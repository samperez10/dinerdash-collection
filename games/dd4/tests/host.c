// Diner Dash 4: Hometown Hero (Gourmet Edition) host verification & visual audit harness.
#include "dd4_images.h"
#include "pg50.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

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
static uint64_t menu_hash = 0;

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

void recomp_unimplemented(CpuContext* ctx, uint32_t va, const char* message) {
    uint32_t r0 = mem_rd32(ctx->mem, ctx->esp);
    fprintf(stderr, "Unexpected DD4 operation at %08x (esp=%08x ret=%08x): %s\n",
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
}

void dd2_create_display(DD2Process* process) {
    printf("DD4 '%s' reached Direct3D 9 after reading %llu asset bytes (window_proc=%08x, workers=%u:",
           process->title, (unsigned long long)process->asset_bytes, process->window_proc, process->worker_count);
    for (uint32_t i = 0; i < process->worker_count; i++)
        printf(" [%u]=%08x", i, process->workers[i].entry);
    printf(").\n");
    CHECK(process->window_created);
    if (!process->test_graphics)
        longjmp(display_reached, 1);
}

void dd2_present(DD2Process* process, const Surface* surface) {
    static bool loading_seen = false;
    static int last_present_fiber = -1;
    int cur_fiber = pg50_active_fiber_index(process);
    if (cur_fiber != last_present_fiber) {
        printf("DD4 Present() switched to fiber %d (frame %u)\n", cur_fiber, presented + 1);
        fflush(stdout);
        last_present_fiber = cur_fiber;
    }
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
        if (x >= 200 && x < 600 && y >= 180 && y < 420 && r > 225 && g > 220 && b > 200)
            panel++;
    }
    if (!loading_seen && panel > 50000) {
        printf("DD4 loading panel presented (frame %u, panel=%u, %llu asset bytes).\n",
               presented, panel, (unsigned long long)process->asset_bytes);
        fflush(stdout);
        save_audit_frame("01_loading", mem, surface);
        loading_seen = true;
        return;
    }
    if (presented == 1 || presented == 120 || presented == 250 || presented == 350 || presented == 500) {
        printf("DD4 frame %u presented (changed=%u, panel=%u, %llu asset bytes)\n",
               presented, changed, panel, (unsigned long long)process->asset_bytes);
        fflush(stdout);
    }
    if (!menu_ready && loading_seen && panel < 20000 && changed > 200000) {
        static unsigned settled = 0;
        if (++settled < 25)
            return;
        printf("DD4 full main menu presented (frame %u, changed=%u, panel=%u, %llu asset bytes).\n",
               presented, changed, panel, (unsigned long long)process->asset_bytes);
        fflush(stdout);
        const char* capture = getenv("DD4_MENU_CAPTURE");
        if (capture)
            write_ppm(capture, mem, surface);
        save_audit_frame("02_mainmenu", mem, surface);
        menu_ready = true;
        menu_hash = frame_hash(mem, surface);
        if (run_mode == 2) {
            puts("DD4 display test passed.");
            pg50_abort_to_main(process, 1);
        }
    }
}

