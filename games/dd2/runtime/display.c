// Headless DirectDraw 7 subset for the DD2 display path.
#include "startup.h"
#include <stdlib.h>

enum {
    DD_OBJECT = 0x70000,
    DD_TABLE = 0x71000,
    SURFACE_TABLE = 0x72000,
    SURFACE_OBJECTS = 0x73000,
    MODE_DESC = 0x74000,
    D3D_OBJECT = 0x75000,
    D3D_TABLE = 0x76000,
    DEVICE_OBJECT = 0x77000,
    PALETTE_OBJECTS = 0x79000,
    PALETTE_TABLE = 0x7a000,
    PALETTE_METHODS = 0x30004000,
    DEVICE_TABLE = 0x78000,
    D3D_METHODS = 0x30002000,
    DEVICE_METHODS = 0x30003000,
    DD_METHODS = 0x30000000,
    SURFACE_METHODS = 0x30001000,
    PIXEL_BASE = 0x08000000,
    PIXEL_LIMIT = 0x0f000000
};

static void object(uint8_t* mem, uint32_t address, uint32_t table, uint32_t methods) {
    mem_wr32(mem, address, table);
    for (uint32_t i = 0; i < 64; i++)
        mem_wr32(mem, table + 4 * i, methods + 4 * i);
}

void dd2_display_init(DD2Process* process) {
    CpuContext* cpu = &process->cpu;
    object(cpu->mem, DD_OBJECT, DD_TABLE, DD_METHODS);
    mem_wr32(cpu->mem, arg(cpu, 1), DD_OBJECT);
    process->next_pixel = PIXEL_BASE;
    finish(cpu, 4, 0);
}

static void pixel_format(uint8_t* mem, uint32_t addr) {
    memset(mem + addr, 0, 32);
    mem_wr32(mem, addr, 32);
    mem_wr32(mem, addr + 4, 0x40); // DDPF_RGB
    mem_wr32(mem, addr + 12, 32);
    mem_wr32(mem, addr + 16, 0xff0000);
    mem_wr32(mem, addr + 20, 0x00ff00);
    mem_wr32(mem, addr + 24, 0x0000ff);
}

static uint32_t pitch(const Surface* surface) {
    return surface->indexed ? (surface->width + 3) & ~3u : surface->width * 4;
}

static void surface_format(uint8_t* mem, uint32_t addr, const Surface* surface) {
    pixel_format(mem, addr);
    if (surface->indexed) {
        mem_wr32(mem, addr + 4, 0x60);
        mem_wr32(mem, addr + 12, 8);
        memset(mem + addr + 16, 0, 16);
    } else if (surface->alpha) {
        mem_wr32(mem, addr + 4, 0x41);
        mem_wr32(mem, addr + 28, 0xff000000);
    }
}

static void describe(uint8_t* mem, uint32_t addr, const Surface* surface) {
    memset(mem + addr, 0, 124);
    mem_wr32(mem, addr, 124);
    mem_wr32(mem, addr + 4, 0x180f);
    mem_wr32(mem, addr + 8, surface->height);
    mem_wr32(mem, addr + 12, surface->width);
    mem_wr32(mem, addr + 16, pitch(surface));
    mem_wr32(mem, addr + 36, surface->pixels);
    surface_format(mem, addr + 72, surface);
    mem_wr32(mem, addr + 104, surface->caps);
}

static uint32_t create_surface(DD2Process* process, uint32_t w, uint32_t h, uint32_t caps, bool indexed) {
    if (!w || !h || w > 4096 || h > 4096)
        recomp_unimplemented(&process->cpu, 0, "invalid surface size");
    Surface desc = {.width = w, .height = h, .caps = caps, .refs = 1, .indexed = indexed};
    uint32_t bytes = pitch(&desc) * h;
    // Retain released allocations and choose the smallest block that fits.
    uint32_t index = process->surface_count;
    for (uint32_t i = 0; i < process->surface_count; i++) {
        Surface* free_slot = &process->surfaces[i];
        if (!free_slot->refs && free_slot->capacity >= bytes &&
            (index == process->surface_count || free_slot->capacity < process->surfaces[index].capacity))
            index = i;
    }
    if (index == process->surface_count) {
        if (index >= DD2_MAX_SURFACES || bytes > PIXEL_LIMIT - process->next_pixel)
            recomp_unimplemented(&process->cpu, index, "surface arena full");
        process->surface_count++;
        desc.pixels = process->next_pixel;
        desc.capacity = bytes;
        process->next_pixel += bytes;
    } else {
        desc.pixels = process->surfaces[index].pixels;
        desc.capacity = process->surfaces[index].capacity;
        memset(process->cpu.mem + desc.pixels, 0, bytes);
    }
    process->surfaces[index] = desc;
    uint32_t address = SURFACE_OBJECTS + 4 * index;
    object(process->cpu.mem, address, SURFACE_TABLE, SURFACE_METHODS);
    if (getenv("DD2_TRACE_IMPORTS"))
        fprintf(stderr, "Surface %u: %ux%u caps=%x\n", index, w, h, caps);
    return address;
}

