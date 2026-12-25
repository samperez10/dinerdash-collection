// PlayFirst Playground 5.0 (Diner Dash 4: Hometown Hero) Win32 Unicode (*W),
// Fibers, DirectSound 8, Registry, WinInet, Shell32, GDI32, and IPHlpApi layer.
#include "pg50.h"
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wctype.h>
#ifdef PG50_ANDROID_LOG
#include <android/log.h>
#endif

enum {
    PG50_WINDOW = 0x5001u,
    PG50_MENU = 0x5002u,
    PG50_HMOD_D3D9 = 0x70010000u,
    PG50_HMOD_KERNEL32 = 0x70000000u,
    PG50_CMDLINE_W_VA = 0x62000u,
    PG50_ENV_W_VA = 0x63000u,
    PG50_ARGV_W_OWNER = 0x7fff00a0u,
};

PG50State* pg50_ensure_state(DD2Process* process) {
    PG50State* st = (PG50State*)process->pg50_state;
    if (!st) {
        st = (PG50State*)calloc(1, sizeof(PG50State));
        st->hmod_d3d9 = PG50_HMOD_D3D9;
        st->cmdline_w_va = PG50_CMDLINE_W_VA;
        st->env_w_va = PG50_ENV_W_VA;
        process->pg50_state = st;
    }
    return st;
}

void pg50_destroy(DD2Process* process) {
    pg50_fibers_destroy(process);
    pg50_d3d9_destroy(process);
    free(process->pg50_state);
    process->pg50_state = NULL;
}

static size_t utf16_to_utf8(const uint8_t* mem, uint32_t va, char* out, size_t cap) {
    if (!va || cap == 0) {
        if (cap) out[0] = '\0';
        return 0;
    }
    size_t n = 0;
    for (uint32_t i = 0;; i++) {
        uint16_t ch = mem_rd16(mem, va + 2 * i);
        if (ch == 0)
            break;
        if (ch < 0x80u) {
            if (n + 1 >= cap) break;
            out[n++] = (char)ch;
        } else if (ch < 0x800u) {
            if (n + 2 >= cap) break;
            out[n++] = (char)(0xC0u | (ch >> 6));
            out[n++] = (char)(0x80u | (ch & 0x3Fu));
        } else {
            if (n + 3 >= cap) break;
            out[n++] = (char)(0xE0u | (ch >> 12));
            out[n++] = (char)(0x80u | ((ch >> 6) & 0x3Fu));
            out[n++] = (char)(0x80u | (ch & 0x3Fu));
        }
    }
    out[n] = '\0';
    return n;
}

static uint32_t utf8_to_utf16(uint8_t* mem, uint32_t dst_va, uint32_t cap_wchars, const char* src) {
    if (!src) src = "";
    uint32_t total = 0;
    const unsigned char* p = (const unsigned char*)src;
    while (*p) {
        uint16_t wc;
        if (*p < 0x80u) {
            wc = *p++;
        } else if ((*p & 0xE0u) == 0xC0u && p[1]) {
            wc = (uint16_t)(((*p & 0x1Fu) << 6) | (p[1] & 0x3Fu));
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u && p[1] && p[2]) {
            wc = (uint16_t)(((*p & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu));
            p += 3;
        } else {
            wc = '?';
            p++;
        }
        if (dst_va && total + 1 < cap_wchars)
            mem_wr16(mem, dst_va + 2 * total, wc);
        total++;
    }
    if (dst_va && cap_wchars > 0) {
        uint32_t term = total < cap_wchars ? total : cap_wchars - 1;
        mem_wr16(mem, dst_va + 2 * term, 0);
    }
    return total;
}

static void fill_find_data_w(uint8_t* mem, uint32_t addr, const char* entry_name, bool is_dir, uint64_t fsize) {
    // WIN32_FIND_DATAW is 592 bytes; cFileName[260] starts at offset 44.
    memset(mem + addr, 0, 592);
    mem_wr32(mem, addr + 0, is_dir ? 0x10u : 0x80u);
    mem_wr32(mem, addr + 28, (uint32_t)(fsize >> 32));
    mem_wr32(mem, addr + 32, (uint32_t)(fsize & 0xffffffffu));
    utf8_to_utf16(mem, addr + 44, 260, entry_name);
}

static inline const char* pg50_virtual_dir(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.virtual_dir) ? p->cfg.virtual_dir : "C:\\DD4";
}
static inline const char* pg50_virtual_save_dir(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.virtual_save_dir) ? p->cfg.virtual_save_dir : "C:\\DD4Save";
}
static inline const char* pg50_exe_path(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.exe_path) ? p->cfg.exe_path : "C:\\DD4\\dinerdash4.exe";
}
static inline const char* pg50_exe_name(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.exe_name) ? p->cfg.exe_name : "dinerdash4.exe";
}

static uint32_t call_wndproc(DD2Process* process, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (!process->window_proc)
        return 0;
    CpuContext* cpu = &process->cpu;
    CpuContext saved = *cpu;
    push32(cpu, lp);
    push32(cpu, wp);
    push32(cpu, msg);
    push32(cpu, hwnd);
    push32(cpu, 0);
    recomp_dispatch(cpu, process->window_proc);
    if (cpu->esp != saved.esp)
        recomp_unimplemented(cpu, process->window_proc, "WndProcW stack imbalance");
    uint32_t ret = cpu->eax;
    *cpu = saved;
    return ret;
}

static bool pop_matching_msg(DD2Process* process, uint32_t min_msg, uint32_t max_msg, bool remove, DD2Msg* out) {
    for (uint32_t i = 0; i < process->msg_count; i++) {
        uint32_t idx = (process->msg_head + i) % DD2_MSG_CAP;
        DD2Msg* m = &process->msgs[idx];
        if ((min_msg || max_msg) && (m->message < min_msg || m->message > max_msg))
            continue;
        *out = *m;
        if (remove) {
            for (uint32_t j = i; j + 1 < process->msg_count; j++) {
                uint32_t cur = (process->msg_head + j) % DD2_MSG_CAP;
                uint32_t next = (process->msg_head + j + 1) % DD2_MSG_CAP;
                process->msgs[cur] = process->msgs[next];
            }
            process->msg_count--;
            process->msg_tail = (process->msg_head + process->msg_count) % DD2_MSG_CAP;
        }
        return true;
    }
    return false;
}

