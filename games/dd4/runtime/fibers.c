// Portable Win32 Fiber implementation for PlayFirst Playground 5.0 (Lua 5.1 Coco).
// Uses lockstep pthread + condvar handoff so only one fiber ever touches CpuContext
// or guest memory at a time, with zero dependence on deprecated ucontext APIs.
#include "pg50.h"
#include <stdlib.h>
#include <string.h>

#define PG50_MAX_FIBERS 128
#define PG50_FIBER_HANDLE_BASE 0x60000100u
#define PG50_FIBER_HEAP_OWNER 0x7fff00f0u

typedef struct PG50Fiber {
    bool active;
    bool is_main;
    bool is_worker;
    bool exited;
    bool deleted;
    bool thread_started;
    uint32_t handle;
    uint32_t tid;
    uint32_t param;
    uint32_t start_va;
    uint32_t stack_va;
    uint32_t stack_size;
    CpuContext ctx;
    pthread_t thread;
    pthread_cond_t cond;
    jmp_buf exit_jb;
    DD2Process* process;
    int index;
} PG50Fiber;

typedef struct PG50FiberManager {
    pthread_mutex_t lock;
    int active_idx;
    int worker_caller_idx;
    int abort_code;
    bool in_worker_tick;
    PG50Fiber fibers[PG50_MAX_FIBERS];
} PG50FiberManager;

static PG50FiberManager* ensure_fibers(DD2Process* process) {
    PG50State* st = pg50_ensure_state(process);
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    if (!mgr) {
        mgr = (PG50FiberManager*)calloc(1, sizeof(PG50FiberManager));
        pthread_mutex_init(&mgr->lock, NULL);
        mgr->active_idx = -1;
        st->fibers = mgr;
    }
    return mgr;
}

static int find_fiber_idx(PG50FiberManager* mgr, uint32_t handle) {
    if (handle < PG50_FIBER_HANDLE_BASE)
        return -1;
    uint32_t diff = handle - PG50_FIBER_HANDLE_BASE;
    if (diff & 0xFu)
        return -1;
    uint32_t idx = diff >> 4;
    if (idx >= PG50_MAX_FIBERS || !mgr->fibers[idx].active)
        return -1;
    return (int)idx;
}

static void* fiber_thread_entry(void* argp) {
    PG50Fiber* f = (PG50Fiber*)argp;
    DD2Process* process = f->process;
    PG50FiberManager* mgr = ensure_fibers(process);

    pthread_mutex_lock(&mgr->lock);
    while (mgr->active_idx != f->index && !f->deleted)
        pthread_cond_wait(&f->cond, &mgr->lock);
    bool del = f->deleted;
    pthread_mutex_unlock(&mgr->lock);

    if (del)
        return NULL;

    if (setjmp(f->exit_jb) == 0) {
        recomp_dispatch(&process->cpu, f->start_va);
    }

    // If a cooperative worker returned normally, hand control back to its caller fiber.
    pthread_mutex_lock(&mgr->lock);
    f->exited = true;
    int ret_idx = (f->is_worker && mgr->worker_caller_idx >= 0 && mgr->fibers[mgr->worker_caller_idx].active)
                      ? mgr->worker_caller_idx
                      : 0;
    if (mgr->active_idx == f->index && mgr->fibers[ret_idx].active) {
        f->ctx = process->cpu;
        process->cpu = mgr->fibers[ret_idx].ctx;
        mem_wr32(process->cpu.mem, process->cpu.teb_self + 0x10u, mgr->fibers[ret_idx].handle);
        mgr->active_idx = ret_idx;
        pthread_cond_signal(&mgr->fibers[ret_idx].cond);
    }
    pthread_mutex_unlock(&mgr->lock);
    return NULL;
}

uint32_t pg50_convert_thread_to_fiber(DD2Process* process, uint32_t param) {
    PG50FiberManager* mgr = ensure_fibers(process);
    pthread_mutex_lock(&mgr->lock);
    PG50Fiber* f = &mgr->fibers[0];
    if (!f->active) {
        memset(f, 0, sizeof(*f));
        f->active = true;
        f->is_main = true;
        f->handle = PG50_FIBER_HANDLE_BASE;
        f->tid = 1;
        f->param = param;
        f->process = process;
        f->index = 0;
        pthread_cond_init(&f->cond, NULL);
        mgr->active_idx = 0;
    } else {
        f->param = param;
    }
    mem_wr32(process->cpu.mem, process->cpu.teb_self + 0x10u, f->handle);
    uint32_t h = f->handle;
    pthread_mutex_unlock(&mgr->lock);
    return h;
}

