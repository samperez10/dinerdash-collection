#pragma once
#include "recomp_runtime.h"
#include <stdio.h>
#define DD2_MAX_FILES 64

#define DD2_MAX_SURFACES 1024
typedef struct {
    uint32_t width, height, caps, pixels, refs, attachment;
    uint32_t palette, capacity;
    bool alpha, indexed, has_private;
    uint8_t private_key[16], private_data[20];
} Surface;

// One process and its main thread for the host initialization test.
typedef struct {
    CpuContext cpu;
    struct {
        uint32_t refs, entries;
    } palettes[DD2_MAX_SURFACES];
    uint32_t palette_count;
    Surface surfaces[DD2_MAX_SURFACES];
    uint32_t surface_count, next_pixel, primary, backbuffer, render_target;
    bool test_graphics;
    uint32_t render_state[256];
    uint32_t texture_state[8][32];
    uint32_t textures[8];
    uint32_t viewport[6];
    float transforms[6][16];
    float material[17];
    bool scene_active;
    const char* assets;
    FILE* files[DD2_MAX_FILES];
    bool is_log[DD2_MAX_FILES];
    uint64_t asset_bytes;
    uint32_t tls[64];
    uint64_t tls_used;
    uint32_t heap_next, free_blocks[27];
    uint32_t heaps;
    char title[80];
    uint32_t window_proc;
    struct {
        uint32_t entry;
        uint32_t argument;
    } workers[2];
    uint32_t worker_count;
    uint32_t mutex_count;
    uint32_t window_style;
    uint32_t user_data;
    uint32_t width, height;
    bool window_created;
    uint32_t unhandled_filter;
} DD2Process;

static inline uint32_t arg(CpuContext* cpu, unsigned index) {
    return mem_rd32(cpu->mem, cpu->esp + 4 * (index + 1));
}

static inline void finish(CpuContext* cpu, unsigned count, uint32_t value) {
    cpu->eax = value;
    cpu->esp += (count + 1) * 4;
}

bool dd2_file_call(DD2Process* process, const char* name);
void dd2_user32(DD2Process* process, uint32_t slot, const char* name);
void dd2_create_display(DD2Process* process);
void dd2_display_init(DD2Process* process);

void dd2_present(DD2Process* process, const Surface* surface);
