// Diner Dash 3: Flo on the Go host verification & visual audit harness.
#include "dd3_images.h"
#include "startup.h"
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
static unsigned menu_frames = 0;
static bool menu_ready = false;
static uint64_t menu_hash = 0;

void recomp_unimplemented(CpuContext* ctx, uint32_t va, const char* message) {
    fprintf(stderr, "Unexpected DD3 operation at %08x (esp=%08x): %s\n", va, ctx->esp, message ? message : "");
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
}

static uint64_t frame_hash(const uint8_t* mem, const Surface* s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned i = 0; i < s->width * s->height; i += 7) {
        h ^= mem_rd32(mem, s->pixels + i * 4) & 0xffffffu;
        h *= 1099511628211ULL;
    }
    return h;
}

static void click_at(DD2Process* p, int32_t x, int32_t y, unsigned* frame_ref, unsigned at) {
    if (*frame_ref == at)
        dd2_post_mouse_move(p, x, y);
    else if (*frame_ref == at + 2)
        dd2_post_mouse_button(p, 0, true, x, y);
    else if (*frame_ref == at + 4)
        dd2_post_mouse_button(p, 0, false, x, y);
}

void dd2_create_display(DD2Process* process) {
    printf("DD3 '%s' reached DirectDraw 7 after reading %llu asset bytes (window_proc=%08x, workers=%u:",
           process->title, (unsigned long long)process->asset_bytes, process->window_proc, process->worker_count);
    for (uint32_t i = 0; i < process->worker_count; i++)
        printf(" [%u]=%08x", i, process->workers[i].entry);
    printf(").\n");
    CHECK(process->window_created);
    CHECK(process->worker_count == 2);
    CHECK(process->workers[1].entry == 0x0046778fu);
    if (!process->test_graphics)
        longjmp(display_reached, 1);
    dd2_display_init(process);
}

void dd2_present(DD2Process* process, const Surface* surface) {
    static bool loading_seen = false;
    static unsigned presented = 0;
    CHECK(process->width == 800 && process->height == 600);
    CHECK(surface->width == 800 && surface->height == 600);
    uint8_t* mem = process->cpu.mem;
    presented++;

    unsigned changed = 0, panel = 0;
    uint32_t bg = mem_rd32(mem, surface->pixels);
    for (unsigned i = 0; i < surface->width * surface->height; i++) {
        uint32_t px = mem_rd32(mem, surface->pixels + i * 4);
        unsigned x = i % 800, y = i / 800;
        unsigned r = (px >> 16) & 255u, g = (px >> 8) & 255u, b = px & 255u;
        if ((px ^ bg) & 0xffffffu)
            changed++;
        if (x >= 190 && x < 610 && y >= 230 && y < 450 && r > 210 && g > 190 && b > 170)
            panel++;
    }
    if (changed < 100000)
        return;

    if (!loading_seen) {
        if (panel > 60000) {
            printf("DD3 loading panel presented (frame %u, panel=%u, %llu asset bytes).\n",
                   presented, panel, (unsigned long long)process->asset_bytes);
            save_audit_frame("01_loading", mem, surface);
            loading_seen = true;
        }
        return;
    }

    if (!menu_ready) {
        if (panel >= 50000)
            return;
        printf("DD3 full main menu presented (frame %u, %u non-bg pixels, %llu asset bytes).\n",
               presented, changed, (unsigned long long)process->asset_bytes);
        CHECK(changed > 350000);
        const char* capture = getenv("DD3_MENU_CAPTURE");
        if (capture)
            write_ppm(capture, mem, surface);
        save_audit_frame("02_mainmenu", mem, surface);
        menu_ready = true;
        menu_hash = frame_hash(mem, surface);
        if (run_mode == 2) {
            puts("DD3 display test passed.");
            longjmp(display_reached, 1);
        }
    }
}