static uint32_t create_fiber_internal(DD2Process* process, uint32_t stack_size, uint32_t start_va,
                                      uint32_t param, bool is_worker, uint32_t* out_tid) {
    PG50FiberManager* mgr = ensure_fibers(process);
    // Ensure main fiber slot 0 exists before any worker/fiber runs
    if (!mgr->fibers[0].active)
        pg50_convert_thread_to_fiber(process, 0);

    uint32_t bytes = stack_size < 0x20000u ? 0x20000u : ((stack_size + 0xFFFu) & ~0xFFFu);
    if (bytes > 0x100000u)
        bytes = 0x100000u;

    pthread_mutex_lock(&mgr->lock);
    int slot = -1;
    for (int i = 1; i < PG50_MAX_FIBERS; i++) {
        if (!mgr->fibers[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&mgr->lock);
        return 0;
    }

    uint32_t stack_va = dd2_heap_alloc(process, PG50_FIBER_HEAP_OWNER, bytes);
    if (!stack_va) {
        pthread_mutex_unlock(&mgr->lock);
        return 0;
    }

    PG50Fiber* f = &mgr->fibers[slot];
    memset(f, 0, sizeof(*f));
    f->active = true;
    f->is_main = false;
    f->is_worker = is_worker;
    f->handle = PG50_FIBER_HANDLE_BASE + (uint32_t)slot * 0x10u;
    f->tid = is_worker ? (uint32_t)(slot + 1) : 1u;
    f->param = param;
    f->start_va = start_va;
    f->stack_va = stack_va;
    f->stack_size = bytes;
    f->process = process;
    f->index = slot;
    f->ctx = process->cpu;
    f->ctx.jumps = NULL;
    f->ctx.fs0 = UINT32_MAX;
    f->ctx.esp = (stack_va + bytes - 16u) & ~15u;
    f->ctx.ebp = 0;
    // __stdcall entry: [esp] = return address (0), [esp+4] = lpParameter
    mem_wr32(process->cpu.mem, f->ctx.esp + 0u, 0u);
    mem_wr32(process->cpu.mem, f->ctx.esp + 4u, param);

    pthread_cond_init(&f->cond, NULL);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 4 * 1024 * 1024);
    int rc = pthread_create(&f->thread, &attr, fiber_thread_entry, f);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        pthread_cond_destroy(&f->cond);
        dd2_heap_free(process, PG50_FIBER_HEAP_OWNER, stack_va);
        f->active = false;
        pthread_mutex_unlock(&mgr->lock);
        return 0;
    }
    f->thread_started = true;
    uint32_t h = f->handle;
    if (out_tid) *out_tid = f->tid;
    pthread_mutex_unlock(&mgr->lock);
    return h;
}

uint32_t pg50_create_fiber(DD2Process* process, uint32_t stack_size, uint32_t start_va, uint32_t param) {
    return create_fiber_internal(process, stack_size, start_va, param, false, NULL);
}

uint32_t pg50_create_worker(DD2Process* process, uint32_t start_va, uint32_t param, uint32_t* out_tid) {
    return create_fiber_internal(process, 0x40000u, start_va, param, true, out_tid);
}

bool pg50_is_worker_active(DD2Process* process) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers) return false;
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    return mgr->active_idx > 0 && mgr->fibers[mgr->active_idx].is_worker;
}

uint32_t pg50_current_tid(DD2Process* process) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers) return 1u;
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    if (mgr->active_idx >= 0 && mgr->active_idx < PG50_MAX_FIBERS && mgr->fibers[mgr->active_idx].active)
        return mgr->fibers[mgr->active_idx].tid;
    return 1u;
}

int pg50_active_fiber_index(DD2Process* process) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers) return 0;
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    return mgr->active_idx >= 0 ? mgr->active_idx : 0;
}

void pg50_abort_to_main(DD2Process* process, int code) {
    if (!process || !process->exit_jump)
        return;
    if (!code) code = 1;
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers) {
        longjmp(*process->exit_jump, code);
    }
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    pthread_mutex_lock(&mgr->lock);
    int cur = mgr->active_idx;
    if (cur <= 0 || !mgr->fibers[0].active) {
        pthread_mutex_unlock(&mgr->lock);
        longjmp(*process->exit_jump, code);
    }
    // Hand control back to Fiber 0 so longjmp(*process->exit_jump) always runs on Fiber 0's OS stack.
    mgr->abort_code = code;
    mgr->fibers[cur].ctx = process->cpu;
    process->cpu = mgr->fibers[0].ctx;
    mem_wr32(process->cpu.mem, process->cpu.teb_self + 0x10u, mgr->fibers[0].handle);
    mgr->active_idx = 0;
    pthread_cond_signal(&mgr->fibers[0].cond);
    while (!mgr->fibers[cur].deleted)
        pthread_cond_wait(&mgr->fibers[cur].cond, &mgr->lock);
    pthread_mutex_unlock(&mgr->lock);
    longjmp(mgr->fibers[cur].exit_jb, 1);
}

