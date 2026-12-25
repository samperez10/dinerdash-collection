#include "recomp_runtime.h"
#include "startup.h"
#include "dd4_images.h"
#include "pg50.h"

void dd4_exe_dispatch(CpuContext*, uint32_t);

static inline float dd4_fast_dt(float dt) {
    if (dt <= 0.0f) return dt;
    float fast = dt * 12.0f;
    return fast > 0.5f ? 0.5f : fast;
}

bool recomp_cheat_hook(CpuContext* ctx, uint32_t va, void (*orig)(CpuContext*)) {
    DD2Process* p = (DD2Process*)ctx;
    DD2CheatFlags* c = &p->cheats;
    switch (va) {
    case 0x006B7EF0u: // TParty::LoseHeart (ret 0xc, returns al=1 while party stays)
        if (c->freeze_patience) {
            c->hit_freeze_patience++;
            ctx->eax = 1u;
            (void)pop32(ctx);
            ctx->esp += 12u;
            return true;
        }
        return false;
    case 0x006B4AC0u: // TPath::Advance (ret 0x14, float speed at [esp+0x14])
        if (c->turbo_flo) {
            c->hit_turbo_flo++;
            float spd = mem_rd_f32(ctx->mem, ctx->esp + 0x14u);
            mem_wr_f32(ctx->mem, ctx->esp + 0x14u, spd * 2.0f);
        }
        return false;
    case 0x00718370u: // TOven::Update (ret 4, float dt at [esp+4])
        if (c->instant_cook && ctx->ecx &&
            mem_rd8(ctx->mem, ctx->ecx + 0x70u) != 0 &&
            mem_rd8(ctx->mem, ctx->ecx + 0x71u) != 0) {
            c->hit_instant_cook++;
            float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
            mem_wr_f32(ctx->mem, ctx->esp + 4u, dd4_fast_dt(dt));
        }
        return false;
    case 0x00736410u: // TDrinkStation::Update (ret 8, float dt at [esp+4], refilling flag at [ecx+0x50])
        if (c->instant_refills && ctx->ecx && mem_rd8(ctx->mem, ctx->ecx + 0x50u) != 0) {
            c->hit_instant_refills++;
            float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
            mem_wr_f32(ctx->mem, ctx->esp + 4u, dd4_fast_dt(dt));
        }
        return false;
    case 0x006B1350u: // TPodium::Update (ret 8, float dt at [esp+4])
        if (c->instant_refills && ctx->ecx && mem_rd8(ctx->mem, ctx->ecx + 0xbdu) != 0) {
            c->hit_instant_refills++;
            float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
            mem_wr_f32(ctx->mem, ctx->esp + 4u, dd4_fast_dt(dt));
        }
        return false;
    case 0x0069B850u: // TScoreManager::AddTipScore (base tip at [ecx + 0x38])
        if (c->double_score && ctx->ecx) {
            uint32_t pt_va = ctx->ecx + 0x38u;
            int32_t base = (int32_t)mem_rd32(ctx->mem, pt_va);
            if (base > 0 && base < 1000000) {
                mem_wr32(ctx->mem, pt_va, (uint32_t)(base * 2));
                c->hit_double_score++;
                orig(ctx);
                mem_wr32(ctx->mem, pt_va, (uint32_t)base);
                return true;
            }
        }
        return false;
    case 0x0069BD00u: // TScoreManager::AddActionScore (base points at [ecx + action*4 + 0x3c])
        if (c->double_score && ctx->ecx) {
            uint32_t action = mem_rd32(ctx->mem, ctx->esp + 8u);
            if (action < 24u) {
                uint32_t pt_va = ctx->ecx + 0x3cu + action * 4u;
                int32_t base = (int32_t)mem_rd32(ctx->mem, pt_va);
                if (base > 0 && base < 1000000) {
                    mem_wr32(ctx->mem, pt_va, (uint32_t)(base * 2));
                    c->hit_double_score++;
                    orig(ctx);
                    mem_wr32(ctx->mem, pt_va, (uint32_t)base);
                    return true;
                }
            }
        }
        return false;
    case 0x0068D680u: // IsCheatModeEnabled (ret 0) — caller-scoped to avoid Main Menu editors & cross-screen side effects
        if (c->pending_ticks > 0u) {
            uint32_t caller = mem_rd32(ctx->mem, ctx->esp);
            bool allow =
                (c->pending_action == 1u && caller == 0x0070f675u) || // Gameplay Win Level (VK_PRIOR)
                (c->pending_action == 2u && caller == 0x0071a254u);   // Flo's Closet Unlock (VK_NEXT)
            if (allow) {
                c->hit_cheat_mode++;
                ctx->eax = 1u;
                (void)pop32(ctx);
                return true;
            }
        }
        return false;
    default:
        return false;
    }
}

void recomp_dispatch(CpuContext* ctx, uint32_t va) {
    if (va - DD4_EXE_IMAGE_BASE < DD4_EXE_IMAGE_SIZE) {
        dd4_exe_dispatch(ctx, va);
    } else if (!pg50_dispatch_external((DD2Process*)ctx, va)) {
        recomp_dispatch_external(ctx, va);
    }
}