void dd2_idle(DD2Process* process) {
    process->time_offset_ms += 33;
    if (!menu_ready || (run_mode != 3 && run_mode != 4 && run_mode != 5))
        return;
    menu_frames++;
    const Surface* surface = dd2_primary_surface(process);
    const uint8_t* mem = process->cpu.mem;
    if (!surface)
        return;

    if (run_mode == 5) {
        static uint64_t music_nonzero = 0, refill_nonzero = 0, muted_nonzero = 0;
        static int32_t music_peak = 0, refill_peak = 0, muted_peak = 0;
        int16_t pcm[1470 * 2];
        dd2_audio_mix(process, pcm, 1470, 44100);
        uint64_t nz = 0;
        int32_t pk = 0;
        for (int i = 0; i < 1470 * 2; i++) {
            int32_t v = pcm[i] < 0 ? -pcm[i] : pcm[i];
            if (v > 0) nz++;
            if (v > pk) pk = v;
        }
        if (menu_frames <= 45) {
            music_nonzero += nz;
            if (pk > music_peak) music_peak = pk;
        } else if (menu_frames <= 105) {
            refill_nonzero += nz;
            if (pk > refill_peak) refill_peak = pk;
        } else if (menu_frames >= 120 && menu_frames <= 135) {
            muted_nonzero += nz;
            if (pk > muted_peak) muted_peak = pk;
        }
        if (menu_frames == 110)
            dd2_audio_set_paused(process, true);
        if (menu_frames == 136) {
            printf("DD3 audio mix stats: initial nz=%llu peak=%d, refill nz=%llu peak=%d, paused nz=%llu peak=%d\n",
                   (unsigned long long)music_nonzero, music_peak,
                   (unsigned long long)refill_nonzero, refill_peak,
                   (unsigned long long)muted_nonzero, muted_peak);
            CHECK(music_nonzero > 40000 && music_peak > 1000);
            CHECK(refill_nonzero > 40000 && refill_peak > 1000);
            CHECK(muted_nonzero == 0 && muted_peak == 0);
            puts("DD3 DirectSound audio streaming and mixer test passed.");
            longjmp(display_reached, 1);
        }
        return;
    }

    if (run_mode == 3) {
        static uint64_t entername_hash = 0, gameplay_start_hash = 0;
        // Options -> Credits -> Back -> OK
        click_at(process, 680, 360, &menu_frames, 4);   // Options
        if (menu_frames == 16) save_audit_frame("03_options", mem, surface);
        click_at(process, 295, 440, &menu_frames, 18);  // Credits
        if (menu_frames == 30) save_audit_frame("04_credits", mem, surface);
        click_at(process, 400, 525, &menu_frames, 32);  // Back from Credits
        click_at(process, 505, 440, &menu_frames, 42);  // OK from Options

        // How to Play -> Page 2 -> Back
        click_at(process, 550, 355, &menu_frames, 52);  // Help
        if (menu_frames == 64) save_audit_frame("05_help", mem, surface);
        click_at(process, 725, 555, &menu_frames, 66);  // Help Page 2
        if (menu_frames == 76) save_audit_frame("05b_help2", mem, surface);
        click_at(process, 400, 560, &menu_frames, 78);  // Back from Help

        // High Scores -> Back
        click_at(process, 550, 395, &menu_frames, 88);  // High Scores
        if (menu_frames == 100) save_audit_frame("06_hiscore", mem, surface);
        click_at(process, 580, 525, &menu_frames, 102); // Back from High Scores

        // Story Mode -> Enter Name -> type "FLX", Backspace, 'O', Enter -> Comic 1 -> Comic 2 -> Map -> Level 1
        click_at(process, 620, 225, &menu_frames, 112); // Story Mode
        if (menu_frames == 124) {
            entername_hash = frame_hash(mem, surface);
            CHECK(entername_hash != menu_hash);
            CHECK(process->text_input_active);
            CHECK(process->tf_count >= 1);
            CHECK(process->tf_rects[0].x1 - process->tf_rects[0].x0 >= 150);
            dd2_post_char(process, 'F');
            dd2_post_char(process, 'L');
            dd2_post_char(process, 'X');
            dd2_post_key(process, 0x08, true);
            dd2_post_char(process, 0x08);
            dd2_post_key(process, 0x08, false);
            dd2_post_char(process, 'O');
        }
        if (menu_frames == 134) save_audit_frame("07_entername", mem, surface);
        if (menu_frames == 136) {
            dd2_post_key(process, 0x0D, true);
            dd2_post_char(process, 0x0D);
            dd2_post_key(process, 0x0D, false);
        }
        if (menu_frames == 150) {
            CHECK(!process->text_input_active);
            save_audit_frame("09_comic", mem, surface);
        }
        click_at(process, 765, 550, &menu_frames, 152); // Next -> comic_1_2
        if (menu_frames == 166) save_audit_frame("09b_comic2", mem, surface);
        click_at(process, 765, 550, &menu_frames, 168); // Next -> chooserestaurant
        if (menu_frames == 184) save_audit_frame("10_chooserestaurant", mem, surface);
        click_at(process, 400, 575, &menu_frames, 186); // Play -> levelintro
        if (menu_frames == 235) save_audit_frame("11_levelintro", mem, surface);
        click_at(process, 400, 515, &menu_frames, 238); // Let's Play -> gameplay
        if (menu_frames == 310) {
            gameplay_start_hash = frame_hash(mem, surface);
            CHECK(gameplay_start_hash != entername_hash);
            save_audit_frame("12_gameplay_start", mem, surface);
        }
        // Drag waiting customer group from boardwalk (75, 480) to empty table (565, 285)
        if (menu_frames == 312) {
            process->hide_cursor = true;
            CHECK(!process->dragging_party);
        }
        if (menu_frames == 314) dd2_post_mouse_move(process, 75, 480);
        if (menu_frames == 316) dd2_post_mouse_button(process, 0, true, 75, 480);
        if (menu_frames == 320) dd2_post_mouse_move(process, 300, 360);
        if (menu_frames == 324) {
            CHECK(process->dragging_party);
            dd2_post_mouse_move(process, 565, 285);
        }
        if (menu_frames == 328) dd2_post_mouse_button(process, 0, false, 565, 285);
        if (menu_frames == 340) {
            CHECK(!process->dragging_party);
            process->hide_cursor = false;
        }
        if (menu_frames == 365) {
            CHECK(frame_hash(mem, surface) != gameplay_start_hash);
            save_audit_frame("13_gameplay_action", mem, surface);
        }
        click_at(process, 715, 570, &menu_frames, 370); // Pause
        if (menu_frames == 386) {
            CHECK(frame_hash(mem, surface) != gameplay_start_hash);
            save_audit_frame("14_pause", mem, surface);
        }
        // Regression test: Quit -> Yes -> Story Mode -> Play -> Let's Play again
        // (previously exhausted 64 file handles, wiped prefs.dat, and crashed at 0x00000000)
        click_at(process, 494, 418, &menu_frames, 390); // Quit from Pause
        click_at(process, 300, 390, &menu_frames, 406); // Confirm Yes
        click_at(process, 620, 225, &menu_frames, 430); // Story Mode -> Map
        click_at(process, 400, 575, &menu_frames, 448); // Play -> LevelIntro
        click_at(process, 400, 515, &menu_frames, 498); // Let's Play -> Gameplay (replay)
        if (menu_frames == 540) {
            CHECK(frame_hash(mem, surface) != menu_hash);
            save_audit_frame("14b_replay_gameplay", mem, surface);
            puts("DD3 audit pass 1 (including replay loop) completed; testing clean WM_QUIT shutdown...");
            dd2_post_quit(process, 0);
        }
        if (menu_frames == 575) {
            CHECK(0 && "DD3 WM_QUIT did not exit cleanly");
        }
    } else if (run_mode == 4) {
        static uint64_t saved_menu_hash = 0, closet_hash = 0;
        if (menu_frames == 8) {
            saved_menu_hash = frame_hash(mem, surface);
            save_audit_frame("02b_mainmenu_saved", mem, surface);
        }
        // Flo's Closet -> dismiss welcome tip -> cycle arrows & Shuffle -> verify outfit changes -> Done (SaveOutfit)
        click_at(process, 620, 320, &menu_frames, 12);  // Flo's Closet
        click_at(process, 400, 495, &menu_frames, 34);  // Dismiss welcome tip OK
        if (menu_frames == 50) {
            closet_hash = frame_hash(mem, surface);
            CHECK(closet_hash != saved_menu_hash);
            save_audit_frame("08b_floscloset", mem, surface);
        }
        click_at(process, 268, 108, &menu_frames, 54);  // Accessory right arrow
        click_at(process, 268, 298, &menu_frames, 64);  // Apron right arrow
        click_at(process, 268, 478, &menu_frames, 74);  // Shoes right arrow
        click_at(process, 678, 148, &menu_frames, 84);  // Top right arrow
        click_at(process, 678, 368, &menu_frames, 94);  // Bottom right arrow
        click_at(process, 400, 575, &menu_frames, 106); // Shuffle 1
        click_at(process, 400, 575, &menu_frames, 118); // Shuffle 2
        if (menu_frames == 132) {
            CHECK(frame_hash(mem, surface) != closet_hash);
            save_audit_frame("08c_floscloset_shuffled", mem, surface);
        }
        click_at(process, 570, 575, &menu_frames, 136); // Done (SaveOutfit -> Main Menu)

        // Change Player -> OK
        click_at(process, 215, 578, &menu_frames, 156); // Change Player
        if (menu_frames == 170) save_audit_frame("08_chooseplayer", mem, surface);
        click_at(process, 495, 505, &menu_frames, 172); // OK/Cancel Choose Player

        // Endless Shift -> Back
        click_at(process, 620, 260, &menu_frames, 186); // Endless Shift
        if (menu_frames == 204) save_audit_frame("15_endless", mem, surface);
        click_at(process, 715, 25, &menu_frames, 206);  // Back from Endless Map

        // Quit Confirm -> Cancel
        click_at(process, 620, 475, &menu_frames, 220); // Quit
        if (menu_frames == 234) save_audit_frame("16_quit_confirm", mem, surface);
        click_at(process, 495, 400, &menu_frames, 236); // Cancel Quit

        // Story Mode with persisted "FLO" profile -> must skip entername!
        click_at(process, 620, 225, &menu_frames, 248); // Story Mode
        if (menu_frames == 264) {
            CHECK(!process->text_input_active);
            puts("DD3 audit pass 2 (save persistence + Flo's Closet + Story Mode reload) completed.");
            dd2_post_quit(process, 0);
        }
        if (menu_frames == 295) {
            CHECK(0 && "DD3 audit pass 2 WM_QUIT did not exit cleanly");
        }
    }
}

