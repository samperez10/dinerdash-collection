// Direct3D 9 2D software renderer for PlayFirst Playground 5.0 (Diner Dash 4).
// Implements Direct3DCreate9, IDirect3D9, IDirect3DDevice9, IDirect3DTexture9,
// IDirect3DSurface9, IDirect3DVertexBuffer9, and IDirect3DIndexBuffer9 with
// SWAR-accelerated axis-aligned quads, general triangle rasterization, viewport
// and scissor clipping, and full integration with DD2Process::surfaces/dd2_present.
#include "pg50.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    D3D9_OBJ_D3D      = 0x7c000u,
    D3D9_VT_D3D       = 0x7c100u,
    D3D9_OBJ_DEV      = 0x7c200u,
    D3D9_VT_DEV       = 0x7c300u, // 128 * 4 = 0x200 bytes -> 0x7c300..0x7c500
    D3D9_VT_TEX       = 0x7c500u,
    D3D9_VT_SURF      = 0x7c600u,
    D3D9_VT_VB        = 0x7c700u,
    D3D9_VT_IB        = 0x7c800u,

    D3D9_TEX_OBJS     = 0x80000u, // up to 4096 textures (4 bytes each -> 16 KB)
    D3D9_SURF_OBJS    = 0x84000u, // up to 4096 surfaces (4 bytes each -> 16 KB)
    D3D9_VB_OBJS      = 0x88000u, // up to 512 VBs
    D3D9_IB_OBJS      = 0x89000u, // up to 512 IBs

    D3D9_M_D3D        = 0x30020100u,
    D3D9_M_DEV        = 0x30021000u,
    D3D9_M_TEX        = 0x30022000u,
    D3D9_M_SURF       = 0x30023000u,
    D3D9_M_VB         = 0x30024000u,
    D3D9_M_IB         = 0x30025000u,

    D3D9_MAX_TEXTURES = 4096,
    D3D9_MAX_BUFFERS  = 512,
    D3D9_PIXEL_BASE   = 0x12000000u,
    D3D9_PIXEL_LIMIT  = DD2_ARENA_SIZE,
    D3D9_BUF_HEAP_OWNER = 0x7fff00d9u,
};

// D3D9 formats
enum {
    D3DFMT_R8G8B8   = 20,
    D3DFMT_A8R8G8B8 = 21,
    D3DFMT_X8R8G8B8 = 22,
    D3DFMT_R5G6B5   = 23,
    D3DFMT_X1R5G5B5 = 24,
    D3DFMT_A1R5G5B5 = 25,
    D3DFMT_A4R4G4B4 = 26,
    D3DFMT_A8       = 28,
    D3DFMT_L8       = 50,
    D3DFMT_INDEX16  = 101,
    D3DFMT_INDEX32  = 102,
};

typedef struct {
    bool active;
    uint32_t refs;
    uint32_t width, height;
    uint32_t format;
    uint32_t usage, pool;
    uint32_t pitch;
    uint32_t pixels;
    uint32_t capacity;
    bool is_cursor;
    bool is_grab_cursor;
    bool is_textfield;
    bool is_cube;
    Surface surface_view;
} D3D9Tex;

typedef struct {
    bool active;
    uint32_t refs;
    uint32_t length;
    uint32_t usage, fvf, format, pool;
    uint32_t data_va;
} D3D9Buf;

typedef struct D3D9State {
    uint32_t d3d_refs;
    uint32_t dev_refs;
    uint32_t hwnd;
    uint32_t bb_idx;      // Backbuffer texture/surface index
    uint32_t rt_idx;      // Active render target index
    uint32_t ds_idx;      // Active depth-stencil surface index
    uint32_t tex_count;
    uint32_t next_pixel;
    D3D9Tex textures[D3D9_MAX_TEXTURES];
    D3D9Buf vbs[D3D9_MAX_BUFFERS];
    D3D9Buf ibs[D3D9_MAX_BUFFERS];

    // Pipeline state
    uint32_t rs[256];
    uint32_t tss[8][36];
    uint32_t samp[8][16];
    uint32_t bound_tex[8];
    uint32_t fvf;
    uint32_t stream_vb[4];
    uint32_t stream_off[4];
    uint32_t stream_stride[4];
    uint32_t ib_va;
    uint32_t vp_x, vp_y, vp_w, vp_h;
    float vp_minz, vp_maxz;
    int32_t sc_x0, sc_y0, sc_x1, sc_y1;
    float mat_world[16];
    float mat_view[16];
    float mat_proj[16];
    float mat_tex0[16];
    bool show_cursor;
    bool frame_saw_grab;
} D3D9State;

static void init_vtable(uint8_t* mem, uint32_t vt, uint32_t methods, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        mem_wr32(mem, vt + 4 * i, methods + 4 * i);
}

