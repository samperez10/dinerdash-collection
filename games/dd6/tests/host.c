// Diner Dash: Flo Through Time host verification & visual audit harness.
#include "dd6_images.h"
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
static unsigned idle_ticks = 0;
static bool menu_ready = false;
static unsigned menu_ready_idle = 0;
static Surface last_surface = {0};
static bool has_surface = false;

static bool saw_text_input = false;
static bool saw_drag_party = false;
static bool saw_drag_release = false;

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
    if (!audit_dir || !surface || !surface->pixels)
        return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.ppm", audit_dir, name);
    write_ppm(path, mem, surface);
    printf("Captured %s (presented=%u, idle=%u, text_in=%d, drag=%d)\n",
           path, presented, idle_ticks, (int)saw_text_input, (int)saw_drag_party);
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

void recomp_unimplemented(CpuContext* ctx, uint32_t va, const char* message) {
    uint32_t r0 = mem_rd32(ctx->mem, ctx->esp);
    fprintf(stderr, "Unexpected DD6 operation at %08x (esp=%08x ret=%08x): %s\n",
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

void dd2_create_display(DD2Process* process) {
    printf("DD6 '%s' reached DirectDrawCreateEx after reading %llu asset bytes (window_proc=%08x, workers=%u:",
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
    last_surface = *surface;
    has_surface = true;

    static bool loading_seen = false;
    unsigned changed = 0, panel = 0;
    uint32_t bg = mem_rd32(mem, surface->pixels);
    for (unsigned i = 0; i < surface->width * surface->height; i++) {
        uint32_t px = mem_rd32(mem, surface->pixels + i * 4);
        unsigned x = i % 800, y = i / 800;
        unsigned r = (px >> 16) & 255u, g = (px >> 8) & 255u, b = px & 255u;
        if ((px ^ bg) & 0xffffffu)
            changed++;
        if (x >= 200 && x < 600 && y >= 180 && y < 420 && r > 225 && g > 220 && b > 200)
            panel++;
    }
    if (!loading_seen && panel > 50000) {
        save_audit_frame("00_loading", mem, surface);
        loading_seen = true;
        return;
    }
    if (!menu_ready && loading_seen && panel < 25000 && changed > 200000) {
        static unsigned settled = 0;
        if (++settled < 20)
            return;
        menu_ready = true;
        menu_ready_idle = idle_ticks;
        printf("DD6 full main menu reached (frame %u, idle %u, changed=%u, panel=%u).\n",
               presented, idle_ticks, changed, panel);
        fflush(stdout);
    }
}

void dd2_idle(DD2Process* process) {
    process->time_offset_ms += 33;
    idle_ticks++;
    if (!menu_ready || !has_surface)
        return;

    unsigned dt = idle_ticks - menu_ready_idle;
    uint8_t* mem = process->cpu.mem;

    if (run_mode == 2) {
        if (dt == 30) {
            save_audit_frame("01_mainmenu", mem, &last_surface);
            puts("DD6 display test passed.");
            pg50_abort_to_main(process, 1);
        }
        return;
    }

    if (run_mode == 3) {
        if (dt == 30) {
            CHECK(!process->text_input_active);
            save_audit_frame("01_mainmenu", mem, &last_surface);
            // Click STORY MODE (710, 355)
            click_at(process, 710, 355);
        } else if (dt == 90) {
            printf("Enter Name state: text_input_active=%d tf_count=%u\n",
                   (int)process->text_input_active, process->tf_count);
            fflush(stdout);
            if (process->text_input_active)
                saw_text_input = true;
            save_audit_frame("02_entername_empty", mem, &last_surface);
            type_text(process, "FLX");
        } else if (dt == 110) {
            dd2_post_key(process, 0x08, true);
            dd2_post_char(process, 0x08);
            dd2_post_key(process, 0x08, false);
        } else if (dt == 125) {
            type_text(process, "O");
        } else if (dt == 150) {
            save_audit_frame("03_entername_flo", mem, &last_surface);
            dd2_post_key(process, 0x0d, true);
            dd2_post_char(process, 0x0d);
            dd2_post_key(process, 0x0d, false);
        } else if (dt == 220) {
            CHECK(!process->text_input_active);
            save_audit_frame("04_time_map", mem, &last_surface);
            // Click PLAY (748, 534) -> enter Caveman Cafe Level 1
            click_at(process, 748, 534);
        } else if (dt == 320) {
            save_audit_frame("05_level1_intro", mem, &last_surface);
            // Click LET'S PLAY! (400, 526)
            click_at(process, 400, 526);
        } else if (dt == 380) {
            save_audit_frame("06_level1_live", mem, &last_surface);
            // Grab the 4 customers lined up at (95, 445)
            dd2_post_mouse_move(process, 95, 445);
            dd2_post_mouse_button(process, 0, true, 95, 445);
        } else if (dt == 395) {
            dd2_post_mouse_move(process, 280, 440);
            printf("DD6 drag check: dragging_party=%d\n", (int)process->dragging_party);
            fflush(stdout);
            if (process->dragging_party)
                saw_drag_party = true;
        } else if (dt == 410) {
            // Drop on the right clean stone table (485, 435)
            dd2_post_mouse_move(process, 485, 435);
            dd2_post_mouse_button(process, 0, false, 485, 435);
        } else if (dt == 450) {
            if (!process->dragging_party)
                saw_drag_release = true;
            save_audit_frame("07_level1_seated", mem, &last_surface);
            process->hide_cursor = true;
        } else if (process->cheats.double_score) {
            // Live cheat gameplay verification: dismiss tutorial, click seated table (485,435)
            // so Flo walks over (Turbo Flo) & takes order (2x Score), then fire scoped Win Level.
            if (dt == 465) click_at(process, 705, 515); // Skip Tutorial
            else if (dt == 490) click_at(process, 305, 328); // Confirm Yes ("Are you sure you want to skip the tutorial?")
            else if (dt == 580) click_at(process, 485, 435); // Click seated table
            else if (dt == 680) click_at(process, 485, 435); // Click seated table
            else if (dt == 780) click_at(process, 485, 435); // Click seated table
            else if (dt == 880) click_at(process, 485, 435); // Click seated table
            else if (dt == 930) {
                process->cheats.pending_action = 1u;
                process->cheats.pending_ticks = 3u;
                dd2_post_key(process, 0x21u, true);
                dd2_post_key(process, 0x21u, false);
            } else if (dt == 970) {
                dd2_post_quit(process, 0);
            }
        } else if (dt == 475) {
            save_audit_frame("08_level1_hidecursor", mem, &last_surface);
            process->hide_cursor = false;
            // Click PAUSE (748, 582)
            click_at(process, 748, 582);
        } else if (dt == 520) {
            save_audit_frame("09_pause", mem, &last_surface);
            dd2_post_quit(process, 0);
        }
        return;
    }

    if (run_mode == 4) {
        if (dt == 30) {
            CHECK(!process->text_input_active);
            save_audit_frame("10_relaunch_mainmenu", mem, &last_surface);
            // Click OPTIONS (566, 582)
            click_at(process, 566, 582);
        } else if (dt == 90) {
            save_audit_frame("11_options", mem, &last_surface);
            // Click OK (475, 384)
            click_at(process, 475, 384);
        } else if (dt == 140) {
            // Click FLO'S CLOSET (710, 444)
            click_at(process, 710, 444);
        } else if (dt == 220) {
            save_audit_frame("12_flos_closet_welcome", mem, &last_surface);
            // Dismiss "Welcome to Flo's Closet!" OK button (400, 488)
            click_at(process, 400, 488);
        } else if (dt == 280) {
            save_audit_frame("12b_flos_closet", mem, &last_surface);
            // Click SHUFFLE (65, 582) to verify closet outfits interact
            click_at(process, 65, 582);
        } else if (dt == 330) {
            save_audit_frame("12c_flos_closet_shuffled", mem, &last_surface);
            // Click "Keep This Outfit" (400, 252)
            click_at(process, 400, 252);
        } else if (dt == 370) {
            // Click DONE (718, 582) -> return to Main Menu
            click_at(process, 718, 582);
        } else if (dt == 450) {
            // Click ENDLESS SHIFT (710, 400)
            click_at(process, 710, 400);
        } else if (dt == 540) {
            save_audit_frame("13_endless_shift", mem, &last_surface);
            dd2_post_quit(process, 0);
        }
        return;
    }

    if (run_mode == 5) {
        if (dt == 60) {
            int16_t pcm[2048];
            int64_t energy = 0;
            for (int b = 0; b < 40; b++) {
                dd2_audio_mix(process, pcm, 1024, 44100);
                for (int i = 0; i < 2048; i++)
                    energy += abs((int)pcm[i]);
            }
            printf("DD6 audio check: energy=%lld\n", (long long)energy);
            CHECK(energy > 100000);
            dd2_audio_set_muted(process, true);
            dd2_audio_mix(process, pcm, 1024, 44100);
            int64_t mute_only_energy = 0;
            for (int i = 0; i < 2048; i++)
                mute_only_energy += abs((int)pcm[i]);
            CHECK(mute_only_energy == 0);
            dd2_audio_set_muted(process, false);
            dd2_audio_set_paused(process, true);
            dd2_audio_mix(process, pcm, 1024, 44100);
            int64_t mute_energy = 0;
            for (int i = 0; i < 2048; i++)
                mute_energy += abs((int)pcm[i]);
            CHECK(mute_energy == 0);
            puts("DD6 audio verification passed.");
            pg50_abort_to_main(process, 1);
        }
    }
}

static void fake_add_score_dd6(CpuContext* ctx) {
    uint32_t action = mem_rd32(ctx->mem, ctx->esp + 8u);
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0x3cu + action * 4u);
    uint32_t score_va = ctx->ecx + 4u;
    int32_t cur = (int32_t)mem_rd32(ctx->mem, score_va);
    mem_wr32(ctx->mem, score_va, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 16u;
}

static void fake_add_tip_dd6(CpuContext* ctx) {
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0x38u);
    uint32_t score_va = ctx->ecx + 4u;
    int32_t cur = (int32_t)mem_rd32(ctx->mem, score_va);
    mem_wr32(ctx->mem, score_va, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 12u;
}

static void verify_dd6_cheat_hooks(DD2Process* p) {
    CpuContext* cpu = &p->cpu;
    CpuContext saved = *cpu;
    uint32_t obj = 0x00080000u;
    memset(cpu->mem + obj, 0, 0x100u);
    p->cheats.freeze_patience = true;
    p->cheats.turbo_flo = true;
    p->cheats.instant_cook = true;
    p->cheats.instant_refills = true;
    p->cheats.double_score = true;

    // 1. Freeze patience (TParty::LoseHeart ret 0xc, returns al=1)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 1u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004A4560u, NULL));
    CHECK(cpu->esp == 0x000ff000u && cpu->eax == 1u && p->cheats.hit_freeze_patience == 1u);

    // 2. Turbo Flo (TPath::Advance [esp+0x14] *= 2.0f)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 120.0f);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x004AA1A0u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 0x14u) == 240.0f && p->cheats.hit_turbo_flo == 1u);

    // 3. Instant cook (TOven::Update clamped min(dt*12, 0.5f))
    cpu->ecx = obj;
    mem_wr8(cpu->mem, obj + 0x70u, 1u);
    mem_wr8(cpu->mem, obj + 0x71u, 1u);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.1f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x00449C00u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.5f && p->cheats.hit_instant_cook == 1u);

    // 4. Instant refills (TDrinkStation::Update idle guard [ecx+0x50] + clamped min(dt*12, 0.5f))
    mem_wr8(cpu->mem, obj + 0x50u, 0u);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.1f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x00428860u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.1f && p->cheats.hit_instant_refills == 0u);
    mem_wr8(cpu->mem, obj + 0x50u, 1u);
    CHECK(!recomp_cheat_hook(cpu, 0x00428860u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.5f && p->cheats.hit_instant_refills == 1u);

    // 5. 2x Score & Tips (pre-doubles base points/tip and restores table)
    mem_wr32(cpu->mem, obj + 4u, 500u);
    mem_wr32(cpu->mem, obj + 0x3cu + 4u * 4u, 100u);
    mem_wr32(cpu->mem, obj + 0x38u, 50u);
    cpu->ecx = obj;
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 4u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004C3410u, fake_add_score_dd6));
    CHECK(mem_rd32(cpu->mem, obj + 4u) == 700u && mem_rd32(cpu->mem, obj + 0x3cu + 4u * 4u) == 100u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 1u);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004C37B0u, fake_add_tip_dd6));
    CHECK(mem_rd32(cpu->mem, obj + 4u) == 800u && mem_rd32(cpu->mem, obj + 0x38u) == 50u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 2u);

    // 6. Caller-scoped IsCheatModeEnabled (blocks Main Menu editors & mismatched actions)
    p->cheats.pending_action = 1u;
    p->cheats.pending_ticks = 2u;
    cpu->esp = 0x000ff000u; push32(cpu, 0x0048955fu); // Main Menu editors -> MUST stay false
    CHECK(!recomp_cheat_hook(cpu, 0x004C8EC0u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x0043ec8cu); // Closet caller when Win Level armed -> false
    CHECK(!recomp_cheat_hook(cpu, 0x004C8EC0u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x00452ef5u); // Gameplay Win Level caller -> true
    CHECK(recomp_cheat_hook(cpu, 0x004C8EC0u, NULL));
    CHECK(cpu->eax == 1u && cpu->esp == 0x000ff000u && p->cheats.hit_cheat_mode == 1u);
    p->cheats.pending_action = 2u;
    cpu->esp = 0x000ff000u; push32(cpu, 0x00452ef5u); // Gameplay Win caller when Closet armed -> false!
    CHECK(!recomp_cheat_hook(cpu, 0x004C8EC0u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x0043ec8cu); // Flo's Closet caller -> true
    CHECK(recomp_cheat_hook(cpu, 0x004C8EC0u, NULL));
    CHECK(cpu->eax == 1u && cpu->esp == 0x000ff000u && p->cheats.hit_cheat_mode == 2u);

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
        recomp_dispatch(&process->cpu, DD6_EXE_ENTRY);
        CHECK(process->quit_posted && "DD6 EXE returned unexpectedly");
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
            .exe_image_base = DD6_EXE_IMAGE_BASE,
            .dll_image_base = 0u,
            .exe_name = "Diner Dash-Flo Through Time.exe",
            .exe_path = "C:\\DD6\\Diner Dash-Flo Through Time.exe",
            .virtual_dir = "C:\\DD6",
            .virtual_save_dir = "C:\\DD6Save",
            .version_ms = 0x00010002u,
            .version_ls = 0x0002002du, // 1.2.2.45
            .cursor_mgr_va = 0x00682aa4u,
            .cursor_id_offset = 0x50u,
            .app_ptr_va = 0x00683f20u,
            .win_mgr_offset = 0x888u,
            .audio_worker_entry = 0x00534b70u,
            .audio_get_app_va = 0x004f8860u,
            .audio_get_snd_va = 0x004f8830u,
            .audio_update_va = 0x00534830u,
            .custom_import_call = pg50_import_call,
            .abort_to_main = pg50_abort_to_main,
            .tick_workers = pg50_tick_workers,
        },
        .heap_next = 0x01000000u,
        .sleep_ms_cap = UINT32_MAX,
        .audio_enabled = true,
        .cpu = {.mxcsr = 0x1f80u, .esp = 0x100000u, .fpu_cw = 0x037fu, .fpu_tags = 0xffffu},
    };
    CpuContext* cpu = &process.cpu;
    cpu->mem = mmap(NULL, DD2_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(cpu->mem && cpu->mem != MAP_FAILED);
    load_image(cpu->mem + DD6_EXE_IMAGE_BASE, "exe/image.bin", DD6_EXE_IMAGE_SIZE);
    strcpy((char*)cpu->mem + 0x60000u, "C:\\DD6\\Diner Dash-Flo Through Time.exe");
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
        char prefs_path[1024];
        snprintf(prefs_path, sizeof(prefs_path), "%s/playfirst/dinerdash4flothroughtime/prefs.dat", argv[3]);
        remove(prefs_path);
        boot(&process, argv[2]);
        CHECK(saw_text_input);
        CHECK(saw_drag_party && saw_drag_release);
        struct stat st;
        CHECK(stat(prefs_path, &st) == 0 && st.st_size > 300);
        printf("DD6 playtest passed (text_input=%d, drag=%d/%d, prefs=%lld B).\n",
               (int)saw_text_input, (int)saw_drag_party, (int)saw_drag_release, (long long)st.st_size);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--audit2")) {
        run_mode = 4;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        boot(&process, argv[2]);
        puts("DD6 save persistence + Options/Closet/Endless audit passed.");
    } else if (argc == 3 && !strcmp(argv[1], "--audio")) {
        run_mode = 5;
        process.test_graphics = true;
        boot(&process, argv[2]);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--cheats")) {
        verify_dd6_cheat_hooks(&process);
        run_mode = 3;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        process.cheats.freeze_patience = true;
        process.cheats.turbo_flo = true;
        process.cheats.instant_cook = true;
        process.cheats.instant_refills = true;
        process.cheats.double_score = true;
        char prefs_path[1024];
        snprintf(prefs_path, sizeof(prefs_path), "%s/playfirst/dinerdash4flothroughtime/prefs.dat", argv[3]);
        remove(prefs_path);
        boot(&process, argv[2]);
        printf("DD6 live cheat hits: turbo=%u score=%u cheat_mode=%u\n",
               process.cheats.hit_turbo_flo, process.cheats.hit_double_score, process.cheats.hit_cheat_mode);
        CHECK(process.cheats.hit_turbo_flo > 0u);
        CHECK(process.cheats.hit_double_score > 0u);
        CHECK(process.cheats.hit_cheat_mode > 0u);
        puts("DD6 cheats verification passed.");
    } else {
        fprintf(stderr, "Usage: %s --boot|--display|--playtest|--audit2|--audio|--cheats <assets_dir> ...\n", argv[0]);
        return 1;
    }
    munmap(cpu->mem, DD2_ARENA_SIZE);
    return 0;
}