static Surface* lookup(DD2Process* process, uint32_t address) {
    uint32_t offset = address - SURFACE_OBJECTS;
    if ((offset & 3) || offset / 4 >= process->surface_count)
        recomp_unimplemented(&process->cpu, address, "unknown surface");
    return &process->surfaces[offset / 4];
}

static uint32_t callback(CpuContext* cpu, uint32_t address, unsigned count, const uint32_t* args) {
    CpuContext saved = *cpu;
    while (count)
        push32(cpu, args[--count]);
    push32(cpu, 0);
    recomp_dispatch(cpu, address);
    if (cpu->esp != saved.esp)
        recomp_unimplemented(cpu, address, "callback stack imbalance");
    uint32_t value = cpu->eax;
    *cpu = saved;
    return value;
}

static void device_caps(uint8_t* mem, uint32_t addr) {
    static const uint8_t hal[16] = {0xe0, 0x3d, 0xe6, 0x84, 0xaa, 0x46, 0xcf, 0x11,
                                    0x81, 0x6f, 0,    0,    0xc0, 0x20, 0x15, 0x6e};
    memset(mem + addr, 0, 236);
    mem_wr32(mem, addr, 0x80000);
    mem_wr32(mem, addr + 4, 56);
    mem_wr32(mem, addr + 60, 56);
    mem_wr32(mem, addr + 88, 8); // triangle shade caps
    mem_wr32(mem, addr + 92, 4); // alpha textures
    mem_wr32(mem, addr + 116, 0x100);
    mem_wr32(mem, addr + 120, 0x400);
    mem_wr32(mem, addr + 124, 1);
    mem_wr32(mem, addr + 128, 1);
    mem_wr32(mem, addr + 132, 2048);
    mem_wr32(mem, addr + 136, 2048);
    mem_wr16(mem, addr + 188, 1);
    mem_wr16(mem, addr + 190, 1);
    memcpy(mem + addr + 196, hal, sizeof(hal));
}

static void d3d_method(DD2Process* process, uint32_t method) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    switch (method) {
    case 3: { // EnumDevices
        device_caps(mem, MODE_DESC);
        strcpy((char*)mem + MODE_DESC + 256, "DD2 Software Display");
        uint32_t args[] = {MODE_DESC + 256, MODE_DESC + 256, MODE_DESC, arg(cpu, 2)};
        callback(cpu, arg(cpu, 1), 4, args);
        finish(cpu, 3, 0);
        break;
    }
    case 4: // CreateDevice
        lookup(process, arg(cpu, 2));
        process->render_target = arg(cpu, 2);
        object(mem, DEVICE_OBJECT, DEVICE_TABLE, DEVICE_METHODS);
        mem_wr32(mem, arg(cpu, 3), DEVICE_OBJECT);
        finish(cpu, 4, 0);
        break;
    case 6: { // EnumZBufferFormats
        memset(mem + MODE_DESC, 0, 32);
        mem_wr32(mem, MODE_DESC, 32);
        mem_wr32(mem, MODE_DESC + 4, 0x400);
        mem_wr32(mem, MODE_DESC + 12, 16);
        mem_wr32(mem, MODE_DESC + 20, 0xffff);
        uint32_t args[] = {MODE_DESC, arg(cpu, 3)};
        callback(cpu, arg(cpu, 2), 2, args);
        finish(cpu, 4, 0);
        break;
    }
    case 0:
        if (mem_rd32(mem, arg(cpu, 1)) == 0x15e65ec0) {
            mem_wr32(mem, arg(cpu, 2), DD_OBJECT);
            finish(cpu, 3, 0);
            break;
        }
        mem_wr32(mem, arg(cpu, 2), 0);
        finish(cpu, 3, 0x80004002);
        break;
    case 2:
        finish(cpu, 1, 1);
        break;
    default:
        recomp_unimplemented(cpu, method, "IDirect3D7 method");
    }
}

