#include "recomp_runtime.h"
#include "startup.h"
#include "dd2_images.h"

void dd2_exe_dispatch(CpuContext*, uint32_t);
void dd2_dll_dispatch(CpuContext*, uint32_t);

bool recomp_cheat_hook(CpuContext* ctx, uint32_t va, void (*orig)(CpuContext*)) {
    DD2Process* p = (DD2Process*)ctx;
    DD2CheatFlags* c = &p->cheats;
    switch (va) {
    case 0x00428620u: // TParty::LoseHeart (ret 0xc, returns al=1 while party stays)
        if (c->freeze_patience) {
            c->hit_freeze_patience++;
            ctx->eax = 1u;
            (void)pop32(ctx);
            ctx->esp += 12u;
            return true;
        }
        return false;
    case 0x0042AB80u: // TPath::Advance (ret 0x14, float speed at [esp+0x14])
        if (c->turbo_flo) {
            c->hit_turbo_flo++;
            float spd = mem_rd_f32(ctx->mem, ctx->esp + 0x14u);
            mem_wr_f32(ctx->mem, ctx->esp + 0x14u, spd * 2.0f);
        }
        return false;
    case 0x00414500u: // TOrder::Update (ret 8, float dt at [esp+4])
        if (c->instant_cook && ctx->ecx && mem_rd8(ctx->mem, ctx->ecx + 0x34u) != 0) {
            float elapsed = mem_rd_f32(ctx->mem, ctx->ecx + 0x48u);
            float dur = mem_rd_f32(ctx->mem, ctx->ecx + 0x4cu);
            if (elapsed < dur) {
                c->hit_instant_cook++;
                float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
                mem_wr_f32(ctx->mem, ctx->esp + 4u, dt * 20.0f);
            }
        }
        return false;
    case 0x0040D240u: // TDrinkStation::Update (ret 4, float dt at [esp+4])
        if (c->instant_refills && ctx->ecx && mem_rd8(ctx->mem, ctx->ecx + 0x44u) != 0) {
            c->hit_instant_refills++;
            float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
            mem_wr_f32(ctx->mem, ctx->esp + 4u, dt * 20.0f);
        }
        return false;
    case 0x00430660u: // TScoreManager::AddScore (score at [ecx+0])
        if (c->double_score && ctx->ecx) {
            uint32_t score_va = ctx->ecx;
            int32_t before = (int32_t)mem_rd32(ctx->mem, score_va);
            orig(ctx);
            int32_t after = (int32_t)mem_rd32(ctx->mem, score_va);
            if (after > before) {
                c->hit_double_score++;
                mem_wr32(ctx->mem, score_va, (uint32_t)(after + (after - before)));
            }
            return true;
        }
        return false;
    case 0x00431E30u: // GetNumUnlockedLevels (ret 0)
        if (c->unlock_all) {
            c->hit_unlock_all++;
            ctx->eax = 50u;
            (void)pop32(ctx);
            return true;
        }
        return false;
    case 0x00431E80u: // GetBonusLevelsUnlocked (ret 0)
        if (c->unlock_all) {
            c->hit_unlock_all++;
            ctx->eax = 1u;
            (void)pop32(ctx);
            return true;
        }
        return false;
    default:
        return false;
    }
}

void recomp_dispatch(CpuContext* ctx, uint32_t va) {
    if (va - DD2_EXE_IMAGE_BASE < DD2_EXE_IMAGE_SIZE)
        dd2_exe_dispatch(ctx, va);
    else if (va - DD2_DLL_IMAGE_BASE < DD2_DLL_IMAGE_SIZE)
        dd2_dll_dispatch(ctx, va);
    else
        recomp_dispatch_external(ctx, va);
}
