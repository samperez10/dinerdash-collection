#pragma once
#include "recomp_runtime.h"
#include <stdio.h>
#define DD2_MAX_FILES 1024
#define DD2_MAX_FINDS 32
#define DD2_MSG_CAP 256

#define DD2_MAX_SURFACES 4096
#define DD2_MAX_TEXTFIELDS 4
#define DD2_ARENA_SIZE 0x38000000u

typedef struct {
    int32_t x0, y0, x1, y1;
} DD2Rect;

typedef struct {
    uint32_t width, height, caps, pixels, refs, attachment;
    uint32_t palette, capacity;
    bool alpha, indexed, has_private, is_cursor, is_textfield, has_colorkey;
    uint32_t colorkey_lo, colorkey_hi;
    uint8_t private_key[16], private_data[20];
} Surface;

typedef struct {
    uint32_t hwnd, message, wparam, lparam, time;
    int32_t x, y;
} DD2Msg;

typedef struct {
    bool active;
    bool is_asset_custom;
    char dir[1024];
    char pattern[256];
    void* dirp;
} DD2Find;

// Optional host-provided asset reader (used on Android via AAssetManager).
typedef struct DD2AssetOps {
    void* userdata;
    void* (*open)(void* userdata, const char* rel_path);
    size_t (*read)(void* handle, void* dst, size_t bytes);
    int64_t (*seek)(void* handle, int64_t offset, int whence);
    int64_t (*tell)(void* handle);
    int64_t (*size)(void* handle);
    void (*close)(void* handle);
    // Returns 0 if missing, 1 if regular file, 2 if directory.
    int (*stat)(void* userdata, const char* rel_path);
    // Optional directory enumeration for FindFirstFileA/FindNextFileA on assets/*.
    void* (*opendir)(void* userdata, const char* rel_dir);
    bool (*readdir)(void* dir_handle, char* name_out, size_t name_cap, bool* is_dir);
    void (*closedir)(void* dir_handle);
} DD2AssetOps;

typedef enum {
    DD2_FILE_NONE = 0,
    DD2_FILE_ASSET_STDIO,
    DD2_FILE_ASSET_CUSTOM,
    DD2_FILE_SAVE,
    DD2_FILE_LOG,
} DD2FileKind;

struct DD2Process;

// Per-game PlayFirst Playground configuration. When custom_cfg is false,
// the shared runtime uses Diner Dash 2's defaults for backward compatibility.
typedef struct PFGameConfig {
    bool custom_cfg;
    uint32_t exe_image_base;
    uint32_t dll_image_base;
    const char* exe_name;
    const char* exe_path;
    const char* virtual_dir;
    const char* virtual_save_dir;
    uint32_t version_ms;
    uint32_t version_ls;
    uint32_t cursor_mgr_va;
    uint32_t cursor_id_offset;
    uint32_t app_ptr_va;
    uint32_t win_mgr_offset;
    uint32_t audio_worker_entry;
    uint32_t audio_get_app_va;
    uint32_t audio_get_snd_va;
    uint32_t audio_update_va;
    bool (*custom_import_call)(struct DD2Process* process, uint32_t slot, const char* dll, const char* name);
    void (*abort_to_main)(struct DD2Process* process, int code);
    void (*tick_workers)(struct DD2Process* process);
} PFGameConfig;

typedef struct DD2CheatFlags {
    bool freeze_patience;
    bool turbo_flo;
    bool instant_cook;
    bool instant_refills;
    bool double_score;
    bool unlock_all;
    uint8_t pending_action;     // 0=none, 1=win_level, 2=unlock_closet
    uint8_t pending_ticks;      // auto-expires after idle pumps so dev hotkeys never stay armed
    int32_t bonus_cash;         // DD5: accumulated +$10,000 shop cash (injected via dd5_cheats_cash)
    uint32_t hit_freeze_patience;
    uint32_t hit_turbo_flo;
    uint32_t hit_instant_cook;
    uint32_t hit_instant_refills;
    uint32_t hit_double_score;
    uint32_t hit_unlock_all;
    uint32_t hit_cheat_mode;
} DD2CheatFlags;