static void mat_identity(float m[16]) {
    memset(m, 0, 64);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static uint32_t fmt_bpp(uint32_t fmt) {
    switch (fmt) {
    case D3DFMT_A8:
    case D3DFMT_L8:
        return 1;
    case D3DFMT_R5G6B5:
    case D3DFMT_X1R5G5B5:
    case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4:
        return 2;
    case D3DFMT_R8G8B8:
        return 3;
    default:
        return 4;
    }
}

static D3D9State* ensure_d3d9(DD2Process* process) {
    PG50State* pg = pg50_ensure_state(process);
    D3D9State* st = (D3D9State*)pg->d3d9;
    if (!st) {
        st = (D3D9State*)calloc(1, sizeof(D3D9State));
        st->next_pixel = D3D9_PIXEL_BASE;
        st->show_cursor = true;
        mat_identity(st->mat_world);
        mat_identity(st->mat_view);
        mat_identity(st->mat_proj);
        mat_identity(st->mat_tex0);
        // Default D3D9 render states
        st->rs[19] = 5;          // SRCBLEND = SRCALPHA
        st->rs[20] = 6;          // DESTBLEND = INVSRCALPHA
        st->rs[27] = 0;          // ALPHABLENDENABLE = FALSE
        st->rs[15] = 0;          // ALPHATESTENABLE = FALSE
        st->rs[24] = 0;          // ALPHAREF = 0
        st->rs[25] = 8;          // ALPHAFUNC = ALWAYS
        st->rs[174] = 0;         // SCISSORTESTENABLE = FALSE
        st->rs[60] = 0xffffffffu;// TEXTUREFACTOR
        for (int s = 0; s < 8; s++) {
            st->tss[s][1] = (s == 0) ? 4 : 1; // COLOROP = MODULATE / DISABLE
            st->tss[s][2] = 2; // COLORARG1 = TEXTURE
            st->tss[s][3] = 0; // COLORARG2 = DIFFUSE
            st->tss[s][4] = (s == 0) ? 4 : 1; // ALPHAOP = MODULATE / DISABLE
            st->tss[s][5] = 2; // ALPHAARG1 = TEXTURE
            st->tss[s][6] = 0; // ALPHAARG2 = DIFFUSE
            st->samp[s][1] = 1; // ADDRESSU = WRAP
            st->samp[s][2] = 1; // ADDRESSV = WRAP
        }
        pg->d3d9 = st;
    }
    return st;
}

void pg50_d3d9_destroy(DD2Process* process) {
    PG50State* pg = (PG50State*)process->pg50_state;
    if (!pg || !pg->d3d9)
        return;
    free(pg->d3d9);
    pg->d3d9 = NULL;
}

const Surface* pg50_d3d9_primary_surface(DD2Process* process) {
    PG50State* pg = (PG50State*)process->pg50_state;
    if (!pg || !pg->d3d9)
        return NULL;
    D3D9State* st = (D3D9State*)pg->d3d9;
    if (st->bb_idx >= st->tex_count || !st->textures[st->bb_idx].active)
        return NULL;
    return &st->textures[st->bb_idx].surface_view;
}

static uint32_t alloc_tex(DD2Process* process, D3D9State* st, uint32_t w, uint32_t h,
                          uint32_t fmt, uint32_t usage, uint32_t pool) {
    if (!w) w = 1;
    if (!h) h = 1;
    uint32_t bpp = fmt_bpp(fmt);
    uint32_t pitch = (w * bpp + 3u) & ~3u;
    uint32_t bytes = pitch * h;

    uint32_t idx = st->tex_count;
    uint32_t fallback = st->tex_count;
    for (uint32_t i = 1; i < st->tex_count; i++) {
        D3D9Tex* t = &st->textures[i];
        if (!t->active && t->capacity >= bytes) {
            if (fallback == st->tex_count || t->capacity < st->textures[fallback].capacity)
                fallback = i;
            if (t->capacity <= bytes * 2u &&
                (idx == st->tex_count || t->capacity < st->textures[idx].capacity))
                idx = i;
        }
    }
    if (idx == st->tex_count &&
        (st->tex_count >= D3D9_MAX_TEXTURES || bytes > D3D9_PIXEL_LIMIT - st->next_pixel)) {
        idx = fallback;
    }
    if (idx == st->tex_count) {
        if (idx >= D3D9_MAX_TEXTURES || bytes > D3D9_PIXEL_LIMIT - st->next_pixel)
            recomp_unimplemented(&process->cpu, idx, "d3d9 texture arena full");
        st->tex_count++;
        D3D9Tex* t = &st->textures[idx];
        memset(t, 0, sizeof(*t));
        t->pixels = st->next_pixel;
        t->capacity = bytes;
        st->next_pixel = (st->next_pixel + bytes + 15u) & ~15u;
    } else {
        uint32_t pix = st->textures[idx].pixels;
        uint32_t cap = st->textures[idx].capacity;
        memset(&st->textures[idx], 0, sizeof(D3D9Tex));
        st->textures[idx].pixels = pix;
        st->textures[idx].capacity = cap;
        memset(process->cpu.mem + pix, 0, bytes);
    }

    D3D9Tex* t = &st->textures[idx];
    t->active = true;
    t->refs = 1;
    t->width = w;
    t->height = h;
    t->format = fmt;
    t->usage = usage;
    t->pool = pool;
    t->pitch = pitch;
    t->is_cursor = process->last_asset_is_cursor;
    t->is_grab_cursor = process->last_asset_is_grab_cursor;
    t->is_textfield = process->last_asset_is_textfield;
    process->last_asset_is_cursor = false;
    process->last_asset_is_grab_cursor = false;
    process->last_asset_is_textfield = false;
    t->surface_view.width = w;
    t->surface_view.height = h;
    t->surface_view.pixels = t->pixels;
    t->surface_view.refs = 1;
    t->surface_view.alpha = (fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_A4R4G4B4 || fmt == D3DFMT_A1R5G5B5 || fmt == D3DFMT_A8);

    mem_wr32(process->cpu.mem, D3D9_TEX_OBJS + 4 * idx, D3D9_VT_TEX);
    mem_wr32(process->cpu.mem, D3D9_SURF_OBJS + 4 * idx, D3D9_VT_SURF);
    return idx;
}

static D3D9Tex* lookup_tex_obj(D3D9State* st, uint32_t va) {
    if (va < D3D9_TEX_OBJS) return NULL;
    uint32_t off = va - D3D9_TEX_OBJS;
    if ((off & 3u) || (off >> 2) >= st->tex_count) return NULL;
    D3D9Tex* t = &st->textures[off >> 2];
    return t->active ? t : NULL;
}

static D3D9Tex* lookup_surf_obj(D3D9State* st, uint32_t va, uint32_t* out_idx) {
    if (va < D3D9_SURF_OBJS) return NULL;
    uint32_t off = va - D3D9_SURF_OBJS;
    if ((off & 3u) || (off >> 2) >= st->tex_count) return NULL;
    uint32_t idx = off >> 2;
    D3D9Tex* t = &st->textures[idx];
    if (!t->active) return NULL;
    if (out_idx) *out_idx = idx;
    return t;
}

static inline uint32_t sample_texel(const uint8_t* mem, const D3D9Tex* tex, int tx, int ty, uint32_t addr_u, uint32_t addr_v) {
    int w = (int)tex->width, h = (int)tex->height;
    if (addr_u == 3) { // CLAMP
        if (tx < 0) tx = 0; else if (tx >= w) tx = w - 1;
    } else {
        tx %= w; if (tx < 0) tx += w;
    }
    if (addr_v == 3) {
        if (ty < 0) ty = 0; else if (ty >= h) ty = h - 1;
    } else {
        ty %= h; if (ty < 0) ty += h;
    }
    uint32_t addr = tex->pixels + (uint32_t)ty * tex->pitch;
    switch (tex->format) {
    case D3DFMT_A8R8G8B8:
        return mem_rd32(mem, addr + (uint32_t)tx * 4u);
    case D3DFMT_X8R8G8B8:
        return mem_rd32(mem, addr + (uint32_t)tx * 4u) | 0xff000000u;
    case D3DFMT_R5G6B5: {
        uint16_t p = mem_rd16(mem, addr + (uint32_t)tx * 2u);
        uint32_t r = ((p >> 11) & 31u) * 255u / 31u;
        uint32_t g = ((p >> 5) & 63u) * 255u / 63u;
        uint32_t b = (p & 31u) * 255u / 31u;
        return 0xff000000u | (r << 16) | (g << 8) | b;
    }
    case D3DFMT_A4R4G4B4: {
        uint16_t p = mem_rd16(mem, addr + (uint32_t)tx * 2u);
        uint32_t a = ((p >> 12) & 15u) * 17u;
        uint32_t r = ((p >> 8) & 15u) * 17u;
        uint32_t g = ((p >> 4) & 15u) * 17u;
        uint32_t b = (p & 15u) * 17u;
        return (a << 24) | (r << 16) | (g << 8) | b;
    }
    case D3DFMT_A1R5G5B5: {
        uint16_t p = mem_rd16(mem, addr + (uint32_t)tx * 2u);
        uint32_t a = (p & 0x8000u) ? 255u : 0u;
        uint32_t r = ((p >> 10) & 31u) * 255u / 31u;
        uint32_t g = ((p >> 5) & 31u) * 255u / 31u;
        uint32_t b = (p & 31u) * 255u / 31u;
        return (a << 24) | (r << 16) | (g << 8) | b;
    }
    case D3DFMT_A8:
        return ((uint32_t)mem[addr + (uint32_t)tx] << 24) | 0x00ffffffu;
    case D3DFMT_L8: {
        uint32_t l = mem[addr + (uint32_t)tx];
        return 0xff000000u | (l << 16) | (l << 8) | l;
    }
    default:
        return mem_rd32(mem, addr + (uint32_t)tx * 4u);
    }
}

static inline uint32_t d3d9_div255(uint32_t x) {
    uint32_t t = x + 128u;
    return (t + (t >> 8)) >> 8;
}

static inline uint32_t mul_argb(uint32_t a, uint32_t b) {
    if (b == 0xffffffffu) return a;
    if (a == 0xffffffffu) return b;
    uint32_t ca = d3d9_div255(((a >> 24) & 255u) * ((b >> 24) & 255u));
    uint32_t cr = d3d9_div255(((a >> 16) & 255u) * ((b >> 16) & 255u));
    uint32_t cg = d3d9_div255(((a >> 8) & 255u) * ((b >> 8) & 255u));
    uint32_t cb = d3d9_div255((a & 255u) * (b & 255u));
    return (ca << 24) | (cr << 16) | (cg << 8) | cb;
}

static inline uint32_t blend_pixel(uint32_t dst, uint32_t src, uint32_t sb, uint32_t db) {
    uint32_t sa = src >> 24;
    // Fast common path: SRCALPHA / INVSRCALPHA (5 / 6)
    if (sb == 5 && db == 6) {
        if (sa == 0) return dst;
        if (sa == 255) return src;
        uint32_t inv = 255u - sa;
        uint32_t rb = (src & 0x00ff00ffu) * sa + (dst & 0x00ff00ffu) * inv + 0x00800080u;
        rb = ((rb + ((rb >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
        uint32_t g  = (src & 0x0000ff00u) * sa + (dst & 0x0000ff00u) * inv + 0x00008000u;
        g = ((g + (g >> 8)) >> 8) & 0x0000ff00u;
        uint32_t da = sa + d3d9_div255((dst >> 24) * inv);
        if (da > 255u) da = 255u;
        return (da << 24) | rb | g;
    }
    // Additive: SRCALPHA / ONE (5 / 2)
    if (sb == 5 && db == 2) {
        if (sa == 0) return dst;
        uint32_t r = ((dst >> 16) & 255u) + d3d9_div255(((src >> 16) & 255u) * sa);
        uint32_t g = ((dst >> 8) & 255u) + d3d9_div255(((src >> 8) & 255u) * sa);
        uint32_t b = (dst & 255u) + d3d9_div255((src & 255u) * sa);
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
        return 0xff000000u | (r << 16) | (g << 8) | b;
    }
    // ONE / INVSRCALPHA (2 / 6 — premultiplied alpha)
    if (sb == 2 && db == 6) {
        if (sa == 0) return src;
        if (sa == 255) return 0xff000000u | (src & 0x00ffffffu);
        uint32_t inv = 255u - sa;
        uint32_t r = ((src >> 16) & 255u) + d3d9_div255(((dst >> 16) & 255u) * inv);
        uint32_t g = ((src >> 8) & 255u) + d3d9_div255(((dst >> 8) & 255u) * inv);
        uint32_t b = (src & 255u) + d3d9_div255((dst & 255u) * inv);
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
        return 0xff000000u | (r << 16) | (g << 8) | b;
    }
    // ONE / ONE (2 / 2)
    if (sb == 2 && db == 2) {
        uint32_t r = ((dst >> 16) & 255u) + ((src >> 16) & 255u);
        uint32_t g = ((dst >> 8) & 255u) + ((src >> 8) & 255u);
        uint32_t b = (dst & 255u) + (src & 255u);
        if (r > 255u) r = 255u;
        if (g > 255u) g = 255u;
        if (b > 255u) b = 255u;
        return 0xff000000u | (r << 16) | (g << 8) | b;
    }
    // General fallback
    uint32_t sr = (src >> 16) & 255u, sg = (src >> 8) & 255u, sbl = src & 255u;
    uint32_t da = (dst >> 24) & 255u, dr = (dst >> 16) & 255u, dg = (dst >> 8) & 255u, dbl = dst & 255u;
    uint32_t fr = 255u, fg = 255u, fb = 255u;
    switch (sb) {
    case 1: fr = fg = fb = 0; break;
    case 2: fr = fg = fb = 255; break;
    case 3: fr = sr; fg = sg; fb = sbl; break;
    case 4: fr = 255 - sr; fg = 255 - sg; fb = 255 - sbl; break;
    case 5: fr = fg = fb = sa; break;
    case 6: fr = fg = fb = 255 - sa; break;
    case 7: fr = fg = fb = da; break;
    case 8: fr = fg = fb = 255 - da; break;
    case 9: fr = dr; fg = dg; fb = dbl; break;
    case 10: fr = 255 - dr; fg = 255 - dg; fb = 255 - dbl; break;
    default: fr = fg = fb = sa; break;
    }
    uint32_t br = 0, bg = 0, bb = 0;
    switch (db) {
    case 1: br = bg = bb = 0; break;
    case 2: br = bg = bb = 255; break;
    case 3: br = sr; bg = sg; bb = sbl; break;
    case 4: br = 255 - sr; bg = 255 - sg; bb = 255 - sbl; break;
    case 5: br = bg = bb = sa; break;
    case 6: br = bg = bb = 255 - sa; break;
    case 7: br = bg = bb = da; break;
    case 8: br = bg = bb = 255 - da; break;
    case 9: br = dr; bg = dg; bb = dbl; break;
    case 10: br = 255 - dr; bg = 255 - dg; bb = 255 - dbl; break;
    default: br = bg = bb = 255 - sa; break;
    }
    uint32_t or_ = d3d9_div255(sr * fr + dr * br);
    uint32_t og_ = d3d9_div255(sg * fg + dg * bg);
    uint32_t ob_ = d3d9_div255(sbl * fb + dbl * bb);
    if (or_ > 255u) or_ = 255u;
    if (og_ > 255u) og_ = 255u;
    if (ob_ > 255u) ob_ = 255u;
    return 0xff000000u | (or_ << 16) | (og_ << 8) | ob_;
}

typedef struct {
    float x, y, u, v;
    uint32_t diffuse;
} Vert2D;

static void mat_mul(float out[16], const float a[16], const float b[16]) {
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] +
                             a[r * 4 + 2] * b[2 * 4 + c] + a[r * 4 + 3] * b[3 * 4 + c];
        }
    }
}

static Vert2D decode_vertex(const uint8_t* mem, uint32_t addr, uint32_t fvf, const D3D9State* st, const float wvp[16]) {
    Vert2D v = {0, 0, 0, 0, 0xffffffffu};
    uint32_t off = 0;
    uint32_t pos = fvf & 0x0eu;
    float x = mem_rd_f32(mem, addr + 0);
    float y = mem_rd_f32(mem, addr + 4);
    float z = mem_rd_f32(mem, addr + 8);
    if (pos == 0x04u) { // D3DFVF_XYZRHW
        v.x = x;
        v.y = y;
        off = 16;
    } else { // D3DFVF_XYZ (0x02)
        float cx = x * wvp[0] + y * wvp[4] + z * wvp[8] + wvp[12];
        float cy = x * wvp[1] + y * wvp[5] + z * wvp[9] + wvp[13];
        float cw = x * wvp[3] + y * wvp[7] + z * wvp[11] + wvp[15];
        if (fabsf(cw) > 1e-6f) {
            cx /= cw;
            cy /= cw;
        }
        v.x = (float)st->vp_x + (cx + 1.0f) * 0.5f * (float)st->vp_w;
        v.y = (float)st->vp_y + (1.0f - cy) * 0.5f * (float)st->vp_h;
        off = 12;
        if (pos == 0x06u) off += 4;
        else if (pos == 0x08u) off += 8;
        else if (pos == 0x0au) off += 12;
        else if (pos == 0x0cu) off += 16;
    }
    if (fvf & 0x10u) off += 12; // NORMAL
    if (fvf & 0x20u) off += 4;  // PSIZE
    if (fvf & 0x40u) { // DIFFUSE
        v.diffuse = mem_rd32(mem, addr + off);
        off += 4;
    }
    if (fvf & 0x80u) off += 4; // SPECULAR
    uint32_t tex_cnt = (fvf >> 8) & 0xfu;
    if (tex_cnt >= 1) {
        v.u = mem_rd_f32(mem, addr + off);
        v.v = mem_rd_f32(mem, addr + off + 4);
    }
    return v;
}

static void get_clip_bounds(const D3D9State* st, const D3D9Tex* rt, int* x0, int* y0, int* x1, int* y1) {
    int rx0 = (int)st->vp_x;
    int ry0 = (int)st->vp_y;
    int rx1 = (int)(st->vp_x + st->vp_w);
    int ry1 = (int)(st->vp_y + st->vp_h);
    if (rx0 < 0) rx0 = 0;
    if (ry0 < 0) ry0 = 0;
    if (rx1 > (int)rt->width) rx1 = (int)rt->width;
    if (ry1 > (int)rt->height) ry1 = (int)rt->height;
    if (st->rs[174]) { // SCISSORTESTENABLE
        if (st->sc_x0 > rx0) rx0 = st->sc_x0;
        if (st->sc_y0 > ry0) ry0 = st->sc_y0;
        if (st->sc_x1 < rx1) rx1 = st->sc_x1;
        if (st->sc_y1 < ry1) ry1 = st->sc_y1;
    }
    *x0 = rx0; *y0 = ry0; *x1 = rx1; *y1 = ry1;
}

static void raster_triangle(DD2Process* process, D3D9State* st, D3D9Tex* rt, const D3D9Tex* tex,
                            Vert2D v0, Vert2D v1, Vert2D v2) {
    int cx0, cy0, cx1, cy1;
    get_clip_bounds(st, rt, &cx0, &cy0, &cx1, &cy1);
    if (cx0 >= cx1 || cy0 >= cy1)
        return;

    float minxf = fminf(v0.x, fminf(v1.x, v2.x));
    float maxxf = fmaxf(v0.x, fmaxf(v1.x, v2.x));
    float minyf = fminf(v0.y, fminf(v1.y, v2.y));
    float maxyf = fmaxf(v0.y, fmaxf(v1.y, v2.y));
    int x0 = (int)floorf(minxf);
    int y0 = (int)floorf(minyf);
    int x1 = (int)ceilf(maxxf);
    int y1 = (int)ceilf(maxyf);
    if (x0 < cx0) x0 = cx0;
    if (y0 < cy0) y0 = cy0;
    if (x1 > cx1) x1 = cx1;
    if (y1 > cy1) y1 = cy1;
    if (x0 >= x1 || y0 >= y1)
        return;

    float area = (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    if (fabsf(area) < 1e-4f)
        return;
    float inv_area = 1.0f / area;
    bool blend = st->rs[27] != 0;
    uint32_t sb = st->rs[19], db = st->rs[20];
    bool atest = st->rs[15] != 0;
    uint32_t aref = st->rs[24] & 255u;
    uint32_t addr_u = st->samp[0][1], addr_v = st->samp[0][2];
    uint32_t colorop = st->tss[0][1];
    uint32_t alphaop = st->tss[0][4];
    bool use_tex = (tex != NULL) && (colorop != 1);
    bool flat_diffuse = (v0.diffuse == v1.diffuse && v1.diffuse == v2.diffuse);
    uint8_t* mem = process->cpu.mem;

    float c0a = (float)((v0.diffuse >> 24) & 255u), c0r = (float)((v0.diffuse >> 16) & 255u),
          c0g = (float)((v0.diffuse >> 8) & 255u), c0b = (float)(v0.diffuse & 255u);
    float c1a = (float)((v1.diffuse >> 24) & 255u), c1r = (float)((v1.diffuse >> 16) & 255u),
          c1g = (float)((v1.diffuse >> 8) & 255u), c1b = (float)(v1.diffuse & 255u);
    float c2a = (float)((v2.diffuse >> 24) & 255u), c2r = (float)((v2.diffuse >> 16) & 255u),
          c2g = (float)((v2.diffuse >> 8) & 255u), c2b = (float)(v2.diffuse & 255u);

    float tw = use_tex ? (float)tex->width : 0.0f;
    float th = use_tex ? (float)tex->height : 0.0f;

    for (int y = y0; y < y1; y++) {
        float py = (float)y + 0.5f;
        uint32_t row_va = rt->pixels + (uint32_t)y * rt->pitch;
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f;
            float w0 = ((v1.x - px) * (v2.y - py) - (v2.x - px) * (v1.y - py)) * inv_area;
            float w1 = ((v2.x - px) * (v0.y - py) - (v0.x - px) * (v2.y - py)) * inv_area;
            float w2 = 1.0f - w0 - w1;
            if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f)
                continue;

            uint32_t diff = v0.diffuse;
            if (!flat_diffuse) {
                int da = (int)(w0 * c0a + w1 * c1a + w2 * c2a + 0.5f);
                int dr = (int)(w0 * c0r + w1 * c1r + w2 * c2r + 0.5f);
                int dg = (int)(w0 * c0g + w1 * c1g + w2 * c2g + 0.5f);
                int db_ = (int)(w0 * c0b + w1 * c1b + w2 * c2b + 0.5f);
                if (da < 0) da = 0; else if (da > 255) da = 255;
                if (dr < 0) dr = 0; else if (dr > 255) dr = 255;
                if (dg < 0) dg = 0; else if (dg > 255) dg = 255;
                if (db_ < 0) db_ = 0; else if (db_ > 255) db_ = 255;
                diff = ((uint32_t)da << 24) | ((uint32_t)dr << 16) | ((uint32_t)dg << 8) | (uint32_t)db_;
            }

            uint32_t src = diff;
            if (use_tex) {
                float u = w0 * v0.u + w1 * v1.u + w2 * v2.u;
                float vv = w0 * v0.v + w1 * v1.v + w2 * v2.v;
                int tx = (int)floorf(u * tw);
                int ty = (int)floorf(vv * th);
                uint32_t tc = sample_texel(mem, tex, tx, ty, addr_u, addr_v);
                if (colorop == 2) { // SELECTARG1
                    uint32_t c_rgb = (st->tss[0][2] == 0) ? diff : tc;
                    uint32_t c_a = (alphaop == 2) ? ((st->tss[0][5] == 0) ? diff : tc)
                                                  : mul_argb(tc, diff);
                    src = (c_a & 0xff000000u) | (c_rgb & 0x00ffffffu);
                } else {
                    src = mul_argb(tc, diff);
                }
            }
            if (atest && ((src >> 24) <= aref))
                continue;
            uint32_t dst_addr = row_va + (uint32_t)x * 4u;
            if (blend) {
                uint32_t dst = mem_rd32(mem, dst_addr);
                mem_wr32(mem, dst_addr, blend_pixel(dst, src, sb, db));
            } else {
                mem_wr32(mem, dst_addr, src);
            }
        }
    }
}

static bool try_fast_quad(DD2Process* process, D3D9State* st, D3D9Tex* rt, const D3D9Tex* tex,
                          const Vert2D q[4]) {
    // Detect axis-aligned 2D screen quad (all Playground sprites & text glyphs!)
    if (q[0].diffuse != q[1].diffuse || q[1].diffuse != q[2].diffuse || q[2].diffuse != q[3].diffuse)
        return false;
    float minx = fminf(fminf(q[0].x, q[1].x), fminf(q[2].x, q[3].x));
    float maxx = fmaxf(fmaxf(q[0].x, q[1].x), fmaxf(q[2].x, q[3].x));
    float miny = fminf(fminf(q[0].y, q[1].y), fminf(q[2].y, q[3].y));
    float maxy = fmaxf(fmaxf(q[0].y, q[1].y), fmaxf(q[2].y, q[3].y));
    if (maxx - minx < 0.5f || maxy - miny < 0.5f)
        return true; // Degenerate quad
    for (int i = 0; i < 4; i++) {
        bool x_ok = fabsf(q[i].x - minx) < 0.05f || fabsf(q[i].x - maxx) < 0.05f;
        bool y_ok = fabsf(q[i].y - miny) < 0.05f || fabsf(q[i].y - maxy) < 0.05f;
        if (!x_ok || !y_ok)
            return false;
    }
    // Find U/V at (minx,miny) and (maxx,maxy)
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
    bool got_tl = false, got_br = false;
    for (int i = 0; i < 4; i++) {
        if (fabsf(q[i].x - minx) < 0.05f && fabsf(q[i].y - miny) < 0.05f) { u0 = q[i].u; v0 = q[i].v; got_tl = true; }
        if (fabsf(q[i].x - maxx) < 0.05f && fabsf(q[i].y - maxy) < 0.05f) { u1 = q[i].u; v1 = q[i].v; got_br = true; }
    }
    if (!got_tl || !got_br)
        return false;
    // Verify U varies only with X and V varies only with Y (no 90-degree UV rotation)
    for (int i = 0; i < 4; i++) {
        float eu = (fabsf(q[i].x - minx) < 0.05f) ? u0 : u1;
        float ev = (fabsf(q[i].y - miny) < 0.05f) ? v0 : v1;
        if (fabsf(q[i].u - eu) > 1e-3f || fabsf(q[i].v - ev) > 1e-3f)
            return false;
    }

    int cx0, cy0, cx1, cy1;
    get_clip_bounds(st, rt, &cx0, &cy0, &cx1, &cy1);
    int x0 = (int)floorf(minx + 0.5f), y0 = (int)floorf(miny + 0.5f);
    int x1 = (int)floorf(maxx + 0.5f), y1 = (int)floorf(maxy + 0.5f);
    if (x0 < cx0) x0 = cx0;
    if (y0 < cy0) y0 = cy0;
    if (x1 > cx1) x1 = cx1;
    if (y1 > cy1) y1 = cy1;
    if (x0 >= x1 || y0 >= y1)
        return true;

    bool blend = st->rs[27] != 0;
    uint32_t sb = st->rs[19], db = st->rs[20];
    bool atest = st->rs[15] != 0;
    uint32_t aref = st->rs[24] & 255u;
    uint32_t colorop = st->tss[0][1];
    uint32_t alphaop = st->tss[0][4];
    bool use_tex = (tex != NULL) && (colorop != 1);
    uint32_t diff = q[0].diffuse;
    uint8_t* mem = process->cpu.mem;

    // Record textfield screen rect for Android auto-IME
    if (use_tex && tex->is_textfield && st->rt_idx == st->bb_idx) {
        process->frame_saw_textfield = true;
        if (process->frame_tf_count < DD2_MAX_TEXTFIELDS && (x1 - x0) >= 60 && (y1 - y0) >= 16) {
            DD2Rect* r = &process->frame_tf_rects[process->frame_tf_count++];
            r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1;
        }
    }
    if (use_tex && tex->is_grab_cursor)
        st->frame_saw_grab = true;
    if (use_tex && tex->is_cursor && process->hide_cursor)
        return true;

    if (!use_tex) {
        if (atest && ((diff >> 24) <= aref)) return true;
        for (int y = y0; y < y1; y++) {
            uint32_t row_va = rt->pixels + (uint32_t)y * rt->pitch;
            for (int x = x0; x < x1; x++) {
                uint32_t dst_addr = row_va + (uint32_t)x * 4u;
                if (blend) {
                    uint32_t dst = mem_rd32(mem, dst_addr);
                    mem_wr32(mem, dst_addr, blend_pixel(dst, diff, sb, db));
                } else {
                    mem_wr32(mem, dst_addr, diff);
                }
            }
        }
        return true;
    }

    float inv_w = 1.0f / (maxx - minx);
    float inv_h = 1.0f / (maxy - miny);
    float tw = (float)tex->width;
    float th = (float)tex->height;
    float du = (u1 - u0) * inv_w * tw;
    float dv = (v1 - v0) * inv_h * th;
    uint32_t addr_u = st->samp[0][1], addr_v = st->samp[0][2];
    bool fast_argb = (tex->format == D3DFMT_A8R8G8B8 || tex->format == D3DFMT_X8R8G8B8) &&
                     colorop != 2 && alphaop != 2;
    uint32_t alpha_or = (tex->format == D3DFMT_X8R8G8B8) ? 0xff000000u : 0u;
    int tex_w = (int)tex->width, tex_h = (int)tex->height;

    for (int y = y0; y < y1; y++) {
        float fy = (v0 * th) + ((float)y + 0.5f - miny) * dv;
        int ty = (int)floorf(fy);
        if (addr_v == 3) { if (ty < 0) ty = 0; else if (ty >= tex_h) ty = tex_h - 1; }
        else { ty %= tex_h; if (ty < 0) ty += tex_h; }
        uint32_t src_row = tex->pixels + (uint32_t)ty * tex->pitch;
        uint32_t dst_row = rt->pixels + (uint32_t)y * rt->pitch;
        float fx = (u0 * tw) + ((float)x0 + 0.5f - minx) * du;

        for (int x = x0; x < x1; x++, fx += du) {
            int tx = (int)floorf(fx);
            uint32_t tc;
            if (fast_argb) {
                if (addr_u == 3) { if (tx < 0) tx = 0; else if (tx >= tex_w) tx = tex_w - 1; }
                else { tx %= tex_w; if (tx < 0) tx += tex_w; }
                tc = mem_rd32(mem, src_row + (uint32_t)tx * 4u) | alpha_or;
            } else {
                tc = sample_texel(mem, tex, tx, ty, addr_u, addr_v);
            }
            uint32_t src;
            if (colorop == 2) {
                uint32_t c_rgb = (st->tss[0][2] == 0) ? diff : tc;
                uint32_t c_a = (alphaop == 2) ? ((st->tss[0][5] == 0) ? diff : tc) : mul_argb(tc, diff);
                src = (c_a & 0xff000000u) | (c_rgb & 0x00ffffffu);
            } else {
                src = mul_argb(tc, diff);
            }
            if (atest && ((src >> 24) <= aref))
                continue;
            uint32_t dst_addr = dst_row + (uint32_t)x * 4u;
            if (blend) {
                uint32_t dst = mem_rd32(mem, dst_addr);
                mem_wr32(mem, dst_addr, blend_pixel(dst, src, sb, db));
            } else {
                mem_wr32(mem, dst_addr, src);
            }
        }
    }
    return true;
}

static void raster_line(DD2Process* process, D3D9State* st, D3D9Tex* rt, Vert2D v0, Vert2D v1) {
    int cx0, cy0, cx1, cy1;
    get_clip_bounds(st, rt, &cx0, &cy0, &cx1, &cy1);
    if (cx0 >= cx1 || cy0 >= cy1)
        return;

    bool blend = st->rs[27] != 0;
    uint32_t sb = st->rs[19], db = st->rs[20];
    uint8_t* mem = process->cpu.mem;

    // Fast path for horizontal font/UI spans (y0 == y1)
    if (fabsf(v0.y - v1.y) < 0.25f) {
        int y = (int)floorf(v0.y);
        if (y < cy0 || y >= cy1)
            return;
        float fx0 = v0.x, fx1 = v1.x;
        uint32_t c0 = v0.diffuse, c1 = v1.diffuse;
        if (fx0 > fx1) {
            float tf = fx0; fx0 = fx1; fx1 = tf;
            uint32_t tc = c0; c0 = c1; c1 = tc;
        }
        int x0 = (int)floorf(fx0);
        int x1 = (int)ceilf(fx1);
        if (x1 <= x0) x1 = x0 + 1;
        if (x0 < cx0) x0 = cx0;
        if (x1 > cx1) x1 = cx1;
        uint32_t row_va = rt->pixels + (uint32_t)y * rt->pitch;
        if (c0 == c1) {
            for (int x = x0; x < x1; x++) {
                uint32_t dst_addr = row_va + (uint32_t)x * 4u;
                if (blend)
                    mem_wr32(mem, dst_addr, blend_pixel(mem_rd32(mem, dst_addr), c0, sb, db));
                else
                    mem_wr32(mem, dst_addr, c0);
            }
        } else {
            float inv = 1.0f / fmaxf(1.0f, fx1 - fx0);
            float a0 = (float)((c0 >> 24) & 255u), r0 = (float)((c0 >> 16) & 255u),
                  g0 = (float)((c0 >> 8) & 255u), b0 = (float)(c0 & 255u);
            float a1 = (float)((c1 >> 24) & 255u), r1 = (float)((c1 >> 16) & 255u),
                  g1 = (float)((c1 >> 8) & 255u), b1 = (float)(c1 & 255u);
            for (int x = x0; x < x1; x++) {
                float t = ((float)x + 0.5f - fx0) * inv;
                if (t < 0.0f) t = 0.0f; else if (t > 1.0f) t = 1.0f;
                uint32_t ca = (uint32_t)(a0 + (a1 - a0) * t + 0.5f);
                uint32_t cr = (uint32_t)(r0 + (r1 - r0) * t + 0.5f);
                uint32_t cg = (uint32_t)(g0 + (g1 - g0) * t + 0.5f);
                uint32_t cb = (uint32_t)(b0 + (b1 - b0) * t + 0.5f);
                uint32_t src = (ca << 24) | (cr << 16) | (cg << 8) | cb;
                uint32_t dst_addr = row_va + (uint32_t)x * 4u;
                if (blend)
                    mem_wr32(mem, dst_addr, blend_pixel(mem_rd32(mem, dst_addr), src, sb, db));
                else
                    mem_wr32(mem, dst_addr, src);
            }
        }
        return;
    }

    // General DDA line
    float dx = v1.x - v0.x, dy = v1.y - v0.y;
    int steps = (int)ceilf(fmaxf(fabsf(dx), fabsf(dy)));
    if (steps < 1) steps = 1;
    float sx = dx / (float)steps, sy = dy / (float)steps;
    float px = v0.x, py = v0.y;
    for (int i = 0; i <= steps; i++, px += sx, py += sy) {
        int x = (int)floorf(px), y = (int)floorf(py);
        if (x < cx0 || x >= cx1 || y < cy0 || y >= cy1)
            continue;
        uint32_t dst_addr = rt->pixels + (uint32_t)y * rt->pitch + (uint32_t)x * 4u;
        if (blend)
            mem_wr32(mem, dst_addr, blend_pixel(mem_rd32(mem, dst_addr), v0.diffuse, sb, db));
        else
            mem_wr32(mem, dst_addr, v0.diffuse);
    }
}

static void draw_primitives(DD2Process* process, D3D9State* st, uint32_t prim_type,
                            uint32_t prim_count, uint32_t vb_va, uint32_t stride,
                            const uint8_t* idx_ptr, bool idx32, int32_t base_vertex) {
    if (st->rt_idx >= st->tex_count || !st->textures[st->rt_idx].active || !prim_count || !vb_va || !stride)
        return;
    D3D9Tex* rt = &st->textures[st->rt_idx];
    const D3D9Tex* tex = lookup_tex_obj(st, st->bound_tex[0]);
    if (tex && tex->is_grab_cursor)
        st->frame_saw_grab = true;
    if (tex && tex->is_cursor && process->hide_cursor)
        return;

    float wv[16], wvp[16];
    mat_mul(wv, st->mat_world, st->mat_view);
    mat_mul(wvp, wv, st->mat_proj);
    const uint8_t* mem = process->cpu.mem;

    #define FETCH_VERT(vi) \
        decode_vertex(mem, vb_va + (uint32_t)((int32_t)(idx_ptr ? (idx32 ? (int32_t)mem_rd32(idx_ptr, (vi) * 4u) : (int32_t)mem_rd16(idx_ptr, (vi) * 2u)) : (int32_t)(vi)) + base_vertex) * stride, st->fvf, st, wvp)

    if (prim_type == 2) { // D3DPT_LINELIST (vector/FreeType glyph spans & UI lines)
        for (uint32_t p = 0; p < prim_count; p++) {
            Vert2D v0 = FETCH_VERT(p * 2 + 0), v1 = FETCH_VERT(p * 2 + 1);
            raster_line(process, st, rt, v0, v1);
        }
    } else if (prim_type == 3) { // D3DPT_LINESTRIP
        for (uint32_t p = 0; p < prim_count; p++) {
            Vert2D v0 = FETCH_VERT(p), v1 = FETCH_VERT(p + 1);
            raster_line(process, st, rt, v0, v1);
        }
    } else if (prim_type == 4) { // D3DPT_TRIANGLELIST
        uint32_t p = 0;
        while (p < prim_count) {
            if (p + 1 < prim_count) {
                Vert2D a0 = FETCH_VERT(p * 3 + 0), a1 = FETCH_VERT(p * 3 + 1), a2 = FETCH_VERT(p * 3 + 2);
                Vert2D b0 = FETCH_VERT(p * 3 + 3), b1 = FETCH_VERT(p * 3 + 4), b2 = FETCH_VERT(p * 3 + 5);
                // Check if two consecutive triangles form a 4-vertex quad (shares 2 vertices)
                Vert2D quad[4] = {a0, a1, a2, b0};
                int uniq = 3;
                Vert2D bs[3] = {b0, b1, b2};
                for (int k = 0; k < 3; k++) {
                    bool dup = false;
                    for (int j = 0; j < 3; j++) {
                        if (fabsf(bs[k].x - quad[j].x) < 0.05f && fabsf(bs[k].y - quad[j].y) < 0.05f) { dup = true; break; }
                    }
                    if (!dup && uniq < 4) quad[uniq++] = bs[k];
                }
                if (uniq == 4 && try_fast_quad(process, st, rt, tex, quad)) {
                    p += 2;
                    continue;
                }
            }
            Vert2D v0 = FETCH_VERT(p * 3 + 0), v1 = FETCH_VERT(p * 3 + 1), v2 = FETCH_VERT(p * 3 + 2);
            raster_triangle(process, st, rt, tex, v0, v1, v2);
            p++;
        }
    } else if (prim_type == 5) { // D3DPT_TRIANGLESTRIP
        if (prim_count == 2) {
            Vert2D quad[4] = {FETCH_VERT(0), FETCH_VERT(1), FETCH_VERT(2), FETCH_VERT(3)};
            if (try_fast_quad(process, st, rt, tex, quad))
                return;
        }
        for (uint32_t p = 0; p < prim_count; p++) {
            Vert2D v0 = FETCH_VERT(p), v1 = FETCH_VERT(p + 1), v2 = FETCH_VERT(p + 2);
            raster_triangle(process, st, rt, tex, v0, v1, v2);
        }
    } else if (prim_type == 6) { // D3DPT_TRIANGLEFAN
        if (prim_count == 2) {
            Vert2D quad[4] = {FETCH_VERT(0), FETCH_VERT(1), FETCH_VERT(2), FETCH_VERT(3)};
            if (try_fast_quad(process, st, rt, tex, quad))
                return;
        }
        Vert2D v0 = FETCH_VERT(0);
        for (uint32_t p = 0; p < prim_count; p++) {
            Vert2D v1 = FETCH_VERT(p + 1), v2 = FETCH_VERT(p + 2);
            raster_triangle(process, st, rt, tex, v0, v1, v2);
        }
    }
    #undef FETCH_VERT
}

static void fill_d3dcaps9(uint8_t* mem, uint32_t addr) {
    memset(mem + addr, 0, 304);
    mem_wr32(mem, addr + 0, 1);           // DeviceType = D3DDEVTYPE_HAL
    mem_wr32(mem, addr + 4, 0);           // AdapterOrdinal
    mem_wr32(mem, addr + 8, 0x00020000u); // Caps = READ_SCANLINE
    mem_wr32(mem, addr + 12, 0x20020000u);// Caps2 = DYNAMICTEXTURES | FULLSCREENGAMMA
    mem_wr32(mem, addr + 16, 0x00000180u);// Caps3
    mem_wr32(mem, addr + 20, 0x80000001u);// PresentationIntervals = IMMEDIATE | ONE
    mem_wr32(mem, addr + 24, 0x00000001u);// CursorCaps = COLOR
    mem_wr32(mem, addr + 28, 0x001b0000u);// DevCaps = HWTRANSFORMANDLIGHT | DRAWPRIMITIVES2EX | TEXTURENONLOCALVIDMEM
    mem_wr32(mem, addr + 32, 0x000000f7u);// PrimitiveMiscCaps
    mem_wr32(mem, addr + 36, 0x01000000u);// RasterCaps = SCISSORTEST
    mem_wr32(mem, addr + 40, 0x000000ffu);// ZCmpCaps
    mem_wr32(mem, addr + 44, 0x00001fffu);// SrcBlendCaps
    mem_wr32(mem, addr + 48, 0x00001fffu);// DestBlendCaps
    mem_wr32(mem, addr + 52, 0x000000ffu);// AlphaCmpCaps
    mem_wr32(mem, addr + 56, 0x00084208u);// ShadeCaps
    mem_wr32(mem, addr + 60, 0x00000003u);// TextureCaps = PERSPECTIVE | ALPHA (no POW2 / SQUAREONLY!)
    mem_wr32(mem, addr + 64, 0x03030300u);// TextureFilterCaps
    mem_wr32(mem, addr + 76, 0x0000003fu);// TextureAddressCaps
    mem_wr32(mem, addr + 88, 2048);       // MaxTextureWidth
    mem_wr32(mem, addr + 92, 2048);       // MaxTextureHeight
    mem_wr32(mem, addr + 96, 256);        // MaxVolumeExtent
    mem_wr32(mem, addr + 100, 2048);      // MaxTextureRepeat
    mem_wr32(mem, addr + 104, 2048);      // MaxTextureAspectRatio
    mem_wr32(mem, addr + 108, 16);        // MaxAnisotropy
    mem_wr_f32(mem, addr + 112, 1e10f);   // MaxVertexW
    mem_wr32(mem, addr + 136, 0x000000ffu);// StencilCaps
    mem_wr32(mem, addr + 140, 0x00080008u);// FVFCaps
    mem_wr32(mem, addr + 144, 0xffffffffu);// TextureOpCaps
    mem_wr32(mem, addr + 148, 8);         // MaxTextureBlendStages
    mem_wr32(mem, addr + 152, 8);         // MaxSimultaneousTextures
    mem_wr32(mem, addr + 156, 0x0000017fu);// VertexProcessingCaps
    mem_wr32(mem, addr + 160, 8);         // MaxActiveLights
    mem_wr32(mem, addr + 164, 6);         // MaxUserClipPlanes
    mem_wr32(mem, addr + 168, 4);         // MaxVertexBlendMatrices
    mem_wr32(mem, addr + 172, 255);       // MaxVertexBlendMatrixIndex
    mem_wr_f32(mem, addr + 176, 64.0f);   // MaxPointSize
    mem_wr32(mem, addr + 180, 0x000fffffu);// MaxPrimitiveCount
    mem_wr32(mem, addr + 184, 0x000fffffu);// MaxVertexIndex
    mem_wr32(mem, addr + 188, 8);         // MaxStreams
    mem_wr32(mem, addr + 192, 256);       // MaxStreamStride
    mem_wr32(mem, addr + 196, 0xfffe0200u);// VertexShaderVersion = 2.0
    mem_wr32(mem, addr + 200, 256);       // MaxVertexShaderConst
    mem_wr32(mem, addr + 204, 0xffff0200u);// PixelShaderVersion = 2.0
    mem_wr_f32(mem, addr + 208, 65535.0f);// PixelShader1xMaxValue
    mem_wr32(mem, addr + 212, 0x0000007fu);// DevCaps2
    mem_wr32(mem, addr + 240, 1);         // NumSimultaneousRTs
}

static bool d3d9_method(DD2Process* process, D3D9State* st, uint32_t m) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    switch (m) {
    case 0: // QueryInterface
        mem_wr32(mem, arg(cpu, 2), D3D9_OBJ_D3D);
        st->d3d_refs++;
        finish(cpu, 3, 0);
        return true;
    case 1: // AddRef
        finish(cpu, 1, ++st->d3d_refs);
        return true;
    case 2: // Release
        finish(cpu, 1, st->d3d_refs ? --st->d3d_refs : 0);
        return true;
    case 4: // GetAdapterCount
        finish(cpu, 1, 1);
        return true;
    case 5: { // GetAdapterIdentifier(this, Adapter, Flags, pIdentifier)
        uint32_t dst = arg(cpu, 3);
        if (dst) {
            memset(mem + dst, 0, 1084);
            strcpy((char*)mem + dst + 0, "d3d9.dll");
            strcpy((char*)mem + dst + 512, "PlayFirst Software D3D9");
            strcpy((char*)mem + dst + 1024, "\\\\.\\DISPLAY1");
        }
        finish(cpu, 4, 0);
        return true;
    }
    case 6: { // GetAdapterModeCount(this, Adapter, Format)
        uint32_t fmt = arg(cpu, 2);
        finish(cpu, 3, (fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_R5G6B5) ? 1u : 0u);
        return true;
    }
    case 7: { // EnumAdapterModes(this, Adapter, Format, Mode, pMode)
        uint32_t fmt = arg(cpu, 2), mode = arg(cpu, 3), out = arg(cpu, 4);
        if (mode == 0 && out) {
            mem_wr32(mem, out + 0, 800);
            mem_wr32(mem, out + 4, 600);
            mem_wr32(mem, out + 8, 60);
            mem_wr32(mem, out + 12, fmt);
            finish(cpu, 5, 0);
        } else {
            finish(cpu, 5, 0x8876086cu); // D3DERR_INVALIDCALL
        }
        return true;
    }
    case 8: { // GetAdapterDisplayMode(this, Adapter, pMode)
        uint32_t out = arg(cpu, 2);
        if (out) {
            mem_wr32(mem, out + 0, 800);
            mem_wr32(mem, out + 4, 600);
            mem_wr32(mem, out + 8, 60);
            mem_wr32(mem, out + 12, D3DFMT_X8R8G8B8);
        }
        finish(cpu, 3, 0);
        return true;
    }
    case 9: // CheckDeviceType
        finish(cpu, 6, 0);
        return true;
    case 10: { // CheckDeviceFormat(this, Adapter, DevType, AdapterFmt, Usage, RType, CheckFmt)
        uint32_t cf = arg(cpu, 6);
        bool ok = (cf == D3DFMT_A8R8G8B8 || cf == D3DFMT_X8R8G8B8 || cf == D3DFMT_R5G6B5 ||
                   cf == D3DFMT_X1R5G5B5 || cf == D3DFMT_A1R5G5B5 || cf == D3DFMT_A4R4G4B4 ||
                   cf == D3DFMT_A8 || cf == D3DFMT_L8 || (cf >= 70 && cf <= 80));
        finish(cpu, 7, ok ? 0u : 0x8876086au); // D3DERR_NOTAVAILABLE
        return true;
    }
    case 11: // CheckDeviceMultiSampleType
        finish(cpu, 7, arg(cpu, 4) <= 1 ? 0u : 0x8876086au);
        return true;
    case 12: // CheckDepthStencilMatch
        finish(cpu, 6, 0);
        return true;
    case 13: // CheckDeviceFormatConversion
        finish(cpu, 5, 0);
        return true;
    case 14: // GetDeviceCaps(this, Adapter, DevType, pCaps)
        if (arg(cpu, 3)) fill_d3dcaps9(mem, arg(cpu, 3));
        finish(cpu, 4, 0);
        return true;
    case 15: // GetAdapterMonitor
        finish(cpu, 2, 0x5100u);
        return true;
    case 16: { // CreateDevice(this, Adapter, DevType, hFocusWindow, BehaviorFlags, pPP, ppDev)
        uint32_t pp = arg(cpu, 5), out_dev = arg(cpu, 6);
        uint32_t w = pp ? mem_rd32(mem, pp + 0) : 800;
        uint32_t h = pp ? mem_rd32(mem, pp + 4) : 600;
        if (!w) w = 800;
        if (!h) h = 600;
        st->hwnd = arg(cpu, 3);
        st->dev_refs = 1;
        st->bb_idx = alloc_tex(process, st, w, h, D3DFMT_A8R8G8B8, 1, 0);
        st->rt_idx = st->bb_idx;
        st->ds_idx = alloc_tex(process, st, w, h, D3DFMT_A8R8G8B8, 2, 0);
        st->vp_x = 0; st->vp_y = 0; st->vp_w = w; st->vp_h = h;
        st->vp_minz = 0.0f; st->vp_maxz = 1.0f;
        st->sc_x0 = 0; st->sc_y0 = 0; st->sc_x1 = (int32_t)w; st->sc_y1 = (int32_t)h;
        process->width = w;
        process->height = h;
        init_vtable(mem, D3D9_VT_DEV, D3D9_M_DEV, 119);
        init_vtable(mem, D3D9_VT_TEX, D3D9_M_TEX, 22);
        init_vtable(mem, D3D9_VT_SURF, D3D9_M_SURF, 17);
        init_vtable(mem, D3D9_VT_VB, D3D9_M_VB, 14);
        init_vtable(mem, D3D9_VT_IB, D3D9_M_IB, 14);
        mem_wr32(mem, D3D9_OBJ_DEV, D3D9_VT_DEV);
        if (out_dev) mem_wr32(mem, out_dev, D3D9_OBJ_DEV);
        finish(cpu, 7, 0);
        return true;
    }
    default:
        return false;
    }
}