static uint32_t blend(uint32_t src, uint32_t dst, bool enabled) {
    if (!enabled)
        return src;
    uint32_t alpha = src >> 24, out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        uint32_t a = (src >> shift) & 255, b = (dst >> shift) & 255;
        out |= ((a * alpha + b * (255 - alpha) + 127) / 255) << shift;
    }
    return out;
}

static void draw_lines(DD2Process* process, uint32_t address, uint32_t count) {
    uint8_t* mem = process->cpu.mem;
    Surface* surface = lookup(process, process->render_target);
    for (uint32_t i = 0; i + 1 < count; i += 2, address += 64) {
        int x = (int)roundf(mem_rd_f32(mem, address));
        int y = (int)roundf(mem_rd_f32(mem, address + 4));
        int dx = (int)roundf(mem_rd_f32(mem, address + 32)) - x;
        int dy = (int)roundf(mem_rd_f32(mem, address + 36)) - y;
        uint32_t color = mem_rd32(mem, address + 16);
        int n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
        for (int step = 0; step < n; step++) {
            uint32_t px = x + (int)round((double)dx * step / n);
            uint32_t py = y + (int)round((double)dy * step / n);
            if (px >= surface->width || py >= surface->height)
                continue;
            uint32_t dst = surface->pixels + 4 * (px + py * surface->width);
            mem_wr32(mem, dst, blend(color, mem_rd32(mem, dst), process->render_state[27]));
        }
    }
}

typedef struct {
    float x, y, z, rhw;
    uint32_t diffuse, specular;
    float u, v;
} Vertex;

static float edge(Vertex a, Vertex b, float x, float y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}

static bool inside(float e, Vertex a, Vertex b) {
    return e > 0 || (e == 0 && (a.y > b.y || (a.y == b.y && a.x < b.x)));
}

static void triangle(DD2Process* p, Vertex a, Vertex b, Vertex c) {
    Surface* dst = lookup(p, p->render_target);
    Surface* tex = p->textures[0] ? lookup(p, p->textures[0]) : NULL;
    uint8_t* mem = p->cpu.mem;
    float area = edge(a, b, c.x, c.y);
    if (!area)
        return;
    if (area < 0) {
        Vertex t = c;
        c = b;
        b = t;
        area = -area;
    }
    int x0 = ceilf(fmaxf(0, fminf(a.x, fminf(b.x, c.x))));
    int y0 = ceilf(fmaxf(0, fminf(a.y, fminf(b.y, c.y))));
    int x1 = floorf(fminf(dst->width - 1, fmaxf(a.x, fmaxf(b.x, c.x))));
    int y1 = floorf(fminf(dst->height - 1, fmaxf(a.y, fmaxf(b.y, c.y))));
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float wa = edge(b, c, x, y), wb = edge(c, a, x, y), wc = edge(a, b, x, y);
            if (!inside(wa, b, c) || !inside(wb, c, a) || !inside(wc, a, b))
                continue;
            wa /= area;
            wb /= area;
            wc /= area;
            uint32_t sample = 0xffffffff;
            if (tex) {
                float u = wa * a.u + wb * b.u + wc * c.u, v = wa * a.v + wb * b.v + wc * c.v;
                unsigned tx = fminf(tex->width - 1, fmaxf(0, u * tex->width));
                unsigned ty = fminf(tex->height - 1, fmaxf(0, v * tex->height));
                sample = mem_rd32(mem, tex->pixels + 4 * (ty * tex->width + tx));
                if (!tex->alpha)
                    sample |= 0xff000000;
            }
            uint32_t src = 0;
            for (unsigned k = 0; k < 32; k += 8) {
                unsigned color = roundf(wa * ((a.diffuse >> k) & 255) + wb * ((b.diffuse >> k) & 255) +
                                        wc * ((c.diffuse >> k) & 255));
                src |= ((color * ((sample >> k) & 255) + 127) / 255) << k;
            }
            uint32_t addr = dst->pixels + 4 * (y * dst->width + x);
            mem_wr32(mem, addr, blend(src, mem_rd32(mem, addr), p->render_state[27]));
        }
}

