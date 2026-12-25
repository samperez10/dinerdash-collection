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
    HEAP_LIMIT = 0x0ec00000,
    PIXEL_BASE = 0x12000000,
    PIXEL_LIMIT = DD2_ARENA_SIZE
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
    for (int m = 0; m < 6; m++) {
        memset(process->transforms[m], 0, sizeof(process->transforms[m]));
        process->transforms[m][0] = 1.0f;
        process->transforms[m][5] = 1.0f;
        process->transforms[m][10] = 1.0f;
        process->transforms[m][15] = 1.0f;
    }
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

static void describe(uint8_t* mem, uint32_t addr, const Surface* surface, bool locked) {
    memset(mem + addr, 0, 124);
    mem_wr32(mem, addr, 124);
    mem_wr32(mem, addr + 4, locked ? 0x180fu : 0x100fu);
    mem_wr32(mem, addr + 8, surface->height);
    mem_wr32(mem, addr + 12, surface->width);
    mem_wr32(mem, addr + 16, pitch(surface));
    mem_wr32(mem, addr + 36, locked ? surface->pixels : 0u);
    surface_format(mem, addr + 72, surface);
    mem_wr32(mem, addr + 104, surface->caps);
}

static uint32_t create_surface(DD2Process* process, uint32_t w, uint32_t h, uint32_t caps, bool indexed) {
    if (!w || !h || w > 4096 || h > 4096)
        recomp_unimplemented(&process->cpu, 0, "invalid surface size");
    Surface desc = {.width = w, .height = h, .caps = caps, .refs = 1, .indexed = indexed};
    uint32_t bytes = pitch(&desc) * h;
    // Retain released allocations: prefer a close fit (<= 2x) so tiny surfaces don't
    // consume multi-MB texture slots; fall back to any fitting slot if arena runs low.
    uint32_t index = process->surface_count;
    uint32_t fallback = process->surface_count;
    for (uint32_t i = 0; i < process->surface_count; i++) {
        Surface* free_slot = &process->surfaces[i];
        if (!free_slot->refs && free_slot->capacity >= bytes) {
            if (fallback == process->surface_count || free_slot->capacity < process->surfaces[fallback].capacity)
                fallback = i;
            if (free_slot->capacity <= bytes * 2u &&
                (index == process->surface_count || free_slot->capacity < process->surfaces[index].capacity))
                index = i;
        }
    }
    if (index == process->surface_count &&
        (process->surface_count >= DD2_MAX_SURFACES || bytes > PIXEL_LIMIT - process->next_pixel)) {
        index = fallback;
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

const Surface* dd2_primary_surface(DD2Process* process) {
    if (!process->primary)
        return NULL;
    return lookup(process, process->primary);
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
    case 4: { // CreateDevice
        Surface* rt = lookup(process, arg(cpu, 2));
        process->render_target = arg(cpu, 2);
        process->viewport[0] = 0;
        process->viewport[1] = 0;
        process->viewport[2] = rt->width;
        process->viewport[3] = rt->height;
        object(mem, DEVICE_OBJECT, DEVICE_TABLE, DEVICE_METHODS);
        mem_wr32(mem, arg(cpu, 3), DEVICE_OBJECT);
        finish(cpu, 4, 0);
        break;
    }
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
    case 1:
        finish(cpu, 1, 1);
        break;
    case 2:
        finish(cpu, 1, 1);
        break;
    default:
        recomp_unimplemented(cpu, method, "IDirect3D7 method");
    }
}

static inline uint32_t div255_round(uint32_t x) {
    uint32_t t = x + 128u;
    return (t + (t >> 8)) >> 8;
}

static inline uint32_t blend_pixel(uint32_t src, uint32_t dst, bool enabled, uint32_t dest_blend) {
    if (!enabled)
        return src;
    uint32_t a = src >> 24;
    if (a == 0)
        return dst;
    if (dest_blend == 2u) {
        // D3DBLEND_ONE (additive glow/sparkles): dst + src * src_alpha
        uint32_t r = ((dst >> 16) & 255u) + div255_round(((src >> 16) & 255u) * a);
        uint32_t g = ((dst >> 8) & 255u) + div255_round(((src >> 8) & 255u) * a);
        uint32_t b = (dst & 255u) + div255_round((src & 255u) * a);
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
        return 0xff000000u | (r << 16) | (g << 8) | b;
    }
    if (a == 255u)
        return src;
    uint32_t ia = 255u - a;
    uint32_t rb = (src & 0x00ff00ffu) * a + (dst & 0x00ff00ffu) * ia + 0x00800080u;
    rb = (rb + ((rb >> 8) & 0x00ff00ffu)) >> 8;
    uint32_t g = (src & 0x0000ff00u) * a + (dst & 0x0000ff00u) * ia + 0x00008000u;
    g = (g + (g >> 8)) >> 8;
    uint32_t oa = div255_round(a * a + (dst >> 24) * ia);
    return (oa << 24) | (rb & 0x00ff00ffu) | (g & 0x0000ff00u);
}

static inline uint32_t modulate_pixel(uint32_t sample, uint32_t diffuse) {
    if (diffuse == 0xffffffffu)
        return sample;
    uint32_t a = ((sample >> 24) * (diffuse >> 24) + 128u);
    a = (a + (a >> 8)) >> 8;
    uint32_t r = (((sample >> 16) & 255u) * ((diffuse >> 16) & 255u) + 128u);
    r = (r + (r >> 8)) >> 8;
    uint32_t g = (((sample >> 8) & 255u) * ((diffuse >> 8) & 255u) + 128u);
    g = (g + (g >> 8)) >> 8;
    uint32_t b = ((sample & 255u) * (diffuse & 255u) + 128u);
    b = (b + (b >> 8)) >> 8;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static inline void viewport_clip(const DD2Process* p, const Surface* dst,
                                 int* cx0, int* cy0, int* cx1, int* cy1) {
    int vx0 = 0, vy0 = 0, vx1 = (int)dst->width - 1, vy1 = (int)dst->height - 1;
    if (p->viewport[2] > 0 && p->viewport[3] > 0) {
        int x0 = (int)p->viewport[0];
        int y0 = (int)p->viewport[1];
        int x1 = x0 + (int)p->viewport[2] - 1;
        int y1 = y0 + (int)p->viewport[3] - 1;
        if (x0 > vx0) vx0 = x0;
        if (y0 > vy0) vy0 = y0;
        if (x1 < vx1) vx1 = x1;
        if (y1 < vy1) vy1 = y1;
    }
    *cx0 = vx0;
    *cy0 = vy0;
    *cx1 = vx1;
    *cy1 = vy1;
}

static void draw_lines(DD2Process* process, uint32_t address, uint32_t count) {
    uint8_t* mem = process->cpu.mem;
    Surface* surface = lookup(process, process->render_target);
    int cx0, cy0, cx1, cy1;
    viewport_clip(process, surface, &cx0, &cy0, &cx1, &cy1);
    if (cx0 > cx1 || cy0 > cy1)
        return;
    bool blend_on = process->render_state[27] != 0;
    uint32_t dest_blend = process->render_state[20];
    for (uint32_t i = 0; i + 1 < count; i += 2, address += 64) {
        int x = (int)roundf(mem_rd_f32(mem, address));
        int y = (int)roundf(mem_rd_f32(mem, address + 4));
        int dx = (int)roundf(mem_rd_f32(mem, address + 32)) - x;
        int dy = (int)roundf(mem_rd_f32(mem, address + 36)) - y;
        uint32_t color = mem_rd32(mem, address + 16);
        int n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
        for (int step = 0; step < n; step++) {
            int px = x + (int)round((double)dx * step / n);
            int py = y + (int)round((double)dy * step / n);
            if (px < cx0 || px > cx1 || py < cy0 || py > cy1)
                continue;
            uint32_t dst = surface->pixels + 4 * ((uint32_t)px + (uint32_t)py * surface->width);
            mem_wr32(mem, dst, blend_pixel(color, mem_rd32(mem, dst), blend_on, dest_blend));
        }
    }
}

typedef struct {
    float x, y, z, rhw;
    uint32_t diffuse, specular;
    float u, v;
} Vertex;

static void mat4_mul(float out[16], const float a[16], const float b[16]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] +
                             a[r * 4 + 2] * b[2 * 4 + c] + a[r * 4 + 3] * b[3 * 4 + c];
}

static void build_mvp(const DD2Process* p, float mvp[16]) {
    float wv[16];
    mat4_mul(wv, p->transforms[1], p->transforms[2]);
    mat4_mul(mvp, wv, p->transforms[3]);
}

static Vertex read_vertex(const DD2Process* p, uint32_t fvf, uint32_t addr, const float mvp[16]) {
    Vertex v;
    memcpy(&v, p->cpu.mem + addr, sizeof(Vertex));
    if (fvf == 0x1e2) {
        float x = v.x, y = v.y, z = v.z;
        float cx = x * mvp[0] + y * mvp[4] + z * mvp[8] + mvp[12];
        float cy = x * mvp[1] + y * mvp[5] + z * mvp[9] + mvp[13];
        float cz = x * mvp[2] + y * mvp[6] + z * mvp[10] + mvp[14];
        float cw = x * mvp[3] + y * mvp[7] + z * mvp[11] + mvp[15];
        float rhw = fabsf(cw) > 1e-9f ? 1.0f / cw : 1.0f;
        float vpx = (float)p->viewport[0];
        float vpy = (float)p->viewport[1];
        float vpw = (float)(p->viewport[2] ? p->viewport[2] : p->width);
        float vph = (float)(p->viewport[3] ? p->viewport[3] : p->height);
        v.x = vpx + (cx * rhw + 1.0f) * 0.5f * vpw;
        v.y = vpy + (1.0f - cy * rhw) * 0.5f * vph;
        v.z = cz * rhw;
        v.rhw = rhw;
    }
    return v;
}

static inline float edge(Vertex a, Vertex b, float x, float y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.y + a.y - a.y);
}

