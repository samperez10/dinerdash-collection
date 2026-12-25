// Link every translated unit and exercise PFLib against the edition's mapped images.
#include "dd2_images.h"
#include "startup.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define CHECK(condition)                                                                                   \
    do {                                                                                                   \
        if (!(condition)) {                                                                                \
            fprintf(stderr, "Line %d: %s failed\n", __LINE__, #condition);                                 \
            exit(1);                                                                                       \
        }                                                                                                  \
    } while (0)

void recomp_unimplemented(CpuContext* ctx, uint32_t va, const char* message) {
    fprintf(stderr, "Unexpected operation at %08x (esp=%08x): %s\n", va, ctx->esp, message);
    exit(1);
}

void recomp_cpuid(CpuContext* ctx) {
    // A single 32-bit CPU with an x87 FPU and no optional vector extensions.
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

static void test_bindings(CpuContext* ctx) {
    const uint32_t stack = ctx->esp;
    const uint32_t object = 0x20000;
    const uint32_t buffer = 0x21000;
    // The key and vtable are data imports, never executable thunks.
    CHECK(mem_rd32(ctx->mem, 0x44f1d4) == 0x100f274c);
    CHECK(mem_rd32(ctx->mem, 0x100f274c) == 27);
    CHECK(mem_rd32(ctx->mem, 0x44f260) == 0x100b75bc);
    CHECK(mem_rd32(ctx->mem, 0x100b75bc) == 0x100067d0);

    // Exercise both the EXE import wrapper and a function pointer read from the IAT.
    mem_wr32(ctx->mem, object + 12, buffer);
    mem_wr32(ctx->mem, buffer + 12, 800);
    mem_wr32(ctx->mem, buffer + 16, 600);
    ctx->ecx = object;
    push32(ctx, 0);
    recomp_dispatch(ctx, 0x44f52c); // TTexture::GetWidth
    CHECK(ctx->eax == 800 && ctx->esp == stack);
    push32(ctx, 0);
    recomp_dispatch(ctx, mem_rd32(ctx->mem, 0x44f494)); // TTexture::GetHeight
    CHECK(ctx->eax == 600 && ctx->esp == stack);

    // TColor::TColor(float, float, float, float) uses thiscall with callee cleanup.
    const float color[] = {1.0f, 0.25f, 0.125f, 0.75f};
    ctx->esp -= sizeof(color);
    memcpy(ctx->mem + ctx->esp, color, sizeof(color));
    ctx->ecx = object;
    push32(ctx, 0);
    recomp_dispatch(ctx, 0x44f314);
    CHECK(ctx->esp == stack && ctx->eax == object);
    CHECK(memcmp(ctx->mem + object, color, sizeof(color)) == 0);
}

static void test_scalar(CpuContext* ctx) {
    uint32_t src = 0x30000, dst = src + 32;
    mem_wr16(ctx->mem, src + 2, 45);
    mem_wr16(ctx->mem, dst + 2, 46);
    ctx->esi = src;
    ctx->edi = dst;
    ctx->ecx = 3;
    op_repe_cmpsw(ctx);
    CHECK(ctx->ecx == 1 && ctx->esi == src + 4 && ctx->edi == dst + 4);
    CHECK(!cc_zf(ctx) && cc_cf(ctx));
    ctx->eflags |= RECOMP_FLAG_DF;
    op_repe_cmpsw(ctx);
    CHECK(ctx->esi == src + 2 && ctx->edi == dst + 2 && cc_zf(ctx));
    ctx->eflags = 0;
    fpu_fxam(ctx);
    CHECK((ctx->fpu_sw & 0x4500) == 0x4100);
    fpu_push(ctx, -0.0);
    fpu_fxam(ctx);
    CHECK((ctx->fpu_sw & 0x4700) == 0x4200);
    ctx->fpu_cw = 0x0340;
    fpu_fnstenv(ctx, src);
    CHECK(ctx->fpu_cw == 0x037f);
    ctx->st_top = 0;
    ctx->fpu_sw = 0;
    fpu_fldenv(ctx, src);
    CHECK(ctx->fpu_cw == 0x0340 && ctx->st_top == 7);
    CHECK((ctx->fpu_sw & 0x4700) == 0x4200 && signbit(fpu_pop(ctx)));
}

static jmp_buf display_reached;

static uint32_t heap_call(CpuContext* cpu, const char* name, uint32_t flags, uint32_t value,
                          uint32_t size) {
    uint32_t esp = cpu->esp;
    if (!strcmp(name, "HeapReAlloc"))
        push32(cpu, size);
    push32(cpu, value);
    push32(cpu, flags);
    push32(cpu, 1);
    push32(cpu, 0);
    recomp_import_call(cpu, 0, "kernel32.dll", name);
    CHECK(cpu->esp == esp);
    return cpu->eax;
}

static void test_heap(CpuContext* cpu) {
    uint32_t block = heap_call(cpu, "HeapAlloc", 0, 17, 0);
    CHECK(block && !(block & 15));
    memset(cpu->mem + block, 0xab, 17);
    CHECK(heap_call(cpu, "HeapReAlloc", 8, block, 31) == block);
    CHECK(cpu->mem[block + 16] == 0xab && cpu->mem[block + 17] == 0);
    CHECK(!heap_call(cpu, "HeapReAlloc", 16, block, 128));
    CHECK(!heap_call(cpu, "HeapReAlloc", 0, block, UINT32_MAX));
    CHECK(heap_call(cpu, "HeapSize", 0, block, 0) == 31);
    uint32_t larger = heap_call(cpu, "HeapReAlloc", 8, block, 128);
    CHECK(larger && larger != block && cpu->mem[larger] == 0xab && !cpu->mem[larger + 127]);
    CHECK(!heap_call(cpu, "HeapFree", 0, block, 0));
    uint32_t reused = heap_call(cpu, "HeapAlloc", 8, 25, 0);
    CHECK(reused == block && !cpu->mem[reused]);
    CHECK(heap_call(cpu, "HeapFree", 0, reused, 0));
    CHECK(heap_call(cpu, "HeapFree", 0, larger, 0));
}

// Use the real PFLib CRT entry points with a guest jump buffer. The saved
// address is a continuation inside the caller, never a new guest function.
static void test_longjmp(CpuContext* cpu, uint32_t value) {
    CpuContext saved = *cpu;
    GuestJump site;
    const uint32_t buffer = 0x66000;
    cpu->fs0 = 0;
    cpu->esi = 11;
    cpu->edi = 12;
    cpu->ebp = 13;
    cpu->ebx = 14;
    push32(cpu, 0);
    push32(cpu, buffer);
    push32(cpu, 0x10058737);
    recomp_dispatch(cpu, 0x1009c0b4);
    CHECK(cpu->eax == 0 && cpu->edx == buffer);
    guest_save_jump(cpu, &site, buffer, 0x10058737);
    if (setjmp(site.host) == 0) {
        cpu->esi = cpu->edi = cpu->ebp = cpu->ebx = 0;
        cpu->esp -= 64;
        push32(cpu, value);
        push32(cpu, buffer);
        push32(cpu, 0);
        recomp_dispatch(cpu, 0x1009c038);
        CHECK(0 && "longjmp returned to its caller");
    }
    CHECK(cpu->esp == saved.esp - 8 && cpu->eax == (value ? value : 1));
    CHECK(cpu->esi == 11 && cpu->edi == 12 && cpu->ebp == 13 && cpu->ebx == 14);
    *cpu = saved;
}

// MSVC's short backward copies branch via a negative index into a jump table.
static void test_memmove(CpuContext* cpu) {
    CpuContext saved = *cpu;
    uint8_t expected[128];
    const uint32_t base = 0x65000;
    for (unsigned n = 0; n <= 64; ++n) {
        for (unsigned dst = 8; dst <= 24; ++dst) {
            for (unsigned i = 0; i < sizeof(expected); ++i)
                expected[i] = (uint8_t)(i * 17);
            memcpy(cpu->mem + base, expected, sizeof(expected));
            memmove(expected + dst, expected + 16, n);
            push32(cpu, n);
            push32(cpu, base + 16);
            push32(cpu, base + dst);
            push32(cpu, 0);
            recomp_dispatch(cpu, 0x10099bf0);
            CHECK(cpu->eax == base + dst && cpu->esp == saved.esp - 12);
            CHECK(!(cpu->eflags & RECOMP_FLAG_DF));
            CHECK(!memcmp(expected, cpu->mem + base, sizeof(expected)));
            *cpu = saved;
        }
    }
}

void dd2_create_display(DD2Process* process) {
    static const uint8_t iid[16] = {0xc0, 0x5e, 0xe6, 0x15, 0x9c, 0x3b, 0xd2, 0x11,
                                    0xb9, 0x2f, 0,    0x60, 0x97, 0x97, 0xea, 0x5b};
    CpuContext* cpu = &process->cpu;
    CHECK(process->window_created && process->window_proc == 0x1003d180);
    CHECK(!strcmp(process->title, "Diner Dash 2"));
    CHECK(process->asset_bytes == 124346);
    CHECK(process->worker_count == 2);
    CHECK(process->workers[0].entry == 0x1003a560);
    CHECK(process->workers[1].entry == 0x10048dd0);
    CHECK(arg(cpu, 0) == 0 && arg(cpu, 1) != 0 && arg(cpu, 3) == 0);
    CHECK(!memcmp(cpu->mem + arg(cpu, 2), iid, sizeof(iid)));
    printf("%s reached DirectDraw 7 after reading %llu asset bytes.\n", process->title,
           (unsigned long long)process->asset_bytes);
    if (!process->test_graphics)
        longjmp(display_reached, 1);
    dd2_display_init(process);
}

static int run_mode = 0; // 0=bindings, 1=boot, 2=display, 3=playtest, 4=audit2, 5=audio
static const char* audit_dir = NULL;
static unsigned menu_frames = 0;
static bool menu_ready = false;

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

static void click_at(DD2Process* p, int32_t x, int32_t y, unsigned* frame_ref, unsigned at) {
    if (*frame_ref == at)
        dd2_post_mouse_move(p, x, y);
    else if (*frame_ref == at + 2)
        dd2_post_mouse_button(p, 0, true, x, y);
    else if (*frame_ref == at + 4)
        dd2_post_mouse_button(p, 0, false, x, y);
}

static uint64_t frame_hash(const uint8_t* mem, const Surface* s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned i = 0; i < s->width * s->height; i += 7) {
        h ^= mem_rd32(mem, s->pixels + i * 4) & 0xffffffu;
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t menu_hash = 0;

void dd2_present(DD2Process* process, const Surface* surface) {
    static bool first_seen;
    // Skip the publisher splash. The next visible frame is the loading panel.
    if (process->asset_bytes < 900000)
        return;
    if (first_seen && process->asset_bytes < 2888630)
        return;
    CHECK(process->width == 800 && process->height == 600);
    CHECK(surface->width == 800 && surface->height == 600);
    uint8_t* mem = process->cpu.mem;
    unsigned changed = 0, menu = 0, loading = 0, right_edge = 0, panel = 0;
    uint32_t bg = mem_rd32(mem, surface->pixels);
    for (unsigned i = 0; i < surface->width * surface->height; i++) {
        uint32_t pixel = mem_rd32(mem, surface->pixels + i * 4);
        unsigned x = i % 800, y = i / 800;
        unsigned red = (pixel >> 16) & 255, blue = pixel & 255;
        if ((pixel ^ bg) & 0xffffff)
            changed++;
        if (x >= 190 && x < 610 && y >= 230 && y < 450 && red > 210 && ((pixel >> 8) & 255) > 190 &&
            blue > 170)
            panel++;
        if (x >= 700 && (pixel & 0xffffff))
            right_edge++;
        if (x < 300 && y >= 220 && y < 560 && red > blue + 16)
            menu++;
        if (x >= 300 && x < 520 && y >= 240 && y < 305 && blue > red + 16)
            loading++;
    }
    if (!changed)
        return;
    if (!first_seen) {
        printf("Presented 800x600 with %u pixels different from the corner after reading %llu bytes.\n",
               changed, (unsigned long long)process->asset_bytes);
        CHECK(changed > 400000 && right_edge > 40000);
        CHECK(menu > 3000 && loading > 1000 && panel > 75000);
        const char* capture = getenv("DD2_CAPTURE");
        if (capture)
            write_ppm(capture, mem, surface);
        save_audit_frame("01_loading", mem, surface);
        first_seen = true;
        return;
    }
    // Wait until the light loading panel disappears.
    if (!menu_ready) {
        if (panel >= 50000)
            return;
        printf("Presented 800x600 with %u pixels different from the corner after reading %llu bytes.\n",
               changed, (unsigned long long)process->asset_bytes);
        CHECK(changed > 400000 && right_edge > 40000 && menu > 3000);
        CHECK(process->palette_count && !process->cpu.jumps);
        const char* capture = getenv("DD2_MENU_CAPTURE");
        if (capture)
            write_ppm(capture, mem, surface);
        save_audit_frame("02_mainmenu", mem, surface);
        menu_ready = true;
        menu_hash = frame_hash(mem, surface);
        if (run_mode == 2) {
            puts("DD2 presented the main menu after loading customer assets.");
            longjmp(display_reached, 1);
        }
        return;
    }
}

void dd2_idle(DD2Process* process) {
    if (!menu_ready || (run_mode != 3 && run_mode != 4 && run_mode != 5))
        return;
    // Advance simulated game clock ~33ms per idle pump so animations & customers progress quickly.
    process->time_offset_ms += 33;
    menu_frames++;
    const Surface* surface = dd2_primary_surface(process);
    const uint8_t* mem = process->cpu.mem;
    if (!surface)
        return;

    if (run_mode == 5) {
        // Audio streaming & mute test: mix 1470 stereo 44.1kHz frames (~33.3ms) per tick.
        static uint64_t music_nonzero = 0, refill_nonzero = 0, muted_nonzero = 0;
        static int32_t music_peak = 0, refill_peak = 0, muted_peak = 0;
        int16_t pcm[1470 * 2];
        dd2_audio_mix(process, pcm, 1470, 44100);
        uint64_t nz = 0;
        int32_t pk = 0;
        for (int i = 0; i < 1470 * 2; i++) {
            int32_t v = pcm[i] < 0 ? -pcm[i] : pcm[i];
            if (v > 0)
                nz++;
            if (v > pk)
                pk = v;
        }
        if (menu_frames <= 45) {
            music_nonzero += nz;
            if (pk > music_peak)
                music_peak = pk;
        } else if (menu_frames <= 105) {
            // 1.5s .. 3.5s: beyond the initial 2s buffer, verifying streaming Ogg refill!
            refill_nonzero += nz;
            if (pk > refill_peak)
                refill_peak = pk;
        } else if (menu_frames >= 120 && menu_frames <= 135) {
            muted_nonzero += nz;
            if (pk > muted_peak)
                muted_peak = pk;
        }
        // Trigger button click SFX at frame 20 (Options) and frame 108 (pause audio mixer).
        click_at(process, 245, 395, &menu_frames, 20);
        click_at(process, 480, 445, &menu_frames, 36);
        if (menu_frames == 110)
            dd2_audio_set_paused(process, true);
        if (menu_frames == 136) {
            printf("Audio mix stats: initial nz=%llu peak=%d, refill nz=%llu peak=%d, paused nz=%llu peak=%d\n",
                   (unsigned long long)music_nonzero, music_peak,
                   (unsigned long long)refill_nonzero, refill_peak,
                   (unsigned long long)muted_nonzero, muted_peak);
            CHECK(music_nonzero > 40000 && music_peak > 1000);
            CHECK(refill_nonzero > 40000 && refill_peak > 1000);
            CHECK(muted_nonzero == 0 && muted_peak == 0);
            puts("DD2 DirectSound audio streaming and mixer test passed.");
            longjmp(display_reached, 1);
        }
        return;
    }

    if (run_mode == 3) {
        // Audit Pass 1: Options -> Credits -> Help -> High Scores -> Story Mode -> Enter Name "FLO"
        // -> Comic 1 -> Comic 2 -> Restaurant Map -> Level Intro -> Level 1 Gameplay -> Pause.
        static uint64_t entername_hash = 0, gameplay_start_hash = 0, gameplay_action_hash = 0;
        click_at(process, 245, 395, &menu_frames, 4);   // Options
        if (menu_frames == 16) save_audit_frame("03_options", mem, surface);
        click_at(process, 300, 445, &menu_frames, 18);  // Credits
        if (menu_frames == 30) save_audit_frame("04_credits", mem, surface);
        click_at(process, 400, 525, &menu_frames, 32);  // Back from Credits
        click_at(process, 480, 445, &menu_frames, 42);  // OK from Options (saves volumes)

        click_at(process, 125, 430, &menu_frames, 52);  // How To Play
        if (menu_frames == 64) save_audit_frame("05_help", mem, surface);
        click_at(process, 700, 550, &menu_frames, 66);  // Help page 2 arrow
        if (menu_frames == 76) save_audit_frame("05b_help2", mem, surface);
        click_at(process, 400, 550, &menu_frames, 78);  // Back from Help

        click_at(process, 135, 470, &menu_frames, 88);  // High Scores
        if (menu_frames == 100) save_audit_frame("06_hiscore", mem, surface);
        click_at(process, 585, 525, &menu_frames, 102); // Back from High Scores

        click_at(process, 155, 305, &menu_frames, 112); // Story Mode
        if (menu_frames == 124) {
            entername_hash = frame_hash(mem, surface);
            CHECK(entername_hash != menu_hash);
            CHECK(process->text_input_active);
            CHECK(process->tf_count >= 1);
            CHECK(process->tf_rects[0].x1 - process->tf_rects[0].x0 >= 150);
            CHECK(process->tf_rects[0].y1 - process->tf_rects[0].y0 >= 20);
            // Type "FLX", Backspace (0x08), then 'O' -> "FLO"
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
            // Submit via Enter (0x0D) -> creates "FLO" & opens comic_1_1
            dd2_post_key(process, 0x0D, true);
            dd2_post_char(process, 0x0D);
            dd2_post_key(process, 0x0D, false);
        }
        if (menu_frames == 150) {
            CHECK(!process->text_input_active);
            save_audit_frame("09_comic", mem, surface);
        }
        click_at(process, 740, 535, &menu_frames, 152); // Next -> comic_1_2
        if (menu_frames == 166) save_audit_frame("09b_comic2", mem, surface);
        click_at(process, 740, 535, &menu_frames, 168); // Next -> chooserestaurant
        if (menu_frames == 184) save_audit_frame("10_chooserestaurant", mem, surface);
        click_at(process, 400, 570, &menu_frames, 186); // Play -> game.lua + levelintro.lua
        if (menu_frames == 235) save_audit_frame("11_levelintro", mem, surface);
        click_at(process, 400, 515, &menu_frames, 238); // Click Let's Play
        if (menu_frames == 310) {
            gameplay_start_hash = frame_hash(mem, surface);
            CHECK(gameplay_start_hash != entername_hash);
            save_audit_frame("12_gameplay_start", mem, surface);
        }
        // Drag waiting customer group from entrance (75, 455) to the clean table (565, 285)
        // Verify dragging_party detects cursor/grab.png even with hide_cursor enabled!
        if (menu_frames == 312) {
            process->hide_cursor = true;
            CHECK(!process->dragging_party);
        }
        if (menu_frames == 314) dd2_post_mouse_move(process, 75, 455);
        if (menu_frames == 316) dd2_post_mouse_button(process, 0, true, 75, 455);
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
        if (menu_frames == 380) {
            gameplay_action_hash = frame_hash(mem, surface);
            CHECK(gameplay_action_hash != gameplay_start_hash);
            save_audit_frame("13_gameplay_action", mem, surface);
        }
        if (process->cheats.double_score) {
            // Dismiss tutorial ("Skip Tutorial" at 715,520 -> confirm "Yes" at 305,396),
            // wait for seated party to finish reading menus, then click table (565,285)
            // so Flo walks over (Turbo Flo) & takes their order (2x Score),
            // then click the ticket wheel (305,165) to trigger Instant Cook!
            click_at(process, 715, 520, &menu_frames, 386); // Skip Tutorial
            click_at(process, 305, 396, &menu_frames, 400); // Confirm "Yes"
            click_at(process, 565, 285, &menu_frames, 490); // Click table
            click_at(process, 565, 285, &menu_frames, 560); // Click table (after menu read)
            click_at(process, 565, 285, &menu_frames, 630); // Click table
            click_at(process, 565, 285, &menu_frames, 700); // Click table
            click_at(process, 305, 165, &menu_frames, 740); // Ticket wheel
            click_at(process, 715, 570, &menu_frames, 790); // Pause button
            if (menu_frames == 806) {
                puts("DD2 cheats playtest completed; testing clean WM_QUIT shutdown...");
                dd2_post_quit(process, 0);
            }
            if (menu_frames == 836) {
                CHECK(0 && "WM_QUIT did not exit cleanly");
            }
        } else {
            click_at(process, 715, 570, &menu_frames, 384); // Pause button
            if (menu_frames == 400) {
                CHECK(frame_hash(mem, surface) != gameplay_action_hash);
                save_audit_frame("14_pause", mem, surface);
                puts("DD2 audit pass 1 completed; testing clean WM_QUIT shutdown...");
                dd2_post_quit(process, 0);
            }
            if (menu_frames == 430) {
                CHECK(0 && "WM_QUIT did not exit cleanly");
            }
        }
    } else if (run_mode == 4) {
        // Audit Pass 2 (with persisted save from Pass 1):
        static uint64_t saved_menu_hash = 0, endless_map_hash = 0;
        if (menu_frames == 8) {
            saved_menu_hash = frame_hash(mem, surface);
            save_audit_frame("02b_mainmenu_saved", mem, surface);
        }
        click_at(process, 470, 540, &menu_frames, 10);  // Change Player
        if (menu_frames == 24) {
            CHECK(frame_hash(mem, surface) != saved_menu_hash);
            save_audit_frame("08_chooseplayer", mem, surface);
        }
        click_at(process, 495, 505, &menu_frames, 26);  // OK on Choose Player

        click_at(process, 170, 345, &menu_frames, 40);  // Endless Shift
        if (menu_frames == 54) {
            endless_map_hash = frame_hash(mem, surface);
            CHECK(endless_map_hash != saved_menu_hash);
            save_audit_frame("15a_endless_map", mem, surface);
        }
        click_at(process, 190, 250, &menu_frames, 56);  // Darla's Cafe -> Choose Difficulty
        if (menu_frames == 70) {
            CHECK(frame_hash(mem, surface) != endless_map_hash);
            save_audit_frame("15_endless", mem, surface);
        }
        click_at(process, 400, 515, &menu_frames, 72);  // Back from Choose Difficulty
        click_at(process, 715, 30, &menu_frames, 86);   // Back from Restaurant Map

        click_at(process, 225, 535, &menu_frames, 100); // Quit
        if (menu_frames == 116) {
            CHECK(frame_hash(mem, surface) != saved_menu_hash);
            save_audit_frame("16_quit_confirm", mem, surface);
        }
        click_at(process, 495, 400, &menu_frames, 118); // Cancel Quit -> back to Main Menu
        // Continue Story Mode with saved "FLO" profile (must skip entername!), play & restart Level 1
        click_at(process, 155, 305, &menu_frames, 130); // Story Mode
        if (menu_frames == 146) {
            CHECK(!process->text_input_active);
        }
        click_at(process, 400, 570, &menu_frames, 148); // Play -> levelintro
        click_at(process, 400, 515, &menu_frames, 196); // Let's Play -> gameplay
        click_at(process, 715, 570, &menu_frames, 220); // Pause
        click_at(process, 300, 395, &menu_frames, 234); // Restart Level
        click_at(process, 400, 515, &menu_frames, 280); // Let's Play again
        if (menu_frames == 310) {
            puts("DD2 audit pass 2 (save reload + Story Mode + Restart + WM_QUIT) completed.");
            dd2_post_quit(process, 0);
        }
        if (menu_frames == 340) {
            CHECK(0 && "Audit pass 2 WM_QUIT did not exit cleanly");
        }
    }
}

static void fake_add_score_dd2(CpuContext* ctx) {
    uint32_t action = mem_rd32(ctx->mem, ctx->esp + 4u);
    int32_t pts = (int32_t)mem_rd32(ctx->mem, ctx->ecx + 0x28u + action * 4u);
    int32_t cur = (int32_t)mem_rd32(ctx->mem, ctx->ecx);
    mem_wr32(ctx->mem, ctx->ecx, (uint32_t)(cur + pts));
    (void)pop32(ctx);
    ctx->esp += 12u;
}

static void verify_dd2_cheat_hooks(DD2Process* p) {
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
    CHECK(recomp_cheat_hook(cpu, 0x00428620u, NULL));
    CHECK(cpu->esp == 0x000ff000u && cpu->eax == 1u && p->cheats.hit_freeze_patience == 1u);

    // 2. Turbo Flo (TPath::Advance [esp+0x14] *= 2.0f)
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 120.0f);
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x0042AB80u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 0x14u) == 240.0f && p->cheats.hit_turbo_flo == 1u);

    // 3. Instant cook (TOrder::Update clamped min(dt*12, 0.5f) only while cooking)
    cpu->ecx = obj;
    mem_wr8(cpu->mem, obj + 0x34u, 1u);
    mem_wr_f32(cpu->mem, obj + 0x48u, 1.0f);
    mem_wr_f32(cpu->mem, obj + 0x4cu, 5.0f);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.1f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x00414500u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) == 0.5f && p->cheats.hit_instant_cook == 1u);

    // 4. Instant refills (TDrinkStation::Update clamped min(dt*12, 0.5f))
    mem_wr8(cpu->mem, obj + 0x44u, 1u);
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); mem_wr_f32(cpu->mem, cpu->esp, 0.02f); push32(cpu, 0xdeadbeefu);
    CHECK(!recomp_cheat_hook(cpu, 0x0040D240u, NULL));
    CHECK(mem_rd_f32(cpu->mem, cpu->esp + 4u) > 0.23f && mem_rd_f32(cpu->mem, cpu->esp + 4u) <= 0.5f &&
          p->cheats.hit_instant_refills == 1u);

    // 5. 2x Score & Tips (TScoreManager::AddScore pre-doubles base points & restores table)
    mem_wr32(cpu->mem, obj, 500u);
    mem_wr32(cpu->mem, obj + 0x28u + 2u * 4u, 100u);
    cpu->ecx = obj;
    cpu->esp = 0x000ff000u;
    push32(cpu, 0u); push32(cpu, 0u); push32(cpu, 2u); push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x00430660u, fake_add_score_dd2));
    CHECK(mem_rd32(cpu->mem, obj) == 700u && mem_rd32(cpu->mem, obj + 0x28u + 2u * 4u) == 100u &&
          cpu->esp == 0x000ff000u && p->cheats.hit_double_score == 1u);

    // 6. Unlock all levels & bonus
    cpu->esp = 0x000ff000u; push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x00431E30u, NULL));
    CHECK(cpu->eax == 50u && cpu->esp == 0x000ff000u);
    push32(cpu, 0xdeadbeefu);
    CHECK(recomp_cheat_hook(cpu, 0x00431E80u, NULL));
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
        recomp_dispatch(&process->cpu, DD2_EXE_ENTRY);
        CHECK(process->quit_posted && "EXE returned unexpectedly");
    }
    dd2_audio_destroy(process);
    dd2_files_close_all(process);
    free(assets);
}