// One process and its main thread.
typedef struct DD2Process {
    CpuContext cpu;
    PFGameConfig cfg;
    DD2CheatFlags cheats;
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
    const char* save_dir;
    const DD2AssetOps* asset_ops;
    void* files[DD2_MAX_FILES];
    DD2FileKind file_kind[DD2_MAX_FILES];
    DD2Find finds[DD2_MAX_FINDS];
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

    // Interactive Win32 message queue & input state
    DD2Msg msgs[DD2_MSG_CAP];
    uint32_t msg_head, msg_tail, msg_count;
    int32_t mouse_x, mouse_y;
    uint32_t mouse_buttons;
    uint8_t key_state[256];
    bool quit_posted;
    bool hide_cursor;
    bool last_asset_is_cursor;
    bool last_asset_is_grab_cursor;
    bool last_asset_is_textfield;
    // Per-frame UI state tracking (recorded in display.c, latched on Flip)
    bool frame_saw_textfield;
    DD2Rect frame_tf_rects[DD2_MAX_TEXTFIELDS];
    uint32_t frame_tf_count;
    bool text_input_active;
    bool dragging_party;
    DD2Rect tf_rects[DD2_MAX_TEXTFIELDS];
    uint32_t tf_count;
    bool audio_enabled;
    void* audio_state;
    uint32_t last_audio_tick_ms;
    bool in_audio_tick;
    uint32_t sleep_ms_cap;
    uint64_t time_offset_ms;
    jmp_buf* exit_jump;
    void* host_userdata;
    void* pg50_state;
} DD2Process;

static inline uint32_t arg(CpuContext* cpu, unsigned index) {
    return mem_rd32(cpu->mem, cpu->esp + 4 * (index + 1));
}

static inline void finish(CpuContext* cpu, unsigned count, uint32_t value) {
    cpu->eax = value;
    cpu->esp += (count + 1) * 4;
}

bool dd2_file_call(DD2Process* process, const char* name);
void dd2_files_close_all(DD2Process* process);
uint32_t dd2_open_file_path(DD2Process* process, const char* name, uint32_t access, uint32_t mode);
uint32_t dd2_get_file_attrs_path(DD2Process* process, const char* requested);
bool dd2_create_dir_path(DD2Process* process, const char* requested);
bool dd2_delete_file_path(DD2Process* process, const char* requested);
uint32_t dd2_find_first_path(DD2Process* process, const char* req, char* out_name, size_t out_cap,
                             bool* out_is_dir, uint64_t* out_size);
bool dd2_find_next_path(DD2Process* process, uint32_t handle, char* out_name, size_t out_cap,
                        bool* out_is_dir, uint64_t* out_size);
uint32_t dd2_heap_alloc(DD2Process* process, uint32_t owner, uint32_t bytes);
bool dd2_heap_free(DD2Process* process, uint32_t owner, uint32_t ptr);
void dd2_user32(DD2Process* process, uint32_t slot, const char* name);
void dd2_create_display(DD2Process* process);
void dd2_display_init(DD2Process* process);
void dd2_present(DD2Process* process, const Surface* surface);
void dd2_idle(DD2Process* process);
const Surface* dd2_primary_surface(DD2Process* process);

// DirectSound 7 audio subsystem (audio.c)
void dd2_audio_create(DD2Process* process);
bool dd2_audio_dispatch(DD2Process* process, uint32_t va);
void dd2_audio_tick(DD2Process* process);
void dd2_audio_mix(DD2Process* process, int16_t* out_stereo, uint32_t frame_count, uint32_t out_sample_rate);
void dd2_audio_set_paused(DD2Process* process, bool paused);
void dd2_audio_set_muted(DD2Process* process, bool muted);
void dd2_audio_destroy(DD2Process* process);

// Message queue helpers (called by host tests or Android JNI)
bool dd2_post_msg(DD2Process* process, uint32_t message, uint32_t wparam, uint32_t lparam, int32_t x, int32_t y);
void dd2_post_mouse_move(DD2Process* process, int32_t x, int32_t y);
void dd2_post_mouse_button(DD2Process* process, int button, bool down, int32_t x, int32_t y);
void dd2_post_key(DD2Process* process, uint32_t vk, bool down);
void dd2_post_char(DD2Process* process, uint32_t ch);
void dd2_post_quit(DD2Process* process, uint32_t code);
uint32_t dd2_now_ms(void);
