#include "recomp_runtime.h"
#include "startup.h"
#include "dd5_images.h"
#include "pg50.h"

#include <string.h>

void dd5_exe_dispatch(CpuContext*, uint32_t);

static inline float dd5_fast_dt(float dt) {
    if (dt <= 0.0f) return dt;
    float fast = dt * 12.0f;
    return fast > 0.5f ? 0.5f : fast;
}

static bool dd5_tstring_equals(const uint8_t* mem, uint32_t tstr_slot_va, const char* target) {
    if (tstr_slot_va == 0u || tstr_slot_va > DD2_ARENA_SIZE - 4u) return false;
    uint32_t rep = mem_rd32(mem, tstr_slot_va);
    if (rep == 0u || rep > DD2_ARENA_SIZE - 4u) return false;
    uint32_t cstr_va = mem_rd32(mem, rep);
    if (cstr_va == 0u || cstr_va > DD2_ARENA_SIZE - 32u) return false;
    return strncmp((const char*)(mem + cstr_va), target, 32) == 0;
}

bool recomp_cheat_hook(CpuContext* ctx, uint32_t va, void (*orig)(CpuContext*)) {
    DD2Process* p = (DD2Process*)ctx;
    DD2CheatFlags* c = &p->cheats;
    switch (va) {
    case 0x0049BE40u: // TParty::LoseHeart (ret 0xc, returns al=1 while party stays)
        if (c->freeze_patience) {
            c->hit_freeze_patience++;
            ctx->eax = 1u;
            (void)pop32(ctx);
            ctx->esp += 12u;
            return true;
        }
        return false;
    case 0x004A8CC0u: // TPath::Advance (ret 0x14, float speed at [esp+0x14])
        if (c->turbo_flo) {
            c->hit_turbo_flo++;
            float spd = mem_rd_f32(ctx->mem, ctx->esp + 0x14u);
            mem_wr_f32(ctx->mem, ctx->esp + 0x14u, spd * 2.0f);
        }
        return false;
    case 0x0043E750u: // TOven::Update (ret 4, float dt at [esp+4])
        if (c->instant_cook && ctx->ecx && mem_rd8(ctx->mem, ctx->ecx + 0xd8u) != 0) {
            c->hit_instant_cook++;
            float dt = mem_rd_f32(ctx->mem, ctx->esp + 4u);
            mem_wr_f32(ctx->mem, ctx->esp + 4u, dd5_fast_dt(dt));
        }
        return false;
    case 0x004C1730u: // TScoreManager::AddActionScore (base points at [ecx + action*4 + 0xb4])
        if (c->double_score && ctx->ecx) {
            uint32_t action = mem_rd32(ctx->mem, ctx->esp + 8u);
            if (action < 24u) {
                uint32_t pt_va = ctx->ecx + 0xb4u + action * 4u;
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
    case 0x004C25E0u: // TScoreManager::AddTipScore (base tip at [ecx + 0xa4])
        if (c->double_score && ctx->ecx) {
            uint32_t pt_va = ctx->ecx + 0xa4u;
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
    case 0x004CABE0u: // GetNumUnlockedLevels (ret 8, by-value TString at [esp+4] — must run orig for ~TString)
        if (c->unlock_all && orig) {
            orig(ctx);
            c->hit_unlock_all++;
            if ((int32_t)ctx->eax < 10) ctx->eax = 10u;
            return true;
        }
        return false;
    case 0x00484590u: // GetEndlessUnlocked (ret 4, by-value TString at [esp+4] — must run orig for ~TString)
        if (c->unlock_all && orig) {
            orig(ctx);
            c->hit_unlock_all++;
            ctx->eax = 1u;
            return true;
        }
        return false;
    case 0x004C6890u: // GetIntSetting (ret 8, by-value TString key at [esp+4] — inject bonus_cash cleanly)
        if (c->bonus_cash > 0 && orig) {
            bool is_cash = dd5_tstring_equals(ctx->mem, ctx->esp + 4u, "dd5_cheats_cash");
            orig(ctx);
            if (is_cash) {
                c->hit_cheat_mode++;
                ctx->eax = (uint32_t)((int32_t)ctx->eax + c->bonus_cash);
            }
            return true;
        }
        return false;
    case 0x004C7190u: // IsCheatModeEnabled (ret 0) — caller-scoped (blocks broken 'C' DisplayDialog modal & map DB overwrite)
        {
            uint32_t caller = mem_rd32(ctx->mem, ctx->esp);
            bool allow =
                (c->pending_action == 1u && c->pending_ticks > 0u && caller == 0x00449b3eu) || // Gameplay Win Level
                (c->bonus_cash > 0 && caller == 0x004c97cau);                                  // Lua CheatsEnabled() for careerchoices.lua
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
    if (va - DD5_EXE_IMAGE_BASE < DD5_EXE_IMAGE_SIZE) {
        dd5_exe_dispatch(ctx, va);
    } else if (!pg50_dispatch_external((DD2Process*)ctx, va)) {
        recomp_dispatch_external(ctx, va);
    }
}