static bool d3d9_dev_method(DD2Process* process, D3D9State* st, uint32_t m) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    switch (m) {
    case 0: mem_wr32(mem, arg(cpu, 2), D3D9_OBJ_DEV); st->dev_refs++; finish(cpu, 3, 0); return true;
    case 1: finish(cpu, 1, ++st->dev_refs); return true;
    case 2: finish(cpu, 1, st->dev_refs ? --st->dev_refs : 0); return true;
    case 3: finish(cpu, 1, 0); return true; // TestCooperativeLevel
    case 4: finish(cpu, 1, 128u * 1024u * 1024u); return true; // GetAvailableTextureMem
    case 5: finish(cpu, 1, 0); return true; // EvictManagedResources
    case 6: if (arg(cpu, 1)) { mem_wr32(mem, arg(cpu, 1), D3D9_OBJ_D3D); st->d3d_refs++; } finish(cpu, 2, 0); return true;
    case 7: if (arg(cpu, 1)) fill_d3dcaps9(mem, arg(cpu, 1)); finish(cpu, 2, 0); return true;
    case 8: { // GetDisplayMode(this, iSwapChain, pMode)
        uint32_t out = arg(cpu, 2);
        if (out) { mem_wr32(mem, out, 800); mem_wr32(mem, out + 4, 600); mem_wr32(mem, out + 8, 60); mem_wr32(mem, out + 12, D3DFMT_X8R8G8B8); }
        finish(cpu, 3, 0); return true;
    }
    case 9: { // GetCreationParameters
        uint32_t out = arg(cpu, 1);
        if (out) { mem_wr32(mem, out, 0); mem_wr32(mem, out + 4, 1); mem_wr32(mem, out + 8, st->hwnd); mem_wr32(mem, out + 12, 0x40); }
        finish(cpu, 2, 0); return true;
    }
    case 10: finish(cpu, 4, 0); return true; // SetCursorProperties
    case 11: finish(cpu, 4, 0); return true; // SetCursorPosition
    case 12: { bool prev = st->show_cursor; st->show_cursor = arg(cpu, 1) != 0; finish(cpu, 2, prev); return true; }
    case 15: finish(cpu, 1, 1); return true; // GetNumberOfSwapChains
    case 16: { // Reset(this, pPP)
        uint32_t pp = arg(cpu, 1);
        uint32_t w = pp ? mem_rd32(mem, pp + 0) : 800;
        uint32_t h = pp ? mem_rd32(mem, pp + 4) : 600;
        if (!w) w = 800; if (!h) h = 600;
        st->vp_x = 0; st->vp_y = 0; st->vp_w = w; st->vp_h = h;
        st->sc_x0 = 0; st->sc_y0 = 0; st->sc_x1 = (int32_t)w; st->sc_y1 = (int32_t)h;
        finish(cpu, 2, 0); return true;
    }
    case 17: { // Present(this, pSrc, pDst, hDest, pDirty)
        process->text_input_active = process->frame_saw_textfield;
        if (process->cfg.cursor_mgr_va) {
            uint32_t cm = mem_rd32(mem, process->cfg.cursor_mgr_va);
            process->dragging_party = (cm >= 0x10000u && cm + 0x2cu < DD2_ARENA_SIZE &&
                                       mem_rd32(mem, cm + 0x28u) == 2u);
        } else {
            process->dragging_party = st->frame_saw_grab;
        }
        st->frame_saw_grab = false;
        process->tf_count = process->frame_tf_count;
        for (uint32_t i = 0; i < process->frame_tf_count; i++)
            process->tf_rects[i] = process->frame_tf_rects[i];
        process->frame_saw_textfield = false;
        process->frame_tf_count = 0;
        const Surface* surf = pg50_d3d9_primary_surface(process);
        if (surf)
            dd2_present(process, surf);
        finish(cpu, 5, 0);
        return true;
    }
    case 18: { // GetBackBuffer(this, iSwapChain, iBackBuffer, Type, ppBackBuffer)
        uint32_t out = arg(cpu, 4);
        if (out) {
            st->textures[st->bb_idx].refs++;
            mem_wr32(mem, out, D3D9_SURF_OBJS + 4 * st->bb_idx);
        }
        finish(cpu, 5, 0); return true;
    }
    case 20: finish(cpu, 2, 0); return true; // SetDialogBoxMode
    case 21: finish(cpu, 4, 0); return true; // SetGammaRamp
    case 22: finish(cpu, 3, 0); return true; // GetGammaRamp
    case 23: { // CreateTexture(this, W, H, Levels, Usage, Format, Pool, ppTexture, pShared)
        uint32_t idx = alloc_tex(process, st, arg(cpu, 1), arg(cpu, 2), arg(cpu, 5), arg(cpu, 4), arg(cpu, 6));
        if (arg(cpu, 7)) mem_wr32(mem, arg(cpu, 7), D3D9_TEX_OBJS + 4 * idx);
        finish(cpu, 9, 0); return true;
    }
    case 25: { // CreateCubeTexture(this, EdgeLength, Levels, Usage, Format, Pool, ppCubeTexture, pShared)
        uint32_t edge = arg(cpu, 1);
        uint32_t idx = alloc_tex(process, st, edge, edge, arg(cpu, 4), arg(cpu, 3), arg(cpu, 5));
        st->textures[idx].is_cube = true;
        if (arg(cpu, 6)) mem_wr32(mem, arg(cpu, 6), D3D9_TEX_OBJS + 4 * idx);
        finish(cpu, 8, 0); return true;
    }
    case 26: { // CreateVertexBuffer(this, Length, Usage, FVF, Pool, ppVB, pShared)
        uint32_t len = arg(cpu, 1);
        uint32_t slot = D3D9_MAX_BUFFERS;
        for (uint32_t i = 0; i < D3D9_MAX_BUFFERS; i++)
            if (!st->vbs[i].active) { slot = i; break; }
        if (slot == D3D9_MAX_BUFFERS) { finish(cpu, 7, 0x8007000eu); return true; }
        uint32_t data = dd2_heap_alloc(process, D3D9_BUF_HEAP_OWNER, len ? len : 16);
        if (!data) { finish(cpu, 7, 0x8007000eu); return true; }
        st->vbs[slot] = (D3D9Buf){.active = true, .refs = 1, .length = len, .usage = arg(cpu, 2), .fvf = arg(cpu, 3), .pool = arg(cpu, 4), .data_va = data};
        mem_wr32(mem, D3D9_VB_OBJS + 4 * slot, D3D9_VT_VB);
        if (arg(cpu, 5)) mem_wr32(mem, arg(cpu, 5), D3D9_VB_OBJS + 4 * slot);
        finish(cpu, 7, 0); return true;
    }
    case 27: { // CreateIndexBuffer(this, Length, Usage, Format, Pool, ppIB, pShared)
        uint32_t len = arg(cpu, 1);
        uint32_t slot = D3D9_MAX_BUFFERS;
        for (uint32_t i = 0; i < D3D9_MAX_BUFFERS; i++)
            if (!st->ibs[i].active) { slot = i; break; }
        if (slot == D3D9_MAX_BUFFERS) { finish(cpu, 7, 0x8007000eu); return true; }
        uint32_t data = dd2_heap_alloc(process, D3D9_BUF_HEAP_OWNER, len ? len : 16);
        if (!data) { finish(cpu, 7, 0x8007000eu); return true; }
        st->ibs[slot] = (D3D9Buf){.active = true, .refs = 1, .length = len, .usage = arg(cpu, 2), .format = arg(cpu, 3), .pool = arg(cpu, 4), .data_va = data};
        mem_wr32(mem, D3D9_IB_OBJS + 4 * slot, D3D9_VT_IB);
        if (arg(cpu, 5)) mem_wr32(mem, arg(cpu, 5), D3D9_IB_OBJS + 4 * slot);
        finish(cpu, 7, 0); return true;
    }
    case 28: { // CreateRenderTarget(this, W, H, Format, MS, MSQ, Lockable, ppSurf, pShared)
        uint32_t idx = alloc_tex(process, st, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3), 1, 0);
        if (arg(cpu, 7)) mem_wr32(mem, arg(cpu, 7), D3D9_SURF_OBJS + 4 * idx);
        finish(cpu, 9, 0); return true;
    }
    case 29: { // CreateDepthStencilSurface(this, W, H, Format, MS, MSQ, Discard, ppSurf, pShared)
        uint32_t idx = alloc_tex(process, st, arg(cpu, 1), arg(cpu, 2), D3DFMT_A8R8G8B8, 2, 0);
        if (arg(cpu, 7)) mem_wr32(mem, arg(cpu, 7), D3D9_SURF_OBJS + 4 * idx);
        finish(cpu, 9, 0); return true;
    }
    case 30: { // UpdateSurface(this, pSrcSurf, pSrcRect, pDstSurf, pDstPt)
        D3D9Tex* s = lookup_surf_obj(st, arg(cpu, 1), NULL);
        D3D9Tex* d = lookup_surf_obj(st, arg(cpu, 3), NULL);
        if (s && d && s->width == d->width && s->height == d->height && s->pitch == d->pitch)
            memcpy(mem + d->pixels, mem + s->pixels, s->pitch * s->height);
        finish(cpu, 5, 0); return true;
    }
    case 31: { // UpdateTexture(this, pSrcTex, pDstTex)
        D3D9Tex* s = lookup_tex_obj(st, arg(cpu, 1));
        D3D9Tex* d = lookup_tex_obj(st, arg(cpu, 2));
        if (s && d && s->width == d->width && s->height == d->height && s->pitch == d->pitch)
            memcpy(mem + d->pixels, mem + s->pixels, s->pitch * s->height);
        finish(cpu, 3, 0); return true;
    }
    case 32: // GetRenderTargetData(this, pRT, pDst)
    case 33: { // GetFrontBufferData(this, iSC, pDst)
        D3D9Tex* s = (m == 32) ? lookup_surf_obj(st, arg(cpu, 1), NULL) : &st->textures[st->bb_idx];
        D3D9Tex* d = lookup_surf_obj(st, arg(cpu, 2), NULL);
        if (s && d && s->width == d->width && s->height == d->height && s->pitch == d->pitch)
            memcpy(mem + d->pixels, mem + s->pixels, s->pitch * s->height);
        finish(cpu, 3, 0); return true;
    }
    case 34: { // StretchRect(this, pSrc, pSrcRect, pDst, pDstRect, Filter)
        D3D9Tex* s = lookup_surf_obj(st, arg(cpu, 1), NULL);
        D3D9Tex* d = lookup_surf_obj(st, arg(cpu, 3), NULL);
        if (s && d) {
            uint32_t sr = arg(cpu, 2), dr = arg(cpu, 4);
            int sx0 = sr ? (int32_t)mem_rd32(mem, sr) : 0;
            int sy0 = sr ? (int32_t)mem_rd32(mem, sr + 4) : 0;
            int sx1 = sr ? (int32_t)mem_rd32(mem, sr + 8) : (int)s->width;
            int sy1 = sr ? (int32_t)mem_rd32(mem, sr + 12) : (int)s->height;
            int dx0 = dr ? (int32_t)mem_rd32(mem, dr) : 0;
            int dy0 = dr ? (int32_t)mem_rd32(mem, dr + 4) : 0;
            int dx1 = dr ? (int32_t)mem_rd32(mem, dr + 8) : (int)d->width;
            int dy1 = dr ? (int32_t)mem_rd32(mem, dr + 12) : (int)d->height;
            int dw = dx1 - dx0, dh = dy1 - dy0;
            if (dw > 0 && dh > 0) {
                for (int y = 0; y < dh; y++) {
                    int dy = dy0 + y;
                    if (dy < 0 || dy >= (int)d->height) continue;
                    int sy = sy0 + (y * (sy1 - sy0)) / dh;
                    for (int x = 0; x < dw; x++) {
                        int dx = dx0 + x;
                        if (dx < 0 || dx >= (int)d->width) continue;
                        int sx = sx0 + (x * (sx1 - sx0)) / dw;
                        uint32_t px = sample_texel(mem, s, sx, sy, 3, 3);
                        mem_wr32(mem, d->pixels + (uint32_t)dy * d->pitch + (uint32_t)dx * 4u, px);
                    }
                }
            }
        }
        finish(cpu, 6, 0); return true;
    }
    case 35: { // ColorFill(this, pSurf, pRect, Color)
        D3D9Tex* d = lookup_surf_obj(st, arg(cpu, 1), NULL);
        if (d) {
            uint32_t r = arg(cpu, 2), col = arg(cpu, 3);
            int x0 = r ? (int32_t)mem_rd32(mem, r) : 0;
            int y0 = r ? (int32_t)mem_rd32(mem, r + 4) : 0;
            int x1 = r ? (int32_t)mem_rd32(mem, r + 8) : (int)d->width;
            int y1 = r ? (int32_t)mem_rd32(mem, r + 12) : (int)d->height;
            if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
            if (x1 > (int)d->width) x1 = (int)d->width;
            if (y1 > (int)d->height) y1 = (int)d->height;
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++)
                    mem_wr32(mem, d->pixels + (uint32_t)y * d->pitch + (uint32_t)x * 4u, col);
        }
        finish(cpu, 4, 0); return true;
    }
    case 36: { // CreateOffscreenPlainSurface(this, W, H, Format, Pool, ppSurf, pShared)
        uint32_t idx = alloc_tex(process, st, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3), 0, arg(cpu, 4));
        if (arg(cpu, 5)) mem_wr32(mem, arg(cpu, 5), D3D9_SURF_OBJS + 4 * idx);
        finish(cpu, 7, 0); return true;
    }
    case 37: { // SetRenderTarget(this, RenderTargetIndex, pRenderTarget)
        uint32_t idx = st->bb_idx;
        if (arg(cpu, 1) == 0 && lookup_surf_obj(st, arg(cpu, 2), &idx)) {
            st->rt_idx = idx;
            st->vp_x = 0; st->vp_y = 0;
            st->vp_w = st->textures[idx].width;
            st->vp_h = st->textures[idx].height;
        }
        finish(cpu, 3, 0); return true;
    }
    case 38: { // GetRenderTarget(this, RenderTargetIndex, ppRenderTarget)
        if (arg(cpu, 2)) {
            st->textures[st->rt_idx].refs++;
            mem_wr32(mem, arg(cpu, 2), D3D9_SURF_OBJS + 4 * st->rt_idx);
        }
        finish(cpu, 3, 0); return true;
    }
    case 39: { // SetDepthStencilSurface(this, pNewZStencil)
        uint32_t idx = 0;
        if (lookup_surf_obj(st, arg(cpu, 1), &idx))
            st->ds_idx = idx;
        else if (!arg(cpu, 1))
            st->ds_idx = 0;
        finish(cpu, 2, 0); return true;
    }
    case 40: { // GetDepthStencilSurface(this, ppZStencilSurface)
        uint32_t out = arg(cpu, 1);
        if (st->ds_idx && st->ds_idx < st->tex_count && st->textures[st->ds_idx].active) {
            if (out) {
                st->textures[st->ds_idx].refs++;
                mem_wr32(mem, out, D3D9_SURF_OBJS + 4 * st->ds_idx);
            }
            finish(cpu, 2, 0);
        } else {
            if (out) mem_wr32(mem, out, 0);
            finish(cpu, 2, 0x8876086au);
        }
        return true;
    }
    case 41: finish(cpu, 1, 0); return true; // BeginScene
    case 42: finish(cpu, 1, 0); return true; // EndScene
    case 43: { // Clear(this, Count, pRects, Flags, Color, Z, Stencil)
        uint32_t count = arg(cpu, 1), rects = arg(cpu, 2), flags = arg(cpu, 3), color = arg(cpu, 4);
        if ((flags & 1u) && st->rt_idx < st->tex_count && st->textures[st->rt_idx].active) {
            D3D9Tex* rt = &st->textures[st->rt_idx];
            int cx0, cy0, cx1, cy1;
            get_clip_bounds(st, rt, &cx0, &cy0, &cx1, &cy1);
            if (!count || !rects) {
                for (int y = cy0; y < cy1; y++)
                    for (int x = cx0; x < cx1; x++)
                        mem_wr32(mem, rt->pixels + (uint32_t)y * rt->pitch + (uint32_t)x * 4u, color);
            } else {
                for (uint32_t r = 0; r < count; r++) {
                    int x0 = (int32_t)mem_rd32(mem, rects + r * 16 + 0);
                    int y0 = (int32_t)mem_rd32(mem, rects + r * 16 + 4);
                    int x1 = (int32_t)mem_rd32(mem, rects + r * 16 + 8);
                    int y1 = (int32_t)mem_rd32(mem, rects + r * 16 + 12);
                    if (x0 < cx0) x0 = cx0; if (y0 < cy0) y0 = cy0;
                    if (x1 > cx1) x1 = cx1; if (y1 > cy1) y1 = cy1;
                    for (int y = y0; y < y1; y++)
                        for (int x = x0; x < x1; x++)
                            mem_wr32(mem, rt->pixels + (uint32_t)y * rt->pitch + (uint32_t)x * 4u, color);
                }
            }
        }
        finish(cpu, 7, 0); return true;
    }
    case 44: { // SetTransform(this, State, pMatrix)
        uint32_t s = arg(cpu, 1), p = arg(cpu, 2);
        float* dst = (s == 2) ? st->mat_view : (s == 3) ? st->mat_proj : (s == 256) ? st->mat_world : (s == 16) ? st->mat_tex0 : NULL;
        if (dst && p) memcpy(dst, mem + p, 64);
        finish(cpu, 3, 0); return true;
    }
    case 45: { // GetTransform(this, State, pMatrix)
        uint32_t s = arg(cpu, 1), p = arg(cpu, 2);
        const float* src = (s == 2) ? st->mat_view : (s == 3) ? st->mat_proj : (s == 256) ? st->mat_world : (s == 16) ? st->mat_tex0 : NULL;
        if (p) { if (src) memcpy(mem + p, src, 64); else { float id[16]; mat_identity(id); memcpy(mem + p, id, 64); } }
        finish(cpu, 3, 0); return true;
    }
    case 46: { // MultiplyTransform
        uint32_t s = arg(cpu, 1), p = arg(cpu, 2);
        float* dst = (s == 2) ? st->mat_view : (s == 3) ? st->mat_proj : (s == 256) ? st->mat_world : (s == 16) ? st->mat_tex0 : NULL;
        if (dst && p) { float rhs[16], res[16]; memcpy(rhs, mem + p, 64); mat_mul(res, rhs, dst); memcpy(dst, res, 64); }
        finish(cpu, 3, 0); return true;
    }
    case 47: { // SetViewport(this, pViewport)
        uint32_t p = arg(cpu, 1);
        if (p) {
            st->vp_x = mem_rd32(mem, p + 0);
            st->vp_y = mem_rd32(mem, p + 4);
            st->vp_w = mem_rd32(mem, p + 8);
            st->vp_h = mem_rd32(mem, p + 12);
            st->vp_minz = mem_rd_f32(mem, p + 16);
            st->vp_maxz = mem_rd_f32(mem, p + 20);
        }
        finish(cpu, 2, 0); return true;
    }
    case 48: { // GetViewport(this, pViewport)
        uint32_t p = arg(cpu, 1);
        if (p) {
            mem_wr32(mem, p + 0, st->vp_x);
            mem_wr32(mem, p + 4, st->vp_y);
            mem_wr32(mem, p + 8, st->vp_w);
            mem_wr32(mem, p + 12, st->vp_h);
            mem_wr_f32(mem, p + 16, st->vp_minz);
            mem_wr_f32(mem, p + 20, st->vp_maxz);
        }
        finish(cpu, 2, 0); return true;
    }
    case 49: case 50: finish(cpu, 2, 0); return true; // Set/GetMaterial
    case 51: case 52: case 53: case 54: finish(cpu, 3, 0); return true; // Lights
    case 55: case 56: finish(cpu, 3, 0); return true; // ClipPlane
    case 57: { // SetRenderState(this, State, Value)
        uint32_t s = arg(cpu, 1);
        if (s < 256) st->rs[s] = arg(cpu, 2);
        finish(cpu, 3, 0); return true;
    }
    case 58: { // GetRenderState(this, State, pValue)
        uint32_t s = arg(cpu, 1), out = arg(cpu, 2);
        if (out) mem_wr32(mem, out, s < 256 ? st->rs[s] : 0);
        finish(cpu, 3, 0); return true;
    }
    case 64: { // GetTexture(this, Stage, ppTexture)
        uint32_t stage = arg(cpu, 1), out = arg(cpu, 2);
        if (out) mem_wr32(mem, out, stage < 8 ? st->bound_tex[stage] : 0);
        finish(cpu, 3, 0); return true;
    }
    case 65: { // SetTexture(this, Stage, pTexture)
        uint32_t stage = arg(cpu, 1);
        if (stage < 8) st->bound_tex[stage] = arg(cpu, 2);
        finish(cpu, 3, 0); return true;
    }
    case 66: { // GetTextureStageState(this, Stage, Type, pValue)
        uint32_t s = arg(cpu, 1), t = arg(cpu, 2), out = arg(cpu, 3);
        if (out) mem_wr32(mem, out, (s < 8 && t < 36) ? st->tss[s][t] : 0);
        finish(cpu, 4, 0); return true;
    }
    case 67: { // SetTextureStageState(this, Stage, Type, Value)
        uint32_t s = arg(cpu, 1), t = arg(cpu, 2);
        if (s < 8 && t < 36) st->tss[s][t] = arg(cpu, 3);
        finish(cpu, 4, 0); return true;
    }
    case 68: { // GetSamplerState(this, Sampler, Type, pValue)
        uint32_t s = arg(cpu, 1), t = arg(cpu, 2), out = arg(cpu, 3);
        if (out) mem_wr32(mem, out, (s < 8 && t < 16) ? st->samp[s][t] : 0);
        finish(cpu, 4, 0); return true;
    }
    case 69: { // SetSamplerState(this, Sampler, Type, Value)
        uint32_t s = arg(cpu, 1), t = arg(cpu, 2);
        if (s < 8 && t < 16) st->samp[s][t] = arg(cpu, 3);
        finish(cpu, 4, 0); return true;
    }
    case 70: // ValidateDevice
        if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), 1);
        finish(cpu, 2, 0); return true;
    case 75: { // SetScissorRect(this, pRect)
        uint32_t r = arg(cpu, 1);
        if (r) {
            st->sc_x0 = (int32_t)mem_rd32(mem, r + 0);
            st->sc_y0 = (int32_t)mem_rd32(mem, r + 4);
            st->sc_x1 = (int32_t)mem_rd32(mem, r + 8);
            st->sc_y1 = (int32_t)mem_rd32(mem, r + 12);
        }
        finish(cpu, 2, 0); return true;
    }
    case 76: { // GetScissorRect(this, pRect)
        uint32_t r = arg(cpu, 1);
        if (r) {
            mem_wr32(mem, r + 0, (uint32_t)st->sc_x0);
            mem_wr32(mem, r + 4, (uint32_t)st->sc_y0);
            mem_wr32(mem, r + 8, (uint32_t)st->sc_x1);
            mem_wr32(mem, r + 12, (uint32_t)st->sc_y1);
        }
        finish(cpu, 2, 0); return true;
    }
    case 77: finish(cpu, 2, 0); return true;
    case 78: finish(cpu, 1, 0); return true;
    case 79: finish(cpu, 2, 0); return true;
    case 80: finish(cpu, 1, 0); return true;
    case 81: { // DrawPrimitive(this, PrimType, StartVertex, PrimitiveCount)
        uint32_t vb_obj = st->stream_vb[0];
        if (vb_obj >= D3D9_VB_OBJS && ((vb_obj - D3D9_VB_OBJS) >> 2) < D3D9_MAX_BUFFERS) {
            D3D9Buf* vb = &st->vbs[(vb_obj - D3D9_VB_OBJS) >> 2];
            if (vb->active) {
                uint32_t stride = st->stream_stride[0];
                draw_primitives(process, st, arg(cpu, 1), arg(cpu, 3),
                                vb->data_va + st->stream_off[0] + arg(cpu, 2) * stride,
                                stride, NULL, false, 0);
            }
        }
        finish(cpu, 4, 0); return true;
    }
    case 82: { // DrawIndexedPrimitive(this, Type, BaseVertIdx, MinVertIdx, NumVerts, StartIdx, PrimCount)
        uint32_t vb_obj = st->stream_vb[0], ib_obj = st->ib_va;
        if (vb_obj >= D3D9_VB_OBJS && ib_obj >= D3D9_IB_OBJS) {
            uint32_t vi = (vb_obj - D3D9_VB_OBJS) >> 2;
            uint32_t ii = (ib_obj - D3D9_IB_OBJS) >> 2;
            if (vi < D3D9_MAX_BUFFERS && ii < D3D9_MAX_BUFFERS && st->vbs[vi].active && st->ibs[ii].active) {
                bool idx32 = st->ibs[ii].format == D3DFMT_INDEX32;
                uint32_t start_idx = arg(cpu, 5);
                const uint8_t* idx_ptr = mem + st->ibs[ii].data_va + start_idx * (idx32 ? 4u : 2u);
                draw_primitives(process, st, arg(cpu, 1), arg(cpu, 6),
                                st->vbs[vi].data_va + st->stream_off[0],
                                st->stream_stride[0], idx_ptr, idx32, (int32_t)arg(cpu, 2));
            }
        }
        finish(cpu, 7, 0); return true;
    }
    case 83: { // DrawPrimitiveUP(this, PrimType, PrimCount, pVertexStreamZeroData, VertexStride)
        draw_primitives(process, st, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3), arg(cpu, 4), NULL, false, 0);
        finish(cpu, 5, 0); return true;
    }
    case 84: { // DrawIndexedPrimitiveUP(this, PrimType, MinVertIdx, NumVerts, PrimCount, pIndexData, IdxFmt, pVtxData, Stride)
        bool idx32 = arg(cpu, 6) == D3DFMT_INDEX32;
        draw_primitives(process, st, arg(cpu, 1), arg(cpu, 4), arg(cpu, 7), arg(cpu, 8),
                        mem + arg(cpu, 5), idx32, 0);
        finish(cpu, 9, 0); return true;
    }
    case 86: // CreateVertexDeclaration(this, pVertexElements, ppDecl)
        if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), 0x7c900u);
        finish(cpu, 3, 0); return true;
    case 87: finish(cpu, 2, 0); return true; // SetVertexDeclaration
    case 88: if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), 0x7c900u); finish(cpu, 2, 0); return true;
    case 89: st->fvf = arg(cpu, 1); finish(cpu, 2, 0); return true; // SetFVF
    case 90: if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), st->fvf); finish(cpu, 2, 0); return true;
    case 91: // CreateVertexShader(this, pFunction, ppShader)
        if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), 0x7c910u);
        finish(cpu, 3, 0); return true;
    case 92: finish(cpu, 2, 0); return true; // SetVertexShader
    case 93: if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), 0); finish(cpu, 2, 0); return true;
    case 94: finish(cpu, 4, 0); return true; // SetVertexShaderConstantF
    case 95: finish(cpu, 4, 0); return true; // GetVertexShaderConstantF
    case 96: case 97: case 98: case 99: finish(cpu, 4, 0); return true;
    case 100: { // SetStreamSource(this, StreamNumber, pStreamData, OffsetInBytes, Stride)
        uint32_t s = arg(cpu, 1);
        if (s < 4) {
            st->stream_vb[s] = arg(cpu, 2);
            st->stream_off[s] = arg(cpu, 3);
            st->stream_stride[s] = arg(cpu, 4);
        }
        finish(cpu, 5, 0); return true;
    }
    case 101: { // GetStreamSource
        uint32_t s = arg(cpu, 1);
        if (s < 4) {
            if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), st->stream_vb[s]);
            if (arg(cpu, 3)) mem_wr32(mem, arg(cpu, 3), st->stream_off[s]);
            if (arg(cpu, 4)) mem_wr32(mem, arg(cpu, 4), st->stream_stride[s]);
        }
        finish(cpu, 5, 0); return true;
    }
    case 104: st->ib_va = arg(cpu, 1); finish(cpu, 2, 0); return true; // SetIndices
    case 105: if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), st->ib_va); finish(cpu, 2, 0); return true;
    case 106: // CreatePixelShader(this, pFunction, ppShader)
        if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), 0x7c920u);
        finish(cpu, 3, 0); return true;
    case 107: finish(cpu, 2, 0); return true; // SetPixelShader
    case 108: if (arg(cpu, 1)) mem_wr32(mem, arg(cpu, 1), 0); finish(cpu, 2, 0); return true;
    case 109: case 110: case 111: case 112: case 113: case 114: finish(cpu, 4, 0); return true;
    default:
        fprintf(stderr, "Unhandled IDirect3DDevice9 method %u (ret=%08x)\n", m, mem_rd32(mem, cpu->esp));
        return false;
    }
}