static inline bool inside(float e, Vertex a, Vertex b) {
    return e > 0 || (e == 0 && (a.y > b.y || (a.y == b.y && a.x < b.x)));
}

// Fast path for axis-aligned quads (95%+ of 2D sprites/UI/backgrounds).
static bool draw_quad_fast(DD2Process* p, const Vertex v[4]) {
    uint32_t diff = v[0].diffuse;
    if (v[1].diffuse != diff || v[2].diffuse != diff || v[3].diffuse != diff)
        return false;
    float x0 = fminf(fminf(v[0].x, v[1].x), fminf(v[2].x, v[3].x));
    float x1 = fmaxf(fmaxf(v[0].x, v[1].x), fmaxf(v[2].x, v[3].x));
    float y0 = fminf(fminf(v[0].y, v[1].y), fminf(v[2].y, v[3].y));
    float y1 = fmaxf(fmaxf(v[0].y, v[1].y), fmaxf(v[2].y, v[3].y));
    if (x1 <= x0 || y1 <= y0)
        return true;

    const float eps = 1e-3f;
    float u_left = 0, u_right = 0, v_top = 0, v_bot = 0;
    bool has_ul = false, has_ur = false, has_vt = false, has_vb = false;
    for (int i = 0; i < 4; i++) {
        bool at_l = fabsf(v[i].x - x0) <= eps;
        bool at_r = fabsf(v[i].x - x1) <= eps;
        bool at_t = fabsf(v[i].y - y0) <= eps;
        bool at_b = fabsf(v[i].y - y1) <= eps;
        if ((!at_l && !at_r) || (!at_t && !at_b))
            return false;
        if (at_l) {
            if (has_ul && fabsf(v[i].u - u_left) > eps) return false;
            u_left = v[i].u; has_ul = true;
        } else {
            if (has_ur && fabsf(v[i].u - u_right) > eps) return false;
            u_right = v[i].u; has_ur = true;
        }
        if (at_t) {
            if (has_vt && fabsf(v[i].v - v_top) > eps) return false;
            v_top = v[i].v; has_vt = true;
        } else {
            if (has_vb && fabsf(v[i].v - v_bot) > eps) return false;
            v_bot = v[i].v; has_vb = true;
        }
    }
    if (!has_ul || !has_ur || !has_vt || !has_vb)
        return false;

    Surface* dst = lookup(p, p->render_target);
    Surface* tex = p->textures[0] ? lookup(p, p->textures[0]) : NULL;
    uint8_t* mem = p->cpu.mem;
    bool blend_on = p->render_state[27] != 0;
    uint32_t dest_blend = p->render_state[20];
    if (blend_on && (diff >> 24) == 0)
        return true;

    int cx0, cy0, cx1, cy1;
    viewport_clip(p, dst, &cx0, &cy0, &cx1, &cy1);
    int ix0 = (int)ceilf(x0);
    int iy0 = (int)ceilf(y0);
    int ix1 = (int)ceilf(x1) - 1;
    int iy1 = (int)ceilf(y1) - 1;
    if (ix0 < cx0) ix0 = cx0;
    if (iy0 < cy0) iy0 = cy0;
    if (ix1 > cx1) ix1 = cx1;
    if (iy1 > cy1) iy1 = cy1;
    if (ix0 > ix1 || iy0 > iy1)
        return true;

    uint32_t* dst_base = (uint32_t*)(mem + dst->pixels);
    if (!tex) {
        for (int y = iy0; y <= iy1; y++) {
            uint32_t* row = dst_base + (size_t)y * dst->width;
            for (int x = ix0; x <= ix1; x++)
                row[x] = blend_pixel(diff, row[x], blend_on, dest_blend);
        }
        return true;
    }

    const uint32_t* tex_base = (const uint32_t*)(mem + tex->pixels);
    uint32_t tw = tex->width, th = tex->height;
    float inv_w = 1.0f / (x1 - x0);
    float inv_h = 1.0f / (y1 - y0);
    float du = (u_right - u_left) * inv_w * (float)tw;
    float dv = (v_bot - v_top) * inv_h * (float)th;
    float u_start = (u_left + ((float)ix0 - x0) * (u_right - u_left) * inv_w) * (float)tw;
    float v_cur = (v_top + ((float)iy0 - y0) * (v_bot - v_top) * inv_h) * (float)th;
    uint32_t opaque_mask = tex->alpha ? 0u : 0xff000000u;

    // 1:1 unscaled integer blit fast path (very common for UI & backgrounds)
    if (fabsf(du - 1.0f) < 1e-3f && fabsf(dv - 1.0f) < 1e-3f && diff == 0xffffffffu &&
        u_start >= 0.0f && u_start + (float)(ix1 - ix0) < (float)tw &&
        v_cur >= 0.0f && v_cur + (float)(iy1 - iy0) < (float)th) {
        int tx0 = (int)u_start;
        int ty0 = (int)v_cur;
        int span = ix1 - ix0 + 1;
        for (int y = iy0; y <= iy1; y++) {
            uint32_t* drow = dst_base + (size_t)y * dst->width + ix0;
            const uint32_t* srow = tex_base + (size_t)(ty0 + (y - iy0)) * tw + tx0;
            if (!blend_on || (!tex->alpha && dest_blend != 2u)) {
                if (!tex->alpha) {
                    for (int i = 0; i < span; i++)
                        drow[i] = srow[i] | 0xff000000u;
                } else {
                    memcpy(drow, srow, (size_t)span * 4u);
                }
            } else {
                for (int i = 0; i < span; i++) {
                    uint32_t s = srow[i] | opaque_mask;
                    if (s >> 24)
                        drow[i] = blend_pixel(s, drow[i], true, dest_blend);
                }
            }
        }
        return true;
    }

    int32_t du_fp = (int32_t)(du * 65536.0f);
    int32_t u0_fp = (int32_t)(u_start * 65536.0f);
    int max_tx = (int)tw - 1;
    int max_ty = (int)th - 1;
    for (int y = iy0; y <= iy1; y++, v_cur += dv) {
        int ty = (int)v_cur;
        if (ty < 0) ty = 0;
        else if (ty > max_ty) ty = max_ty;
        const uint32_t* srow = tex_base + (size_t)ty * tw;
        uint32_t* drow = dst_base + (size_t)y * dst->width;
        int32_t u_fp = u0_fp;
        for (int x = ix0; x <= ix1; x++, u_fp += du_fp) {
            int tx = u_fp >> 16;
            if (tx < 0) tx = 0;
            else if (tx > max_tx) tx = max_tx;
            uint32_t sample = srow[tx] | opaque_mask;
            uint32_t src = modulate_pixel(sample, diff);
            if (!blend_on)
                drow[x] = src;
            else if (src >> 24)
                drow[x] = blend_pixel(src, drow[x], true, dest_blend);
        }
    }
    return true;
}