static bool pg50_kernel32(DD2Process* process, uint32_t slot, const char* name) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 0);
    PG50State* st = pg50_ensure_state(process);

    // Fibers (Lua 5.1 Coco)
    if (!strcmp(name, "ConvertThreadToFiber")) {
        finish(cpu, 1, pg50_convert_thread_to_fiber(process, first));
        return true;
    }
    if (!strcmp(name, "CreateFiber")) {
        finish(cpu, 3, pg50_create_fiber(process, first, arg(cpu, 1), arg(cpu, 2)));
        return true;
    }
    if (!strcmp(name, "SwitchToFiber")) {
        uint32_t target = first;
        finish(cpu, 1, 0);
        pg50_switch_to_fiber(process, target);
        return true;
    }
    if (!strcmp(name, "DeleteFiber")) {
        pg50_delete_fiber(process, first);
        finish(cpu, 1, 0);
        return true;
    }

    // Unicode file I/O
    if (!strcmp(name, "CreateFileW")) {
        char path[PATH_MAX];
        utf16_to_utf8(mem, first, path, sizeof(path));
        finish(cpu, 7, dd2_open_file_path(process, path, arg(cpu, 1), arg(cpu, 4)));
        return true;
    }
    if (!strcmp(name, "GetFileAttributesW")) {
        char path[PATH_MAX];
        utf16_to_utf8(mem, first, path, sizeof(path));
        finish(cpu, 1, dd2_get_file_attrs_path(process, path));
        return true;
    }
    if (!strcmp(name, "CreateDirectoryW")) {
        char path[PATH_MAX];
        utf16_to_utf8(mem, first, path, sizeof(path));
        finish(cpu, 2, dd2_create_dir_path(process, path));
        return true;
    }
    if (!strcmp(name, "DeleteFileW")) {
        char path[PATH_MAX];
        utf16_to_utf8(mem, first, path, sizeof(path));
        finish(cpu, 1, dd2_delete_file_path(process, path));
        return true;
    }
    if (!strcmp(name, "FindFirstFileW")) {
        char req[PATH_MAX], entry[260];
        bool is_dir = false;
        uint64_t fsize = 0;
        utf16_to_utf8(mem, first, req, sizeof(req));
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "searchW: %s\n", req);
        uint32_t h = dd2_find_first_path(process, req, entry, sizeof(entry), &is_dir, &fsize);
        if (h != UINT32_MAX)
            fill_find_data_w(mem, arg(cpu, 1), entry, is_dir, fsize);
        finish(cpu, 2, h);
        return true;
    }
    if (!strcmp(name, "FindNextFileW")) {
        char entry[260];
        bool is_dir = false;
        uint64_t fsize = 0;
        bool ok = dd2_find_next_path(process, first, entry, sizeof(entry), &is_dir, &fsize);
        if (ok)
            fill_find_data_w(mem, arg(cpu, 1), entry, is_dir, fsize);
        finish(cpu, 2, ok);
        return true;
    }
    if (!strcmp(name, "GetFullPathNameW")) {
        char src[PATH_MAX];
        utf16_to_utf8(mem, first, src, sizeof(src));
        uint32_t cap = arg(cpu, 1), dst = arg(cpu, 2), part = arg(cpu, 3);
        uint32_t len = utf8_to_utf16(mem, dst, cap, src);
        if (part && dst && cap > len) {
            const char* slash = strrchr(src, '\\');
            const char* slash2 = strrchr(src, '/');
            if (slash2 > slash) slash = slash2;
            uint32_t off = slash ? (uint32_t)(slash - src + 1) : 0;
            mem_wr32(mem, part, dst + 2 * off);
        }
        finish(cpu, 4, len + (cap <= len));
        return true;
    }
    if (!strcmp(name, "GetShortPathNameW")) {
        char src[PATH_MAX];
        utf16_to_utf8(mem, first, src, sizeof(src));
        uint32_t cap = arg(cpu, 2);
        uint32_t len = utf8_to_utf16(mem, arg(cpu, 1), cap, src);
        finish(cpu, 3, len + (cap <= len));
        return true;
    }
    if (!strcmp(name, "GetCurrentDirectoryW") || !strcmp(name, "GetSystemDirectoryW")) {
        const char* path = !strcmp(name, "GetSystemDirectoryW") ? "C:\\Windows\\System32" : pg50_virtual_dir(process);
        uint32_t cap = !strcmp(name, "GetSystemDirectoryW") ? arg(cpu, 1) : first;
        uint32_t dst = !strcmp(name, "GetSystemDirectoryW") ? first : arg(cpu, 1);
        uint32_t len = utf8_to_utf16(mem, dst, cap, path);
        finish(cpu, 2, len + (cap <= len));
        return true;
    }
    if (!strcmp(name, "SetCurrentDirectoryW")) {
        char path[PATH_MAX];
        utf16_to_utf8(mem, first, path, sizeof(path));
        const char* vdir = pg50_virtual_dir(process);
        size_t vlen = strlen(vdir);
        bool valid = !strcasecmp(path, vdir) ||
                     (!strncasecmp(path, vdir, vlen) && (path[vlen] == '\\' || path[vlen] == '/') && path[vlen + 1] == '\0') ||
                     !strcmp(path, ".");
        if (!valid) cpu->last_error = 3;
        finish(cpu, 1, valid);
        return true;
    }
    if (!strcmp(name, "ExpandEnvironmentStringsW")) {
        char src[PATH_MAX];
        utf16_to_utf8(mem, first, src, sizeof(src));
        uint32_t cap = arg(cpu, 2);
        uint32_t len = utf8_to_utf16(mem, arg(cpu, 1), cap, src);
        finish(cpu, 3, len + 1);
        return true;
    }

    // Modules & dynamic loading (d3d9.dll!)
    if (!strcmp(name, "LoadLibraryA")) {
        const char* lib = first ? (const char*)mem + first : "";
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "loadA: %s\n", lib);
        if (!strcasecmp(lib, "d3d9.dll") || !strcasecmp(lib, "d3d9")) {
            cpu->last_error = 0;
            finish(cpu, 1, st->hmod_d3d9);
            return true;
        }
        return false;
    }
    if (!strcmp(name, "GetModuleHandleA") && first) {
        const char* mod = (const char*)mem + first;
        if (!strcasecmp(mod, "d3d9.dll") || !strcasecmp(mod, "d3d9")) {
            finish(cpu, 1, st->hmod_d3d9);
            return true;
        }
        return false;
    }
    if (!strcmp(name, "LoadLibraryW")) {
        char lib[256];
        utf16_to_utf8(mem, first, lib, sizeof(lib));
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "loadW: %s\n", lib);
        if (!strcasecmp(lib, "d3d9.dll") || !strcasecmp(lib, "d3d9")) {
            cpu->last_error = 0;
            finish(cpu, 1, st->hmod_d3d9);
            return true;
        }
        if (!strcasecmp(lib, "kernel32.dll") || !strcasecmp(lib, "kernel32")) {
            cpu->last_error = 0;
            finish(cpu, 1, PG50_HMOD_KERNEL32);
            return true;
        }
        cpu->last_error = 126;
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcmp(name, "GetProcAddress")) {
        uint32_t hmod = first;
        uint32_t proc_arg = arg(cpu, 1);
        const char* proc = proc_arg >= 0x10000u ? (const char*)mem + proc_arg : "";
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "GetProcAddress(%08x, %s)\n", hmod, proc);
        if (hmod == st->hmod_d3d9 && !strcmp(proc, "Direct3DCreate9")) {
            cpu->last_error = 0;
            finish(cpu, 2, PG50_D3D9_CREATE_VA);
            return true;
        }
        cpu->last_error = 127;
        finish(cpu, 2, 0);
        return true;
    }
    if (!strcmp(name, "GetModuleHandleW")) {
        uint32_t handle = 0;
        if (!first) {
            handle = process->cfg.exe_image_base;
        } else {
            char mod[256];
            utf16_to_utf8(mem, first, mod, sizeof(mod));
            if (!strcasecmp(mod, pg50_exe_name(process)))
                handle = process->cfg.exe_image_base;
            else if (!strcasecmp(mod, "kernel32.dll") || !strcasecmp(mod, "kernel32"))
                handle = PG50_HMOD_KERNEL32;
            else if (!strcasecmp(mod, "d3d9.dll") || !strcasecmp(mod, "d3d9"))
                handle = st->hmod_d3d9;
        }
        finish(cpu, 1, handle);
        return true;
    }
    if (!strcmp(name, "GetModuleFileNameW")) {
        const char* path = pg50_exe_path(process);
        uint32_t cap = arg(cpu, 2);
        uint32_t len = utf8_to_utf16(mem, arg(cpu, 1), cap, path);
        finish(cpu, 3, len < cap ? len : cap);
        return true;
    }
    if (!strcmp(name, "GetCommandLineW")) {
        utf8_to_utf16(mem, st->cmdline_w_va, 512, pg50_exe_path(process));
        finish(cpu, 0, st->cmdline_w_va);
        return true;
    }
    if (!strcmp(name, "lstrlenW")) {
        uint32_t n = 0;
        if (first) {
            while (mem_rd16(mem, first + 2 * n))
                n++;
        }
        finish(cpu, 1, n);
        return true;
    }
    if (!strcmp(name, "GetVersion")) {
        finish(cpu, 0, 0x0a280105u); // Windows XP SP2 (5.1.2600)
        return true;
    }
    if (!strcmp(name, "GetUserDefaultLCID")) {
        finish(cpu, 0, 0x0409u); // en-US
        return true;
    }
    if (!strcmp(name, "IsValidLocale")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "EnumSystemLocalesA")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "GetLocaleInfoW")) {
        uint32_t lctype = arg(cpu, 1) & 0xffffu;
        uint32_t dst = arg(cpu, 2), cap = arg(cpu, 3);
        const char* val = "en-US";
        if (lctype == 0x000eu) val = ".";       // LOCALE_SDECIMAL
        else if (lctype == 0x000fu) val = ",";  // LOCALE_STHOUSAND
        else if (lctype == 0x1004u) val = "1252"; // LOCALE_IDEFAULTANSICODEPAGE
        uint32_t len = utf8_to_utf16(mem, dst, cap, val);
        finish(cpu, 4, len + 1);
        return true;
    }
    if (!strcmp(name, "GetVersionExW")) {
        uint32_t sz = mem_rd32(mem, first);
        if (sz != 276 && sz != 284) {
            finish(cpu, 1, 0);
            return true;
        }
        memset(mem + first + 4, 0, sz - 4);
        mem_wr32(mem, first + 4, 5);
        mem_wr32(mem, first + 8, 1);
        mem_wr32(mem, first + 12, 2600);
        mem_wr32(mem, first + 16, 2);
        finish(cpu, 1, 1);
        return true;
    }

    // Synchronization & atomics
    if (!strcmp(name, "InterlockedIncrement")) {
        int32_t v = (int32_t)mem_rd32(mem, first) + 1;
        mem_wr32(mem, first, (uint32_t)v);
        finish(cpu, 1, (uint32_t)v);
        return true;
    }
    if (!strcmp(name, "InterlockedDecrement")) {
        int32_t v = (int32_t)mem_rd32(mem, first) - 1;
        mem_wr32(mem, first, (uint32_t)v);
        finish(cpu, 1, (uint32_t)v);
        return true;
    }
    if (!strcmp(name, "InitializeCriticalSectionAndSpinCount")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "CreateMutexW") || !strcmp(name, "OpenMutexA")) {
        cpu->last_error = 0;
        finish(cpu, 3, 0x40000000u + ++process->mutex_count);
        return true;
    }
    if (!strcmp(name, "CreateEventW") || !strcmp(name, "CreateSemaphoreW")) {
        cpu->last_error = 0;
        finish(cpu, 4, 0x42000000u + ++st->event_count);
        return true;
    }
    if (!strcmp(name, "ReleaseSemaphore")) {
        if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), 1);
        finish(cpu, 3, 1);
        return true;
    }
    if (!strcmp(name, "QueryPerformanceFrequency")) {
        if (first) mem_wr64(mem, first, UINT64_C(1000000));
        finish(cpu, 1, 1);
        return true;
    }
    if (!strcmp(name, "IsDebuggerPresent")) {
        finish(cpu, 0, 0);
        return true;
    }
    if (!strcmp(name, "SetThreadExecutionState")) {
        finish(cpu, 1, first ? first : 0x80000000u);
        return true;
    }
    if (!strcmp(name, "ExitThread")) {
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcmp(name, "TerminateProcess")) {
        process->quit_posted = true;
        pg50_abort_to_main(process, 1);
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "GetProcessHeap")) {
        if (!process->heaps) process->heaps = 1;
        finish(cpu, 0, 1);
        return true;
    }
    if (!strcmp(name, "LocalFree")) {
        dd2_heap_free(process, PG50_ARGV_W_OWNER, first);
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcmp(name, "CreateFileMappingA") || !strcmp(name, "CreateFileMappingW")) {
        uint32_t hfile = first;
        uint32_t fl_protect = arg(cpu, 2);
        uint32_t max_lo = arg(cpu, 4);
        uint32_t size = max_lo;
        if (hfile != UINT32_MAX) {
            uint32_t fi = hfile - 0x100u;
            if (fi >= DD2_MAX_FILES || !process->files[fi]) {
                cpu->last_error = 6; // ERROR_INVALID_HANDLE
                finish(cpu, 6, 0);
                return true;
            }
            DD2FileKind kind = process->file_kind[fi];
            int64_t fsize = 0;
            if (kind == DD2_FILE_ASSET_CUSTOM && process->asset_ops) {
                fsize = process->asset_ops->size(process->files[fi]);
            } else if (kind != DD2_FILE_LOG) {
                FILE* f = (FILE*)process->files[fi];
                fflush(f);
                long saved = ftell(f);
                fseek(f, 0, SEEK_END);
                fsize = ftell(f);
                if (saved >= 0) fseek(f, saved, SEEK_SET);
            }
            if (!size) size = fsize > 0 ? (uint32_t)fsize : 0u;
            if (!size) {
                cpu->last_error = 1006; // ERROR_FILE_INVALID
                finish(cpu, 6, 0);
                return true;
            }
        } else if (!size) {
            size = 4096u;
        }
        uint32_t slot_idx = 64;
        for (uint32_t i = 0; i < 64; i++)
            if (!st->maps[i].active) { slot_idx = i; break; }
        if (slot_idx == 64) {
            cpu->last_error = 8;
            finish(cpu, 6, 0);
            return true;
        }
        st->maps[slot_idx] = (PG50FileMap){
            .active = true,
            .hfile = hfile,
            .size = size,
            .writable = (fl_protect == 4u || fl_protect == 0x40u),
        };
        cpu->last_error = 0;
        finish(cpu, 6, 0x44000000u + slot_idx);
        return true;
    }
    if (!strcmp(name, "OpenFileMappingA")) {
        cpu->last_error = 2;
        finish(cpu, 3, 0);
        return true;
    }
    if (!strcmp(name, "MapViewOfFile")) {
        uint32_t hmap = first;
        uint32_t access = arg(cpu, 1);
        uint32_t off_lo = arg(cpu, 3);
        uint32_t bytes = arg(cpu, 4);
        uint32_t mi = hmap - 0x44000000u;
        if (mi >= 64 || !st->maps[mi].active) {
            cpu->last_error = 6;
            finish(cpu, 5, 0);
            return true;
        }
        PG50FileMap* m = &st->maps[mi];
        if (!bytes) bytes = m->size > off_lo ? m->size - off_lo : 0u;
        uint32_t alloc_sz = bytes ? bytes : 16u;
        uint32_t va = dd2_heap_alloc(process, 0x7fff00b0u, alloc_sz);
        if (!va) {
            cpu->last_error = 8;
            finish(cpu, 5, 0);
            return true;
        }
        memset(mem + va, 0, alloc_sz);
        if (m->hfile != UINT32_MAX && bytes > 0) {
            uint32_t fi = m->hfile - 0x100u;
            if (fi < DD2_MAX_FILES && process->files[fi]) {
                DD2FileKind kind = process->file_kind[fi];
                if (kind == DD2_FILE_ASSET_CUSTOM && process->asset_ops) {
                    int64_t saved = process->asset_ops->tell(process->files[fi]);
                    process->asset_ops->seek(process->files[fi], (int64_t)off_lo, SEEK_SET);
                    process->asset_ops->read(process->files[fi], mem + va, bytes);
                    if (saved >= 0) process->asset_ops->seek(process->files[fi], saved, SEEK_SET);
                } else if (kind != DD2_FILE_LOG) {
                    FILE* f = (FILE*)process->files[fi];
                    fflush(f);
                    long saved = ftell(f);
                    if (fseek(f, (long)off_lo, SEEK_SET) == 0)
                        (void)fread(mem + va, 1, bytes, f);
                    if (saved >= 0) fseek(f, saved, SEEK_SET);
                }
            }
        }
        for (uint32_t i = 0; i < 64; i++) {
            if (!st->views[i].active) {
                st->views[i] = (PG50MapView){
                    .active = true,
                    .va = va,
                    .hfile = m->hfile,
                    .offset = off_lo,
                    .size = bytes,
                    .writable = m->writable && ((access & 2u) != 0),
                };
                break;
            }
        }
        cpu->last_error = 0;
        finish(cpu, 5, va);
        return true;
    }
    if (!strcmp(name, "UnmapViewOfFile")) {
        for (uint32_t i = 0; i < 64; i++) {
            if (st->views[i].active && st->views[i].va == first) {
                PG50MapView v = st->views[i];
                st->views[i].active = false;
                if (v.writable && v.hfile != UINT32_MAX && v.size > 0) {
                    uint32_t fi = v.hfile - 0x100u;
                    if (fi < DD2_MAX_FILES && process->files[fi] && process->file_kind[fi] == DD2_FILE_SAVE) {
                        FILE* f = (FILE*)process->files[fi];
                        long saved = ftell(f);
                        if (fseek(f, (long)v.offset, SEEK_SET) == 0) {
                            (void)fwrite(mem + v.va, 1, v.size, f);
                            fflush(f);
                        }
                        if (saved >= 0) fseek(f, saved, SEEK_SET);
                    }
                }
                break;
            }
        }
        dd2_heap_free(process, 0x7fff00b0u, first);
        finish(cpu, 1, 1);
        return true;
    }
    if (!strcmp(name, "GetEnvironmentVariableA")) {
        cpu->last_error = 203; // ERROR_ENVVAR_NOT_FOUND
        finish(cpu, 3, 0);
        return true;
    }
    if (!strcmp(name, "SetEnvironmentVariableA")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "GetFileType")) {
        finish(cpu, 1, 1); // FILE_TYPE_DISK
        return true;
    }
    if (!strcmp(name, "GetConsoleCP") || !strcmp(name, "GetConsoleOutputCP")) {
        finish(cpu, 0, 1252);
        return true;
    }
    if (!strcmp(name, "GetConsoleMode")) {
        if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), 0);
        finish(cpu, 2, 0);
        return true;
    }
    if (!strcmp(name, "WriteConsoleA") || !strcmp(name, "WriteConsoleW")) {
        if (arg(cpu, 3)) mem_wr32(mem, arg(cpu, 3), arg(cpu, 2));
        finish(cpu, 5, 1);
        return true;
    }
    if (!strcmp(name, "SetStdHandle")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "FormatMessageA") || !strcmp(name, "FormatMessageW")) {
        finish(cpu, 7, 0);
        return true;
    }
    if (!strcmp(name, "GetStringTypeA")) {
        uint32_t src = arg(cpu, 2), count = arg(cpu, 3), dest = arg(cpu, 4);
        if (count == UINT32_MAX) count = (uint32_t)strlen((char*)mem + src) + 1;
        for (uint32_t i = 0; i < count; i++) {
            uint8_t ch = mem[src + i];
            uint16_t flags = 0;
            if (ch >= 'A' && ch <= 'Z') flags |= 0x101;
            if (ch >= 'a' && ch <= 'z') flags |= 0x102;
            if (ch >= '0' && ch <= '9') flags |= 0x004;
            if ((ch >= 9 && ch <= 13) || ch == 32) flags |= 0x008;
            if (ch < 32 || ch == 127) flags |= 0x020;
            if (ch == 9 || ch == 32) flags |= 0x040;
            if ((flags & 4) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) flags |= 0x080;
            if (!flags && ch < 127) flags |= 0x010;
            mem_wr16(mem, dest + 2 * i, flags);
        }
        finish(cpu, 5, 1);
        return true;
    }
    if (!strcmp(name, "CloseHandle")) {
        if (first > 0x42000000u && first <= 0x42000000u + st->event_count) {
            finish(cpu, 1, 1);
            return true;
        }
        if (first >= 0x44000000u && first < 0x44000000u + 64u) {
            st->maps[first - 0x44000000u].active = false;
            finish(cpu, 1, 1);
            return true;
        }
        return false; // Let dd2 files.c / startup.c handle files, mutexes, threads
    }
    if (!strcmp(name, "CreateThread")) {
        uint32_t entry = arg(cpu, 2), param = arg(cpu, 3), tid_out = arg(cpu, 5);
        uint32_t i = process->worker_count;
        if (i < 2) {
            process->workers[i].entry = entry;
            process->workers[i].argument = param;
            process->worker_count++;
        }
        uint32_t tid = i + 2;
        pg50_create_worker(process, entry, param, &tid);
        if (tid_out)
            mem_wr32(mem, tid_out, tid);
        finish(cpu, 6, 0x4100u + i);
        return true;
    }
    if (!strcmp(name, "GetCurrentThreadId")) {
        finish(cpu, 0, pg50_current_tid(process));
        return true;
    }
    if (!strcmp(name, "Sleep")) {
        finish(cpu, 1, 0);
        if (pg50_is_worker_active(process)) {
            pg50_worker_yield(process);
        } else {
            pg50_tick_workers(process);
        }
        return true;
    }
    if (!strcmp(name, "WaitForSingleObject")) {
        bool is_event = (first > 0x42000000u && first <= 0x42000000u + st->event_count);
        if (pg50_is_worker_active(process) && arg(cpu, 1) > 0) {
            // Yield worker when waiting on a semaphore/event so main thread can proceed.
            // Only yield on non-mutex waits OR periodically; mutex handles are 0x40000001..
            uint32_t ms = arg(cpu, 1);
            finish(cpu, 2, 0);
            if (ms != UINT32_MAX || is_event)
                pg50_worker_yield(process);
            return true;
        }
        if (is_event) {
            finish(cpu, 2, 0);
            return true;
        }
        return false;
    }
    if (!strcmp(name, "RaiseException")) {
        recomp_unimplemented(cpu, slot, "RaiseException");
        return true;
    }
    if (!strcmp(name, "RtlUnwind")) {
        finish(cpu, 4, 0);
        return true;
    }
    if (!strcmp(name, "UnhandledExceptionFilter")) {
        finish(cpu, 1, 0);
        return true;
    }
    return false;
}