static bool d3d9_tex_method(DD2Process* process, D3D9State* st, uint32_t m) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t self = arg(cpu, 0);
    D3D9Tex* t = lookup_tex_obj(st, self);
    uint32_t idx = (self - D3D9_TEX_OBJS) >> 2;
    switch (m) {
    case 0: if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), self); if (t) t->refs++; finish(cpu, 3, 0); return true;
    case 1: finish(cpu, 1, t ? ++t->refs : 1); return true;
    case 2: { // Release
        uint32_t r = 0;
        if (t && t->refs) {
            r = --t->refs;
            if (r == 0 && idx != st->bb_idx) {
                t->active = false;
                for (int s = 0; s < 8; s++)
                    if (st->bound_tex[s] == self) st->bound_tex[s] = 0;
            }
        }
        finish(cpu, 1, r); return true;
    }
    case 3: if (arg(cpu, 1)) { mem_wr32(mem, arg(cpu, 1), D3D9_OBJ_DEV); st->dev_refs++; } finish(cpu, 2, 0); return true;
    case 7: finish(cpu, 2, 0); return true;
    case 8: finish(cpu, 1, 0); return true;
    case 9: finish(cpu, 1, 0); return true;
    case 10: finish(cpu, 1, 3); return true; // D3DRTYPE_TEXTURE
    case 11: finish(cpu, 2, 0); return true;
    case 12: finish(cpu, 1, 0); return true;
    case 13: finish(cpu, 1, 1); return true; // GetLevelCount = 1
    case 16: finish(cpu, 1, 0); return true; // GenerateMipSubLevels
    case 17: { // GetLevelDesc(this, Level, pDesc)
        uint32_t d = arg(cpu, 2);
        if (t && d) {
            memset(mem + d, 0, 32);
            mem_wr32(mem, d + 0, t->format);
            mem_wr32(mem, d + 4, 1); // D3DRTYPE_SURFACE
            mem_wr32(mem, d + 8, t->usage);
            mem_wr32(mem, d + 12, t->pool);
            mem_wr32(mem, d + 24, t->width);
            mem_wr32(mem, d + 28, t->height);
        }
        finish(cpu, 3, 0); return true;
    }
    case 18: { // GetSurfaceLevel(this, Level, ppSurfaceLevel)
        if (t && arg(cpu, 2)) {
            t->refs++;
            mem_wr32(mem, arg(cpu, 2), D3D9_SURF_OBJS + 4 * idx);
        }
        finish(cpu, 3, 0); return true;
    }
    case 19: { // LockRect: Tex(this,Level,pLR,pRect,Flags)=5 vs Cube(this,Face,Level,pLR,pRect,Flags)=6
        bool cube = t && t->is_cube;
        uint32_t lr = arg(cpu, cube ? 3 : 2), rect = arg(cpu, cube ? 4 : 3);
        if (t && lr) {
            uint32_t bits = t->pixels;
            if (rect) {
                uint32_t x = mem_rd32(mem, rect + 0);
                uint32_t y = mem_rd32(mem, rect + 4);
                bits += y * t->pitch + x * fmt_bpp(t->format);
            }
            mem_wr32(mem, lr + 0, t->pitch);
            mem_wr32(mem, lr + 4, bits);
        }
        finish(cpu, cube ? 6 : 5, 0); return true;
    }
    case 20: finish(cpu, (t && t->is_cube) ? 3 : 2, 0); return true; // UnlockRect
    case 21: finish(cpu, 2, 0); return true; // AddDirtyRect
    default:
        return false;
    }
}