static void triangle(DD2Process* p, Vertex a, Vertex b, Vertex c) {
    Surface* dst = lookup(p, p->render_target);
    Surface* tex = p->textures[0] ? lookup(p, p->textures[0]) : NULL;
    uint8_t* mem = p->cpu.mem;
    float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (!area)
        return;
    if (area < 0) {
        Vertex t = c;
        c = b;
        b = t;
        area = -area;
    }
    int cx0, cy0, cx1, cy1;
    viewport_clip(p, dst, &cx0, &cy0, &cx1, &cy1);
    int x0 = (int)ceilf(fmaxf((float)cx0, fminf(a.x, fminf(b.x, c.x))));
    int y0 = (int)ceilf(fmaxf((float)cy0, fminf(a.y, fminf(b.y, c.y))));
    int x1 = (int)floorf(fminf((float)cx1, fmaxf(a.x, fmaxf(b.x, c.x))));
    int y1 = (int)floorf(fminf((float)cy1, fmaxf(a.y, fmaxf(b.y, c.y))));
    if (x0 > x1 || y0 > y1)
        return;

    float inv_area = 1.0f / area;
    bool blend_on = p->render_state[27] != 0;
    uint32_t dest_blend = p->render_state[20];
    bool uniform_diff = (a.diffuse == b.diffuse && b.diffuse == c.diffuse);
    uint32_t opaque_mask = (tex && !tex->alpha) ? 0xff000000u : 0u;
    const uint32_t* tex_base = tex ? (const uint32_t*)(mem + tex->pixels) : NULL;
    uint32_t* dst_base = (uint32_t*)(mem + dst->pixels);

    float dx_bc = c.x - b.x, dy_bc = c.y - b.y;
    float dx_ca = a.x - c.x, dy_ca = a.y - c.y;
    float dx_ab = b.x - a.x, dy_ab = b.y - a.y;
    bool tl_bc = b.y > c.y || (b.y == c.y && b.x < c.x);
    bool tl_ca = c.y > a.y || (c.y == a.y && c.x < a.x);
    bool tl_ab = a.y > b.y || (a.y == b.y && a.x < b.x);

    for (int y = y0; y <= y1; y++) {
        float fy = (float)y;
        float wa = dx_bc * (fy - b.y) - dy_bc * ((float)x0 - b.x);
        float wb = dx_ca * (fy - c.y) - dy_ca * ((float)x0 - c.x);
        float wc = dx_ab * (fy - a.y) - dy_ab * ((float)x0 - a.x);
        uint32_t* drow = dst_base + (size_t)y * dst->width;
        for (int x = x0; x <= x1; x++, wa -= dy_bc, wb -= dy_ca, wc -= dy_ab) {
            if ((wa < 0 || (wa == 0 && !tl_bc)) || (wb < 0 || (wb == 0 && !tl_ca)) ||
                (wc < 0 || (wc == 0 && !tl_ab)))
                continue;
            float fa = wa * inv_area, fb = wb * inv_area, fc = wc * inv_area;
            uint32_t sample = 0xffffffffu;
            if (tex) {
                float u = fa * a.u + fb * b.u + fc * c.u;
                float v = fa * a.v + fb * b.v + fc * c.v;
                int tx = (int)(u * (float)tex->width);
                int ty = (int)(v * (float)tex->height);
                if (tx < 0) tx = 0; else if (tx >= (int)tex->width) tx = (int)tex->width - 1;
                if (ty < 0) ty = 0; else if (ty >= (int)tex->height) ty = (int)tex->height - 1;
                sample = tex_base[(size_t)ty * tex->width + tx] | opaque_mask;
            }
            uint32_t src;
            if (uniform_diff) {
                src = modulate_pixel(sample, a.diffuse);
            } else {
                src = 0;
                for (unsigned k = 0; k < 32; k += 8) {
                    unsigned color = (unsigned)(fa * ((a.diffuse >> k) & 255u) +
                                                fb * ((b.diffuse >> k) & 255u) +
                                                fc * ((c.diffuse >> k) & 255u) + 0.5f);
                    src |= div255_round(color * ((sample >> k) & 255u)) << k;
                }
            }
            if (!blend_on)
                drow[x] = src;
            else if (src >> 24)
                drow[x] = blend_pixel(src, drow[x], true, dest_blend);
        }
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
    case 8: { // SetRenderTarget
        Surface* rt = lookup(process, arg(cpu, 1));
        process->render_target = arg(cpu, 1);
        process->viewport[0] = 0;
        process->viewport[1] = 0;
        process->viewport[2] = rt->width;
        process->viewport[3] = rt->height;
        finish(cpu, 3, 0);
        break;
    }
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
            int cx0, cy0, cx1, cy1;
            viewport_clip(process, target, &cx0, &cy0, &cx1, &cy1);
            uint32_t color = arg(cpu, 4);
            for (int y = cy0; y <= cy1; ++y) {
                uint32_t* row = (uint32_t*)(mem + target->pixels) + (size_t)y * target->width;
                for (int x = cx0; x <= cx1; ++x)
                    row[x] = color;
            }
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
        uint32_t ptype = arg(cpu, 1), fvf = arg(cpu, 2), vaddr = arg(cpu, 3), count = arg(cpu, 4);
        bool known_fvf = (fvf == 0x1c4 || fvf == 0x1e2);
        float mvp[16];
        if (fvf == 0x1e2)
            build_mvp(process, mvp);
        Surface* bound_tex = process->textures[0] ? lookup(process, process->textures[0]) : NULL;
        if (bound_tex) {
            if (bound_tex->is_textfield) {
                process->frame_saw_textfield = true;
                if (known_fvf && count >= 3 && count <= 8 && process->frame_tf_count < DD2_MAX_TEXTFIELDS) {
                    float fx0 = 1e9f, fy0 = 1e9f, fx1 = -1e9f, fy1 = -1e9f;
                    for (uint32_t vi = 0; vi < count; vi++) {
                        Vertex tv = read_vertex(process, fvf, vaddr + vi * sizeof(Vertex), mvp);
                        if (tv.x < fx0) fx0 = tv.x;
                        if (tv.x > fx1) fx1 = tv.x;
                        if (tv.y < fy0) fy0 = tv.y;
                        if (tv.y > fy1) fy1 = tv.y;
                    }
                    if (fx1 > fx0 && fy1 > fy0) {
                        DD2Rect* r = &process->frame_tf_rects[process->frame_tf_count++];
                        r->x0 = (int32_t)fx0;
                        r->y0 = (int32_t)fy0;
                        r->x1 = (int32_t)fx1;
                        r->y1 = (int32_t)fy1;
                    }
                }
            }
            if (process->hide_cursor && bound_tex->is_cursor) {
                finish(cpu, 6, 0);
                break;
            }
        }
        if (ptype == 2 && known_fvf && !process->textures[0]) {
            if (fvf == 0x1c4) {
                draw_lines(process, vaddr, count);
            } else {
                Surface* surface = lookup(process, process->render_target);
                int cx0, cy0, cx1, cy1;
                viewport_clip(process, surface, &cx0, &cy0, &cx1, &cy1);
                if (cx0 <= cx1 && cy0 <= cy1) {
                    bool blend_on = process->render_state[27] != 0;
                    uint32_t dest_blend = process->render_state[20];
                    for (uint32_t i = 0; i + 1 < count; i += 2) {
                        Vertex a = read_vertex(process, fvf, vaddr + i * sizeof(Vertex), mvp);
                        Vertex b = read_vertex(process, fvf, vaddr + (i + 1) * sizeof(Vertex), mvp);
                        int x = (int)roundf(a.x), y = (int)roundf(a.y);
                        int dx = (int)roundf(b.x) - x, dy = (int)roundf(b.y) - y;
                        int n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
                        for (int step = 0; step < n; step++) {
                            int px = x + (int)round((double)dx * step / n);
                            int py = y + (int)round((double)dy * step / n);
                            if (px < cx0 || px > cx1 || py < cy0 || py > cy1)
                                continue;
                            uint32_t dst = surface->pixels + 4 * ((uint32_t)px + (uint32_t)py * surface->width);
                            mem_wr32(mem, dst, blend_pixel(a.diffuse, mem_rd32(mem, dst), blend_on, dest_blend));
                        }
                    }
                }
            }
            finish(cpu, 6, 0);
            break;
        }
        if (ptype == 6 && known_fvf && count >= 3) {
            if (count == 4) {
                Vertex q[4];
                for (unsigned i = 0; i < 4; i++)
                    q[i] = read_vertex(process, fvf, vaddr + i * sizeof(Vertex), mvp);
                if (draw_quad_fast(process, q)) {
                    finish(cpu, 6, 0);
                    break;
                }
            }
            Vertex v[3];
            v[0] = read_vertex(process, fvf, vaddr, mvp);
            v[1] = read_vertex(process, fvf, vaddr + sizeof(Vertex), mvp);
            for (unsigned i = 2; i < count; i++) {
                v[2] = read_vertex(process, fvf, vaddr + i * sizeof(Vertex), mvp);
                triangle(process, v[0], v[1], v[2]);
                v[1] = v[2];
            }
            finish(cpu, 6, 0);
            break;
        }
        if (ptype == 4 && known_fvf && count >= 3) {
            for (unsigned i = 0; i + 2 < count; i += 3) {
                Vertex v[3];
                v[0] = read_vertex(process, fvf, vaddr + i * sizeof(Vertex), mvp);
                v[1] = read_vertex(process, fvf, vaddr + (i + 1) * sizeof(Vertex), mvp);
                v[2] = read_vertex(process, fvf, vaddr + (i + 2) * sizeof(Vertex), mvp);
                triangle(process, v[0], v[1], v[2]);
            }
            finish(cpu, 6, 0);
            break;
        }
        if (ptype == 5 && known_fvf && count >= 3) {
            Vertex v[3];
            v[0] = read_vertex(process, fvf, vaddr, mvp);
            v[1] = read_vertex(process, fvf, vaddr + sizeof(Vertex), mvp);
            for (unsigned i = 2; i < count; i++) {
                v[2] = read_vertex(process, fvf, vaddr + i * sizeof(Vertex), mvp);
                triangle(process, v[0], v[1], v[2]);
                v[0] = v[1];
                v[1] = v[2];
            }
            finish(cpu, 6, 0);
            break;
        }
        fprintf(stderr, "primitive %u FVF %x\n", ptype, fvf);
        recomp_unimplemented(cpu, method, "draw primitive");
        break;
    }
    case 26: { // DrawIndexedPrimitive(this, ptype, fvf, vaddr, vcount, iaddr, icount, flags)
        uint32_t ptype = arg(cpu, 1), fvf = arg(cpu, 2), vaddr = arg(cpu, 3);
        uint32_t vcount = arg(cpu, 4), iaddr = arg(cpu, 5), icount = arg(cpu, 6);
        bool known_fvf = (fvf == 0x1c4 || fvf == 0x1e2);
        float mvp[16];
        if (fvf == 0x1e2)
            build_mvp(process, mvp);
        Surface* bound_tex = process->textures[0] ? lookup(process, process->textures[0]) : NULL;
        if (bound_tex && process->hide_cursor && bound_tex->is_cursor) {
            finish(cpu, 8, 0);
            break;
        }
        if (known_fvf && ptype == 4 && icount >= 3) {
            for (uint32_t i = 0; i + 2 < icount; i += 3) {
                uint16_t i0 = mem_rd16(mem, iaddr + i * 2u);
                uint16_t i1 = mem_rd16(mem, iaddr + (i + 1u) * 2u);
                uint16_t i2 = mem_rd16(mem, iaddr + (i + 2u) * 2u);
                if (i0 >= vcount || i1 >= vcount || i2 >= vcount)
                    continue;
                Vertex v0 = read_vertex(process, fvf, vaddr + i0 * sizeof(Vertex), mvp);
                Vertex v1 = read_vertex(process, fvf, vaddr + i1 * sizeof(Vertex), mvp);
                Vertex v2 = read_vertex(process, fvf, vaddr + i2 * sizeof(Vertex), mvp);
                triangle(process, v0, v1, v2);
            }
            finish(cpu, 8, 0);
            break;
        }
        if (known_fvf && ptype == 5 && icount >= 3) {
            uint16_t i0 = mem_rd16(mem, iaddr);
            uint16_t i1 = mem_rd16(mem, iaddr + 2u);
            Vertex v0 = read_vertex(process, fvf, vaddr + i0 * sizeof(Vertex), mvp);
            Vertex v1 = read_vertex(process, fvf, vaddr + i1 * sizeof(Vertex), mvp);
            for (uint32_t i = 2; i < icount; i++) {
                uint16_t i2 = mem_rd16(mem, iaddr + i * 2u);
                Vertex v2 = read_vertex(process, fvf, vaddr + i2 * sizeof(Vertex), mvp);
                triangle(process, v0, v1, v2);
                v0 = v1;
                v1 = v2;
            }
            finish(cpu, 8, 0);
            break;
        }
        if (known_fvf && ptype == 6 && icount >= 3) {
            uint16_t i0 = mem_rd16(mem, iaddr);
            uint16_t i1 = mem_rd16(mem, iaddr + 2u);
            Vertex v0 = read_vertex(process, fvf, vaddr + i0 * sizeof(Vertex), mvp);
            Vertex v1 = read_vertex(process, fvf, vaddr + i1 * sizeof(Vertex), mvp);
            for (uint32_t i = 2; i < icount; i++) {
                uint16_t i2 = mem_rd16(mem, iaddr + i * 2u);
                Vertex v2 = read_vertex(process, fvf, vaddr + i2 * sizeof(Vertex), mvp);
                triangle(process, v0, v1, v2);
                v1 = v2;
            }
            finish(cpu, 8, 0);
            break;
        }
        fprintf(stderr, "indexed primitive %u FVF %x vcount=%u icount=%u\n", ptype, fvf, vcount, icount);
        recomp_unimplemented(cpu, method, "draw indexed primitive");
        break;
    }
    case 1: // AddRef
        finish(cpu, 1, 1);
        break;
    case 2: // Release
        finish(cpu, 1, 0);
        break;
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
    case 1:
        finish(cpu, 1, 1);
        break;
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
    case 5: { // CreatePalette (recycle released palette slots)
        if (first != 0x44 || !arg(cpu, 2))
            recomp_unimplemented(cpu, first, "unsupported palette");
        uint32_t index = process->palette_count;
        for (uint32_t i = 0; i < process->palette_count; i++) {
            if (!process->palettes[i].refs) {
                index = i;
                break;
            }
        }
        if (index == process->palette_count) {
            if (process->palette_count == DD2_MAX_SURFACES || PIXEL_LIMIT - process->next_pixel < 1024)
                recomp_unimplemented(cpu, first, "palette arena full");
            process->palette_count++;
            process->palettes[index].entries = process->next_pixel;
            process->next_pixel += 1024;
        }
        uint32_t address = PALETTE_OBJECTS + 4 * index;
        object(mem, address, PALETTE_TABLE, PALETTE_METHODS);
        process->palettes[index].refs = 1;
        memcpy(mem + process->palettes[index].entries, mem + arg(cpu, 2), 1024);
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
            if (!ptr || stride < bytes || (uint64_t)ptr + (uint64_t)stride * (h - 1) + bytes > PIXEL_LIMIT)
                recomp_unimplemented(cpu, ptr, "invalid upload bounds");
            for (uint32_t y = 0; y < h; y++)
                memcpy(mem + target->pixels + y * pitch(target), mem + ptr + y * stride, bytes);
        }
        Surface* created = lookup(process, address);
        created->alpha = (mem_rd32(mem, first + 76) & 1) != 0;
        created->is_cursor = process->last_asset_is_cursor && w <= 64 && h <= 64;
        created->is_textfield = process->last_asset_is_textfield && !(caps & 0x200) &&
                                w <= 512 && h <= 512;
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
        describe(mem, MODE_DESC, &mode, false);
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
        describe(mem, first, &mode, false);
        finish(cpu, 2, 0);
        break;
    }
    case 15: // GetMonitorFrequency
        if (first)
            mem_wr32(mem, first, 60);
        finish(cpu, 2, 0);
        break;
    case 22: // WaitForVerticalBlank
        finish(cpu, 3, 0);
        break;
    case 25: // RestoreAllSurfaces
    case 26: // TestCooperativeLevel
        finish(cpu, 1, 0);
        break;
    case 27: { // GetDeviceIdentifier(this, LPDDDEVICEIDENTIFIER2 lpdddi, DWORD dwFlags)
        uint32_t out = arg(cpu, 1);
        if (out) {
            memset(mem + out, 0, 1072);
            strcpy((char*)mem + out, "ddraw.dll");
            strcpy((char*)mem + out + 512, "PlayFirst Software Display");
        }
        finish(cpu, 3, 0);
        break;
    }
    case 23: // GetAvailableVidMem
        if (arg(cpu, 2))
            mem_wr32(mem, arg(cpu, 2), PIXEL_LIMIT - PIXEL_BASE);
        if (arg(cpu, 3))
            mem_wr32(mem, arg(cpu, 3), PIXEL_LIMIT - process->next_pixel);
        finish(cpu, 4, 0);
        break;
    case 19: // RestoreDisplayMode
        finish(cpu, 1, 0);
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
    if (src->is_cursor && dst->width <= 64 && dst->height <= 64)
        dst->is_cursor = true;
    if (src->is_textfield && dst->width <= 512 && dst->height <= 512)
        dst->is_textfield = true;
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

