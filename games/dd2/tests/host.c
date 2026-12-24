// Link every translated unit and exercise PFLib against the edition's mapped images.
#include "dd2_images.h"
#include "startup.h"
#include <stdio.h>
#include <stdlib.h>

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

void recomp_dispatch_external(CpuContext* ctx, uint32_t va) {
    recomp_unimplemented(ctx, va, "unknown dispatch target");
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
    longjmp(display_reached, 1);
}

static void boot(DD2Process* process, const char* folder) {
    char* assets = realpath(folder, NULL);
    CHECK(assets);
    process->assets = assets;
    if (setjmp(display_reached) == 0) {
        push32(&process->cpu, 0);
        recomp_dispatch(&process->cpu, DD2_EXE_ENTRY);
        CHECK(0 && "EXE returned before graphics initialization");
    }
    for (int i = 0; i < DD2_MAX_FILES; ++i)
        if (process->files[i])
            fclose(process->files[i]);
    free(assets);
}

int main(int argc, char** argv) {
    DD2Process process = {.heap_next = 0x01000000,
                          .cpu = {.mxcsr = 0x1f80, .esp = 0x100000, .fpu_cw = 0x037f, .fpu_tags = 0xffff}};
    CpuContext* cpu = &process.cpu;
    cpu->mem = calloc(DD2_DLL_IMAGE_BASE + DD2_DLL_IMAGE_SIZE, 1);
    CHECK(cpu->mem);
    load_image(cpu->mem + DD2_EXE_IMAGE_BASE, "exe/image.bin", DD2_EXE_IMAGE_SIZE);
    load_image(cpu->mem + DD2_DLL_IMAGE_BASE, "dll/image.bin", DD2_DLL_IMAGE_SIZE);
    strcpy((char*)cpu->mem + 0x60000, "C:\\DD2\\dinerdash2.exe");
    test_bindings(cpu);
    test_scalar(cpu);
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
    if (argc == 3 && !strcmp(argv[1], "--boot"))
        boot(&process, argv[2]);
    else
        CHECK(argc == 1);
    free(cpu->mem);
    puts("DD2 module and instruction checks passed.");
    return 0;
}