static void fake_add_score_dd3(CpuContext* ctx) {
    uint32_t action = mem_rd32(ctx->mem, ctx->esp + 4u);
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0x2cu + action * 4u);
    int32_t cur = (int32_t)mem_rd32(ctx->mem, ctx->ecx);
    mem_wr32(ctx->mem, ctx->ecx, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 12u;
}

static void verify_dd3_cheat_hooks(DD2Process* p) {
    CpuContext* cpu = &p->cpu;
    CpuContext saved = *cpu;
    uint32_t obj = 0x00080000u;
    memset(cpu->mem + obj, 0, 0x100u);
    p->cheats.freeze_patience = true;
    p->cheats.turbo_flo = true;
    p->cheats.instant_cook = true;
    p->cheats.instant_refills = true;
    p->cheats.double_score = true;
    p->cheats.unlock_all = true;

    // 1. Freeze patience (TParty::LoseHeart ret 0xc, returns al=1)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 1u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x00438C50u, NULL));
    CHECK(cpu->esp == 0x000ff000u && cpu->eax == 1u && p->cheats.hit_freeze_patience == 1u);

    // 2. Turbo Flo (TPath::Advance [esp+0x14] *= 2.0f)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 120.0f);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x0043B670u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 0x14u) == 240.0f && p->cheats.hit_turbo_flo == 1u);

    // 3. Instant cook (TOrder::Update clamped min(dt*12, 0.5f))
    cpu->ecx = obj;
    mem_wr8(cpu->mem, obj + 0x2cu, 1u);
    mem_wr_f32(cpu->mem, obj + 0x3cu, 1.0f);
    mem_wr_f32(cpu->mem, obj + 0x40u, 5.0f);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.1f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x0041CA90u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.5f && p->cheats.hit_instant_cook == 1u);

    // 4. Instant refills (TDrinkStation::Update clamped min(dt*12, 0.5f))
    mem_wr8(cpu->mem, obj + 0x44u, 1u);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.02f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x00411400u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) > 0.23f && mem_rd_f32(cpu->mem, cpu->esp + 4u) <= 0.5f &&
          p->cheats.hit_instant_refills == 1u);

    // 5. 2x Score & Tips (TScoreManager::AddScore pre-doubles base points & restores table)
    mem_wr32(cpu->mem, obj, 500u);
    mem_wr32(cpu->mem, obj + 0x2cu + 3u * 4u, 100u);
    cpu->ecx = obj;
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 3u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x00443A70u, fake_add_score_dd3));
    CHECK(mem_rd32(cpu->mem, obj) == 700u && mem_rd32(cpu->mem, obj + 0x2cu + 3u * 4u) == 100u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 1u);

    // 6. Unlock all levels & bonus
    cpu->esp = 0x000ff000u; push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x00447070u, NULL));
    CHECK(cpu->eax == 50u && cpu->esp == 0x000ff000u);
    push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x004470B0u, NULL));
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
        recomp_dispatch(&process->cpu, DD3_EXE_ENTRY);
        CHECK(process->quit_posted && "DD3 EXE returned unexpectedly");
    }
    dd2_audio_destroy(process);
    dd2_files_close_all(process);
    free(assets);
}