static bool find_pf_textedit(const uint8_t* mem, uint32_t heap_next, uint32_t win, int depth) {
    if (depth > 8 || win < 0x00400000u || win + 0x64u > heap_next)
        return false;
    uint32_t vt = mem_rd32(mem, win);
    // DD5: TTextEdit (0x67cdc4), TTextEditExtra (0x6777ac), TTextEditFB (0x679c84)
    // DD6: TTextEdit (0x62365c), TTextEditExtra (0x60db4c)
    if ((vt == 0x0067cdc4u || vt == 0x006777acu || vt == 0x00679c84u ||
         vt == 0x0062365cu || vt == 0x0060db4cu) && mem_rd8(mem, win + 0x60u) != 0)
        return true;
    uint32_t head = mem_rd32(mem, win + 0x0cu);
    uint32_t count = mem_rd32(mem, win + 0x10u);
    if (count == 0 || count > 128 || head < 0x00400000u || head + 12u > heap_next)
        return false;
    uint32_t cur = mem_rd32(mem, head);
    for (uint32_t i = 0; i < count && cur != head; i++) {
        if (cur < 0x00400000u || cur + 12u > heap_next)
            break;
        uint32_t child = mem_rd32(mem, cur + 8u);
        if (find_pf_textedit(mem, heap_next, child, depth + 1))
            return true;
        cur = mem_rd32(mem, cur);
    }
    return false;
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
        uint32_t flags = arg(cpu, 4);
        if (arg(cpu, 2) && !(flags & ~0x09008000u)) {
            Surface* src = lookup(process, arg(cpu, 2));
            uint32_t rect = arg(cpu, 3);
            uint32_t sx = rect ? mem_rd32(cpu->mem, rect) : 0;
            uint32_t sy = rect ? mem_rd32(cpu->mem, rect + 4) : 0;
            uint32_t ex = rect ? mem_rd32(cpu->mem, rect + 8) : src->width;
            uint32_t ey = rect ? mem_rd32(cpu->mem, rect + 12) : src->height;
            if (src == surface || ex > src->width || ey > src->height || sx > ex || sy > ey ||
                ex - sx != right - left || ey - sy != bottom - top)
                recomp_unimplemented(cpu, method, "unsupported copy bounds");
            if (process->hide_cursor &&
                (src->is_cursor || (process->cfg.custom_cfg && process->cfg.app_ptr_va &&
                                    src->width <= 64 && src->height <= 64 && src->caps == 0))) {
                finish(cpu, 6, 0);
                break;
            }
            if ((flags & 0x8000u) && src->has_colorkey && !src->indexed && !surface->indexed) {
                uint32_t lo = src->colorkey_lo & 0x00ffffffu;
                uint32_t hi = src->colorkey_hi & 0x00ffffffu;
                uint32_t w = ex - sx, h = ey - sy;
                for (uint32_t r = 0; r < h; r++) {
                    uint32_t* out = (uint32_t*)(cpu->mem + surface->pixels + (top + r) * pitch(surface)) + left;
                    const uint32_t* in = (const uint32_t*)(cpu->mem + src->pixels + (sy + r) * pitch(src)) + sx;
                    for (uint32_t c = 0; c < w; c++) {
                        uint32_t rgb = in[c] & 0x00ffffffu;
                        if (rgb < lo || rgb > hi)
                            out[c] = in[c];
                    }
                }
            } else {
                copy_rect(process, surface, left, top, src, sx, sy, ex - sx, ey - sy);
            }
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
        if (arg(cpu, 0) != process->primary)
            recomp_unimplemented(cpu, method, "non-primary flip");
        // Copy backbuffer -> primary so backbuffer retains the last frame for incremental
        // dirty-rect UI updates (e.g. DD3's blinking TextEdit and slider controls).
        if (back->width == surface->width && back->height == surface->height && back->indexed == surface->indexed) {
            memcpy(cpu->mem + surface->pixels, cpu->mem + back->pixels, pitch(surface) * surface->height);
        } else {
            uint32_t pixels = back->pixels;
            back->pixels = surface->pixels;
            surface->pixels = pixels;
        }
        process->text_input_active = process->frame_saw_textfield;
        // For PFP-packed PlayFirst games (DD5/DD6), traverse the active TWindow tree
        // from TApplication -> TApplicationImpl (+win_mgr_offset TWindowManager) -> +0x3c/+0x0c
        // to detect any focused TTextEdit / TTextEditExtra / TTextEditFB.
        if (!process->text_input_active && process->cfg.custom_cfg && process->cfg.app_ptr_va) {
            uint32_t wm_off = process->cfg.win_mgr_offset ? process->cfg.win_mgr_offset : 0x898u;
            uint32_t app = mem_rd32(cpu->mem, process->cfg.app_ptr_va);
            if (app >= 0x00400000u && app + 4u <= process->heap_next) {
                uint32_t impl = mem_rd32(cpu->mem, app);
                if (impl >= 0x00400000u && impl + wm_off + 4u <= process->heap_next) {
                    uint32_t wm = mem_rd32(cpu->mem, impl + wm_off);
                    if (wm >= 0x00400000u && wm + 0x40u <= process->heap_next) {
                        uint32_t modal = mem_rd32(cpu->mem, wm + 0x3cu);
                        uint32_t root = mem_rd32(cpu->mem, wm + 0x0cu);
                        if (find_pf_textedit(cpu->mem, process->heap_next, modal, 0) ||
                            find_pf_textedit(cpu->mem, process->heap_next, root, 0)) {
                            process->text_input_active = true;
                            if (process->frame_tf_count == 0) {
                                process->frame_tf_rects[0] = (DD2Rect){210, 180, 590, 240};
                                process->frame_tf_count = 1;
                            }
                        }
                    }
                }
            }
        }
        // CursorManager singleton (e.g. 0x0045cbd8 in DD2): offset +0x28 holds
        // the active cursor ID (0=arrow, 1=open, 2=grab when holding a customer party).
        // Gate on left mouse button held because PFLib only resets cursor ID on next MouseMove.
        uint32_t cm_va = process->cfg.custom_cfg ? process->cfg.cursor_mgr_va : 0x0045cbd8u;
        uint32_t cm_off = (process->cfg.custom_cfg && process->cfg.cursor_id_offset)
                              ? process->cfg.cursor_id_offset
                              : 0x28u;
        uint32_t cursor_mgr = cm_va ? mem_rd32(cpu->mem, cm_va) : 0u;
        process->dragging_party = ((process->mouse_buttons & 1u) != 0) &&
                                  cursor_mgr >= 0x01000000u && cursor_mgr + cm_off + 4u <= process->heap_next &&
                                  mem_rd32(cpu->mem, cursor_mgr + cm_off) == 2u;
        process->tf_count = process->frame_tf_count;
        if (process->tf_count > 0)
            memcpy(process->tf_rects, process->frame_tf_rects, process->tf_count * sizeof(DD2Rect));
        process->frame_saw_textfield = false;
        process->frame_tf_count = 0;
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
    case 13: // GetBltStatus
    case 18: // GetFlipStatus
        finish(cpu, 2, 0);
        break;
    case 14: // GetCaps
        if (first) {
            memset(cpu->mem + first, 0, 16);
            mem_wr32(cpu->mem, first, surface->caps);
        }
        finish(cpu, 2, 0);
        break;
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
        describe(cpu->mem, first, surface, false);
        finish(cpu, 2, 0);
        break;
    case 24:
    case 27: // Restore
        finish(cpu, 1, 0);
        break;
    case 28: // SetClipper
        finish(cpu, 2, 0);
        break;
    case 29: { // SetColorKey
        uint32_t ck = arg(cpu, 2);
        if (ck) {
            surface->has_colorkey = true;
            surface->colorkey_lo = mem_rd32(cpu->mem, ck);
            surface->colorkey_hi = mem_rd32(cpu->mem, ck + 4);
        } else {
            surface->has_colorkey = false;
        }
        finish(cpu, 3, 0);
        break;
    }
    case 25: { // Lock
        uint32_t out = arg(cpu, 2);
        describe(cpu->mem, out, surface, true);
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
    else if (dd2_audio_dispatch((DD2Process*)cpu, va))
        return;
    else
        recomp_unimplemented(cpu, va, "unknown dispatch target");
}