void dd2_idle(DD2Process* process) {
    process->time_offset_ms += 33;
    if (!menu_ready || (run_mode != 3 && run_mode != 4 && run_mode != 5))
        return;
    menu_frames++;
    const Surface* surface = pg50_d3d9_primary_surface(process);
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
            printf("DD4 audio mix stats: initial nz=%llu peak=%d, refill nz=%llu peak=%d, paused nz=%llu peak=%d\n",
                   (unsigned long long)music_nonzero, music_peak,
                   (unsigned long long)refill_nonzero, refill_peak,
                   (unsigned long long)muted_nonzero, muted_peak);
            fflush(stdout);
            CHECK(music_nonzero > 40000 && music_peak > 1000);
            CHECK(refill_nonzero > 40000 && refill_peak > 1000);
            CHECK(muted_nonzero == 0 && muted_peak == 0);
            puts("DD4 DirectSound 8 audio streaming and mixer test passed.");
            pg50_abort_to_main(process, 1);
        }
        return;
    }

    if (run_mode == 3) {
        // 1. Story Mode -> Enter Name -> type "FLX", Backspace, 'O', Enter -> Dinertown Map
        click_at(process, 615, 108, &menu_frames, 8);
        if (menu_frames == 28) {
            printf("Enter Name: text_input_active=%d tf_count=%u rect=(%d,%d,%d,%d)\n",
                   process->text_input_active, process->tf_count,
                   process->tf_count ? process->tf_rects[0].x0 : 0,
                   process->tf_count ? process->tf_rects[0].y0 : 0,
                   process->tf_count ? process->tf_rects[0].x1 : 0,
                   process->tf_count ? process->tf_rects[0].y1 : 0);
            fflush(stdout);
            CHECK(process->text_input_active);
            CHECK(process->tf_count >= 1);
            dd2_post_char(process, 'F');
            dd2_post_char(process, 'L');
            dd2_post_char(process, 'X');
            dd2_post_key(process, 0x08, true);
            dd2_post_char(process, 0x08);
            dd2_post_key(process, 0x08, false);
            dd2_post_char(process, 'O');
        }
        if (menu_frames == 44) {
            save_audit_frame("04_entername", mem, surface);
            dd2_post_key(process, 0x0D, true);
            dd2_post_char(process, 0x0D);
            dd2_post_key(process, 0x0D, false);
        }
        // 2. Dinertown Map -> PLAY (748, 535)
        if (menu_frames == 80) {
            CHECK(!process->text_input_active);
            save_audit_frame("05_map_dinertown", mem, surface);
        }
        click_at(process, 748, 535, &menu_frames, 84); // PLAY -> Level 1 Intro
        if (menu_frames == 135) save_audit_frame("06_levelintro", mem, surface);
        click_at(process, 400, 530, &menu_frames, 140); // LET'S PLAY! -> Gameplay
        // Drag waiting customer group from (80, 455) to empty table (585, 285)
        static uint64_t gp_start_hash = 0;
        if (menu_frames == 195) {
            gp_start_hash = frame_hash(mem, surface);
            save_audit_frame("07_gameplay_start", mem, surface);
        }
        if (menu_frames == 198) {
            process->hide_cursor = true;
            CHECK(!process->dragging_party);
        }
        if (menu_frames == 200) dd2_post_mouse_move(process, 80, 455);
        if (menu_frames == 202) dd2_post_mouse_button(process, 0, true, 80, 455);
        if (menu_frames == 208) dd2_post_mouse_move(process, 300, 360);
        if (menu_frames == 212) {
            printf("Mid-drag check: dragging_party=%d\n", process->dragging_party);
            fflush(stdout);
            CHECK(process->dragging_party);
            dd2_post_mouse_move(process, 585, 285);
        }
        if (menu_frames == 216) dd2_post_mouse_button(process, 0, false, 585, 285);
        if (menu_frames == 220) dd2_post_mouse_move(process, 400, 300);
        if (menu_frames == 232) {
            printf("Post-drop check: dragging_party=%d\n", process->dragging_party);
            fflush(stdout);
            CHECK(!process->dragging_party);
            process->hide_cursor = false;
        }
        if (menu_frames == 255) {
            CHECK(frame_hash(mem, surface) != gp_start_hash);
            save_audit_frame("08_gameplay_action", mem, surface);
        }
        if (process->cheats.double_score) {
            // Live cheat gameplay verification: wait for seated customers to finish reading menus,
            // click table (585,285) so Flo walks over (Turbo Flo) & takes order (2x Score),
            // then fire scoped Win Level (pending_action=1 + VK_PRIOR) and exit cleanly.
            click_at(process, 705, 515, &menu_frames, 260); // Skip Tutorial
            click_at(process, 305, 328, &menu_frames, 276); // Confirm Yes ("Are you sure you want to skip the tutorial?")
            click_at(process, 585, 285, &menu_frames, 340); // Click seated table
            click_at(process, 585, 285, &menu_frames, 400); // Click seated table
            click_at(process, 585, 285, &menu_frames, 460); // Click seated table
            click_at(process, 585, 285, &menu_frames, 520); // Click seated table (deterministic on fast x86_64 CI)
            click_at(process, 585, 285, &menu_frames, 580); // Click seated table
            click_at(process, 585, 285, &menu_frames, 640); // Click seated table
            if (menu_frames == 680) {
                process->cheats.pending_action = 1u;
                process->cheats.pending_ticks = 3u;
                dd2_post_key(process, 0x21u, true);
                dd2_post_key(process, 0x21u, false);
            }
            if (menu_frames == 715) {
                puts("DD4 live cheats playtest completed.");
                dd2_post_quit(process, 0);
            }
            if (menu_frames == 755)
                CHECK(0 && "DD4 cheats WM_QUIT did not exit cleanly");
            return;
        }
        // Pause (740, 580) -> Quit (480, 360) -> Confirm Yes (315, 365) -> Story Mode -> PLAY -> LET'S PLAY! (replay check)
        click_at(process, 740, 580, &menu_frames, 260);
        if (menu_frames == 280) save_audit_frame("08b_pause", mem, surface);
        click_at(process, 480, 360, &menu_frames, 284); // QUIT from Pause
        if (menu_frames == 302) save_audit_frame("08c_quit_confirm", mem, surface);
        click_at(process, 315, 365, &menu_frames, 306); // Confirm Yes -> Map
        click_at(process, 748, 535, &menu_frames, 345); // PLAY from map
        click_at(process, 400, 530, &menu_frames, 395); // LET'S PLAY!
        if (menu_frames == 445) {
            CHECK(frame_hash(mem, surface) != menu_hash);
            save_audit_frame("08d_replay", mem, surface);
            puts("DD4 audit pass 1 (gameplay, drag-lift, pause, quit, replay) completed.");
            dd2_post_quit(process, 0);
        }
        if (menu_frames == 485)
            CHECK(0 && "DD4 WM_QUIT did not exit cleanly");
    } else if (run_mode == 4) {
        static uint64_t saved_menu_hash = 0, closet_hash = 0;
        if (menu_frames == 10) {
            saved_menu_hash = frame_hash(mem, surface);
            save_audit_frame("02b_mainmenu_saved", mem, surface);
        }
        // Options (565, 578) -> OK (475, 385)
        click_at(process, 565, 578, &menu_frames, 14);
        if (menu_frames == 32) {
            CHECK(!process->text_input_active);
            save_audit_frame("03_options", mem, surface);
        }
        click_at(process, 475, 385, &menu_frames, 36);
        // Flo's Closet (560, 222) -> Welcome OK (398, 488) -> Shuffle (70, 582) -> Done (725, 582)
        click_at(process, 560, 222, &menu_frames, 52);
        click_at(process, 398, 488, &menu_frames, 90);
        if (menu_frames == 112) {
            CHECK(!process->text_input_active);
            closet_hash = frame_hash(mem, surface);
            CHECK(closet_hash != saved_menu_hash);
            save_audit_frame("09_floscloset", mem, surface);
        }
        click_at(process, 70, 582, &menu_frames, 116);  // SHUFFLE
        if (menu_frames == 136) {
            CHECK(frame_hash(mem, surface) != closet_hash);
            save_audit_frame("09b_floscloset_shuffled", mem, surface);
        }
        click_at(process, 398, 250, &menu_frames, 140); // Keep This Outfit
        click_at(process, 725, 582, &menu_frames, 158); // DONE -> Main Menu
        // Endless Shift (615, 158) -> capture -> MAIN MENU (748, 576)
        click_at(process, 615, 158, &menu_frames, 186);
        if (menu_frames == 222) save_audit_frame("11_endless", mem, surface);
        click_at(process, 748, 576, &menu_frames, 226);
        // Story Mode (615, 108) -> skips Enter Name -> Dinertown Map!
        click_at(process, 615, 108, &menu_frames, 256);
        if (menu_frames == 290) {
            CHECK(!process->text_input_active);
            save_audit_frame("12_story_reload", mem, surface);
        }
        // Train to Hometown (748, 330)
        click_at(process, 748, 330, &menu_frames, 294);
        if (menu_frames == 330) save_audit_frame("13_map_hometown", mem, surface);
        // Back to Dinertown (50, 330) -> Once Upon a Diner (50, 330)
        click_at(process, 50, 330, &menu_frames, 334);
        click_at(process, 50, 330, &menu_frames, 370);
        if (menu_frames == 406) {
            save_audit_frame("14_map_gourmet", mem, surface);
            puts("DD4 audit pass 2 (save persistence, Flo's Closet, Endless Shift, Hometown + Gourmet maps) completed.");
            dd2_post_quit(process, 0);
        }
        if (menu_frames == 446)
            CHECK(0 && "DD4 audit2 WM_QUIT did not exit cleanly");
    }
}

