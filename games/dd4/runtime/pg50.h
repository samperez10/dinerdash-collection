#pragma once
#include "startup.h"
#include <pthread.h>

// Shared Playground 5.0 (Diner Dash 4) runtime interfaces.
bool pg50_import_call(DD2Process* process, uint32_t slot, const char* dll, const char* name);
bool pg50_dispatch_external(DD2Process* process, uint32_t va);
void pg50_destroy(DD2Process* process);

// Win32 Fibers (Lua 5.1 Coco coroutines) & cooperative worker threads — fibers.c
uint32_t pg50_convert_thread_to_fiber(DD2Process* process, uint32_t param);
uint32_t pg50_create_fiber(DD2Process* process, uint32_t stack_size, uint32_t start_va, uint32_t param);
void pg50_switch_to_fiber(DD2Process* process, uint32_t target_handle);
void pg50_delete_fiber(DD2Process* process, uint32_t target_handle);
uint32_t pg50_create_worker(DD2Process* process, uint32_t start_va, uint32_t param, uint32_t* out_tid);
bool pg50_is_worker_active(DD2Process* process);
void pg50_worker_yield(DD2Process* process);
void pg50_tick_workers(DD2Process* process);
uint32_t pg50_current_tid(DD2Process* process);
int pg50_active_fiber_index(DD2Process* process);
void pg50_abort_to_main(DD2Process* process, int code);
void pg50_fibers_destroy(DD2Process* process);

// Direct3D 9 2D software renderer — d3d9.c
enum {
    PG50_D3D9_CREATE_VA = 0x30020000u,
    PG50_D3D9_VA_START  = 0x30020000u,
    PG50_D3D9_VA_END    = 0x30030000u,
};
bool pg50_d3d9_dispatch(DD2Process* process, uint32_t va);
void pg50_d3d9_destroy(DD2Process* process);
const Surface* pg50_d3d9_primary_surface(DD2Process* process);

typedef struct {
    bool active;
    uint32_t hfile;
    uint32_t size;
    bool writable;
} PG50FileMap;

typedef struct {
    bool active;
    uint32_t va;
    uint32_t hfile;
    uint32_t offset;
    uint32_t size;
    bool writable;
} PG50MapView;

typedef struct PG50State {
    void* fibers;
    void* d3d9;
    uint32_t hmod_d3d9;
    uint32_t cmdline_w_va;
    uint32_t env_w_va;
    uint32_t timer_count;
    uint32_t hook_count;
    uint32_t gdi_count;
    uint32_t event_count;
    PG50FileMap maps[64];
    PG50MapView views[64];
} PG50State;

PG50State* pg50_ensure_state(DD2Process* process);