static bool d3d9_surf_method(DD2Process* process, D3D9State* st, uint32_t m) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t self = arg(cpu, 0);
    uint32_t idx = 0;
    D3D9Tex* t = lookup_surf_obj(st, self, &idx);
    switch (m) {
    case 0: if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), self); if (t) t->refs++; finish(cpu, 3, 0); return true;
    case 1: finish(cpu, 1, t ? ++t->refs : 1); return true;
    case 2: {
        uint32_t r = 0;
        if (t && t->refs) {
            r = --t->refs;
            if (r == 0 && idx != st->bb_idx)
                t->active = false;
        }
        finish(cpu, 1, r); return true;
    }
    case 3: if (arg(cpu, 1)) { mem_wr32(mem, arg(cpu, 1), D3D9_OBJ_DEV); st->dev_refs++; } finish(cpu, 2, 0); return true;
    case 10: finish(cpu, 1, 1); return true; // D3DRTYPE_SURFACE
    case 12: { // GetDesc(this, pDesc)
        uint32_t d = arg(cpu, 1);
        if (t && d) {
            memset(mem + d, 0, 32);
            mem_wr32(mem, d + 0, t->format);
            mem_wr32(mem, d + 4, 1);
            mem_wr32(mem, d + 8, t->usage);
            mem_wr32(mem, d + 12, t->pool);
            mem_wr32(mem, d + 24, t->width);
            mem_wr32(mem, d + 28, t->height);
        }
        finish(cpu, 2, 0); return true;
    }
    case 13: { // LockRect(this, pLockedRect, pRect, Flags)
        uint32_t lr = arg(cpu, 1), rect = arg(cpu, 2);
        if (t && lr) {
            uint32_t bits = t->pixels;
            if (rect) {
                uint32_t x = mem_rd32(mem, rect + 0);
                uint32_t y = mem_rd32(mem, rect + 4);
                bits += y * t->pitch + x * fmt_bpp(t->format);
            }
            mem_wr32(mem, lr + 0, t->pitch);
            mem_wr32(mem, lr + 4, bits);
        }
        finish(cpu, 4, 0); return true;
    }
    case 14: finish(cpu, 1, 0); return true; // UnlockRect
    default:
        return false;
    }
}