static void device_method(DD2Process* process, uint32_t method) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    switch (method) {
    case 3:
        device_caps(mem, arg(cpu, 1));
        finish(cpu, 2, 0);
        break;
    case 4: { // EnumTextureFormats
        uint32_t args[] = {MODE_DESC, arg(cpu, 2)};
        pixel_format(mem, MODE_DESC);
        if (!callback(cpu, arg(cpu, 1), 2, args)) {
            finish(cpu, 3, 0);
            break;
        }
        mem_wr32(mem, MODE_DESC + 4, 0x41);
        mem_wr32(mem, MODE_DESC + 28, 0xff000000);
        callback(cpu, arg(cpu, 1), 2, args);
        finish(cpu, 3, 0);
        break;
    }
    case 8: // SetRenderTarget
        lookup(process, arg(cpu, 1));
        process->render_target = arg(cpu, 1);
        finish(cpu, 3, 0);
        break;
    case 9: // GetRenderTarget
        lookup(process, process->render_target)->refs++;
        mem_wr32(mem, arg(cpu, 1), process->render_target);
        finish(cpu, 2, 0);
        break;
    case 5:
    case 6:
        process->scene_active = method == 5;
        finish(cpu, 1, 0);
        break;
    case 10: // Clear
        if (arg(cpu, 3) & 1) {
            Surface* target = lookup(process, process->render_target);
            if (arg(cpu, 1))
                recomp_unimplemented(cpu, method, "partial clear");
            uint32_t color = arg(cpu, 4);
            for (uint32_t i = 0; i < target->width * target->height; ++i)
                mem_wr32(mem, target->pixels + 4 * i, color);
        }
        finish(cpu, 7, 0);
        break;
    case 13:
        memcpy(process->viewport, mem + arg(cpu, 1), sizeof(process->viewport));
        finish(cpu, 2, 0);
        break;
    case 15:
        memcpy(mem + arg(cpu, 1), process->viewport, sizeof(process->viewport));
        finish(cpu, 2, 0);
        break;
    case 20:
    case 21: {
        uint32_t key = arg(cpu, 1);
        if (key >= 256)
            recomp_unimplemented(cpu, key, "render state");
        if (method == 20)
            process->render_state[key] = arg(cpu, 2);
        else
            mem_wr32(mem, arg(cpu, 2), process->render_state[key]);
        finish(cpu, 3, 0);
        break;
    }
    case 35: {
        uint32_t stage = arg(cpu, 1);
        if (stage >= 8)
            recomp_unimplemented(cpu, stage, "texture stage");
        process->textures[stage] = arg(cpu, 2);
        finish(cpu, 3, 0);
        break;
    }
    case 36:
    case 37: {
        uint32_t stage = arg(cpu, 1), state = arg(cpu, 2);
        if (stage >= 8 || state >= 32)
            recomp_unimplemented(cpu, state, "texture stage state");
        if (method == 37)
            process->texture_state[stage][state] = arg(cpu, 3);
        else
            mem_wr32(mem, arg(cpu, 3), process->texture_state[stage][state]);
        finish(cpu, 4, 0);
        break;
    }
    case 11:
    case 12: {
        uint32_t key = arg(cpu, 1);
        if (key >= 6)
            recomp_unimplemented(cpu, key, "matrix");
        if (method == 11)
            memcpy(process->transforms[key], mem + arg(cpu, 2), 64);
        else
            memcpy(mem + arg(cpu, 2), process->transforms[key], 64);
        finish(cpu, 3, 0);
        break;
    }
    case 16: // SetMaterial
        memcpy(process->material, mem + arg(cpu, 1), sizeof(process->material));
        finish(cpu, 2, 0);
        break;
    case 25: {
        if (arg(cpu, 1) == 2 && arg(cpu, 2) == 0x1c4 && !process->textures[0]) {
            draw_lines(process, arg(cpu, 3), arg(cpu, 4));
            finish(cpu, 6, 0);
            break;
        }
        if (arg(cpu, 1) == 6 && arg(cpu, 2) == 0x1c4 && arg(cpu, 4) >= 3) {
            Vertex v[3];
            memcpy(v, mem + arg(cpu, 3), 2 * sizeof(Vertex));
            for (unsigned i = 2; i < arg(cpu, 4); i++) {
                memcpy(&v[2], mem + arg(cpu, 3) + i * sizeof(Vertex), sizeof(Vertex));
                triangle(process, v[0], v[1], v[2]);
                v[1] = v[2];
            }
            finish(cpu, 6, 0);
            break;
        }
        fprintf(stderr, "primitive %u FVF %x\n", arg(cpu, 1), arg(cpu, 2));
        recomp_unimplemented(cpu, method, "draw primitive");
        break;
    }
    case 7: // GetDirect3D
        mem_wr32(mem, arg(cpu, 1), D3D_OBJECT);
        finish(cpu, 2, 0);
        break;
    default:
        recomp_unimplemented(cpu, method, "IDirect3DDevice7 method");
    }
}

