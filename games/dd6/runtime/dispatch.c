#include "recomp_runtime.h"
#include "startup.h"
#include "dd6_images.h"
#include "pg50.h"

void dd6_exe_dispatch(CpuContext*, uint32_t);

static inline float dd6_fast_dt(float dt) {
    if (dt <= 0.0f) return dt;
    float fast = dt * 12.0f;
    return fast > 0.5f ? 0.5f : fast;
}

bool recomp_cheat_hook(CpuContext* ctx, uint32_t va, void (*orig)(CpuContext*)) {
    DD2Process* p = (DD2Process*)ctx;
    DD2CheatFlags* c = &p->cheats;
    switch (va) {
    case 0x004A4560u: // TParty::LoseHeart (ret 0xc, returns al=1 while party stays)
        if (c->freeze_patience) {
            c->hit_freeze_patience++;
            ctx->eax = 1u;
            (void)pop32(ctx);
            ctx->esp += 12u;
            return true;
        }
        return false;
    case 0x004AA1A0u: // TPath::Advance (ret 0x14, float speed at [esp+0x14])
        if (c->turbo_flo) {
            c->hit_turbo_flo++;
            float spd = mem_rd_f32(ctx->mem, ctx->esp + 0x14u);
            mem_wr_f32(ctx->mem, ctx->esp + 0x14u, spd * 2.0f);
        }
        return false;
    case 0x00449C00u: // TOven::Update (ret 4, float dt at [esp+4])
        if (c->instant_cook && ctx->ecx &&
            mem_rd8(ctx->mem, ctx->ecx + 0x70u) != 0 &&
            mem_rd8(ctx->mem, ctx->ecx + 0x71u) != 0) {
            c->hit_instant_cook++;
            float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
            mem_wr_f32(ctx->mem, ctx->esp + 4u, dd6_fast_dt(dt));
        }
        return false;
    case 0x00428860u: // TDrinkStation::Update (ret 8, float dt at [esp+4])
        if (c->instant_refills && ctx->ecx && mem_rd8(ctx->mem, ctx->ecx + 0x50u) != 0) {
            c->hit_instant_refills++;
            float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
            mem_wr_f32(ctx->mem, ctx->esp + 4u, dd6_fast_dt(dt));
        }
        return false;
    case 0x004C3410u: // TScoreManager::AddActionScore (base points at [ecx + action*4 + 0x3c])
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
    case 0x004C37B0u: // TScoreManager::AddTipScore (base tip at [ecx + 0x38])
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
    case 0x004C8EC0u: // IsCheatModeEnabled (ret 0) — caller-scoped to avoid Main Menu editors, 'L' lose & cross-screen side effects
        if (c->pending_ticks > 0u) {
            uint32_t caller = mem_rd32(ctx->mem, ctx->esp);
            bool allow =
                (c->pending_action == 1u && caller == 0x00452ef5u) || // Gameplay Win Level (VK_PRIOR)
                (c->pending_action == 2u && caller == 0x0043ec8cu);   // Flo's Closet Unlock (VK_NEXT)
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
    if (va - DD6_EXE_IMAGE_BASE < DD6_EXE_IMAGE_SIZE) {
        dd6_exe_dispatch(ctx, va);
    } else if (!pg50_dispatch_external((DD2Process*)ctx, va)) {
        recomp_dispatch_external(ctx, va);
    }
}