int main(int argc, char** argv) {
    DD2Process process = {.heap_next = 0x01000000,
                          .sleep_ms_cap = UINT32_MAX,
                          .cpu = {.mxcsr = 0x1f80, .esp = 0x100000, .fpu_cw = 0x037f, .fpu_tags = 0xffff}};
    CpuContext* cpu = &process.cpu;
    cpu->mem = mmap(NULL, DD2_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(cpu->mem && cpu->mem != MAP_FAILED);
    load_image(cpu->mem + DD2_EXE_IMAGE_BASE, "exe/image.bin", DD2_EXE_IMAGE_SIZE);
    load_image(cpu->mem + DD2_DLL_IMAGE_BASE, "dll/image.bin", DD2_DLL_IMAGE_SIZE);
    strcpy((char*)cpu->mem + 0x60000, "C:\\DD2\\dinerdash2.exe");
    test_bindings(cpu);
    test_scalar(cpu);
    test_memmove(cpu);
    test_longjmp(cpu, 0);
    test_longjmp(cpu, 42);
    cpu->fs0 = UINT32_MAX;
    cpu->teb_self = 0x50000;
    cpu->fpu_cw = 0x037f;
    cpu->eflags = 2;
    push32(cpu, 0);
    push32(cpu, 1);
    push32(cpu, DD2_DLL_IMAGE_BASE);
    push32(cpu, 0);
    recomp_dispatch(cpu, DD2_DLL_ENTRY);
    CHECK(cpu->eax && cpu->esp == 0x100000);
    puts("PFLib process attach passed.");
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
        if (argc == 5)
            audit_dir = argv[4];
        char prefs[1024];
        snprintf(prefs, sizeof(prefs), "%s/prefs.dat", argv[3]);
        remove(prefs);
        boot(&process, argv[2]);
        FILE* pf = fopen(prefs, "rb");
        CHECK(pf);
        CHECK(fseek(pf, 0, SEEK_END) == 0 && ftell(pf) > 400);
        CHECK(fclose(pf) == 0);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--audit2")) {
        run_mode = 4;
        process.test_graphics = true;
        process.save_dir = argv[3];
        if (argc == 5)
            audit_dir = argv[4];
        boot(&process, argv[2]);
        char prefs[1024];
        snprintf(prefs, sizeof(prefs), "%s/prefs.dat", argv[3]);
        FILE* pf = fopen(prefs, "rb");
        CHECK(pf);
        CHECK(fseek(pf, 0, SEEK_END) == 0 && ftell(pf) > 400);
        CHECK(fclose(pf) == 0);
    } else if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--cheats")) {
        verify_dd2_cheat_hooks(&process);
        mkdir(argv[3], 0755);
        if (argc == 5) audit_dir = argv[4];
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
        printf("DD2 live cheat hits: unlock=%u turbo=%u score=%u cook=%u\n",
               process.cheats.hit_unlock_all, process.cheats.hit_turbo_flo,
               process.cheats.hit_double_score, process.cheats.hit_instant_cook);
        CHECK(process.cheats.hit_unlock_all > 0u);
        CHECK(process.cheats.hit_turbo_flo > 0u);
        CHECK(process.cheats.hit_double_score > 0u);
        puts("DD2 cheats verification passed.");
    } else {
        CHECK(argc == 1);
    }
    test_heap(cpu);
    munmap(cpu->mem, DD2_ARENA_SIZE);
    puts("DD2 module and instruction checks passed.");
    return 0;
}