static unsigned palette_index(DD2Process* p, uint32_t addr) {
    uint32_t offset = addr - PALETTE_OBJECTS;
    if ((offset & 3) || offset / 4 >= p->palette_count || !p->palettes[offset / 4].refs)
        recomp_unimplemented(&p->cpu, addr, "invalid palette");
    return offset / 4;
}

static void palette_method(DD2Process* p, uint32_t method) {
    CpuContext* cpu = &p->cpu;
    unsigned index = palette_index(p, arg(cpu, 0));
    switch (method) {
    case 1:
        finish(cpu, 1, ++p->palettes[index].refs);
        break;
    case 2:
        finish(cpu, 1, --p->palettes[index].refs);
        break;
    case 4:
    case 6: { // GetEntries / SetEntries
        uint32_t start = arg(cpu, 2), count = arg(cpu, 3);
        if (arg(cpu, 1) || start > 256 || count > 256 - start || !arg(cpu, 4))
            recomp_unimplemented(cpu, method, "invalid palette range");
        uint8_t* entries = cpu->mem + p->palettes[index].entries + 4 * start;
        uint8_t* buffer = cpu->mem + arg(cpu, 4);
        if (method == 4)
            memmove(buffer, entries, count * 4);
        else
            memmove(entries, buffer, count * 4);
        finish(cpu, 5, 0);
        break;
    }
    default:
        recomp_unimplemented(cpu, method, "IDirectDrawPalette method");
    }
}