int main(int argc, char** argv) {
    DD2Process process = {
        .cfg = {
            .custom_cfg = true,
            .exe_image_base = DD3_EXE_IMAGE_BASE,
            .dll_image_base = 0u,
            .exe_name = "Diner Dash - Flo On The Go.exe",
            .exe_path = "C:\\DD3\\Diner Dash - Flo On The Go.exe",
            .virtual_dir = "C:\\DD3",
            .virtual_save_dir = "C:\\DD3Save",
            .version_ms = 0x00010000u,
            .version_ls = 0x00000077u, // 1.0.0.119
            .cursor_mgr_va = 0x00532ad8u,
            .audio_worker_entry = 0x0046778fu,
            .audio_get_app_va = 0x00455f33u,
            .audio_get_snd_va = 0x00455ed3u,
            .audio_update_va = 0x00467726u,
        },
        .heap_next = 0x01000000u,
        .sleep_ms_cap = UINT32_MAX,
        .cpu = {.mxcsr = 0x1f80u, .esp = 0x100000u, .fpu_cw = 0x037fu, .fpu_tags = 0xffffu},
    };
    CpuContext* cpu = &process.cpu;
    cpu->mem = mmap(NULL, DD2_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(cpu->mem && cpu->mem != MAP_FAILED);
    load_image(cpu->mem + DD3_EXE_IMAGE_BASE, "exe/image.bin", DD3_EXE_IMAGE_SIZE);
    strcpy((char*)cpu->mem + 0x60000u, "C:\\DD3\\Diner Dash - Flo On The Go.exe");
    cpu->fs0 = UINT32_MAX;
    cpu->teb_self = 0x50000u;
    cpu->eflags = 2u;

    if (argc == 3 && !strcmp(argv[1], "--boot")) {
        run_mode = 1;
        boot(&process, argv[2]);
    } else if (argc == 3 && !strcmp(argv[1], "--display")) {
        run_mode = 2;
        process.test_graphics = true;
        boot(&process, argv[2]);
    } else if (argc == 3 && !strcmp(argv[1], "--audio")) {
        run_mode = 5;
        process.test_graphics = true;
        process.audio_enabled = true;
        boot(&process, argv[2]);
    } else if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--playtest") || !strcmp(argv[1], "--audit1"))) {
        run_mode = 3;
        process.test_graphics = true;
        process.audio_enabled = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        char prefs[1024];
        snprintf(prefs, sizeof(prefs), "%s/prefs.dat", argv[3]);
        remove(prefs);
        boot(&process, argv[2]);
        FILE* pf = fopen(prefs, "rb");
        CHECK(pf);
        CHECK(fseek(pf, 0, SEEK_END) == 0 && ftell(pf) > 300);
        CHECK(fclose(pf) == 0);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--audit2")) {
        run_mode = 4;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        boot(&process, argv[2]);
        char prefs[1024];
        snprintf(prefs, sizeof(prefs), "%s/prefs.dat", argv[3]);
        FILE* pf = fopen(prefs, "rb");
        CHECK(pf);
        CHECK(fseek(pf, 0, SEEK_END) == 0 && ftell(pf) > 300);
        CHECK(fclose(pf) == 0);
    } else if (argc == 4 && !strcmp(argv[1], "--cheats")) {
        verify_dd3_cheat_hooks(&process);
        mkdir(argv[3], 0755);
        run_mode = 3;
        process.test_graphics = true;
        process.audio_enabled = true;
        process.save_dir = argv[3];
        process.cheats.freeze_patience = true;
        process.cheats.turbo_flo = true;
        process.cheats.instant_cook = true;
        process.cheats.instant_refills = true;
        process.cheats.double_score = true;
        process.cheats.unlock_all = true;
        char prefs[1024];
        snprintf(prefs, sizeof(prefs), "%s/prefs.dat", argv[3]);
        remove(prefs);
        boot(&process, argv[2]);
        printf("DD3 live cheat hits: unlock=%u turbo=%u score=%u\n",
               process.cheats.hit_unlock_all, process.cheats.hit_turbo_flo, process.cheats.hit_double_score);
        CHECK(process.cheats.hit_unlock_all > 0u);
        puts("DD3 cheats verification passed.");
    } else {
        fprintf(stderr, "Usage: %s --boot|--display|--audio|--playtest|--audit2|--cheats ...\n", argv[0]);
        return 1;
    }

    munmap(cpu->mem, DD2_ARENA_SIZE);
    return 0;
}