static bool d3d9_buf_method(DD2Process* process, D3D9State* st, uint32_t m, bool is_ib) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t self = arg(cpu, 0);
    uint32_t base = is_ib ? D3D9_IB_OBJS : D3D9_VB_OBJS;
    uint32_t idx = (self - base) >> 2;
    D3D9Buf* b = (idx < D3D9_MAX_BUFFERS) ? (is_ib ? &st->ibs[idx] : &st->vbs[idx]) : NULL;
    switch (m) {
    case 0: if (arg(cpu, 2)) mem_wr32(mem, arg(cpu, 2), self); if (b) b->refs++; finish(cpu, 3, 0); return true;
    case 1: finish(cpu, 1, b ? ++b->refs : 1); return true;
    case 2: {
        uint32_t r = 0;
        if (b && b->active && b->refs) {
            r = --b->refs;
            if (r == 0) {
                if (b->data_va) dd2_heap_free(process, D3D9_BUF_HEAP_OWNER, b->data_va);
                memset(b, 0, sizeof(*b));
            }
        }
        finish(cpu, 1, r); return true;
    }
    case 3: if (arg(cpu, 1)) { mem_wr32(mem, arg(cpu, 1), D3D9_OBJ_DEV); st->dev_refs++; } finish(cpu, 2, 0); return true;
    case 10: finish(cpu, 1, is_ib ? 7u : 6u); return true;
    case 11: { // Lock(this, OffsetToLock, SizeToLock, ppbData, Flags)
        if (b && b->active && arg(cpu, 3))
            mem_wr32(mem, arg(cpu, 3), b->data_va + arg(cpu, 1));
        finish(cpu, 5, 0); return true;
    }
    case 12: finish(cpu, 1, 0); return true; // Unlock
    case 13: { // GetDesc(this, pDesc)
        uint32_t d = arg(cpu, 1);
        if (b && d) {
            memset(mem + d, 0, 24);
            mem_wr32(mem, d + 0, is_ib ? b->format : 0);
            mem_wr32(mem, d + 4, is_ib ? 7u : 6u);
            mem_wr32(mem, d + 8, b->usage);
            mem_wr32(mem, d + 12, b->pool);
            mem_wr32(mem, d + 16, b->length);
            if (!is_ib) mem_wr32(mem, d + 20, b->fvf);
        }
        finish(cpu, 2, 0); return true;
    }
    default:
        return false;
    }
}