static void display_method(DD2Process* process, uint32_t method) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 1);
    switch (method) {
    case 2:
        finish(cpu, 1, 1);
        break;
    case 0: { // QueryInterface for IDirect3D7
        static const uint8_t iid[16] = {0x77, 0x9e, 0x04, 0xf5, 0x61, 0x48, 0xd2, 0x11,
                                        0xa4, 0x07, 0,    0xa0, 0xc9, 0x06, 0x29, 0xa8};
        if (memcmp(mem + first, iid, 16))
            recomp_unimplemented(cpu, first, "unknown DDraw interface");
        object(mem, D3D_OBJECT, D3D_TABLE, D3D_METHODS);
        mem_wr32(mem, arg(cpu, 2), D3D_OBJECT);
        finish(cpu, 3, 0);
        break;
    }
    case 5: { // CreatePalette
        if (first != 0x44 || !arg(cpu, 2) || process->palette_count == DD2_MAX_SURFACES ||
            PIXEL_LIMIT - process->next_pixel < 1024)
            recomp_unimplemented(cpu, first, "unsupported palette");
        uint32_t index = process->palette_count++;
        uint32_t address = PALETTE_OBJECTS + 4 * index;
        object(mem, address, PALETTE_TABLE, PALETTE_METHODS);
        process->palettes[index].refs = 1;
        process->palettes[index].entries = process->next_pixel;
        memcpy(mem + process->next_pixel, mem + arg(cpu, 2), 1024);
        process->next_pixel += 1024;
        mem_wr32(mem, arg(cpu, 3), address);
        finish(cpu, 5, 0);
        break;
    }
    case 6: { // CreateSurface
        uint32_t caps = mem_rd32(mem, first + 104);
        uint32_t w = mem_rd32(mem, first + 12);
        uint32_t h = mem_rd32(mem, first + 8);
        if (caps & 0x200) {
            w = process->width;
            h = process->height;
        }
        uint32_t address = create_surface(process, w, h, caps, (mem_rd32(mem, first + 76) & 0x20) != 0);
        // PFLib supplies decoded pixels in a temporary system-memory surface.
        // Its source pitch can exceed the displayed width.
        if (mem_rd32(mem, first + 4) & 0x800) {
            Surface* target = lookup(process, address);
            uint32_t ptr = mem_rd32(mem, first + 36), stride = mem_rd32(mem, first + 16);
            uint32_t bytes = w * (target->indexed ? 1 : 4);
            if (!ptr || stride < bytes || (uint64_t)ptr + (uint64_t)stride * (h - 1) + bytes > PIXEL_BASE)
                recomp_unimplemented(cpu, ptr, "invalid upload bounds");
            for (uint32_t y = 0; y < h; y++)
                memcpy(mem + target->pixels + y * pitch(target), mem + ptr + y * stride, bytes);
        }
        lookup(process, address)->alpha = (mem_rd32(mem, first + 76) & 1) != 0;
        mem_wr32(mem, arg(cpu, 2), address);
        if (caps & 0x200) {
            process->primary = address;
            if (caps & 0x10)
                process->backbuffer = create_surface(process, w, h, 0x2004, false);
            lookup(process, address)->attachment = process->backbuffer;
        }
        finish(cpu, 4, 0);
        break;
    }
    case 8: { // EnumDisplayModes: call the guest's real callback.
        Surface mode = {.width = 800, .height = 600};
        describe(mem, MODE_DESC, &mode);
        uint32_t args[] = {MODE_DESC, arg(cpu, 3)};
        callback(cpu, arg(cpu, 4), 2, args);
        finish(cpu, 5, 0);
        break;
    }
    case 11: // GetCaps
        for (int i = 1; i <= 2; ++i) {
            uint32_t dst = arg(cpu, i);
            if (!dst)
                continue;
            uint32_t size = mem_rd32(mem, dst);
            if (size < 68 || size > 380)
                recomp_unimplemented(cpu, dst, "invalid DDCAPS size");
            memset(mem + dst + 4, 0, size - 4);
            mem_wr32(mem, dst + 8, 0x1000); // DDCAPS2_WIDESURFACES: textures may exceed screen width.
            mem_wr32(mem, dst + 60, PIXEL_LIMIT - PIXEL_BASE);
            mem_wr32(mem, dst + 64, PIXEL_LIMIT - process->next_pixel);
        }
        finish(cpu, 3, 0);
        break;
    case 12: { // GetDisplayMode
        Surface mode = {.width = process->width, .height = process->height};
        describe(mem, first, &mode);
        finish(cpu, 2, 0);
        break;
    }
    case 23: // GetAvailableVidMem
        if (arg(cpu, 2))
            mem_wr32(mem, arg(cpu, 2), PIXEL_LIMIT - PIXEL_BASE);
        if (arg(cpu, 3))
            mem_wr32(mem, arg(cpu, 3), PIXEL_LIMIT - process->next_pixel);
        finish(cpu, 4, 0);
        break;
    case 20: // SetCooperativeLevel
        finish(cpu, 3, 0);
        break;
    case 21: // SetDisplayMode
        if (first != 800 || arg(cpu, 2) != 600 || arg(cpu, 3) != 32)
            recomp_unimplemented(cpu, method, "unexpected display mode");
        process->width = first;
        process->height = arg(cpu, 2);
        finish(cpu, 6, 0);
        break;
    default:
        recomp_unimplemented(cpu, method, "IDirectDraw7 method");
    }
}

static void copy_rect(DD2Process* p, Surface* dst, unsigned x, unsigned y, Surface* src, unsigned sx,
                      unsigned sy, unsigned width, unsigned height) {
    uint8_t* mem = p->cpu.mem;
    if (dst->indexed && !src->indexed)
        recomp_unimplemented(&p->cpu, 0, "quantized blit");
    for (unsigned row = 0; row < height; row++) {
        uint8_t* out = mem + dst->pixels + (y + row) * pitch(dst) + x * (dst->indexed ? 1 : 4);
        uint8_t* in = mem + src->pixels + (sy + row) * pitch(src) + sx * (src->indexed ? 1 : 4);
        if (src->indexed == dst->indexed)
            memcpy(out, in, width * (src->indexed ? 1 : 4));
        else {
            uint8_t* palette = mem + p->palettes[palette_index(p, src->palette)].entries;
            for (unsigned i = 0; i < width; i++) {
                const uint8_t* rgb = palette + in[i] * 4;
                out[4 * i] = rgb[2];
                out[4 * i + 1] = rgb[1];
                out[4 * i + 2] = rgb[0];
                out[4 * i + 3] = 255;
            }
        }
    }
}