static void fake_add_score_dd4(CpuContext* ctx) {
    uint32_t action = mem_rd32(ctx->mem, ctx->esp + 8u);
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0x3cu + action * 4u);
    uint32_t score_va = ctx->ecx + 4u;
    int32_t cur = (int32_t)mem_rd32(ctx->mem, score_va);
    mem_wr32(ctx->mem, score_va, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 16u;
}

static void fake_add_tip_dd4(CpuContext* ctx) {
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0x38u);
    uint32_t score_va = ctx->ecx + 4u;
    int32_t cur = (int32_t)mem_rd32(ctx->mem, score_va);
    mem_wr32(ctx->mem, score_va, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 12u;
}

static void verify_dd4_cheat_hooks(DD2Process* p) {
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
    CHECK(recomp_cheat_hook(cpu, 0x006B7EF0u, NULL));
    CHECK(cpu->esp == 0x000ff000u && cpu->eax == 1u && p->cheats.hit_freeze_patience == 1u);

    // 2. Turbo Flo (TPath::Advance [esp+0x14] *= 2.0f)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 120.0f);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x006B4AC0u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 0x14u) == 240.0f && p->cheats.hit_turbo_flo == 1u);

    // 3. Instant cook (TOven::Update clamped min(dt*12, 0.5f))
    cpu->ecx = obj;
    mem_wr8(cpu->mem, obj + 0x70u, 1u);
    mem_wr8(cpu->mem, obj + 0x71u, 1u);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.1f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x00718370u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.5f && p->cheats.hit_instant_cook == 1u);

    // 4. Instant refills (TDrinkStation idle guard [ecx+0x50] + refilling + TPodium)
    mem_wr8(cpu->mem, obj + 0x50u, 0u);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.1f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x00736410u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.1f && p->cheats.hit_instant_refills == 0u);
    mem_wr8(cpu->mem, obj + 0x50u, 1u);
    CHECK(!recomp_cheat_hook(cpu, 0x00736410u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.5f && p->cheats.hit_instant_refills == 1u);
    mem_wr8(cpu->mem, obj + 0xbdu, 1u);
    mem_wr_f32(cpu->mem, cpu->esp + 4u, 0.02f);
    CHECK(!recomp_cheat_hook(cpu, 0x006B1350u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) > 0.23f && mem_rd_f32(cpu->mem, cpu->esp + 4u) <= 0.5f &&
          p->cheats.hit_instant_refills == 2u);

    // 5. 2x Score & Tips (pre-doubles base points/tip and restores table)
    mem_wr32(cpu->mem, obj + 4u, 500u);
    mem_wr32(cpu->mem, obj + 0x3cu + 4u * 4u, 100u);
    mem_wr32(cpu->mem, obj + 0x38u, 50u);
    cpu->ecx = obj;
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 4u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x0069BD00u, fake_add_score_dd4));
    CHECK(mem_rd32(cpu->mem, obj + 4u) == 700u && mem_rd32(cpu->mem, obj + 0x3cu + 4u * 4u) == 100u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 1u);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x0069B850u, fake_add_tip_dd4));
    CHECK(mem_rd32(cpu->mem, obj + 4u) == 800u && mem_rd32(cpu->mem, obj + 0x38u) == 50u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 2u);

    // 6. Caller-scoped IsCheatModeEnabled (blocks Main Menu editors & mismatched actions)
    p->cheats.pending_action = 1u;
    p->cheats.pending_ticks = 2u;
    cpu->esp = 0x000ff000u; push32(cpu, 0x006d0815u); // Main Menu editors -> MUST stay false
    CHECK(!recomp_cheat_hook(cpu, 0x0068D680u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x0071a254u); // Closet caller when Win Level armed -> false
    CHECK(!recomp_cheat_hook(cpu, 0x0068D680u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x0070f675u); // Gameplay Win Level caller -> true
    CHECK(recomp_cheat_hook(cpu, 0x0068D680u, NULL));
    CHECK(cpu->eax == 1u && cpu->esp == 0x000ff000u && p->cheats.hit_cheat_mode == 1u);
    p->cheats.pending_action = 2u;
    cpu->esp = 0x000ff000u; push32(cpu, 0x0070f675u); // Gameplay Win caller when Closet armed -> false!
    CHECK(!recomp_cheat_hook(cpu, 0x0068D680u, NULL));
    cpu->esp = 0x000ff000u; push32(cpu, 0x0071a254u); // Flo's Closet caller -> true
    CHECK(recomp_cheat_hook(cpu, 0x0068D680u, NULL));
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
        recomp_dispatch(&process->cpu, DD4_EXE_ENTRY);
        CHECK(process->quit_posted && "DD4 EXE returned unexpectedly");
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
            .exe_image_base = DD4_EXE_IMAGE_BASE,
            .dll_image_base = 0u,
            .exe_name = "dinerdash4.exe",
            .exe_path = "C:\\DD4\\dinerdash4.exe",
            .virtual_dir = "C:\\DD4",
            .virtual_save_dir = "C:\\DD4Save",
            .version_ms = 0x00010000u,
            .version_ls = 0x00010012u, // 1.0.1.18
            .cursor_mgr_va = 0x008bf604u,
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
    load_image(cpu->mem + DD4_EXE_IMAGE_BASE, "exe/image.bin", DD4_EXE_IMAGE_SIZE);
    strcpy((char*)cpu->mem + 0x60000u, "C:\\DD4\\dinerdash4.exe");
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
    } else if (argc == 3 && !strcmp(argv[1], "--audio")) {
        run_mode = 5;
        process.test_graphics = true;
        boot(&process, argv[2]);
    } else if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--playtest") || !strcmp(argv[1], "--audit1"))) {
        run_mode = 3;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        boot(&process, argv[2]);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--audit2")) {
        run_mode = 4;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5) audit_dir = argv[4];
        boot(&process, argv[2]);
    } else if (argc == 4 && !strcmp(argv[1], "--cheats")) {
        verify_dd4_cheat_hooks(&process);
        run_mode = 3;
        process.test_graphics = true;
        process.save_dir = argv[3];
        process.cheats.freeze_patience = true;
        process.cheats.turbo_flo = true;
        process.cheats.instant_cook = true;
        process.cheats.instant_refills = true;
        process.cheats.double_score = true;
        boot(&process, argv[2]);
        printf("DD4 live cheat hits: turbo=%u score=%u cheat_mode=%u\n",
               process.cheats.hit_turbo_flo, process.cheats.hit_double_score, process.cheats.hit_cheat_mode);
        CHECK(process.cheats.hit_turbo_flo > 0u);
        CHECK(process.cheats.hit_double_score > 0u);
        CHECK(process.cheats.hit_cheat_mode > 0u);
        puts("DD4 cheats verification passed.");
    } else {
        fprintf(stderr, "Usage: %s --boot|--display|--audio|--playtest|--cheats <assets_dir> ...\n", argv[0]);
        return 1;
    }

    munmap(cpu->mem, DD2_ARENA_SIZE);
    return 0;
}