bool pg50_d3d9_dispatch(DD2Process* process, uint32_t va) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    D3D9State* st = ensure_d3d9(process);

    if (va == PG50_D3D9_CREATE_VA) {
        // IDirect3D9* WINAPI Direct3DCreate9(UINT SDKVersion)
        dd2_create_display(process);
        init_vtable(mem, D3D9_VT_D3D, D3D9_M_D3D, 17);
        mem_wr32(mem, D3D9_OBJ_D3D, D3D9_VT_D3D);
        st->d3d_refs = 1;
        finish(cpu, 1, D3D9_OBJ_D3D);
        return true;
    }
    if (va >= D3D9_M_D3D && va < D3D9_M_D3D + 17 * 4)
        return d3d9_method(process, st, (va - D3D9_M_D3D) >> 2);
    if (va >= D3D9_M_DEV && va < D3D9_M_DEV + 119 * 4)
        return d3d9_dev_method(process, st, (va - D3D9_M_DEV) >> 2);
    if (va >= D3D9_M_TEX && va < D3D9_M_TEX + 22 * 4)
        return d3d9_tex_method(process, st, (va - D3D9_M_TEX) >> 2);
    if (va >= D3D9_M_SURF && va < D3D9_M_SURF + 17 * 4)
        return d3d9_surf_method(process, st, (va - D3D9_M_SURF) >> 2);
    if (va >= D3D9_M_VB && va < D3D9_M_VB + 14 * 4)
        return d3d9_buf_method(process, st, (va - D3D9_M_VB) >> 2, false);
    if (va >= D3D9_M_IB && va < D3D9_M_IB + 14 * 4)
        return d3d9_buf_method(process, st, (va - D3D9_M_IB) >> 2, true);
    return false;
}