static void surface_method(DD2Process* process, uint32_t method) {
    CpuContext* cpu = &process->cpu;
    Surface* surface = lookup(process, arg(cpu, 0));
    uint32_t first = arg(cpu, 1);
    switch (method) {
    case 1:
        finish(cpu, 1, ++surface->refs);
        break;
    case 2:
        if (!surface->refs)
            recomp_unimplemented(cpu, method, "released surface");
        if (surface->refs == 1 && surface->palette) {
            process->palettes[palette_index(process, surface->palette)].refs--;
            surface->palette = 0;
        }
        finish(cpu, 1, --surface->refs);
        break;
    case 3: // AddAttachedSurface
        surface->attachment = first;
        lookup(process, first)->refs++;
        finish(cpu, 2, 0);
        break;
    case 5: { // Blt using DDBLT_COLORFILL
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "blit dst=%x rect=%x src=%x rect=%x flags=%x fx=%x\n", arg(cpu, 0), first,
                    arg(cpu, 2), arg(cpu, 3), arg(cpu, 4), arg(cpu, 5));
        uint32_t left = first ? mem_rd32(cpu->mem, first) : 0;
        uint32_t top = first ? mem_rd32(cpu->mem, first + 4) : 0;
        uint32_t right = first ? mem_rd32(cpu->mem, first + 8) : surface->width;
        uint32_t bottom = first ? mem_rd32(cpu->mem, first + 12) : surface->height;
        if (right > surface->width || bottom > surface->height || left > right || top > bottom)
            recomp_unimplemented(cpu, method, "invalid fill bounds");
        if (arg(cpu, 2) && !(arg(cpu, 4) & ~0x01000000u)) {
            Surface* src = lookup(process, arg(cpu, 2));
            uint32_t rect = arg(cpu, 3);
            uint32_t sx = rect ? mem_rd32(cpu->mem, rect) : 0;
            uint32_t sy = rect ? mem_rd32(cpu->mem, rect + 4) : 0;
            uint32_t ex = rect ? mem_rd32(cpu->mem, rect + 8) : src->width;
            uint32_t ey = rect ? mem_rd32(cpu->mem, rect + 12) : src->height;
            if (src == surface || ex > src->width || ey > src->height || sx > ex || sy > ey ||
                ex - sx != right - left || ey - sy != bottom - top)
                recomp_unimplemented(cpu, method, "unsupported copy bounds");
            copy_rect(process, surface, left, top, src, sx, sy, ex - sx, ey - sy);
            finish(cpu, 6, 0);
            break;
        }
        if (!(arg(cpu, 4) & 0x400) || !arg(cpu, 5))
            recomp_unimplemented(cpu, method, "unsupported blit");
        uint32_t color = mem_rd32(cpu->mem, arg(cpu, 5) + 80);
        for (uint32_t y = top; y < bottom; y++)
            for (uint32_t x = left; x < right; x++)
                if (surface->indexed)
                    cpu->mem[surface->pixels + y * pitch(surface) + x] = (uint8_t)color;
                else
                    mem_wr32(cpu->mem, surface->pixels + (y * surface->width + x) * 4, color);
        finish(cpu, 6, 0);
        break;
    }
    case 7: { // BltFast
        Surface* src = lookup(process, arg(cpu, 3));
        uint32_t rect = arg(cpu, 4), y = arg(cpu, 2);
        uint32_t sx = rect ? mem_rd32(cpu->mem, rect) : 0, sy = rect ? mem_rd32(cpu->mem, rect + 4) : 0;
        uint32_t ex = rect ? mem_rd32(cpu->mem, rect + 8) : src->width,
                 ey = rect ? mem_rd32(cpu->mem, rect + 12) : src->height;
        if (src == surface || (arg(cpu, 5) & ~16u) || ex > src->width || ey > src->height || sx > ex ||
            sy > ey || first > surface->width || y > surface->height || ex - sx > surface->width - first ||
            ey - sy > surface->height - y)
            recomp_unimplemented(cpu, method, "unsupported BltFast");
        copy_rect(process, surface, first, y, src, sx, sy, ex - sx, ey - sy);
        finish(cpu, 6, 0);
        break;
    }
    case 11: { // Flip
        Surface* back = lookup(process, process->backbuffer);
        uint32_t pixels = back->pixels;
        back->pixels = surface->pixels;
        surface->pixels = pixels;
        if (arg(cpu, 0) != process->primary)
            recomp_unimplemented(cpu, method, "non-primary flip");
        dd2_present(process, surface);
        finish(cpu, 3, 0);
        break;
    }
    case 8: // DeleteAttachedSurface
        if (!surface->attachment || surface->attachment != arg(cpu, 2))
            recomp_unimplemented(cpu, method, "unknown attachment");
        lookup(process, surface->attachment)->refs--;
        surface->attachment = 0;
        finish(cpu, 3, 0);
        break;
    case 12: { // GetAttachedSurface
        uint32_t attached = surface->attachment;
        if (attached)
            lookup(process, attached)->refs++;
        mem_wr32(cpu->mem, arg(cpu, 2), attached);
        finish(cpu, 3, attached ? 0 : 0x887600ffu);
        break;
    }
    case 20: // GetPalette
        if (surface->palette)
            process->palettes[palette_index(process, surface->palette)].refs++;
        mem_wr32(cpu->mem, first, surface->palette);
        finish(cpu, 2, surface->palette ? 0 : 0x8876023cu);
        break;
    case 31: // SetPalette
        if (first)
            process->palettes[palette_index(process, first)].refs++;
        if (surface->palette)
            process->palettes[palette_index(process, surface->palette)].refs--;
        surface->palette = first;
        finish(cpu, 2, 0);
        break;
    case 21:
        surface_format(cpu->mem, first, surface);
        finish(cpu, 2, 0);
        break;
    case 22:
        describe(cpu->mem, first, surface);
        finish(cpu, 2, 0);
        break;
    case 24:
        finish(cpu, 1, 0);
        break; // IsLost
    case 25: { // Lock
        uint32_t out = arg(cpu, 2);
        describe(cpu->mem, out, surface);
        if (first) {
            uint32_t x = mem_rd32(cpu->mem, first), y = mem_rd32(cpu->mem, first + 4);
            uint32_t right = mem_rd32(cpu->mem, first + 8), bottom = mem_rd32(cpu->mem, first + 12);
            if (right > surface->width || bottom > surface->height || x >= right || y >= bottom)
                recomp_unimplemented(cpu, first, "invalid lock rectangle");
            mem_wr32(cpu->mem, out + 36,
                     surface->pixels + y * pitch(surface) + x * (surface->indexed ? 1 : 4));
        }
        finish(cpu, 5, 0);
        break;
    }
    case 40: // SetPrivateData: D3DX texture metadata
        if (arg(cpu, 3) != sizeof(surface->private_data) || arg(cpu, 4))
            recomp_unimplemented(cpu, method, "unexpected private data");
        memcpy(surface->private_key, cpu->mem + first, 16);
        memcpy(surface->private_data, cpu->mem + arg(cpu, 2), sizeof(surface->private_data));
        surface->has_private = true;
        finish(cpu, 5, 0);
        break;
    case 41: // GetPrivateData
        if (!surface->has_private || memcmp(surface->private_key, cpu->mem + first, 16) ||
            mem_rd32(cpu->mem, arg(cpu, 3)) < sizeof(surface->private_data))
            recomp_unimplemented(cpu, method, "unknown texture metadata");
        memcpy(cpu->mem + arg(cpu, 2), surface->private_data, sizeof(surface->private_data));
        mem_wr32(cpu->mem, arg(cpu, 3), sizeof(surface->private_data));
        finish(cpu, 4, 0);
        break;
    case 32:
        finish(cpu, 2, 0);
        break; // Unlock
    default:
        recomp_unimplemented(cpu, method, "IDirectDrawSurface7 method");
    }
}

void recomp_dispatch_external(CpuContext* cpu, uint32_t va) {
    if (getenv("DD2_TRACE_IMPORTS"))
        fprintf(stderr, "%08x COM target %08x\n", mem_rd32(cpu->mem, cpu->esp), va);
    if (va - PALETTE_METHODS < 256 && !(va & 3))
        palette_method((DD2Process*)cpu, (va - PALETTE_METHODS) / 4);
    else if (va - DD_METHODS < 256 && !(va & 3))
        display_method((DD2Process*)cpu, (va - DD_METHODS) / 4);
    else if (va - SURFACE_METHODS < 256 && !(va & 3))
        surface_method((DD2Process*)cpu, (va - SURFACE_METHODS) / 4);
    else if (va - D3D_METHODS < 256 && !(va & 3))
        d3d_method((DD2Process*)cpu, (va - D3D_METHODS) / 4);
    else if (va - DEVICE_METHODS < 256 && !(va & 3))
        device_method((DD2Process*)cpu, (va - DEVICE_METHODS) / 4);
    else
        recomp_unimplemented(cpu, va, "unknown dispatch target");
}