static bool pg50_user32(DD2Process* process, uint32_t slot, const char* name) {
    (void)slot;
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 0);
    PG50State* st = pg50_ensure_state(process);

    if (!strcmp(name, "RegisterClassW")) {
        process->window_proc = mem_rd32(mem, first + 4);
        finish(cpu, 1, 1);
        return true;
    }
    if (!strcmp(name, "UnregisterClassW")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "LoadIconW") || !strcmp(name, "LoadCursorW")) {
        finish(cpu, 2, arg(cpu, 1));
        return true;
    }
    if (!strcmp(name, "CreateWindowExW")) {
        process->window_style = arg(cpu, 3);
        process->width = arg(cpu, 6);
        process->height = arg(cpu, 7);
        if (!process->width || process->width == 0x80000000u) process->width = 800;
        if (!process->height || process->height == 0x80000000u) process->height = 600;
        utf16_to_utf8(mem, arg(cpu, 2), process->title, sizeof(process->title));
        process->window_created = true;
        call_wndproc(process, PG50_WINDOW, 0x0001u, 0, 0); // WM_CREATE
        finish(cpu, 12, PG50_WINDOW);
        return true;
    }
    if (!strcmp(name, "FindWindowW")) {
        finish(cpu, 2, 0);
        return true;
    }
    if (!strcmp(name, "GetWindowLongW")) {
        int32_t idx = (int32_t)arg(cpu, 1);
        uint32_t val = idx == -16 ? process->window_style : idx == -21 ? process->user_data : 0;
        finish(cpu, 2, val);
        return true;
    }
    if (!strcmp(name, "SetWindowLongW")) {
        int32_t idx = (int32_t)arg(cpu, 1);
        uint32_t val = arg(cpu, 2), old = 0;
        if (idx == -16) { old = process->window_style; process->window_style = val; }
        else if (idx == -21) { old = process->user_data; process->user_data = val; }
        else if (idx == -4) { old = process->window_proc; process->window_proc = val; }
        finish(cpu, 3, old);
        return true;
    }
    if (!strcmp(name, "GetClassLongW") || !strcmp(name, "SetClassLongW")) {
        finish(cpu, name[0] == 'G' ? 2 : 3, 0);
        return true;
    }
    if (!strcmp(name, "DefWindowProcW")) {
        finish(cpu, 4, 0);
        return true;
    }
    if (!strcmp(name, "CallWindowProcW") || !strcmp(name, "CallWindowProcA")) {
        uint32_t fn = first;
        uint32_t res = 0;
        if (fn >= 0x400000u && fn < 0x10000000u) {
            uint32_t saved_wp = process->window_proc;
            process->window_proc = fn;
            res = call_wndproc(process, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3), arg(cpu, 4));
            process->window_proc = saved_wp;
        }
        finish(cpu, 5, res);
        return true;
    }
    if (!strcmp(name, "PeekMessageW")) {
        uint32_t msg_addr = first;
        uint32_t min_msg = arg(cpu, 2), max_msg = arg(cpu, 3), flags = arg(cpu, 4);
        DD2Msg m;
        if (pop_matching_msg(process, min_msg, max_msg, (flags & 1u) != 0, &m)) {
            mem_wr32(mem, msg_addr + 0, m.hwnd);
            mem_wr32(mem, msg_addr + 4, m.message);
            mem_wr32(mem, msg_addr + 8, m.wparam);
            mem_wr32(mem, msg_addr + 12, m.lparam);
            mem_wr32(mem, msg_addr + 16, m.time);
            mem_wr32(mem, msg_addr + 20, (uint32_t)m.x);
            mem_wr32(mem, msg_addr + 24, (uint32_t)m.y);
            if (flags & 1u) {
                process->mouse_x = m.x;
                process->mouse_y = m.y;
            }
            finish(cpu, 5, 1);
            return true;
        }
        dd2_audio_tick(process);
        pg50_tick_workers(process);
        dd2_idle(process);
        if (pop_matching_msg(process, min_msg, max_msg, (flags & 1u) != 0, &m)) {
            mem_wr32(mem, msg_addr + 0, m.hwnd);
            mem_wr32(mem, msg_addr + 4, m.message);
            mem_wr32(mem, msg_addr + 8, m.wparam);
            mem_wr32(mem, msg_addr + 12, m.lparam);
            mem_wr32(mem, msg_addr + 16, m.time);
            mem_wr32(mem, msg_addr + 20, (uint32_t)m.x);
            mem_wr32(mem, msg_addr + 24, (uint32_t)m.y);
            if (flags & 1u) {
                process->mouse_x = m.x;
                process->mouse_y = m.y;
            }
            finish(cpu, 5, 1);
            return true;
        }
        finish(cpu, 5, 0);
        return true;
    }
    if (!strcmp(name, "DispatchMessageW")) {
        uint32_t hwnd = mem_rd32(mem, first + 0);
        uint32_t msg = mem_rd32(mem, first + 4);
        uint32_t wp = mem_rd32(mem, first + 8);
        uint32_t lp = mem_rd32(mem, first + 12);
        uint32_t res = (msg != 0x0012u) ? call_wndproc(process, hwnd, msg, wp, lp) : 0;
        finish(cpu, 1, res);
        return true;
    }
    if (!strcmp(name, "PostMessageW")) {
        dd2_post_msg(process, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3), process->mouse_x, process->mouse_y);
        finish(cpu, 4, 1);
        return true;
    }
    if (!strcmp(name, "SendMessageW") || !strcmp(name, "SendMessageA")) {
        uint32_t res = call_wndproc(process, first, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3));
        finish(cpu, 4, res);
        return true;
    }
    if (!strcmp(name, "SetWindowTextW")) {
        utf16_to_utf8(mem, arg(cpu, 1), process->title, sizeof(process->title));
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "CreateIconIndirect")) {
        finish(cpu, 1, 0x5600u + ++st->gdi_count);
        return true;
    }
    if (!strcmp(name, "DestroyIcon")) {
        finish(cpu, 1, 1);
        return true;
    }
    if (!strcmp(name, "EnumDisplaySettingsW")) {
        uint32_t mode = arg(cpu, 1), dm = arg(cpu, 2);
        if (mode == UINT32_MAX || mode == 0 || mode == UINT32_MAX - 1u) {
            // DEVMODEW is 220 bytes: dmSize@68=220, dmFields@72, dmBitsPerPel@168, dmPelsWidth@172, dmPelsHeight@176, dmDisplayFrequency@184
            memset(mem + dm, 0, 220);
            mem_wr16(mem, dm + 68, 220);
            mem_wr32(mem, dm + 72, 0x005c0000u);
            mem_wr32(mem, dm + 168, 32);
            mem_wr32(mem, dm + 172, 800);
            mem_wr32(mem, dm + 176, 600);
            mem_wr32(mem, dm + 184, 60);
            finish(cpu, 3, 1);
        } else {
            finish(cpu, 3, 0);
        }
        return true;
    }
    if (!strcmp(name, "SystemParametersInfoA") || !strcmp(name, "SystemParametersInfoW")) {
        uint32_t action = first, param = arg(cpu, 2);
        if (action == 48 && param) { // SPI_GETWORKAREA
            mem_wr32(mem, param + 0, 0);
            mem_wr32(mem, param + 4, 0);
            mem_wr32(mem, param + 8, 800);
            mem_wr32(mem, param + 12, 600);
        }
        finish(cpu, 4, 1);
        return true;
    }
    if (!strcmp(name, "GetWindowInfo")) {
        uint32_t pwi = arg(cpu, 1);
        if (pwi) {
            memset(mem + pwi, 0, 60);
            mem_wr32(mem, pwi + 0, 60);
            mem_wr32(mem, pwi + 12, process->width ? process->width : 800);
            mem_wr32(mem, pwi + 16, process->height ? process->height : 600);
            mem_wr32(mem, pwi + 28, process->width ? process->width : 800);
            mem_wr32(mem, pwi + 32, process->height ? process->height : 600);
            mem_wr32(mem, pwi + 36, process->window_style);
        }
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "GetWindowPlacement")) {
        uint32_t wp = arg(cpu, 1);
        if (wp) {
            memset(mem + wp, 0, 44);
            mem_wr32(mem, wp + 0, 44);
            mem_wr32(mem, wp + 8, 1); // SW_SHOWNORMAL
            mem_wr32(mem, wp + 36, process->width ? process->width : 800);
            mem_wr32(mem, wp + 40, process->height ? process->height : 600);
        }
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "SetWindowPlacement")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "GetParent")) {
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcmp(name, "IsWindow") || !strcmp(name, "IsWindowVisible")) {
        finish(cpu, 1, first == PG50_WINDOW);
        return true;
    }
    if (!strcmp(name, "IsZoomed") || !strcmp(name, "IsIconic")) {
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcmp(name, "GetCapture")) {
        finish(cpu, 0, 0);
        return true;
    }
    if (!strcmp(name, "AdjustWindowRect")) {
        finish(cpu, 3, 1);
        return true;
    }
    if (!strcmp(name, "GetMenu")) {
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcmp(name, "SetMenu")) {
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "DestroyMenu") || !strcmp(name, "DestroyAcceleratorTable")) {
        finish(cpu, 1, 1);
        return true;
    }
    if (!strcmp(name, "SetMenuItemInfoW")) {
        finish(cpu, 4, 1);
        return true;
    }
    if (!strcmp(name, "TranslateAcceleratorW")) {
        finish(cpu, 3, 0);
        return true;
    }
    if (!strcmp(name, "ClipCursor") || !strcmp(name, "TrackMouseEvent")) {
        finish(cpu, 1, 1);
        return true;
    }
    if (!strcmp(name, "SetCursorPos")) {
        process->mouse_x = (int32_t)first;
        process->mouse_y = (int32_t)arg(cpu, 1);
        finish(cpu, 2, 1);
        return true;
    }
    if (!strcmp(name, "SetTimer")) {
        finish(cpu, 4, ++st->timer_count);
        return true;
    }
    if (!strcmp(name, "SetWindowsHookExW")) {
        finish(cpu, 4, 0x5500u + ++st->hook_count);
        return true;
    }
    if (!strcmp(name, "UnhookWindowsHookEx")) {
        finish(cpu, 1, 1);
        return true;
    }
    if (!strcmp(name, "CallNextHookEx")) {
        finish(cpu, 4, 0);
        return true;
    }
    if (!strcmp(name, "GetIconInfo")) {
        uint32_t info = arg(cpu, 1);
        if (info) memset(mem + info, 0, 20);
        finish(cpu, 2, 0);
        return true;
    }
    if (!strcmp(name, "MessageBoxW")) {
        char text[512], cap[256];
        utf16_to_utf8(mem, arg(cpu, 1), text, sizeof(text));
        utf16_to_utf8(mem, arg(cpu, 2), cap, sizeof(cap));
        fprintf(stderr, "PG50 MessageBoxW [%s]: %s\n", cap, text);
#ifdef PG50_ANDROID_LOG
        __android_log_print(ANDROID_LOG_WARN, "PG50", "MessageBoxW [%s]: %s", cap, text);
#endif
        finish(cpu, 4, 1); // IDOK
        return true;
    }
    if (!strcmp(name, "OpenClipboard") || !strcmp(name, "CloseClipboard") ||
        !strcmp(name, "EmptyClipboard") || !strcmp(name, "IsClipboardFormatAvailable")) {
        finish(cpu, (!strcmp(name, "CloseClipboard") || !strcmp(name, "EmptyClipboard")) ? 0 : 1, 0);
        return true;
    }
    if (!strcmp(name, "GetClipboardData")) {
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcmp(name, "SetClipboardData")) {
        finish(cpu, 2, 0);
        return true;
    }
    return false;
}