void pg50_worker_yield(DD2Process* process) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers) return;
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    int ret_idx = (mgr->worker_caller_idx >= 0 && mgr->fibers[mgr->worker_caller_idx].active)
                      ? mgr->worker_caller_idx
                      : 0;
    if (mgr->active_idx > 0 && mgr->fibers[mgr->active_idx].is_worker && mgr->fibers[ret_idx].active) {
        pg50_switch_to_fiber(process, mgr->fibers[ret_idx].handle);
    }
}

void pg50_tick_workers(DD2Process* process) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers) return;
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    int cur = mgr->active_idx;
    if (cur < 0 || cur >= PG50_MAX_FIBERS || mgr->fibers[cur].is_worker || mgr->in_worker_tick)
        return;
    mgr->in_worker_tick = true;
    mgr->worker_caller_idx = cur;
    for (int i = 1; i < PG50_MAX_FIBERS; i++) {
        if (mgr->fibers[i].active && mgr->fibers[i].is_worker && !mgr->fibers[i].exited && !mgr->fibers[i].deleted) {
            pg50_switch_to_fiber(process, mgr->fibers[i].handle);
        }
    }
    mgr->in_worker_tick = false;
}

void pg50_switch_to_fiber(DD2Process* process, uint32_t target_handle) {
    PG50FiberManager* mgr = ensure_fibers(process);
    pthread_mutex_lock(&mgr->lock);
    int cur = mgr->active_idx;
    if (cur < 0) {
        // Implicitly treat current thread as main fiber if not yet converted
        pthread_mutex_unlock(&mgr->lock);
        pg50_convert_thread_to_fiber(process, 0);
        pthread_mutex_lock(&mgr->lock);
        cur = mgr->active_idx;
    }
    int dst = find_fiber_idx(mgr, target_handle);
    if (dst < 0 || dst == cur) {
        pthread_mutex_unlock(&mgr->lock);
        return;
    }

    mgr->fibers[cur].ctx = process->cpu;
    process->cpu = mgr->fibers[dst].ctx;
    mem_wr32(process->cpu.mem, process->cpu.teb_self + 0x10u, mgr->fibers[dst].handle);
    mgr->active_idx = dst;
    pthread_cond_signal(&mgr->fibers[dst].cond);

    while (mgr->active_idx != cur && !mgr->fibers[cur].deleted)
        pthread_cond_wait(&mgr->fibers[cur].cond, &mgr->lock);

    bool del = mgr->fibers[cur].deleted;
    bool is_main = mgr->fibers[cur].is_main;
    int abort_code = is_main ? mgr->abort_code : 0;
    pthread_mutex_unlock(&mgr->lock);

    if (abort_code && process->exit_jump) {
        longjmp(*process->exit_jump, abort_code);
    }
    if (del && !is_main) {
        longjmp(mgr->fibers[cur].exit_jb, 1);
    }
}

void pg50_delete_fiber(DD2Process* process, uint32_t target_handle) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers)
        return;
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    pthread_mutex_lock(&mgr->lock);
    int idx = find_fiber_idx(mgr, target_handle);
    if (idx <= 0 || idx == mgr->active_idx) {
        pthread_mutex_unlock(&mgr->lock);
        return;
    }
    PG50Fiber* f = &mgr->fibers[idx];
    f->deleted = true;
    pthread_cond_signal(&f->cond);
    bool join = f->thread_started;
    pthread_t th = f->thread;
    uint32_t stack_va = f->stack_va;
    pthread_mutex_unlock(&mgr->lock);

    if (join)
        pthread_join(th, NULL);

    pthread_mutex_lock(&mgr->lock);
    pthread_cond_destroy(&f->cond);
    if (stack_va)
        dd2_heap_free(process, PG50_FIBER_HEAP_OWNER, stack_va);
    memset(f, 0, sizeof(*f));
    pthread_mutex_unlock(&mgr->lock);
}

void pg50_fibers_destroy(DD2Process* process) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st || !st->fibers)
        return;
    PG50FiberManager* mgr = (PG50FiberManager*)st->fibers;
    for (int i = 1; i < PG50_MAX_FIBERS; i++) {
        if (mgr->fibers[i].active)
            pg50_delete_fiber(process, mgr->fibers[i].handle);
    }
    if (mgr->fibers[0].active) {
        pthread_cond_destroy(&mgr->fibers[0].cond);
        mgr->fibers[0].active = false;
    }
    pthread_mutex_destroy(&mgr->lock);
    free(mgr);
    st->fibers = NULL;
}
