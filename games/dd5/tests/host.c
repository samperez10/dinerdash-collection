// Diner Dash 5: BOOM! (Collector's Edition) host verification & visual audit harness.
#include "dd5_images.h"
#include "pg50.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define CHECK(condition)                                                                                   \
    do {                                                                                                   \
        if (!(condition)) {                                                                                \
            fprintf(stderr, "Line %d: %s failed\n", __LINE__, #condition);                                 \
            exit(1);                                                                                       \
        }                                                                                                  \
    } while (0)

static jmp_buf display_reached;
static int run_mode = 0; // 1=boot, 2=display, 3=playtest, 4=audit2, 5=audio
static const char* audit_dir = NULL;
static unsigned presented = 0;
static unsigned menu_frames = 0;
static bool menu_ready = false;
static bool saw_text_input = false;
static bool saw_drag_party = false;
static bool saw_drag_release = false;

void recomp_unimplemented(CpuContext* ctx, uint32_t va, const char* message) {
    uint32_t r0 = mem_rd32(ctx->mem, ctx->esp);
    fprintf(stderr, "Unexpected DD5 operation at %08x (esp=%08x ret=%08x): %s\n",
            va, ctx->esp, r0, message ? message : "");
    exit(1);
}

void recomp_cpuid(CpuContext* ctx) {
    uint32_t leaf = ctx->eax;
    ctx->eax = ctx->ebx = ctx->ecx = ctx->edx = 0;
    if (leaf == 0) {
        ctx->eax = 1;
        ctx->ebx = 0x756e6547;
        ctx->edx = 0x49656e69;
        ctx->ecx = 0x6c65746e;
    } else if (leaf == 1) {
        ctx->eax = 0x00000520;
        ctx->edx = 1;
    }
}

static void load_image(uint8_t* dst, const char* name, size_t size) {
    FILE* f = fopen(name, "rb");
    CHECK(f);
    CHECK(fread(dst, 1, size, f) == size);
    CHECK(fgetc(f) == EOF && !ferror(f));
    CHECK(fclose(f) == 0);
}

static void write_ppm(const char* path, const uint8_t* mem, const Surface* surface) {
    FILE* out = fopen(path, "wb");
    CHECK(out);
    fprintf(out, "P6\n%u %u\n255\n", surface->width, surface->height);
    for (unsigned i = 0; i < surface->width * surface->height; i++) {
        uint32_t rgb = mem_rd32(mem, surface->pixels + 4 * i);
        fputc((rgb >> 16) & 255, out);
        fputc((rgb >> 8) & 255, out);
        fputc(rgb & 255, out);
    }
    CHECK(!fclose(out));
}

static void save_audit_frame(const char* name, const uint8_t* mem, const Surface* surface) {
    if (!audit_dir)
        return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.ppm", audit_dir, name);
    write_ppm(path, mem, surface);
    printf("Captured %s\n", path);
    fflush(stdout);
}

static void click_at(DD2Process* p, int x, int y) {
    dd2_post_mouse_move(p, x, y);
    dd2_post_mouse_button(p, 0, true, x, y);
    dd2_post_mouse_button(p, 0, false, x, y);
}

static void type_text(DD2Process* p, const char* s) {
    for (; *s; s++) {
        uint32_t ch = (unsigned char)*s;
        uint32_t vk = (ch >= 'a' && ch <= 'z') ? (ch - 32) : ch;
        dd2_post_key(p, vk, true);
        dd2_post_char(p, ch);
        dd2_post_key(p, vk, false);
    }
}

void dd2_create_display(DD2Process* process) {
    printf("DD5 '%s' reached DirectDraw 7 after reading %llu asset bytes (window_proc=%08x, workers=%u:",
           process->title, (unsigned long long)process->asset_bytes, process->window_proc, process->worker_count);
    for (uint32_t i = 0; i < process->worker_count; i++)
        printf(" [%u]=%08x", i, process->workers[i].entry);
    printf(").\n");
    fflush(stdout);
    CHECK(process->window_created);
    if (!process->test_graphics)
        pg50_abort_to_main(process, 1);
    dd2_display_init(process);
}

void dd2_present(DD2Process* process, const Surface* surface) {
    CHECK(surface->width == 800 && surface->height == 600);
    uint8_t* mem = process->cpu.mem;
    presented++;

    if (run_mode == 2) {
        if (presented == 150) {
            save_audit_frame("dd5_display_menu", mem, surface);
            puts("DD5 display probe finished.");
            pg50_abort_to_main(process, 1);
        }
        return;
    }

    if (run_mode == 3) {
        if (presented == 140) {
            CHECK(!process->text_input_active);
            save_audit_frame("01_mainmenu", mem, surface);
            // Click PLAY (742, 526) -> opens "PLEASE ENTER YOUR NAME"
            click_at(process, 742, 526);
        } else if (presented == 175) {
            printf("Enter Name text_input_active=%d tf_count=%u\n",
                   (int)process->text_input_active, process->tf_count);
            fflush(stdout);
            if (process->text_input_active)
                saw_text_input = true;
            save_audit_frame("02_entername_empty", mem, surface);
            type_text(process, "FLX");
        } else if (presented == 190) {
            dd2_post_key(process, 0x08, true);
            dd2_post_char(process, 0x08);
            dd2_post_key(process, 0x08, false);
        } else if (presented == 200) {
            type_text(process, "O");
        } else if (presented == 220) {
            save_audit_frame("03_entername_flo", mem, surface);
            // Confirm name with Enter
            dd2_post_key(process, 0x0d, true);
            dd2_post_char(process, 0x0d);
            dd2_post_key(process, 0x0d, false);
        } else if (presented == 260) {
            CHECK(!process->text_input_active);
            save_audit_frame("04_map_avenueflo", mem, surface);
            // Click PLAY (742, 526) -> enter Level 1
            click_at(process, 742, 526);
        } else if (presented == 380) {
            save_audit_frame("05_level1_intro", mem, surface);
            // Click "LET'S PLAY!" (400, 525)
            click_at(process, 400, 525);
        } else if (presented == 460) {
            save_audit_frame("06_level1_tutorial", mem, surface);
            // Grab the 4 Young Ladies lined up at (50, 475) and drag to Left Table (285, 290)
            dd2_post_mouse_move(process, 50, 475);
            dd2_post_mouse_button(process, 0, true, 50, 475);
        } else if (presented == 475) {
            dd2_post_mouse_move(process, 180, 380);
            printf("DD5 drag check: dragging_party=%d\n", (int)process->dragging_party);
            fflush(stdout);
            if (process->dragging_party)
                saw_drag_party = true;
        } else if (presented == 490) {
            dd2_post_mouse_move(process, 285, 290);
            dd2_post_mouse_button(process, 0, false, 285, 290);
        } else if (presented == 530) {
            if (!process->dragging_party)
                saw_drag_release = true;
            save_audit_frame("07_level1_seated", mem, surface);
            process->hide_cursor = true;
        } else if (presented == 550) {
            save_audit_frame("08_level1_hidecursor", mem, surface);
            process->hide_cursor = false;
            click_at(process, 516, 540);
        } else if (presented == 585) {
            save_audit_frame("09_pause", mem, surface);
            dd2_post_quit(process, 0);
        }
        return;
    }

    if (run_mode == 4) {
        // Relaunch with existing save directory: verify profile persisted ("FLO")
        if (presented == 145) {
            CHECK(!process->text_input_active);
            save_audit_frame("10_relaunch_mainmenu", mem, surface);
            // Click OPTIONS (345, 565)
            click_at(process, 345, 565);
        } else if (presented == 185) {
            save_audit_frame("11_options", mem, surface);
            // Click BACK (540, 515)
            click_at(process, 540, 515);
        } else if (presented == 220) {
            // Click MEDALS (472, 565)
            click_at(process, 472, 565);
        } else if (presented == 260) {
            save_audit_frame("12_medals", mem, surface);
            // Click BACK (400, 540)
            click_at(process, 400, 540);
        } else if (presented == 300) {
            // Click PLAY (742, 526) -> should go straight to Map (skipping Enter Name!)
            click_at(process, 742, 526);
        } else if (presented == 345) {
            CHECK(!process->text_input_active);
            save_audit_frame("13_relaunch_map", mem, surface);
            dd2_post_quit(process, 0);
        }
        return;
    }

    if (run_mode == 5) {
        if (presented == 140)
            menu_ready = true;
        if (presented >= 200) {
            int16_t pcm[2048];
            int64_t energy = 0;
            for (int b = 0; b < 40; b++) {
                dd2_audio_mix(process, pcm, 1024, 44100);
                for (int i = 0; i < 2048; i++)
                    energy += abs((int)pcm[i]);
            }
            printf("DD5 audio check: energy=%lld\n", (long long)energy);
            CHECK(energy > 100000);
            dd2_audio_set_paused(process, true);
            dd2_audio_mix(process, pcm, 1024, 44100);
            int64_t mute_energy = 0;
            for (int i = 0; i < 2048; i++)
                mute_energy += abs((int)pcm[i]);
            CHECK(mute_energy == 0);
            puts("DD5 audio verification passed.");
            pg50_abort_to_main(process, 1);
        }
    }
}

void dd2_idle(DD2Process* process) {
    process->time_offset_ms += 33;
    if (!menu_ready || run_mode != 5)
        return;
    menu_frames++;
}

static uint32_t fake_orig_calls_dd5 = 0;

static void fake_add_score_dd5(CpuContext* ctx) {
    uint32_t action = mem_rd32(ctx->mem, ctx->esp + 8u);
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0xb4u + action * 4u);
    uint32_t score_va = ctx->ecx + 4u;
    int32_t cur = (int32_t)mem_rd32(ctx->mem, score_va);
    mem_wr32(ctx->mem, score_va, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 16u;
}

static void fake_add_tip_dd5(CpuContext* ctx) {
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0xa4u);
    uint32_t score_va = ctx->ecx + 4u;
    int32_t cur = (int32_t)mem_rd32(ctx->mem, score_va);
    mem_wr32(ctx->mem, score_va, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 12u;
}

static void fake_ret8_dd5(CpuContext* ctx) {
    fake_orig_calls_dd5++;
    ctx->eax = 3u;
    (void)pop32(ctx);
    ctx->esp += 8u;
}

static void fake_ret4_dd5(CpuContext* ctx) {
    fake_orig_calls_dd5++;
    ctx->eax = 0u;
    (void)pop32(ctx);
    ctx->esp += 4u;
}

static void verify_dd5_cheat_hooks(DD2Process* p) {
    CpuContext* cpu = &p->cpu;
    CpuContext saved = *cpu;
    uint32_t obj = 0x00080000u;
    memset(cpu->mem + obj, 0, 0x200u);
    p->cheats.freeze_patience = true;
    p->cheats.turbo_flo = true;
    p->cheats.instant_cook = true;
    p->cheats.double_score = true;
    p->cheats.unlock_all = true;

    // 1. Freeze patience (TParty::LoseHeart ret 0xc, returns al=1)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 1u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x0049BE40u, NULL));
    CHECK(cpu->esp == 0x000ff000u && cpu->eax == 1u && p->cheats.hit_freeze_patience == 1u);

    // 2. Turbo Flo (TPath::Advance [esp+0x14] *= 2.0f)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 120.0f);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x004A8CC0u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 0x14u) == 240.0f && p->cheats.hit_turbo_flo == 1u);

    // 3. Instant cook (TOven::Update clamped min(dt*12, 0.5f))
    cpu->ecx = obj;
    mem_wr8(cpu->mem, obj + 0xd8u, 1u);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.1f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x0043E750u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.5f && p->cheats.hit_instant_cook == 1u);

    // 4. 2x Score & Tips (pre-doubles base points/tip and restores table)
    mem_wr32(cpu->mem, obj + 4u, 500u);
    mem_wr32(cpu->mem, obj + 0xb4u + 3u * 4u, 100u);
    mem_wr32(cpu->mem, obj + 0xa4u, 50u);
    cpu->ecx = obj;
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 3u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004C1730u, fake_add_score_dd5));
    CHECK(mem_rd32(cpu->mem, obj + 4u) == 700u && mem_rd32(cpu->mem, obj + 0xb4u + 3u * 4u) == 100u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 1u);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004C25E0u, fake_add_tip_dd5));
    CHECK(mem_rd32(cpu->mem, obj + 4u) == 800u && mem_rd32(cpu->mem, obj + 0xa4u) == 50u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 2u);

    // 5. Unlock all levels (runs orig for ~TString & returns 10 per venue) & endless (returns 1)
    fake_orig_calls_dd5 = 0;
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004CABE0u, fake_ret8_dd5));
    CHECK(cpu->eax == 10u && cpu->esp == 0x000ff000u && fake_orig_calls_dd5 == 1u);
    push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x00484590u, fake_ret4_dd5));
    CHECK(cpu->eax == 1u && cpu->esp == 0x000ff000u && fake_orig_calls_dd5 == 2u);

    // 6. Clean dd5_cheats_cash injection via GetIntSetting (0x004C6890) without DisplayDialog hang
    p->cheats.bonus_cash = 20000;
    uint32_t rep_cash = obj + 0x180u;
    uint32_t str_cash = obj + 0x190u;
    uint32_t rep_other = obj + 0x1b0u;
    uint32_t str_other = obj + 0x1c0u;
    strcpy((char*)(cpu->mem + str_cash), "dd5_cheats_cash");
    mem_wr32(cpu->mem, rep_cash, str_cash);
    strcpy((char*)(cpu->mem + str_other), "music_volume");
    mem_wr32(cpu->mem, rep_other, str_other);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, rep_cash); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004C6890u, fake_ret8_dd5));
    CHECK(cpu->eax == 20003u && cpu->esp == 0x000ff000u && fake_orig_calls_dd5 == 3u);
    push32(cpu, 0u); push32(cpu, rep_other); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004C6890u, fake_ret8_dd5));
    CHECK(cpu->eax == 3u && cpu->esp == 0x000ff000u && fake_orig_calls_dd5 == 4u);

    // 7. Caller-scoped IsCheatModeEnabled (blocks broken TCashCheatKeyboardListener & Map DB overwrite)
    cpu->esp = 0x000ff000u; push32(cpu, 0x004e5903u); // TCashCheatKeyboardListener -> MUST stay false!
    CHECK(!recomp_cheat_hook(cpu, 0x004C7190u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x0048505cu); // Map DB overwrite / 'Z' -> MUST stay false!
    CHECK(!recomp_cheat_hook(cpu, 0x004C7190u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x004c97cau); // Lua CheatsEnabled() when bonus_cash > 0 -> true
    CHECK(recomp_cheat_hook(cpu, 0x004C7190u, NULL));
    CHECK(cpu->eax == 1u && cpu->esp == 0x000ff000u);
    p->cheats.pending_action = 1u;
    p->cheats.pending_ticks = 2u;
    cpu->esp = 0x000ff000u; push32(cpu, 0x00449b3eu); // Gameplay Win Level -> true
    CHECK(recomp_cheat_hook(cpu, 0x004C7190u, NULL));
    CHECK(cpu->eax == 1u && cpu->esp == 0x000ff000u);

    memset(&p->cheats, 0, sizeof(p->cheats));
    *cpu = saved;
}

static void boot(DD2Process* process, const char* folder) {
    char* assets = realpath(folder, NULL);
    CHECK(assets);
    process->assets = assets;
    process->exit_jump = &display_reached;
    if (setjmp(display_reached) == 0) {
        push32(&process->cpu, 0);
        recomp_dispatch(&process->cpu, DD5_EXE_ENTRY);
        CHECK(process->quit_posted && "DD5 EXE returned unexpectedly");
    }
    pg50_destroy(process);
    dd2_audio_destroy(process);
    dd2_files_close_all(process);
    free(assets);
}

int main(int argc, char** argv) {
    DD2Process process = {
        .cfg = {
            .custom_cfg = true,
            .exe_image_base = DD5_EXE_IMAGE_BASE,
            .dll_image_base = 0u,
            .exe_name = "Diner Dash 5 - BOOM.exe",
            .exe_path = "C:\\DD5\\Diner Dash 5 - BOOM.exe",
            .virtual_dir = "C:\\DD5",
            .virtual_save_dir = "C:\\DD5Save",
            .version_ms = 0x00010000u,
            .version_ls = 0x0001012eu, // 1.0.1.302
            .cursor_mgr_va = 0x006fd304u,
            .cursor_id_offset = 0x34u,
            .app_ptr_va = 0x006fe7ccu,
            .audio_worker_entry = 0x00557000u,
            .audio_get_app_va = 0x0052d1c0u,
            .audio_get_snd_va = 0x0052d190u,
            .audio_update_va = 0x00556c20u,
            .custom_import_call = pg50_import_call,
            .abort_to_main = pg50_abort_to_main,
        },
        .heap_next = 0x01000000u,
        .sleep_ms_cap = UINT32_MAX,
        .audio_enabled = true,
        .cpu = {.mxcsr = 0x1f80u, .esp = 0x100000u, .fpu_cw = 0x037fu, .fpu_tags = 0xffffu},
    };
    CpuContext* cpu = &process.cpu;
    cpu->mem = mmap(NULL, DD2_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(cpu->mem && cpu->mem != MAP_FAILED);
    load_image(cpu->mem + DD5_EXE_IMAGE_BASE, "exe/image.bin", DD5_EXE_IMAGE_SIZE);
    strcpy((char*)cpu->mem + 0x60000u, "C:\\DD5\\Diner Dash 5 - BOOM.exe");
    cpu->fs0 = UINT32_MAX;
    cpu->teb_self = 0x50000u;
    cpu->eflags = 2u;

    if (argc == 3 && !strcmp(argv[1], "--boot")) {
        run_mode = 1;
        boot(&process, argv[2]);
    } else if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--display")) {
        run_mode = 2;
        process.test_graphics = true;
        if (argc == 4) audit_dir = argv[3];
        boot(&process, argv[2]);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--playtest")) {
        run_mode = 3;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        char db_path[1024];
        snprintf(db_path, sizeof(db_path), "%s/playfirst/diner-dash-5-boom-collectors/prefsdb.dat", argv[3]);
        remove(db_path);
        boot(&process, argv[2]);
        CHECK(saw_text_input);
        CHECK(saw_drag_party && saw_drag_release);
        struct stat st;
        CHECK(stat(db_path, &st) == 0 && st.st_size > 600);
        printf("DD5 playtest passed (text_input=%d, drag=%d/%d, prefsdb=%lld B).\n",
               (int)saw_text_input, (int)saw_drag_party, (int)saw_drag_release, (long long)st.st_size);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--audit2")) {
        run_mode = 4;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        boot(&process, argv[2]);
        puts("DD5 save persistence + Options/Medals audit passed.");
    } else if (argc == 3 && !strcmp(argv[1], "--audio")) {
        run_mode = 5;
        process.test_graphics = true;
        boot(&process, argv[2]);
    } else if (argc == 4 && !strcmp(argv[1], "--cheats")) {
        verify_dd5_cheat_hooks(&process);
        run_mode = 3;
        process.test_graphics = true;
        process.save_dir = argv[3];
        process.cheats.freeze_patience = true;
        process.cheats.turbo_flo = true;
        process.cheats.instant_cook = true;
        process.cheats.double_score = true;
        process.cheats.unlock_all = true;
        process.cheats.bonus_cash = 10000;
        char db_path[1024];
        snprintf(db_path, sizeof(db_path), "%s/playfirst/diner-dash-5-boom-collectors/prefsdb.dat", argv[3]);
        remove(db_path);
        boot(&process, argv[2]);
        printf("DD5 live cheat hits: unlock=%u turbo=%u score=%u cheat_mode=%u\n",
               process.cheats.hit_unlock_all, process.cheats.hit_turbo_flo,
               process.cheats.hit_double_score, process.cheats.hit_cheat_mode);
        CHECK(process.cheats.hit_unlock_all > 0u || process.cheats.hit_double_score > 0u || process.cheats.hit_turbo_flo > 0u);
        puts("DD5 cheats verification passed.");
    } else {
        fprintf(stderr, "Usage: %s --boot|--display|--playtest|--audit2|--audio|--cheats <assets_dir> ...\n", argv[0]);
        return 1;
    }

    munmap(cpu->mem, DD2_ARENA_SIZE);
    return 0;
}