bool pg50_import_call(DD2Process* process, uint32_t slot, const char* dll, const char* name) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 0);
    PG50State* st = pg50_ensure_state(process);

    if (!strcasecmp(dll, "kernel32.dll"))
        return pg50_kernel32(process, slot, name);
    if (!strcasecmp(dll, "user32.dll"))
        return pg50_user32(process, slot, name);
    if (!strcasecmp(dll, "dsound.dll") && (!strcmp(name, "ord_11") || !strcmp(name, "DirectSoundCreate8"))) {
        dd2_audio_create(process);
        return true;
    }
    if (!strcasecmp(dll, "winmm.dll") && (!strcmp(name, "timeBeginPeriod") || !strcmp(name, "timeEndPeriod"))) {
        finish(cpu, 1, 0);
        return true;
    }
    if (!strcasecmp(dll, "iphlpapi.dll") && !strcmp(name, "GetAdaptersInfo")) {
        finish(cpu, 2, 232); // ERROR_NO_DATA
        return true;
    }
    if (!strcasecmp(dll, "advapi32.dll")) {
        if (!strcmp(name, "RegOpenKeyExW") || !strcmp(name, "RegOpenKeyExA")) { finish(cpu, 5, 2); return true; }
        if (!strcmp(name, "RegQueryValueExW")) { finish(cpu, 6, 2); return true; }
        if (!strcmp(name, "RegSetValueExA") || !strcmp(name, "RegSetValueExW")) { finish(cpu, 6, 0); return true; }
        if (!strcmp(name, "RegCloseKey")) { finish(cpu, 1, 0); return true; }
        return false;
    }
    if (!strcasecmp(dll, "oleaut32.dll")) {
        if (!strcmp(name, "SysAllocString")) {
            uint32_t n = 0;
            if (first) { while (mem_rd16(mem, first + 2 * n)) n++; }
            uint32_t block = dd2_heap_alloc(process, 0x7fff00c0u, 4 + (n + 1) * 2);
            if (block) {
                mem_wr32(mem, block, n * 2);
                if (first && n) memcpy(mem + block + 4, mem + first, n * 2);
                mem_wr16(mem, block + 4 + n * 2, 0);
            }
            finish(cpu, 1, block ? block + 4 : 0);
            return true;
        }
        if (!strcmp(name, "SysFreeString")) {
            if (first >= 4) dd2_heap_free(process, 0x7fff00c0u, first - 4);
            finish(cpu, 1, 0);
            return true;
        }
        return false;
    }
    if (!strcasecmp(dll, "shell32.dll")) {
        if (!strcmp(name, "SHGetSpecialFolderPathW")) {
            const char* path = pg50_virtual_save_dir(process);
            uint32_t dst = arg(cpu, 1);
            if (process->save_dir && dst) {
                utf8_to_utf16(mem, dst, 260, path);
                finish(cpu, 4, 1);
            } else {
                finish(cpu, 4, 0);
            }
            return true;
        }
        if (!strcmp(name, "CommandLineToArgvW")) {
            uint32_t out_argc = arg(cpu, 1);
            uint32_t block = dd2_heap_alloc(process, PG50_ARGV_W_OWNER, 520);
            if (block) {
                mem_wr32(mem, block + 0, block + 8);
                mem_wr32(mem, block + 4, 0);
                utf8_to_utf16(mem, block + 8, 250, pg50_exe_path(process));
            }
            if (out_argc) mem_wr32(mem, out_argc, block ? 1 : 0);
            finish(cpu, 2, block);
            return true;
        }
        if (!strcmp(name, "ExtractIconW")) {
            finish(cpu, 3, 0);
            return true;
        }
        if (!strcmp(name, "ShellExecuteW")) {
            finish(cpu, 6, 33);
            return true;
        }
        return false;
    }
    if (!strcasecmp(dll, "version.dll")) {
        if (!strcmp(name, "GetFileVersionInfoSizeW")) {
            if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), 0);
            finish(cpu, 2, 64);
            return true;
        }
        if (!strcmp(name, "GetFileVersionInfoW")) {
            uint32_t len = arg(cpu, 2), dst = arg(cpu, 3);
            if (len >= 52 && dst) {
                uint32_t vms = process->cfg.version_ms ? process->cfg.version_ms : 0x00010000u;
                uint32_t vls = process->cfg.version_ls ? process->cfg.version_ls : 0x00010012u;
                memset(mem + dst, 0, 52);
                mem_wr32(mem, dst + 0, 0xfeef04bdu);
                mem_wr32(mem, dst + 4, 0x00010000u);
                mem_wr32(mem, dst + 8, vms);
                mem_wr32(mem, dst + 12, vls);
                mem_wr32(mem, dst + 16, vms);
                mem_wr32(mem, dst + 20, vls);
                finish(cpu, 4, 1);
            } else {
                finish(cpu, 4, 0);
            }
            return true;
        }
        if (!strcmp(name, "VerQueryValueW")) {
            uint32_t block = first;
            char sub[64];
            utf16_to_utf8(mem, arg(cpu, 1), sub, sizeof(sub));
            uint32_t out_ptr = arg(cpu, 2), out_len = arg(cpu, 3);
            if (!strcmp(sub, "\\")) {
                if (out_ptr) mem_wr32(mem, out_ptr, block);
                if (out_len) mem_wr32(mem, out_len, 52);
                finish(cpu, 4, 1);
            } else {
                if (out_ptr) mem_wr32(mem, out_ptr, 0);
                if (out_len) mem_wr32(mem, out_len, 0);
                finish(cpu, 4, 0);
            }
            return true;
        }
        return false;
    }
    if (!strcasecmp(dll, "wininet.dll")) {
        cpu->last_error = 12007;
        if (!strcmp(name, "InternetOpenW")) { finish(cpu, 5, 0); return true; }
        if (!strcmp(name, "InternetConnectW") || !strcmp(name, "HttpOpenRequestW")) { finish(cpu, 8, 0); return true; }
        if (!strcmp(name, "InternetOpenUrlW")) { finish(cpu, 6, 0); return true; }
        if (!strcmp(name, "HttpSendRequestW")) { finish(cpu, 5, 0); return true; }
        if (!strcmp(name, "InternetCloseHandle")) { finish(cpu, 1, 1); return true; }
        if (!strcmp(name, "InternetReadFile") || !strcmp(name, "InternetQueryDataAvailable") ||
            !strcmp(name, "InternetSetOptionW") || !strcmp(name, "InternetQueryOptionW") ||
            !strcmp(name, "HttpAddRequestHeadersW") || !strcmp(name, "InternetCrackUrlW")) {
            finish(cpu, 4, 0);
            return true;
        }
        return false;
    }
    if (!strcasecmp(dll, "gdi32.dll")) {
        if (!strcmp(name, "CreateCompatibleDC")) { finish(cpu, 1, 0x6200u + ++st->gdi_count); return true; }
        if (!strcmp(name, "CreateBitmap")) { finish(cpu, 5, 0x6300u + ++st->gdi_count); return true; }
        if (!strcmp(name, "CreateDIBSection")) {
            uint32_t pbmi = arg(cpu, 1), ppv = arg(cpu, 3);
            int32_t w = pbmi ? (int32_t)mem_rd32(mem, pbmi + 4) : 32;
            int32_t h = pbmi ? (int32_t)mem_rd32(mem, pbmi + 8) : 32;
            if (w < 0) w = -w; if (h < 0) h = -h;
            if (!w || w > 2048) w = 32; if (!h || h > 2048) h = 32;
            uint32_t bits = dd2_heap_alloc(process, 0x7fff00d0u, (uint32_t)(w * h * 4));
            if (ppv) mem_wr32(mem, ppv, bits);
            finish(cpu, 6, bits ? (0x6300u + ++st->gdi_count) : 0);
            return true;
        }
        if (!strcmp(name, "DeleteDC") || !strcmp(name, "DeleteObject")) { finish(cpu, 1, 1); return true; }
        if (!strcmp(name, "SelectObject")) { finish(cpu, 2, 0x6100u); return true; }
        if (!strcmp(name, "BitBlt")) { finish(cpu, 9, 1); return true; }
        if (!strcmp(name, "StretchBlt")) { finish(cpu, 11, 1); return true; }
        if (!strcmp(name, "SetTextColor")) { finish(cpu, 2, 0); return true; }
        if (!strcmp(name, "SetBkMode")) { finish(cpu, 2, 1); return true; }
        if (!strcmp(name, "GetPaletteEntries")) { finish(cpu, 4, 0); return true; }
        if (!strcmp(name, "GetDIBits")) { finish(cpu, 7, 0); return true; }
        if (!strcmp(name, "GetObjectW")) {
            uint32_t sz = arg(cpu, 1), buf = arg(cpu, 2);
            if (buf && sz) memset(mem + buf, 0, sz);
            finish(cpu, 3, 0);
            return true;
        }
        if (!strcmp(name, "GetTextMetricsW") || !strcmp(name, "GetTextMetricsA")) {
            uint32_t tm = arg(cpu, 1);
            if (tm) {
                memset(mem + tm, 0, 56);
                mem_wr32(mem, tm + 0, 16); // tmHeight
                mem_wr32(mem, tm + 4, 13); // tmAscent
                mem_wr32(mem, tm + 8, 3);  // tmDescent
                mem_wr32(mem, tm + 20, 8); // tmAveCharWidth
                mem_wr32(mem, tm + 24, 16); // tmMaxCharWidth
            }
            finish(cpu, 2, 1);
            return true;
        }
        return false;
    }
    return false;
}

bool pg50_dispatch_external(DD2Process* process, uint32_t va) {
    if (va >= PG50_D3D9_VA_START && va < PG50_D3D9_VA_END)
        return pg50_d3d9_dispatch(process, va);
    return false;
}
