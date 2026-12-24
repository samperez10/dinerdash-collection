#include "lingo_vm.h"
#include "afterburner_loader.h"
#include "audio_mixer.h"
#include "score_stage.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace dd {

static uint64_t steadyMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

DirectorVM::DirectorVM() {
    startEpochMs_ = steadyMs();
    actorList_ = LVal::makeList();
}

DirectorVM::~DirectorVM() = default;

void DirectorVM::registerLiftedScripts() {
    scripts_.clear();
    scriptsByName_.clear();
    size_t count = 0;
    const LingoScriptDesc* const* arr = getLiftedScripts(count);
    for (size_t i = 0; i < count; ++i) {
        const LingoScriptDesc* sd = arr[i];
        scripts_.push_back(sd);
        scriptsByName_[sd->castNameSym].push_back(sd);
    }
}

void DirectorVM::resetState() {
    globals_.clear();
    actorList_ = LVal::makeList();
    alertHook_ = LVal::voidVal();
    itemDelim_ = ',';
    quitRequested_ = false;
    startEpochMs_ = steadyMs();
}

uint32_t DirectorVM::internSymbol(std::string_view name) {
    std::string lo = toLowerAscii(name);
    uint32_t sid = findStaticSymbol(lo);
    if (sid != UINT32_MAX) return sid;
    auto it = dynSymbolMap_.find(lo);
    if (it != dynSymbolMap_.end()) return it->second;
    uint32_t id = Sym::kStaticCount + static_cast<uint32_t>(dynSymbols_.size());
    dynSymbols_.emplace_back(name);
    dynSymbolMap_.emplace(std::move(lo), id);
    return id;
}

std::string DirectorVM::symbolName(uint32_t id) const {
    if (id < Sym::kStaticCount) return staticSymbolName(id);
    uint32_t dynIdx = id - Sym::kStaticCount;
    if (dynIdx < dynSymbols_.size()) return dynSymbols_[dynIdx];
    return "";
}

const LingoScriptDesc* DirectorVM::findScriptByName(std::string_view name, std::string_view castLib) const {
    std::string lo = toLowerAscii(name);
    uint32_t sid = findStaticSymbol(lo);
    if (sid == UINT32_MAX) {
        auto it = dynSymbolMap_.find(lo);
        if (it == dynSymbolMap_.end()) return nullptr;
        sid = it->second;
    }
    auto it = scriptsByName_.find(sid);
    if (it == scriptsByName_.end() || it->second.empty()) return nullptr;
    if (!castLib.empty()) {
        for (const auto* sd : it->second) {
            if (cmpCaseInsensitive(sd->castLibName, castLib) == 0) return sd;
        }
    }
    return it->second.front();
}

const LingoScriptDesc* DirectorVM::findScriptByCastMember(int castLibNum, int memberNum) const {
    if (!engine_) return nullptr;
    CastLib* cl = engine_->assets().getCastLib(castLibNum);
    if (!cl) return nullptr;
    CastMember* cm = engine_->assets().findMember(castLibNum, memberNum);
    for (const auto* sd : scripts_) {
        if (cmpCaseInsensitive(sd->castLibName, cl->name) != 0) continue;
        if (cm && cm->scriptId > 0 && (sd->scriptNum + 1) == cm->scriptId) return sd;
        if (sd->castMemberNum == memberNum) return sd;
        if (cm && !cm->name.empty() && cmpCaseInsensitive(sd->castName, cm->name) == 0) return sd;
    }
    return nullptr;
}

const LingoScriptDesc* DirectorVM::findScriptByResId(std::string_view castLib, int resId) const {
    for (const auto* sd : scripts_) {
        if (sd->resId == resId && (castLib.empty() || cmpCaseInsensitive(sd->castLibName, castLib) == 0)) {
            return sd;
        }
    }
    return nullptr;
}

const LingoHandlerDesc* DirectorVM::findHandler(const LingoScriptDesc* script, uint32_t handlerSym) const {
    if (!script) return nullptr;
    for (int i = 0; i < script->handlerCount; ++i) {
        if (script->handlers[i].nameSym == handlerSym) return &script->handlers[i];
    }
    return nullptr;
}

LVal DirectorVM::literalToVal(const LingoLiteral& lit) const {
    switch (lit.kind) {
        case LingoLiteral::Kind::Int: return LVal::makeInt(lit.iVal);
        case LingoLiteral::Kind::Float: return LVal::makeFloat(lit.fVal);
        case LingoLiteral::Kind::Str: return LVal::makeString(lit.sVal ? lit.sVal : "");
    }
    return LVal::voidVal();
}

LVal DirectorVM::invokeHandler(const LingoScriptDesc* script, ScriptInstance* self,
                               const LingoHandlerDesc* h, LVal* args, int argc) {
    if (!h || !h->fn) return LVal::voidVal();
    static thread_local int s_depth = 0;
    if (s_depth >= 192) {
        if (s_depth < 210) {
            std::fprintf(stderr, "[Lingo] Deep call (%d): %s.%s\n", s_depth,
                         script && script->castName ? script->castName : "?",
                         h->name ? h->name : "?");
        }
        if (s_depth >= 210) return LVal::voidVal();
    }
    ++s_depth;
    LVal res = h->fn(*this, self, script, args, argc);
    --s_depth;
    return res;
}

LVal DirectorVM::invokeMovieHandler(uint32_t handlerSym, LVal* args, int argc) {
    // Only invoke handlers on actual Movie scripts (Lscr scriptFlags bit 0x2)
    for (const auto* sd : scripts_) {
        if ((sd->flags & 0x2u) == 0) continue;
        if (const LingoHandlerDesc* h = findHandler(sd, handlerSym)) {
            return invokeHandler(sd, nullptr, h, args, argc);
        }
    }
    return LVal::voidVal();
}

LVal DirectorVM::invokeInstanceHandler(std::shared_ptr<ScriptInstance> inst, uint32_t handlerSym,
                                       LVal* args, int argc, bool* handled) {
    if (!inst) {
        if (handled) *handled = false;
        return LVal::voidVal();
    }
    // Walk me -> ancestor chain
    std::shared_ptr<ScriptInstance> cur = inst;
    int depth = 0;
    while (cur && depth++ < 16) {
        if (const LingoHandlerDesc* h = findHandler(cur->script, handlerSym)) {
            if (handled) *handled = true;
            // Prepend receiver 'me' as param[0]
            std::vector<LVal> fullArgs;
            fullArgs.reserve(static_cast<size_t>(argc + 1));
            fullArgs.push_back(LVal::makeInstance(cur));
            for (int i = 0; i < argc; ++i) fullArgs.push_back(args[i]);
            return invokeHandler(cur->script, cur.get(), h, fullArgs.data(), static_cast<int>(fullArgs.size()));
        }
        auto it = cur->props.find(Sym::k_ancestor);
        if (it != cur->props.end() && it->second.type == LVal::Type::Instance && it->second.instPtr) {
            cur = it->second.instPtr;
        } else if (cur->ancestor.type == LVal::Type::Instance && cur->ancestor.instPtr) {
            cur = cur->ancestor.instPtr;
        } else {
            break;
        }
    }
    if (handled) *handled = false;
    return LVal::voidVal();
}

std::shared_ptr<ScriptInstance> DirectorVM::instantiateScript(const LingoScriptDesc* script,
                                                              LVal* args, int argc, bool callNew) {
    if (!script) return nullptr;
    auto inst = std::make_shared<ScriptInstance>();
    inst->script = script;
    for (int i = 0; i < script->propCount; ++i) {
        inst->props[script->propSyms[i]] = LVal::voidVal();
    }
    if (callNew) {
        if (const LingoHandlerDesc* h = findHandler(script, Sym::k_new)) {
            std::vector<LVal> fullArgs;
            fullArgs.reserve(static_cast<size_t>(argc + 1));
            fullArgs.push_back(LVal::makeInstance(inst));
            for (int i = 0; i < argc; ++i) fullArgs.push_back(args[i]);
            LVal r = invokeHandler(script, inst.get(), h, fullArgs.data(), static_cast<int>(fullArgs.size()));
            if (r.type == LVal::Type::Instance && r.instPtr) return r.instPtr;
        }
    }
    return inst;
}

LVal DirectorVM::callLocal(const LingoScriptDesc* script, ScriptInstance* self, int handlerIdx, const LVal& argList) {
    if (!script || handlerIdx < 0 || handlerIdx >= script->handlerCount) return LVal::voidVal();
    const LingoHandlerDesc* h = &script->handlers[handlerIdx];
    LVal* args = argList.argData();
    int argc = argList.argCount();
    // In Director bytecode, `handlerName(obj, ...)` compiles to localcall when the
    // current script also defines `handlerName`. If arg[0] is a different ScriptInstance,
    // dispatch polymorphically on arg[0] (matching Macromedia Director's runtime).
    if (argc >= 1 && args[0].type == LVal::Type::Instance && args[0].instPtr &&
        args[0].instPtr.get() != self) {
        bool handled = false;
        LVal r = invokeInstanceHandler(args[0].instPtr, h->nameSym,
                                       argc > 1 ? args + 1 : nullptr, argc - 1, &handled);
        if (handled) return r;
    }
    return invokeHandler(script, self, h, args, argc);
}

LVal DirectorVM::callExt(const LingoScriptDesc* script, ScriptInstance* self, uint32_t nameSym, const LVal& argList) {
    LVal* args = argList.argData();
    int argc = argList.argCount();

    // 1. Check built-ins first
    bool handled = false;
    LVal builtinRes = callBuiltin(nameSym, args, argc, handled);
    if (handled) return builtinRes;

    // 2. Check current script if local handler exists
    if (script) {
        if (const LingoHandlerDesc* h = findHandler(script, nameSym)) {
            return invokeHandler(script, self, h, args, argc);
        }
    }

    // 3. Check movie handlers (only movie scripts: flags & 0x2)
    for (const auto* sd : scripts_) {
        if ((sd->flags & 0x2u) == 0) continue;
        if (const LingoHandlerDesc* h = findHandler(sd, nameSym)) {
            return invokeHandler(sd, nullptr, h, args, argc);
        }
    }

    if (verboseLog) {
        std::fprintf(stderr, "[Lingo] Unhandled extcall: %s (argc=%d)\n", symbolName(nameSym).c_str(), argc);
    }
    return LVal::voidVal();
}

LVal DirectorVM::callObj(const LingoScriptDesc* script, ScriptInstance* self, uint32_t methodSym, const LVal& argList) {
    (void)script;
    (void)self;
    int argc = argList.argCount();
    if (argc <= 0) return LVal::voidVal();
    LVal* raw = argList.argData();
    LVal target = raw[0];
    LVal* margs = (argc > 1) ? (raw + 1) : nullptr;
    int margc = argc - 1;

    switch (target.type) {
        case LVal::Type::Instance: {
            bool h = false;
            LVal r = invokeInstanceHandler(target.instPtr, methodSym, margs, margc, &h);
            if (h) return r;
            if (methodSym == Sym::k_ilk) return LVal::makeSym(Sym::k_instance);
            if (methodSym == internSymbol("handlers")) {
                LVal res = LVal::makeList();
                std::shared_ptr<ScriptInstance> cur = target.instPtr;
                int depth = 0;
                while (cur && depth++ < 16) {
                    if (cur->script) {
                        for (int i = 0; i < cur->script->handlerCount; ++i) {
                            uint32_t hsym = cur->script->handlers[i].nameSym;
                            bool seen = false;
                            for (const auto& existing : res.listPtr->items) {
                                if (existing.type == LVal::Type::Symbol && existing.symId == hsym) {
                                    seen = true;
                                    break;
                                }
                            }
                            if (!seen) res.listPtr->items.push_back(LVal::makeSym(hsym));
                        }
                    }
                    auto it = cur->props.find(Sym::k_ancestor);
                    if (it != cur->props.end() && it->second.type == LVal::Type::Instance && it->second.instPtr) {
                        cur = it->second.instPtr;
                    } else if (cur->ancestor.type == LVal::Type::Instance && cur->ancestor.instPtr) {
                        cur = cur->ancestor.instPtr;
                    } else {
                        break;
                    }
                }
                return res;
            }
            if ((methodSym == Sym::k_getprop || methodSym == Sym::k_getaprop || methodSym == Sym::k_getat || methodSym == Sym::k_getpropref) && margc >= 1) {
                LVal cur = target;
                for (int i = 0; i < margc; ++i) {
                    if (cur.type == LVal::Type::Instance) {
                        uint32_t ksym = (margs[i].type == LVal::Type::Symbol) ? margs[i].symId : internSymbol(margs[i].toString(this));
                        LVal pv = getSelfProp(cur.instPtr.get(), ksym);
                        if (!pv.isVoid()) {
                            cur = std::move(pv);
                        } else {
                            bool handled = false;
                            LVal r = invokeInstanceHandler(cur.instPtr, Sym::k_getat, &margs[i], 1, &handled);
                            cur = handled ? std::move(r) : LVal::voidVal();
                        }
                    } else if (cur.type == LVal::Type::PropList) {
                        cur = callPropListMethod(cur, Sym::k_getprop, &margs[i], 1);
                    } else if (cur.type == LVal::Type::List) {
                        cur = callListMethod(cur, Sym::k_getat, &margs[i], 1);
                    } else if (cur.type == LVal::Type::Point) {
                        int idx = margs[i].toInt();
                        cur = (idx == 1) ? LVal::makeFloat(cur.pt.h)
                            : ((idx == 2) ? LVal::makeFloat(cur.pt.v) : LVal::voidVal());
                    } else if (cur.type == LVal::Type::Vec3) {
                        int idx = margs[i].toInt();
                        cur = (idx == 1) ? LVal::makeFloat(cur.vec.x)
                            : ((idx == 2) ? LVal::makeFloat(cur.vec.y)
                            : ((idx == 3) ? LVal::makeFloat(cur.vec.z) : LVal::voidVal()));
                    } else if (cur.type == LVal::Type::Rect) {
                        cur = callRectMethod(cur, Sym::k_getat, &margs[i], 1);
                    } else {
                        return LVal::voidVal();
                    }
                }
                return cur;
            }
            if ((methodSym == Sym::k_setprop || methodSym == Sym::k_setaprop || methodSym == Sym::k_setat) && margc >= 2) {
                LVal cur = target;
                for (int i = 0; i + 2 < margc; ++i) {
                    if (cur.type == LVal::Type::Instance) {
                        uint32_t ksym = (margs[i].type == LVal::Type::Symbol) ? margs[i].symId : internSymbol(margs[i].toString(this));
                        cur = getSelfProp(cur.instPtr.get(), ksym);
                    } else if (cur.type == LVal::Type::PropList) {
                        cur = callPropListMethod(cur, Sym::k_getaprop, &margs[i], 1);
                    } else if (cur.type == LVal::Type::List) {
                        cur = callListMethod(cur, Sym::k_getat, &margs[i], 1);
                    }
                }
                const LVal& lastK = margs[margc - 2];
                const LVal& val = margs[margc - 1];
                if (cur.type == LVal::Type::Instance) {
                    uint32_t ksym = (lastK.type == LVal::Type::Symbol) ? lastK.symId : internSymbol(lastK.toString(this));
                    setSelfProp(cur.instPtr.get(), ksym, val);
                } else if (cur.type == LVal::Type::PropList) {
                    LVal tmp[2] = {lastK, val};
                    callPropListMethod(cur, Sym::k_setaprop, tmp, 2);
                } else if (cur.type == LVal::Type::List) {
                    LVal tmp[2] = {lastK, val};
                    callListMethod(cur, Sym::k_setat, tmp, 2);
                }
                return LVal::voidVal();
            }
            if (methodSym == Sym::k_count && target.instPtr) {
                if (margc >= 1) {
                    uint32_t ksym = (margs[0].type == LVal::Type::Symbol) ? margs[0].symId : internSymbol(margs[0].toString(this));
                    LVal pv = getSelfProp(target.instPtr.get(), ksym);
                    if (pv.type == LVal::Type::List && pv.listPtr) return LVal::makeInt(static_cast<int32_t>(pv.listPtr->items.size()));
                    if (pv.type == LVal::Type::PropList && pv.propListPtr) return LVal::makeInt(static_cast<int32_t>(pv.propListPtr->entries.size()));
                    if (pv.type == LVal::Type::String) return LVal::makeInt(static_cast<int32_t>(pv.str.size()));
                    if (pv.type == LVal::Type::Instance && pv.instPtr) return LVal::makeInt(static_cast<int32_t>(pv.instPtr->props.size()));
                    return LVal::makeInt(0);
                }
                return LVal::makeInt(static_cast<int32_t>(target.instPtr->props.size()));
            }
            if (methodSym == Sym::k_findpos && margc >= 1 && target.instPtr) {
                uint32_t ksym = (margs[0].type == LVal::Type::Symbol) ? margs[0].symId : internSymbol(margs[0].toString(this));
                return target.instPtr->props.count(ksym) ? LVal::makeInt(1) : LVal::voidVal();
            }
            return LVal::voidVal();
        }
        case LVal::Type::ScriptRef: {
            if (methodSym == Sym::k_new) {
                auto inst = instantiateScript(target.scriptDesc, margs, margc, true);
                return inst ? LVal::makeInstance(inst) : LVal::voidVal();
            }
            if (methodSym == Sym::k_rawnew) {
                auto inst = instantiateScript(target.scriptDesc, margs, margc, false);
                return inst ? LVal::makeInstance(inst) : LVal::voidVal();
            }
            if (methodSym == internSymbol("handlers") && target.scriptDesc) {
                LVal res = LVal::makeList();
                for (int i = 0; i < target.scriptDesc->handlerCount; ++i) {
                    res.listPtr->items.push_back(LVal::makeSym(target.scriptDesc->handlers[i].nameSym));
                }
                return res;
            }
            if (const LingoHandlerDesc* h = findHandler(target.scriptDesc, methodSym)) {
                return invokeHandler(target.scriptDesc, nullptr, h, margs, margc);
            }
            return LVal::voidVal();
        }
        case LVal::Type::List:
            return callListMethod(target, methodSym, margs, margc);
        case LVal::Type::PropList:
            return callPropListMethod(target, methodSym, margs, margc);
        case LVal::Type::Image:
            return callImageMethod(target, methodSym, margs, margc);
        case LVal::Type::SoundRef:
            return callSoundMethod(target.iVal, methodSym, margs, margc);
        case LVal::Type::Point: {
            if (methodSym == Sym::k_count) return LVal::makeInt(2);
            if (methodSym == Sym::k_duplicate) return target;
            if (methodSym == Sym::k_inside && margc >= 1 && margs[0].type == LVal::Type::Rect) {
                const LRect& r = margs[0].rect;
                return LVal::makeInt((target.pt.h >= r.left && target.pt.h < r.right &&
                                      target.pt.v >= r.top && target.pt.v < r.bottom) ? 1 : 0);
            }
            if (methodSym == Sym::k_getat && margc >= 1) {
                int idx = margs[0].toInt();
                if (idx == 1) return LVal::makeFloat(target.pt.h);
                if (idx == 2) return LVal::makeFloat(target.pt.v);
            }
            return LVal::voidVal();
        }
        case LVal::Type::Vec3: {
            if (methodSym == Sym::k_count) return LVal::makeInt(3);
            if (methodSym == Sym::k_duplicate) return target;
            if (methodSym == Sym::k_getat && margc >= 1) {
                int idx = margs[0].toInt();
                if (idx == 1) return LVal::makeFloat(target.vec.x);
                if (idx == 2) return LVal::makeFloat(target.vec.y);
                if (idx == 3) return LVal::makeFloat(target.vec.z);
            }
            if (methodSym == internSymbol("distanceto") && margc >= 1 && margs[0].type == LVal::Type::Vec3) {
                double dx = target.vec.x - margs[0].vec.x;
                double dy = target.vec.y - margs[0].vec.y;
                double dz = target.vec.z - margs[0].vec.z;
                return LVal::makeFloat(std::sqrt(dx * dx + dy * dy + dz * dz));
            }
            if (methodSym == internSymbol("normalize")) {
                double len = std::sqrt(target.vec.x * target.vec.x + target.vec.y * target.vec.y + target.vec.z * target.vec.z);
                if (len > 1e-9) {
                    return LVal::makeVec3(target.vec.x / len, target.vec.y / len, target.vec.z / len);
                }
                return LVal::makeVec3(0, 0, 0);
            }
            return LVal::voidVal();
        }
        case LVal::Type::Rect:
            return callRectMethod(target, methodSym, margs, margc);
        case LVal::Type::XtraRef: {
            if (methodSym == Sym::k_new) {
                return target; // Xtra instance is itself
            }
            if (methodSym == Sym::k_pfsetfullscreen) {
                return LVal::makeInt(1); // Android is always fullscreen
            }
            return LVal::voidVal();
        }
        case LVal::Type::VarRef: {
            if (methodSym == Sym::k_getpropref && margc >= 2) {
                auto cr = std::make_shared<ChunkRef>();
                cr->target = target;
                cr->chunkKind = margs[0].symId;
                cr->first = margs[1].toInt();
                cr->last = (margc >= 3) ? margs[2].toInt() : cr->first;
                LVal out;
                out.type = LVal::Type::ChunkRef;
                out.chunkPtr = cr;
                return out;
            }
            return LVal::voidVal();
        }
        case LVal::Type::ChunkRef: {
            if (target.chunkPtr && target.chunkPtr->target.type == LVal::Type::VarRef && target.chunkPtr->target.varPtr) {
                std::string s = target.chunkPtr->target.varPtr->toString(this);
                std::string rep = (margc >= 1) ? margs[0].toString(this) : "";
                int mode = 0;
                if (methodSym == Sym::k_setcontentsbefore) mode = 1;
                else if (methodSym == Sym::k_setcontentsafter) mode = 2;
                mutateLingoChunk(s, itemDelim_, target.chunkPtr->chunkKind,
                                 target.chunkPtr->first, target.chunkPtr->last, rep, mode);
                *target.chunkPtr->target.varPtr = LVal::makeString(std::move(s));
            }
            return LVal::voidVal();
        }
        case LVal::Type::String: {
            // Chunk count / getProp on strings: str.count(#line), str.getProp(#char, a, b)
            if (methodSym == Sym::k_count && margc >= 1) {
                uint32_t kind = margs[0].symId;
                const std::string& s = target.str;
                int cnt = 0;
                if (kind == Sym::k_char) cnt = static_cast<int>(s.size());
                else if (kind == Sym::k_word) {
                    size_t i = 0;
                    while (i < s.size()) {
                        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
                        if (i >= s.size()) break;
                        ++cnt;
                        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
                    }
                } else if (kind == Sym::k_item) {
                    cnt = s.empty() ? 0 : 1;
                    for (char c : s) if (c == itemDelim_) ++cnt;
                } else if (kind == Sym::k_line) {
                    cnt = s.empty() ? 0 : 1;
                    for (size_t i = 0; i < s.size(); ++i) {
                        if (s[i] == '\r' || s[i] == '\n') {
                            ++cnt;
                            if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
                        }
                    }
                }
                return LVal::makeInt(cnt);
            }
            if ((methodSym == Sym::k_getprop || methodSym == Sym::k_getpropref) && margc >= 2) {
                uint32_t kind = margs[0].symId;
                int a = margs[1].toInt();
                int b = (margc >= 3) ? margs[2].toInt() : a;
                int fc = 0, lc = 0, fw = 0, lw = 0, fi = 0, li = 0, fl = 0, ll = 0;
                if (kind == Sym::k_char) { fc = a; lc = b; }
                else if (kind == Sym::k_word) { fw = a; lw = b; }
                else if (kind == Sym::k_item) { fi = a; li = b; }
                else if (kind == Sym::k_line) { fl = a; ll = b; }
                return LVal::makeString(extractLingoChunk(target.str, itemDelim_, fc, lc, fw, lw, fi, li, fl, ll));
            }
            return LVal::voidVal();
        }
        case LVal::Type::MemberRef: {
            if (!engine_) return LVal::voidVal();
            CastMember* cm = engine_->assets().findMember(target.mem.castLib, target.mem.memberNum);
            if (!cm && !target.mem.name.empty()) cm = engine_->assets().findMemberByName(target.mem.name, target.mem.castLib);
            if (cm && methodSym == Sym::k_count && margc >= 1) {
                LVal strTarget = LVal::makeString(cm->text);
                LVal callArgs = LVal::makeArgList({strTarget, margs[0]}, true);
                return callObj(script, self, Sym::k_count, callArgs);
            }
            if (cm && methodSym == Sym::k_getprop && margc >= 2) {
                uint32_t kind = margs[0].symId;
                int a = margs[1].toInt();
                int b = (margc >= 3) ? margs[2].toInt() : a;
                int fc = 0, lc = 0, fw = 0, lw = 0, fi = 0, li = 0, fl = 0, ll = 0;
                if (kind == Sym::k_char) { fc = a; lc = b; }
                else if (kind == Sym::k_word) { fw = a; lw = b; }
                else if (kind == Sym::k_item) { fi = a; li = b; }
                else if (kind == Sym::k_line) { fl = a; ll = b; }
                return LVal::makeString(extractLingoChunk(cm->text, itemDelim_, fc, lc, fw, lw, fi, li, fl, ll));
            }
            if (cm && methodSym == Sym::k_duplicate) {
                auto img = engine_->assets().getMemberImage(cm);
                if (img) return LVal::makeImage(img->duplicate());
            }
            return LVal::voidVal();
        }
        case LVal::Type::SpriteRef: {
            if (engine_) {
                engine_->sendSprite(target.iVal, methodSym, margs, margc);
            }
            return LVal::voidVal();
        }
        default:
            return LVal::voidVal();
    }
}

// ============================================================================
// Globals, Self Props, Object Props, Movie Props
// ============================================================================

LVal DirectorVM::getGlobal(uint32_t symId) {
    auto it = globals_.find(symId);
    return (it != globals_.end()) ? it->second : LVal::voidVal();
}

void DirectorVM::setGlobal(uint32_t symId, LVal v) {
    globals_[symId] = std::move(v);
}

LVal DirectorVM::getSelfProp(ScriptInstance* self, uint32_t symId) {
    if (!self) return LVal::voidVal();
    if (symId == Sym::k_ancestor && !self->ancestor.isVoid()) return self->ancestor;
    auto it = self->props.find(symId);
    if (it != self->props.end()) return it->second;
    if (symId == internSymbol("spriteNum")) return LVal::makeInt(self->spriteNum);
    if (self->ancestor.type == LVal::Type::Instance && self->ancestor.instPtr) {
        return getSelfProp(self->ancestor.instPtr.get(), symId);
    }
    return LVal::voidVal();
}

void DirectorVM::setSelfProp(ScriptInstance* self, uint32_t symId, LVal v) {
    if (!self) return;
    if (symId == Sym::k_ancestor) {
        self->ancestor = v;
        self->props[symId] = std::move(v);
        return;
    }
    auto it = self->props.find(symId);
    if (it != self->props.end()) {
        it->second = std::move(v);
        return;
    }
    if (self->ancestor.type == LVal::Type::Instance && self->ancestor.instPtr) {
        auto ait = self->ancestor.instPtr->props.find(symId);
        if (ait != self->ancestor.instPtr->props.end()) {
            ait->second = std::move(v);
            return;
        }
    }
    self->props[symId] = std::move(v);
}

LVal DirectorVM::makeGlobalVarRef(const LingoScriptDesc* script, int lnamIdx) {
    if (!script || lnamIdx < 0 || lnamIdx >= script->lnamCount) return LVal::voidVal();
    uint32_t sym = script->lnamSyms[lnamIdx];
    auto& ref = globals_[sym];
    return LVal::makeVarRef(&ref);
}

LVal DirectorVM::makeSelfPropVarRef(ScriptInstance* self, const LingoScriptDesc* script, int lnamIdx) {
    if (!self || !script || lnamIdx < 0 || lnamIdx >= script->lnamCount) return LVal::voidVal();
    uint32_t sym = script->lnamSyms[lnamIdx];
    auto& ref = self->props[sym];
    return LVal::makeVarRef(&ref);
}

LVal DirectorVM::getObjProp(const LVal& obj, uint32_t symId) {
    if (symId == internSymbol("voidp")) return LVal::makeInt(obj.isVoid() ? 1 : 0);
    if (symId == internSymbol("integerp")) return LVal::makeInt(obj.type == LVal::Type::Int ? 1 : 0);
    if (symId == internSymbol("floatp")) return LVal::makeInt(obj.type == LVal::Type::Float ? 1 : 0);
    if (symId == internSymbol("stringp")) return LVal::makeInt(obj.type == LVal::Type::String ? 1 : 0);
    if (symId == internSymbol("symbolp")) return LVal::makeInt(obj.type == LVal::Type::Symbol ? 1 : 0);
    if (symId == internSymbol("listp"))
        return LVal::makeInt((obj.type == LVal::Type::List || obj.type == LVal::Type::PropList ||
                              obj.type == LVal::Type::Point || obj.type == LVal::Type::Rect) ? 1 : 0);
    if (symId == internSymbol("objectp"))
        return LVal::makeInt((obj.type == LVal::Type::Instance || obj.type == LVal::Type::List ||
                              obj.type == LVal::Type::PropList || obj.type == LVal::Type::Image ||
                              obj.type == LVal::Type::XtraRef) ? 1 : 0);
    if (symId == Sym::k_ilk) {
        switch (obj.type) {
            case LVal::Type::Void: return LVal::makeSym(Sym::k_void);
            case LVal::Type::Int: return LVal::makeSym(Sym::k_integer);
            case LVal::Type::Float: return LVal::makeSym(Sym::k_float);
            case LVal::Type::String: return LVal::makeSym(Sym::k_string);
            case LVal::Type::Symbol: return LVal::makeSym(Sym::k_symbol);
            case LVal::Type::List: return LVal::makeSym(Sym::k_list);
            case LVal::Type::PropList: return LVal::makeSym(Sym::k_proplist);
            case LVal::Type::Point: return LVal::makeSym(Sym::k_point);
            case LVal::Type::Vec3: return LVal::makeSym(internSymbol("vector"));
            case LVal::Type::Rect: return LVal::makeSym(Sym::k_rect);
            case LVal::Type::Color: return LVal::makeSym(Sym::k_color);
            case LVal::Type::Instance: return LVal::makeSym(Sym::k_instance);
            case LVal::Type::MemberRef: return LVal::makeSym(Sym::k_member);
            case LVal::Type::SpriteRef: return LVal::makeSym(Sym::k_sprite);
            case LVal::Type::Image: return LVal::makeSym(Sym::k_image);
            default: return LVal::makeSym(Sym::k_object);
        }
    }

    switch (obj.type) {
        case LVal::Type::Instance:
            return getSelfProp(obj.instPtr.get(), symId);

        case LVal::Type::PropList: {
            if (!obj.propListPtr) return LVal::voidVal();
            if (symId == Sym::k_count) return LVal::makeInt(static_cast<int32_t>(obj.propListPtr->entries.size()));
            LVal keySym = LVal::makeSym(symId);
            std::string keyStr = symbolName(symId);
            for (const auto& kv : obj.propListPtr->entries) {
                if (kv.first.type == LVal::Type::Symbol && kv.first.symId == symId) return kv.second;
                if (kv.first.type == LVal::Type::String && cmpCaseInsensitive(kv.first.str, keyStr) == 0) return kv.second;
            }
            return LVal::voidVal();
        }

        case LVal::Type::List: {
            if (!obj.listPtr) return LVal::voidVal();
            if (symId == Sym::k_count) return LVal::makeInt(static_cast<int32_t>(obj.listPtr->items.size()));
            return LVal::voidVal();
        }

        case LVal::Type::String: {
            if (symId == Sym::k_count || symId == internSymbol("length")) {
                return LVal::makeInt(static_cast<int32_t>(obj.str.size()));
            }
            if (symId == internSymbol("chartonum")) {
                return LVal::makeInt(obj.str.empty() ? 0 : static_cast<unsigned char>(obj.str[0]));
            }
            return LVal::voidVal();
        }

        case LVal::Type::Point: {
            if (symId == Sym::k_loch) return LVal::makeFloat(obj.pt.h);
            if (symId == Sym::k_locv) return LVal::makeFloat(obj.pt.v);
            return LVal::voidVal();
        }

        case LVal::Type::Vec3: {
            if (symId == internSymbol("x")) return LVal::makeFloat(obj.vec.x);
            if (symId == internSymbol("y")) return LVal::makeFloat(obj.vec.y);
            if (symId == internSymbol("z")) return LVal::makeFloat(obj.vec.z);
            if (symId == internSymbol("magnitude") || symId == internSymbol("length")) {
                return LVal::makeFloat(std::sqrt(obj.vec.x * obj.vec.x + obj.vec.y * obj.vec.y + obj.vec.z * obj.vec.z));
            }
            return LVal::voidVal();
        }

        case LVal::Type::Rect: {
            if (symId == Sym::k_left) return LVal::makeFloat(obj.rect.left);
            if (symId == Sym::k_top) return LVal::makeFloat(obj.rect.top);
            if (symId == Sym::k_right) return LVal::makeFloat(obj.rect.right);
            if (symId == Sym::k_bottom) return LVal::makeFloat(obj.rect.bottom);
            if (symId == Sym::k_width) return LVal::makeFloat(obj.rect.width());
            if (symId == Sym::k_height) return LVal::makeFloat(obj.rect.height());
            return LVal::voidVal();
        }

        case LVal::Type::Color: {
            if (symId == Sym::k_red) return LVal::makeInt(obj.col.r);
            if (symId == Sym::k_green) return LVal::makeInt(obj.col.g);
            if (symId == Sym::k_blue) return LVal::makeInt(obj.col.b);
            return LVal::voidVal();
        }

        case LVal::Type::Image: {
            if (!obj.imgPtr) return LVal::voidVal();
            if (symId == Sym::k_width) return LVal::makeInt(obj.imgPtr->width);
            if (symId == Sym::k_height) return LVal::makeInt(obj.imgPtr->height);
            if (symId == Sym::k_rect) return LVal::makeRect(0, 0, obj.imgPtr->width, obj.imgPtr->height);
            if (symId == Sym::k_depth) return LVal::makeInt(obj.imgPtr->depth);
            if (symId == Sym::k_usealpha) return LVal::makeInt(obj.imgPtr->useAlpha ? 1 : 0);
            return LVal::voidVal();
        }

        case LVal::Type::MemberRef: {
            if (!engine_) return LVal::voidVal();
            CastMember* cm = engine_->assets().findMember(obj.mem.castLib, obj.mem.memberNum);
            if (!cm && !obj.mem.name.empty()) cm = engine_->assets().findMemberByName(obj.mem.name, obj.mem.castLib);
            if (!cm) {
                if (symId == Sym::k_number) return LVal::makeInt(-1);
                if (symId == Sym::k_type) return LVal::makeSym(Sym::k_empty);
                return LVal::voidVal();
            }
            if (symId == Sym::k_name) return LVal::makeString(cm->name);
            if (symId == Sym::k_number || symId == Sym::k_membernum) return LVal::makeInt(cm->memberNum);
            if (symId == Sym::k_castlibnum) return LVal::makeInt(cm->castLibNum);
            if (symId == Sym::k_text) return LVal::makeString(cm->text);
            if (symId == Sym::k_html) return LVal::makeString(cm->html.empty() ? cm->text : cm->html);
            if (symId == Sym::k_type) {
                switch (cm->castType) {
                    case 1: return LVal::makeSym(Sym::k_bitmap);
                    case 2: return LVal::makeSym(Sym::k_filmloop);
                    case 4: return LVal::makeSym(Sym::k_palette);
                    case 6: return LVal::makeSym(Sym::k_sound);
                    case 11: return LVal::makeSym(Sym::k_script);
                    case 15: return LVal::makeSym(cm->isFont ? Sym::k_font : Sym::k_text);
                    default: return LVal::makeSym(Sym::k_empty);
                }
            }
            if (symId == Sym::k_image) {
                auto img = engine_->assets().getMemberImage(cm);
                return img ? LVal::makeImage(img) : LVal::voidVal();
            }
            if (symId == Sym::k_rect) {
                auto img = engine_->assets().getMemberImage(cm);
                if (img) return LVal::makeRect(0, 0, img->width, img->height);
                return LVal::makeRect(0, 0, cm->bmWidth, cm->bmHeight);
            }
            if (symId == Sym::k_width) {
                auto img = engine_->assets().getMemberImage(cm);
                return LVal::makeInt(img ? img->width : cm->bmWidth);
            }
            if (symId == Sym::k_height) {
                auto img = engine_->assets().getMemberImage(cm);
                return LVal::makeInt(img ? img->height : cm->bmHeight);
            }
            if (symId == Sym::k_regpoint) {
                return LVal::makePoint(cm->regX, cm->regY);
            }
            if (symId == Sym::k_depth) return LVal::makeInt(cm->bmDepth);
            if (symId == Sym::k_usealpha) return LVal::makeInt((cm->bmFlags & 0x10) ? 1 : 0);
            if (symId == Sym::k_script) {
                const LingoScriptDesc* sd = findScriptByCastMember(cm->castLibNum, cm->memberNum);
                if (!sd && !cm->name.empty()) {
                    CastLib* cl = engine_->assets().getCastLib(cm->castLibNum);
                    sd = findScriptByName(cm->name, cl ? cl->name : std::string_view{});
                }
                return sd ? LVal::makeScriptRef(sd) : LVal::voidVal();
            }
            if (symId == Sym::k_font) return LVal::makeString(cm->textStyle.fontName);
            if (symId == Sym::k_fontsize) return LVal::makeInt(cm->textStyle.fontSize);
            if (symId == Sym::k_color) return LVal::makeColor(cm->textStyle.r, cm->textStyle.g, cm->textStyle.b);
            if (symId == internSymbol("duration") && cm->castType == 6) {
                if (engine_->assets().ensureSoundDecoded(cm) && cm->sound.sampleRate > 0) {
                    size_t frames = cm->sound.pcm.size() / static_cast<size_t>(std::max(1, cm->sound.channels));
                    return LVal::makeInt(static_cast<int32_t>((frames * 1000ULL) / static_cast<size_t>(cm->sound.sampleRate)));
                }
                return LVal::makeInt(0);
            }
            return LVal::voidVal();
        }

        case LVal::Type::SpriteRef: {
            if (!engine_) return LVal::voidVal();
            const SpriteState& sp = engine_->sprite(obj.iVal);
            if (symId == Sym::k_member) return LVal::makeMemberRef(sp.castLib, sp.memberNum);
            if (symId == Sym::k_membernum) return LVal::makeInt(sp.memberNum);
            if (symId == Sym::k_castlibnum) return LVal::makeInt(sp.castLib);
            if (symId == Sym::k_loc) return LVal::makePoint(sp.locH, sp.locV);
            if (symId == Sym::k_loch) return LVal::makeFloat(sp.locH);
            if (symId == Sym::k_locv) return LVal::makeFloat(sp.locV);
            if (symId == Sym::k_locz) return LVal::makeInt(sp.locZ ? sp.locZ : sp.channel);
            if (symId == Sym::k_rect) {
                LRect r = engine_->spriteRect(obj.iVal);
                return LVal::makeRect(r.left, r.top, r.right, r.bottom);
            }
            if (symId == Sym::k_left) return LVal::makeFloat(engine_->spriteRect(obj.iVal).left);
            if (symId == Sym::k_top) return LVal::makeFloat(engine_->spriteRect(obj.iVal).top);
            if (symId == Sym::k_right) return LVal::makeFloat(engine_->spriteRect(obj.iVal).right);
            if (symId == Sym::k_bottom) return LVal::makeFloat(engine_->spriteRect(obj.iVal).bottom);
            if (symId == Sym::k_width) return LVal::makeFloat(engine_->spriteRect(obj.iVal).width());
            if (symId == Sym::k_height) return LVal::makeFloat(engine_->spriteRect(obj.iVal).height());
            if (symId == Sym::k_visible) return LVal::makeInt(sp.visible ? 1 : 0);
            if (symId == Sym::k_blend || symId == Sym::k_blendlevel) return LVal::makeInt(sp.blend);
            if (symId == Sym::k_ink) return LVal::makeInt(sp.ink);
            if (symId == Sym::k_rotation) return LVal::makeFloat(sp.rotation);
            if (symId == Sym::k_skew) return LVal::makeFloat(sp.skew);
            if (symId == Sym::k_fliph) return LVal::makeInt(sp.flipH ? 1 : 0);
            if (symId == Sym::k_flipv) return LVal::makeInt(sp.flipV ? 1 : 0);
            if (symId == Sym::k_puppet) return LVal::makeInt(sp.puppet ? 1 : 0);
            if (symId == Sym::k_color || symId == Sym::k_forecolor) {
                return LVal::makeColor(sp.foreColor.r, sp.foreColor.g, sp.foreColor.b, sp.foreColor.isPaletteIndex, sp.foreColor.paletteIdx);
            }
            if (symId == Sym::k_bgcolor) {
                return LVal::makeColor(sp.bgColor.r, sp.bgColor.g, sp.bgColor.b, sp.bgColor.isPaletteIndex, sp.bgColor.paletteIdx);
            }
            if (symId == Sym::k_scriptinstancelist) {
                return sp.scriptInstanceList;
            }
            if (symId == Sym::k_cursor) return LVal::makeInt(sp.cursor);
            return LVal::voidVal();
        }

        case LVal::Type::CastLibRef: {
            if (!engine_) return LVal::voidVal();
            CastLib* cl = engine_->assets().getCastLib(obj.iVal);
            if (!cl) return LVal::voidVal();
            if (symId == Sym::k_name) return LVal::makeString(cl->name);
            if (symId == Sym::k_number) return LVal::makeInt(cl->number);
            if (symId == Sym::k_member) return LVal::makeInt(static_cast<int32_t>(cl->members.size()) - 1);
            return LVal::voidVal();
        }

        case LVal::Type::SoundRef: {
            if (!engine_) return LVal::voidVal();
            if (symId == Sym::k_volume) return LVal::makeInt(engine_->audio().getVolume(obj.iVal));
            if (symId == Sym::k_status) return LVal::makeInt(engine_->audio().getStatus(obj.iVal));
            return LVal::voidVal();
        }

        case LVal::Type::WindowRef: {
            if (symId == Sym::k_rect) return LVal::makeRect(0, 0, DirectorEngine::kStageW, DirectorEngine::kStageH);
            if (symId == Sym::k_image && engine_) return LVal::makeImage(engine_->stageImage());
            if (symId == Sym::k_titlebaroptions) return LVal::makeTopObj(Sym::k_titlebaroptions);
            return LVal::voidVal();
        }

        case LVal::Type::TopObj: {
            if (symId == Sym::k_displaytemplate) return LVal::makeTopObj(Sym::k_displaytemplate);
            if (symId == Sym::k_titlebaroptions) return LVal::makeTopObj(Sym::k_titlebaroptions);
            if (symId == Sym::k_stage) return LVal::makeWindowRef("stage");
            return LVal::voidVal();
        }

        default:
            return LVal::voidVal();
    }
}

void DirectorVM::setObjProp(LVal& obj, uint32_t symId, LVal val) {
    switch (obj.type) {
        case LVal::Type::Vec3:
            if (symId == internSymbol("x")) obj.vec.x = val.toFloat();
            else if (symId == internSymbol("y")) obj.vec.y = val.toFloat();
            else if (symId == internSymbol("z")) obj.vec.z = val.toFloat();
            return;

        case LVal::Type::Instance:
            setSelfProp(obj.instPtr.get(), symId, std::move(val));
            return;

        case LVal::Type::PropList: {
            if (!obj.propListPtr) return;
            std::string keyStr = symbolName(symId);
            for (auto& kv : obj.propListPtr->entries) {
                if ((kv.first.type == LVal::Type::Symbol && kv.first.symId == symId) ||
                    (kv.first.type == LVal::Type::String && cmpCaseInsensitive(kv.first.str, keyStr) == 0)) {
                    kv.second = std::move(val);
                    return;
                }
            }
            obj.propListPtr->entries.emplace_back(LVal::makeSym(symId), std::move(val));
            return;
        }

        case LVal::Type::SpriteRef: {
            if (!engine_) return;
            SpriteState& sp = engine_->sprite(obj.iVal);
            if (symId == Sym::k_member) {
                if (val.type == LVal::Type::MemberRef) {
                    sp.castLib = val.mem.castLib;
                    sp.memberNum = val.mem.memberNum;
                    if (sp.memberNum == 0 && !val.mem.name.empty()) {
                        if (CastMember* cm = engine_->assets().findMemberByName(val.mem.name, val.mem.castLib)) {
                            sp.castLib = cm->castLibNum;
                            sp.memberNum = cm->memberNum;
                        }
                    }
                } else if (val.type == LVal::Type::String) {
                    if (CastMember* cm = engine_->assets().findMemberByName(val.str)) {
                        sp.castLib = cm->castLibNum;
                        sp.memberNum = cm->memberNum;
                    }
                } else if (val.type == LVal::Type::Int) {
                    sp.memberNum = val.iVal;
                }
                sp.hasCustomSize = false;
            } else if (symId == Sym::k_membernum) {
                sp.memberNum = val.toInt();
                sp.hasCustomSize = false;
            } else if (symId == Sym::k_castlibnum) {
                sp.castLib = val.toInt();
            } else if (symId == Sym::k_loc && val.type == LVal::Type::Point) {
                sp.locH = val.pt.h;
                sp.locV = val.pt.v;
            } else if (symId == Sym::k_loch) {
                sp.locH = val.toFloat();
            } else if (symId == Sym::k_locv) {
                sp.locV = val.toFloat();
            } else if (symId == Sym::k_locz) {
                sp.locZ = val.toInt();
            } else if (symId == Sym::k_rect && val.type == LVal::Type::Rect) {
                sp.width = val.rect.width();
                sp.height = val.rect.height();
                sp.hasCustomSize = true;
                // Compute loc from rect + regPoint
                double rx = sp.width * 0.5, ry = sp.height * 0.5;
                if (CastMember* cm = engine_->assets().findMember(sp.castLib, sp.memberNum)) {
                    if (cm->bmWidth > 0 && cm->bmHeight > 0) {
                        rx = (cm->regX / double(cm->bmWidth)) * sp.width;
                        ry = (cm->regY / double(cm->bmHeight)) * sp.height;
                    }
                }
                sp.locH = val.rect.left + rx;
                sp.locV = val.rect.top + ry;
            } else if (symId == Sym::k_width) {
                sp.width = val.toFloat();
                sp.hasCustomSize = true;
            } else if (symId == Sym::k_height) {
                sp.height = val.toFloat();
                sp.hasCustomSize = true;
            } else if (symId == Sym::k_visible) {
                sp.visible = val.isTruthy();
            } else if (symId == Sym::k_blend || symId == Sym::k_blendlevel) {
                sp.blend = std::clamp(val.toInt(), 0, 100);
            } else if (symId == Sym::k_ink) {
                sp.ink = val.toInt();
            } else if (symId == Sym::k_rotation) {
                sp.rotation = val.toFloat();
            } else if (symId == Sym::k_skew) {
                sp.skew = val.toFloat();
            } else if (symId == Sym::k_fliph) {
                sp.flipH = val.isTruthy();
            } else if (symId == Sym::k_flipv) {
                sp.flipV = val.isTruthy();
            } else if (symId == Sym::k_puppet) {
                sp.puppet = val.isTruthy();
            } else if (symId == Sym::k_color || symId == Sym::k_forecolor) {
                if (val.type == LVal::Type::Color) sp.foreColor = val.col;
                else sp.foreColor = {0, 0, 0, true, val.toInt()};
            } else if (symId == Sym::k_bgcolor) {
                if (val.type == LVal::Type::Color) sp.bgColor = val.col;
                else sp.bgColor = {255, 255, 255, true, val.toInt()};
            } else if (symId == Sym::k_cursor) {
                sp.cursor = val.toInt();
            } else if (symId == Sym::k_scriptinstancelist && val.type == LVal::Type::List && val.listPtr) {
                sp.scriptInstanceList = val;
                for (auto& item : sp.scriptInstanceList.listPtr->items) {
                    if (item.type == LVal::Type::Instance && item.instPtr) {
                        item.instPtr->spriteNum = obj.iVal;
                    }
                }
            }
            return;
        }

        case LVal::Type::MemberRef: {
            if (!engine_) return;
            CastMember* cm = engine_->assets().findMember(obj.mem.castLib, obj.mem.memberNum);
            if (!cm && !obj.mem.name.empty()) cm = engine_->assets().findMemberByName(obj.mem.name, obj.mem.castLib);
            if (!cm) return;
            if (symId == Sym::k_text) {
                cm->text = val.toString(this);
                cm->textDirty = true;
            } else if (symId == Sym::k_html) {
                cm->html = val.toString(this);
                // Strip basic HTML tags into plain text
                std::string plain;
                bool inTag = false;
                for (char c : cm->html) {
                    if (c == '<') inTag = true;
                    else if (c == '>') inTag = false;
                    else if (!inTag) plain.push_back(c);
                }
                cm->text = plain;
                cm->textDirty = true;
            } else if (symId == Sym::k_name) {
                cm->name = val.toString(this);
            } else if (symId == Sym::k_image && val.type == LVal::Type::Image && val.imgPtr) {
                cm->image = val.imgPtr;
                cm->bmWidth = val.imgPtr->width;
                cm->bmHeight = val.imgPtr->height;
                cm->imageDecoded = true;
            } else if (symId == Sym::k_regpoint && val.type == LVal::Type::Point) {
                cm->regX = static_cast<int>(std::llround(val.pt.h));
                cm->regY = static_cast<int>(std::llround(val.pt.v));
                if (cm->image) { cm->image->regX = cm->regX; cm->image->regY = cm->regY; }
            } else if (symId == Sym::k_font) {
                cm->textStyle.fontName = val.toString(this);
                cm->textDirty = true;
            } else if (symId == Sym::k_fontsize) {
                cm->textStyle.fontSize = val.toInt();
                cm->textDirty = true;
            } else if (symId == Sym::k_color && val.type == LVal::Type::Color) {
                cm->textStyle.r = val.col.r; cm->textStyle.g = val.col.g; cm->textStyle.b = val.col.b;
                cm->textDirty = true;
            } else if (symId == Sym::k_alignment) {
                std::string al = toLowerAscii(val.toString(this));
                if (al == "center") cm->textStyle.alignment = 1;
                else if (al == "right") cm->textStyle.alignment = 2;
                else cm->textStyle.alignment = 0;
                cm->textDirty = true;
            }
            return;
        }

        case LVal::Type::SoundRef: {
            if (!engine_) return;
            if (symId == Sym::k_volume) engine_->audio().setVolume(obj.iVal, val.toInt());
            return;
        }

        default:
            return;
    }
}

LVal DirectorVM::getMovieProp(uint32_t symId) {
    if (symId == Sym::k_milliseconds) return LVal::makeInt(static_cast<int32_t>(nowMs()));
    if (symId == Sym::k_ticks) return LVal::makeInt(static_cast<int32_t>((nowMs() * 60ULL) / 1000ULL));
    if (symId == Sym::k_runmode) return LVal::makeString("Projector");
    if (symId == Sym::k_lastchannel) return LVal::makeInt(engine_ ? engine_->lastChannel() : 150);
    if (symId == Sym::k_mouseloc) {
        return engine_ ? LVal::makePoint(engine_->mouseH(), engine_->mouseV()) : LVal::makePoint(0, 0);
    }
    if (symId == Sym::k_moviepath) return LVal::makeString(moviePath_);
    if (symId == Sym::k_stage) return LVal::makeWindowRef("stage");
    if (symId == Sym::k_itemdelimiter) return LVal::makeString(std::string(1, itemDelim_));
    if (symId == Sym::k_actorlist) return actorList_;
    if (symId == Sym::k_frametempo) return LVal::makeInt(engine_ ? engine_->frameTempo() : 60);
    if (symId == Sym::k_alerthook) return alertHook_;
    if (symId == Sym::k_frame) return LVal::makeInt(engine_ ? engine_->currentFrame() : 1);
    return LVal::voidVal();
}

void DirectorVM::setMovieProp(uint32_t symId, LVal val) {
    if (symId == Sym::k_itemdelimiter) {
        std::string s = val.toString(this);
        if (!s.empty()) itemDelim_ = s[0];
    } else if (symId == Sym::k_alerthook) {
        alertHook_ = std::move(val);
    } else if (symId == Sym::k_actorlist && val.type == LVal::Type::List) {
        actorList_ = std::move(val);
    }
}

LVal DirectorVM::getTopLevelProp(uint32_t symId) {
    return LVal::makeTopObj(symId);
}

LVal DirectorVM::evalTheBuiltin(uint32_t symId, const LVal& argList, int callerArgc) {
    (void)argList;
    if (symId == Sym::k_frame) return LVal::makeInt(engine_ ? engine_->currentFrame() : 1);
    if (symId == Sym::k_stilldown) return LVal::makeInt((engine_ && engine_->mouseDown()) ? 1 : 0);
    if (symId == Sym::k_key) return LVal::makeString(engine_ ? engine_->lastKeyChar() : "");
    if (symId == Sym::k_keycode) return LVal::makeInt(engine_ ? engine_->lastKeyCode() : 0);
    if (symId == Sym::k_paramcount) return LVal::makeInt(callerArgc);
    if (symId == Sym::k_milliseconds) return LVal::makeInt(static_cast<int32_t>(nowMs()));
    if (symId == Sym::k_ticks) return LVal::makeInt(static_cast<int32_t>((nowMs() * 60ULL) / 1000ULL));
    return LVal::voidVal();
}

void DirectorVM::opGetLegacy(LingoStack& st, int propType) {
    int propId = st.pop().toInt();
    if (propType == 0) {
        // String last-chunk properties (propId 12 = last char of str)
        LVal target = st.pop();
        std::string s = target.toString(this);
        if (propId == 12) {
            st.push(LVal::makeString(s.empty() ? "" : s.substr(s.size() - 1, 1)));
        } else {
            st.push(LVal::makeString(""));
        }
    } else if (propType == 1) {
        // the number of chars/words/items/lines of str
        LVal target = st.pop();
        std::string s = target.toString(this);
        int cnt = 0;
        if (propId == 1) {
            cnt = static_cast<int>(s.size());
        } else if (propId == 2) {
            size_t i = 0;
            while (i < s.size()) {
                while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
                if (i >= s.size()) break;
                ++cnt;
                while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            }
        } else if (propId == 3) {
            cnt = s.empty() ? 0 : 1;
            for (char c : s) if (c == itemDelim_) ++cnt;
        } else if (propId == 4) {
            cnt = s.empty() ? 0 : 1;
            for (size_t i = 0; i < s.size(); ++i) {
                if (s[i] == '\r' || s[i] == '\n') {
                    ++cnt;
                    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
                }
            }
        }
        st.push(LVal::makeInt(cnt));
    } else if (propType == 8) {
        if (propId == 2) {
            // the number of members of castLib(x)
            LVal clVal = st.pop();
            int cnt = 0;
            if (engine_) {
                CastLib* cl = (clVal.type == LVal::Type::String)
                                  ? engine_->assets().getCastLibByName(clVal.str)
                                  : engine_->assets().getCastLib(clVal.toInt());
                if (cl) cnt = std::max(0, static_cast<int>(cl->members.size()) - 1);
            }
            st.push(LVal::makeInt(cnt));
        } else if (propId == 4) {
            // the number of castLibs (no extra stack operand)
            st.push(LVal::makeInt(engine_ ? engine_->assets().castLibCount() : 0));
        } else {
            st.push(LVal::makeInt(0));
        }
    } else {
        st.push(LVal::voidVal());
    }
}

void DirectorVM::opSetLegacy(LingoStack& st, int propType) {
    (void)propType;
    (void)st.pop(); // propId
    (void)st.pop(); // value (e.g. exitLock = 1)
}

// ============================================================================
// Operators
// ============================================================================

LVal DirectorVM::opAdd(const LVal& a, const LVal& b) {
    if (a.type == LVal::Type::Point && b.type == LVal::Type::List && b.listPtr && b.listPtr->items.size() >= 2)
        return LVal::makePoint(a.pt.h + b.listPtr->items[0].toFloat(), a.pt.v + b.listPtr->items[1].toFloat());
    if (a.type == LVal::Type::List && a.listPtr && a.listPtr->items.size() >= 2 && b.type == LVal::Type::Point) {
        LVal res = LVal::makeList();
        res.listPtr->items.push_back(LVal::makeFloat(a.listPtr->items[0].toFloat() + b.pt.h));
        res.listPtr->items.push_back(LVal::makeFloat(a.listPtr->items[1].toFloat() + b.pt.v));
        return res;
    }
    if (a.type == LVal::Type::List && a.listPtr) {
        LVal res = LVal::makeList();
        if (b.type == LVal::Type::List && b.listPtr) {
            size_t n = std::min(a.listPtr->items.size(), b.listPtr->items.size());
            res.listPtr->items.reserve(n);
            for (size_t i = 0; i < n; ++i) res.listPtr->items.push_back(opAdd(a.listPtr->items[i], b.listPtr->items[i]));
        } else {
            res.listPtr->items.reserve(a.listPtr->items.size());
            for (const auto& item : a.listPtr->items) res.listPtr->items.push_back(opAdd(item, b));
        }
        return res;
    }
    if (b.type == LVal::Type::List && b.listPtr) {
        LVal res = LVal::makeList();
        res.listPtr->items.reserve(b.listPtr->items.size());
        for (const auto& item : b.listPtr->items) res.listPtr->items.push_back(opAdd(a, item));
        return res;
    }
    if (a.type == LVal::Type::Vec3 && b.type == LVal::Type::Vec3)
        return LVal::makeVec3(a.vec.x + b.vec.x, a.vec.y + b.vec.y, a.vec.z + b.vec.z);
    if (a.type == LVal::Type::Point && b.type == LVal::Type::Point)
        return LVal::makePoint(a.pt.h + b.pt.h, a.pt.v + b.pt.v);
    if (a.type == LVal::Type::Point && b.isNumeric())
        return LVal::makePoint(a.pt.h + b.toFloat(), a.pt.v + b.toFloat());
    if (b.type == LVal::Type::Point && a.isNumeric())
        return LVal::makePoint(a.toFloat() + b.pt.h, a.toFloat() + b.pt.v);
    if (a.type == LVal::Type::Rect && b.type == LVal::Type::Rect)
        return LVal::makeRect(a.rect.left + b.rect.left, a.rect.top + b.rect.top, a.rect.right + b.rect.right, a.rect.bottom + b.rect.bottom);
    if ((a.type == LVal::Type::Int || a.type == LVal::Type::Void) &&
        (b.type == LVal::Type::Int || b.type == LVal::Type::Void))
        return LVal::makeInt(a.toInt() + b.toInt());
    return LVal::makeFloat(a.toFloat() + b.toFloat());
}

LVal DirectorVM::opSub(const LVal& a, const LVal& b) {
    if (a.type == LVal::Type::Point && b.type == LVal::Type::List && b.listPtr && b.listPtr->items.size() >= 2)
        return LVal::makePoint(a.pt.h - b.listPtr->items[0].toFloat(), a.pt.v - b.listPtr->items[1].toFloat());
    if (a.type == LVal::Type::List && a.listPtr && a.listPtr->items.size() >= 2 && b.type == LVal::Type::Point) {
        LVal res = LVal::makeList();
        res.listPtr->items.push_back(LVal::makeFloat(a.listPtr->items[0].toFloat() - b.pt.h));
        res.listPtr->items.push_back(LVal::makeFloat(a.listPtr->items[1].toFloat() - b.pt.v));
        return res;
    }
    if (a.type == LVal::Type::List && a.listPtr) {
        LVal res = LVal::makeList();
        if (b.type == LVal::Type::List && b.listPtr) {
            size_t n = std::min(a.listPtr->items.size(), b.listPtr->items.size());
            res.listPtr->items.reserve(n);
            for (size_t i = 0; i < n; ++i) res.listPtr->items.push_back(opSub(a.listPtr->items[i], b.listPtr->items[i]));
        } else {
            res.listPtr->items.reserve(a.listPtr->items.size());
            for (const auto& item : a.listPtr->items) res.listPtr->items.push_back(opSub(item, b));
        }
        return res;
    }
    if (b.type == LVal::Type::List && b.listPtr) {
        LVal res = LVal::makeList();
        res.listPtr->items.reserve(b.listPtr->items.size());
        for (const auto& item : b.listPtr->items) res.listPtr->items.push_back(opSub(a, item));
        return res;
    }
    if (a.type == LVal::Type::Vec3 && b.type == LVal::Type::Vec3)
        return LVal::makeVec3(a.vec.x - b.vec.x, a.vec.y - b.vec.y, a.vec.z - b.vec.z);
    if (a.type == LVal::Type::Point && b.type == LVal::Type::Point)
        return LVal::makePoint(a.pt.h - b.pt.h, a.pt.v - b.pt.v);
    if (a.type == LVal::Type::Point && b.isNumeric())
        return LVal::makePoint(a.pt.h - b.toFloat(), a.pt.v - b.toFloat());
    if (a.type == LVal::Type::Rect && b.type == LVal::Type::Rect)
        return LVal::makeRect(a.rect.left - b.rect.left, a.rect.top - b.rect.top, a.rect.right - b.rect.right, a.rect.bottom - b.rect.bottom);
    if ((a.type == LVal::Type::Int || a.type == LVal::Type::Void) &&
        (b.type == LVal::Type::Int || b.type == LVal::Type::Void))
        return LVal::makeInt(a.toInt() - b.toInt());
    return LVal::makeFloat(a.toFloat() - b.toFloat());
}

LVal DirectorVM::opMul(const LVal& a, const LVal& b) {
    if (a.type == LVal::Type::Point && b.type == LVal::Type::List && b.listPtr && b.listPtr->items.size() >= 2)
        return LVal::makePoint(a.pt.h * b.listPtr->items[0].toFloat(), a.pt.v * b.listPtr->items[1].toFloat());
    if (a.type == LVal::Type::List && a.listPtr && a.listPtr->items.size() >= 2 && b.type == LVal::Type::Point) {
        LVal res = LVal::makeList();
        res.listPtr->items.push_back(LVal::makeFloat(a.listPtr->items[0].toFloat() * b.pt.h));
        res.listPtr->items.push_back(LVal::makeFloat(a.listPtr->items[1].toFloat() * b.pt.v));
        return res;
    }
    if (a.type == LVal::Type::List && a.listPtr) {
        LVal res = LVal::makeList();
        if (b.type == LVal::Type::List && b.listPtr) {
            size_t n = std::min(a.listPtr->items.size(), b.listPtr->items.size());
            res.listPtr->items.reserve(n);
            for (size_t i = 0; i < n; ++i) res.listPtr->items.push_back(opMul(a.listPtr->items[i], b.listPtr->items[i]));
        } else {
            res.listPtr->items.reserve(a.listPtr->items.size());
            for (const auto& item : a.listPtr->items) res.listPtr->items.push_back(opMul(item, b));
        }
        return res;
    }
    if (b.type == LVal::Type::List && b.listPtr) {
        LVal res = LVal::makeList();
        res.listPtr->items.reserve(b.listPtr->items.size());
        for (const auto& item : b.listPtr->items) res.listPtr->items.push_back(opMul(a, item));
        return res;
    }
    if (a.type == LVal::Type::Vec3 && b.isNumeric())
        return LVal::makeVec3(a.vec.x * b.toFloat(), a.vec.y * b.toFloat(), a.vec.z * b.toFloat());
    if (b.type == LVal::Type::Vec3 && a.isNumeric())
        return LVal::makeVec3(b.vec.x * a.toFloat(), b.vec.y * a.toFloat(), b.vec.z * a.toFloat());
    if (a.type == LVal::Type::Point && b.type == LVal::Type::Point)
        return LVal::makePoint(a.pt.h * b.pt.h, a.pt.v * b.pt.v);
    if (a.type == LVal::Type::Point && b.isNumeric())
        return LVal::makePoint(a.pt.h * b.toFloat(), a.pt.v * b.toFloat());
    if (b.type == LVal::Type::Point && a.isNumeric())
        return LVal::makePoint(b.pt.h * a.toFloat(), b.pt.v * a.toFloat());
    if ((a.type == LVal::Type::Int || a.type == LVal::Type::Void) &&
        (b.type == LVal::Type::Int || b.type == LVal::Type::Void))
        return LVal::makeInt(a.toInt() * b.toInt());
    return LVal::makeFloat(a.toFloat() * b.toFloat());
}

LVal DirectorVM::opDiv(const LVal& a, const LVal& b) {
    if (a.type == LVal::Type::Point && b.type == LVal::Type::List && b.listPtr && b.listPtr->items.size() >= 2) {
        double d0 = b.listPtr->items[0].toFloat();
        double d1 = b.listPtr->items[1].toFloat();
        double r0 = (d0 != 0.0) ? ((b.listPtr->items[0].type == LVal::Type::Int) ? double(int32_t(a.pt.h) / b.listPtr->items[0].iVal) : (a.pt.h / d0)) : 0.0;
        double r1 = (d1 != 0.0) ? ((b.listPtr->items[1].type == LVal::Type::Int) ? double(int32_t(a.pt.v) / b.listPtr->items[1].iVal) : (a.pt.v / d1)) : 0.0;
        return LVal::makePoint(r0, r1);
    }
    if (a.type == LVal::Type::Point && b.type == LVal::Type::Point) {
        return LVal::makePoint(b.pt.h != 0.0 ? a.pt.h / b.pt.h : 0.0, b.pt.v != 0.0 ? a.pt.v / b.pt.v : 0.0);
    }
    if (a.type == LVal::Type::List && a.listPtr) {
        LVal res = LVal::makeList();
        if (b.type == LVal::Type::List && b.listPtr) {
            size_t n = std::min(a.listPtr->items.size(), b.listPtr->items.size());
            res.listPtr->items.reserve(n);
            for (size_t i = 0; i < n; ++i) res.listPtr->items.push_back(opDiv(a.listPtr->items[i], b.listPtr->items[i]));
        } else {
            res.listPtr->items.reserve(a.listPtr->items.size());
            for (const auto& item : a.listPtr->items) res.listPtr->items.push_back(opDiv(item, b));
        }
        return res;
    }
    if (a.type == LVal::Type::Vec3 && b.isNumeric()) {
        double d = b.toFloat();
        return d != 0.0 ? LVal::makeVec3(a.vec.x / d, a.vec.y / d, a.vec.z / d) : LVal::makeVec3(0, 0, 0);
    }
    if (a.type == LVal::Type::Point && b.isNumeric()) {
        double d = b.toFloat();
        return d != 0.0 ? LVal::makePoint(a.pt.h / d, a.pt.v / d) : LVal::makePoint(0, 0);
    }
    if (a.type == LVal::Type::Int && b.type == LVal::Type::Int) {
        return b.iVal != 0 ? LVal::makeInt(a.iVal / b.iVal) : LVal::makeInt(0);
    }
    double d = b.toFloat();
    return d != 0.0 ? LVal::makeFloat(a.toFloat() / d) : LVal::makeFloat(0.0);
}

LVal DirectorVM::opMod(const LVal& a, const LVal& b) {
    int32_t bv = b.toInt();
    return bv != 0 ? LVal::makeInt(a.toInt() % bv) : LVal::makeInt(0);
}

LVal DirectorVM::opNeg(const LVal& a) {
    if (a.type == LVal::Type::Vec3) return LVal::makeVec3(-a.vec.x, -a.vec.y, -a.vec.z);
    if (a.type == LVal::Type::Point) return LVal::makePoint(-a.pt.h, -a.pt.v);
    if (a.type == LVal::Type::Int) return LVal::makeInt(-a.iVal);
    return LVal::makeFloat(-a.toFloat());
}

LVal DirectorVM::opJoinStr(const LVal& a, const LVal& b, bool padSpace) {
    std::string sa = a.toString(this);
    std::string sb = b.toString(this);
    if (padSpace) return LVal::makeString(sa + " " + sb);
    return LVal::makeString(sa + sb);
}

bool DirectorVM::opEq(const LVal& a, const LVal& b) const {
    if (a.type == LVal::Type::Void && b.type == LVal::Type::Void) return true;
    if (a.type == LVal::Type::Void || b.type == LVal::Type::Void) {
        // In Director, VOID = 0 is true!
        if (a.isNumeric()) return a.toFloat() == 0.0;
        if (b.isNumeric()) return b.toFloat() == 0.0;
        return false;
    }
    if (a.isNumeric() && b.isNumeric()) return a.toFloat() == b.toFloat();
    if (a.type == LVal::Type::Symbol && b.type == LVal::Type::Symbol) return a.symId == b.symId;
    if (a.type == LVal::Type::String && b.type == LVal::Type::String) return cmpCaseInsensitive(a.str, b.str) == 0;
    if (a.type == LVal::Type::Point && b.type == LVal::Type::Point) return a.pt.h == b.pt.h && a.pt.v == b.pt.v;
    if (a.type == LVal::Type::Vec3 && b.type == LVal::Type::Vec3) return a.vec.x == b.vec.x && a.vec.y == b.vec.y && a.vec.z == b.vec.z;
    if (a.type == LVal::Type::Rect && b.type == LVal::Type::Rect)
        return a.rect.left == b.rect.left && a.rect.top == b.rect.top && a.rect.right == b.rect.right && a.rect.bottom == b.rect.bottom;
    if (a.type == LVal::Type::Instance && b.type == LVal::Type::Instance) return a.instPtr == b.instPtr;
    if (a.type == LVal::Type::MemberRef && b.type == LVal::Type::MemberRef)
        return a.mem.castLib == b.mem.castLib && a.mem.memberNum == b.mem.memberNum;
    if (a.type == LVal::Type::SpriteRef && b.type == LVal::Type::SpriteRef) return a.iVal == b.iVal;
    if (a.type == LVal::Type::List && b.type == LVal::Type::List) {
        if (a.listPtr == b.listPtr) return true;
        if (!a.listPtr || !b.listPtr || a.listPtr->items.size() != b.listPtr->items.size()) return false;
        for (size_t i = 0; i < a.listPtr->items.size(); ++i) {
            if (!opEq(a.listPtr->items[i], b.listPtr->items[i])) return false;
        }
        return true;
    }
    if (a.type == LVal::Type::PropList && b.type == LVal::Type::PropList) {
        if (a.propListPtr == b.propListPtr) return true;
        if (!a.propListPtr || !b.propListPtr ||
            a.propListPtr->entries.size() != b.propListPtr->entries.size()) return false;
        for (size_t i = 0; i < a.propListPtr->entries.size(); ++i) {
            if (!opEq(a.propListPtr->entries[i].first, b.propListPtr->entries[i].first) ||
                !opEq(a.propListPtr->entries[i].second, b.propListPtr->entries[i].second)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

int DirectorVM::opCmp(const LVal& a, const LVal& b) const {
    if (a.type == LVal::Type::String && b.type == LVal::Type::String) return cmpCaseInsensitive(a.str, b.str);
    if (a.type == LVal::Type::Symbol && b.type == LVal::Type::Symbol)
        return cmpCaseInsensitive(symbolName(a.symId), symbolName(b.symId));
    if (a.type == LVal::Type::PropList && b.type == LVal::Type::PropList && a.propListPtr && b.propListPtr) {
        size_t n = std::min(a.propListPtr->entries.size(), b.propListPtr->entries.size());
        for (size_t i = 0; i < n; ++i) {
            int c = opCmp(a.propListPtr->entries[i].second, b.propListPtr->entries[i].second);
            if (c != 0) return c;
        }
        return (a.propListPtr->entries.size() < b.propListPtr->entries.size()) ? -1
             : (a.propListPtr->entries.size() > b.propListPtr->entries.size() ? 1 : 0);
    }
    if (a.type == LVal::Type::List && b.type == LVal::Type::List && a.listPtr && b.listPtr) {
        size_t n = std::min(a.listPtr->items.size(), b.listPtr->items.size());
        for (size_t i = 0; i < n; ++i) {
            int c = opCmp(a.listPtr->items[i], b.listPtr->items[i]);
            if (c != 0) return c;
        }
        return (a.listPtr->items.size() < b.listPtr->items.size()) ? -1
             : (a.listPtr->items.size() > b.listPtr->items.size() ? 1 : 0);
    }
    double fa = a.toFloat(), fb = b.toFloat();
    return (fa < fb) ? -1 : (fa > fb ? 1 : 0);
}

bool DirectorVM::opContains(const LVal& a, const LVal& b) const {
    std::string sa = toLowerAscii(a.toString(this));
    std::string sb = toLowerAscii(b.toString(this));
    return sa.find(sb) != std::string::npos;
}

LVal DirectorVM::opGetChunk(const LVal& src, int fc, int lc, int fw, int lw, int fi, int li, int fl, int ll) {
    return LVal::makeString(extractLingoChunk(src.toString(this), itemDelim_, fc, lc, fw, lw, fi, li, fl, ll));
}

LVal DirectorVM::makeListFromArgList(const LVal& argList) {
    LVal out = LVal::makeList();
    int n = argList.argCount();
    out.listPtr->items.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) out.listPtr->items.push_back(argList.argAt(i));
    return out;
}

LVal DirectorVM::makePropListFromArgList(const LVal& argList) {
    LVal out = LVal::makePropList();
    int n = argList.argCount();
    for (int i = 0; i + 1 < n; i += 2) {
        out.propListPtr->entries.emplace_back(argList.argAt(i), argList.argAt(i + 1));
    }
    return out;
}

// ============================================================================
// Built-in Lingo Functions
// ============================================================================

LVal DirectorVM::callBuiltin(uint32_t nameSym, LVal* args, int argc, bool& handled) {
    handled = true;

    // Type predicates & conversions
    if (nameSym == internSymbol("voidp")) return LVal::makeInt((argc == 0 || args[0].isVoid()) ? 1 : 0);
    if (nameSym == internSymbol("integerp")) return LVal::makeInt((argc > 0 && args[0].type == LVal::Type::Int) ? 1 : 0);
    if (nameSym == internSymbol("floatp")) return LVal::makeInt((argc > 0 && args[0].type == LVal::Type::Float) ? 1 : 0);
    if (nameSym == internSymbol("stringp")) return LVal::makeInt((argc > 0 && args[0].type == LVal::Type::String) ? 1 : 0);
    if (nameSym == internSymbol("symbolp")) return LVal::makeInt((argc > 0 && args[0].type == LVal::Type::Symbol) ? 1 : 0);
    if (nameSym == internSymbol("listp"))
        return LVal::makeInt((argc > 0 && (args[0].type == LVal::Type::List || args[0].type == LVal::Type::PropList ||
                                           args[0].type == LVal::Type::Point || args[0].type == LVal::Type::Rect)) ? 1 : 0);
    if (nameSym == internSymbol("objectp"))
        return LVal::makeInt((argc > 0 && (args[0].type == LVal::Type::Instance || args[0].type == LVal::Type::List ||
                                          args[0].type == LVal::Type::PropList || args[0].type == LVal::Type::Image ||
                                          args[0].type == LVal::Type::XtraRef)) ? 1 : 0);
    if (nameSym == Sym::k_ilk) {
        if (argc == 0) return LVal::makeSym(Sym::k_void);
        LVal k = getObjProp(args[0], Sym::k_ilk);
        if (argc >= 2) return LVal::makeInt(opEq(k, args[1]) ? 1 : 0);
        return k;
    }
    if (nameSym == Sym::k_integer) {
        if (argc == 0 || args[0].isVoid()) return LVal::voidVal();
        if (args[0].type == LVal::Type::String) {
            char* endp = nullptr;
            long v = std::strtol(args[0].str.c_str(), &endp, 10);
            if (endp == args[0].str.c_str()) return LVal::voidVal();
            return LVal::makeInt(static_cast<int32_t>(v));
        }
        return LVal::makeInt(args[0].toInt());
    }
    if (nameSym == Sym::k_float) return argc > 0 ? LVal::makeFloat(args[0].toFloat()) : LVal::makeFloat(0.0);
    if (nameSym == Sym::k_string) return argc > 0 ? LVal::makeString(args[0].toString(this)) : LVal::makeString("");
    if (nameSym == Sym::k_symbol) return argc > 0 ? LVal::makeSym(internSymbol(args[0].toString(this))) : LVal::makeSym(0);
    if (nameSym == Sym::k_void) return LVal::voidVal();
    if (nameSym == internSymbol("pfsetfullscreen")) return LVal::makeInt(0);
    if (nameSym == internSymbol("soundbusy")) {
        int ch = (argc >= 1) ? args[0].toInt() : 1;
        return LVal::makeInt((engine_ && engine_->audio().isBusy(ch)) ? 1 : 0);
    }
    if (nameSym == internSymbol("space")) return LVal::makeString(" ");
    if (nameSym == internSymbol("empty")) return LVal::makeString("");
    if (nameSym == internSymbol("return")) return LVal::makeString("\r");
    if (nameSym == internSymbol("enter")) return LVal::makeString("\x03");
    if (nameSym == internSymbol("tab")) return LVal::makeString("\t");
    if (nameSym == internSymbol("quote")) return LVal::makeString("\"");
    if (nameSym == internSymbol("backspace")) return LVal::makeString("\b");
    if (nameSym == Sym::k_value) {
        if (argc == 0) return LVal::voidVal();
        if (args[0].type != LVal::Type::String) return args[0];
        return parseValueLiteral(args[0].str);
    }

    // Constructors
    if (nameSym == Sym::k_list) {
        LVal l = LVal::makeList();
        for (int i = 0; i < argc; ++i) l.listPtr->items.push_back(args[i]);
        return l;
    }
    if (nameSym == Sym::k_proplist) {
        LVal p = LVal::makePropList();
        for (int i = 0; i + 1 < argc; i += 2) p.propListPtr->entries.emplace_back(args[i], args[i + 1]);
        return p;
    }
    if (nameSym == Sym::k_point) {
        return LVal::makePoint(argc >= 1 ? args[0].toFloat() : 0.0, argc >= 2 ? args[1].toFloat() : 0.0);
    }
    if (nameSym == internSymbol("vector")) {
        return LVal::makeVec3(argc >= 1 ? args[0].toFloat() : 0.0,
                              argc >= 2 ? args[1].toFloat() : 0.0,
                              argc >= 3 ? args[2].toFloat() : 0.0);
    }
    if (nameSym == Sym::k_rect) {
        if (argc == 2 && args[0].type == LVal::Type::Point && args[1].type == LVal::Type::Point) {
            return LVal::makeRect(args[0].pt.h, args[0].pt.v, args[1].pt.h, args[1].pt.v);
        }
        return LVal::makeRect(argc >= 1 ? args[0].toFloat() : 0.0, argc >= 2 ? args[1].toFloat() : 0.0,
                              argc >= 3 ? args[2].toFloat() : 0.0, argc >= 4 ? args[3].toFloat() : 0.0);
    }
    if (nameSym == Sym::k_color) {
        if (argc >= 2 && args[0].type == LVal::Type::Symbol) {
            if (args[0].symId == Sym::k_paletteindex) {
                int idx = args[1].toInt();
                uint32_t pal[256];
                getStandardPalette(-101, pal);
                uint32_t c = pal[idx & 0xFF];
                return LVal::makeColor(uint8_t((c >> 16) & 0xFF), uint8_t((c >> 8) & 0xFF), uint8_t(c & 0xFF), true, idx);
            }
            if (argc >= 4) {
                return LVal::makeColor(
                    static_cast<uint8_t>(std::clamp(args[1].toInt(), 0, 255)),
                    static_cast<uint8_t>(std::clamp(args[2].toInt(), 0, 255)),
                    static_cast<uint8_t>(std::clamp(args[3].toInt(), 0, 255)));
            }
        }
        if (argc >= 3) {
            return LVal::makeColor(
                static_cast<uint8_t>(std::clamp(args[0].toInt(), 0, 255)),
                static_cast<uint8_t>(std::clamp(args[1].toInt(), 0, 255)),
                static_cast<uint8_t>(std::clamp(args[2].toInt(), 0, 255)));
        }
        if (argc == 1) {
            if (args[0].type == LVal::Type::Color) return args[0];
            int idx = args[0].toInt();
            uint32_t pal[256];
            getStandardPalette(-101, pal);
            uint32_t c = pal[idx & 0xFF];
            return LVal::makeColor(uint8_t((c >> 16) & 0xFF), uint8_t((c >> 8) & 0xFF), uint8_t(c & 0xFF), true, idx);
        }
        return LVal::makeColor(0, 0, 0);
    }
    if (nameSym == Sym::k_rgb) {
        if (argc == 1 && args[0].type == LVal::Type::String) {
            std::string h = args[0].str;
            if (!h.empty() && h[0] == '#') h = h.substr(1);
            unsigned long v = std::strtoul(h.c_str(), nullptr, 16);
            return LVal::makeColor(static_cast<uint8_t>((v >> 16) & 0xFF),
                                   static_cast<uint8_t>((v >> 8) & 0xFF),
                                   static_cast<uint8_t>(v & 0xFF));
        }
        return LVal::makeColor(
            static_cast<uint8_t>(std::clamp(argc >= 1 ? args[0].toInt() : 0, 0, 255)),
            static_cast<uint8_t>(std::clamp(argc >= 2 ? args[1].toInt() : 0, 0, 255)),
            static_cast<uint8_t>(std::clamp(argc >= 3 ? args[2].toInt() : 0, 0, 255)));
    }
    if (nameSym == Sym::k_paletteindex) {
        int idx = argc >= 1 ? args[0].toInt() : 0;
        uint32_t pal[256];
        getStandardPalette(-101, pal);
        uint32_t c = pal[idx & 0xFF];
        return LVal::makeColor(uint8_t((c >> 16) & 0xFF), uint8_t((c >> 8) & 0xFF), uint8_t(c & 0xFF), true, idx);
    }
    if (nameSym == Sym::k_image) {
        int w = argc >= 1 ? args[0].toInt() : 1;
        int h = argc >= 2 ? args[1].toInt() : 1;
        int d = argc >= 3 ? args[2].toInt() : 32;
        return LVal::makeImage(std::make_shared<ImageBuffer>(std::max(1, w), std::max(1, h), d));
    }

    // Director Object Lookups: script(), member(), sprite(), castLib(), sound(), xtra(), new()
    if (nameSym == Sym::k_script) {
        if (argc == 0) return LVal::voidVal();
        if (args[0].type == LVal::Type::ScriptRef) return args[0];
        if (args[0].type == LVal::Type::MemberRef) {
            return getObjProp(args[0], Sym::k_script);
        }
        std::string clib = (argc >= 2) ? args[1].toString(this) : "";
        if (args[0].type == LVal::Type::String) {
            const LingoScriptDesc* sd = findScriptByName(args[0].str, clib);
            return sd ? LVal::makeScriptRef(sd) : LVal::voidVal();
        }
        int clNum = (argc >= 2 && engine_) ? (args[1].type == LVal::Type::String ? (engine_->assets().getCastLibByName(clib) ? engine_->assets().getCastLibByName(clib)->number : 0) : args[1].toInt()) : 1;
        const LingoScriptDesc* sd = findScriptByCastMember(clNum, args[0].toInt());
        return sd ? LVal::makeScriptRef(sd) : LVal::voidVal();
    }
    if (nameSym == Sym::k_new) {
        // new(script "foo", ...) or new(#bitmap, castLib "dynamic")
        if (argc >= 1 && args[0].type == LVal::Type::ScriptRef) {
            auto inst = instantiateScript(args[0].scriptDesc, argc > 1 ? args + 1 : nullptr, argc - 1, true);
            return inst ? LVal::makeInstance(inst) : LVal::voidVal();
        }
        if (argc >= 1 && args[0].type == LVal::Type::XtraRef) {
            return args[0];
        }
        if (argc >= 1 && args[0].type == LVal::Type::Symbol && engine_) {
            int ctype = (args[0].symId == Sym::k_bitmap) ? 1 : 15;
            int clNum = 1;
            if (argc >= 2) {
                if (args[1].type == LVal::Type::CastLibRef) clNum = args[1].iVal;
                else if (args[1].type == LVal::Type::String) {
                    if (auto* cl = engine_->assets().getCastLibByName(args[1].str)) clNum = cl->number;
                } else {
                    clNum = args[1].toInt();
                }
            }
            if (CastMember* cm = engine_->assets().createDynamicMember(clNum, ctype)) {
                return LVal::makeMemberRef(cm->castLibNum, cm->memberNum, cm->name);
            }
        }
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_member) {
        if (argc == 0 || !engine_) return LVal::makeMemberRef(0, -1);
        if (args[0].type == LVal::Type::MemberRef) return args[0];
        int clNum = 0;
        if (argc >= 2) {
            if (args[1].type == LVal::Type::CastLibRef) clNum = args[1].iVal;
            else if (args[1].type == LVal::Type::String) {
                if (auto* cl = engine_->assets().getCastLibByName(args[1].str)) clNum = cl->number;
            } else {
                clNum = args[1].toInt();
            }
        }
        if (args[0].type == LVal::Type::String) {
            CastMember* cm = engine_->assets().findMemberByName(args[0].str, clNum);
            if (cm) return LVal::makeMemberRef(cm->castLibNum, cm->memberNum, cm->name);
            return LVal::makeMemberRef(clNum, -1, args[0].str);
        }
        int mnum = args[0].toInt();
        if (clNum == 0) clNum = 1;
        CastMember* cm = engine_->assets().findMember(clNum, mnum);
        return cm ? LVal::makeMemberRef(cm->castLibNum, cm->memberNum, cm->name)
                  : LVal::makeMemberRef(clNum, mnum);
    }
    if (nameSym == Sym::k_castlib) {
        if (argc == 0 || !engine_) return LVal::makeCastLibRef(1);
        if (args[0].type == LVal::Type::CastLibRef) return args[0];
        if (args[0].type == LVal::Type::String) {
            if (auto* cl = engine_->assets().getCastLibByName(args[0].str)) return LVal::makeCastLibRef(cl->number);
            return LVal::makeCastLibRef(0);
        }
        return LVal::makeCastLibRef(args[0].toInt());
    }
    if (nameSym == Sym::k_sprite) {
        if (argc > 0 && args[0].type == LVal::Type::SpriteRef) return args[0];
        return LVal::makeSpriteRef(argc > 0 ? args[0].toInt() : 1);
    }
    if (nameSym == Sym::k_sound) {
        if (argc > 0 && args[0].type == LVal::Type::SoundRef) return args[0];
        return LVal::makeSoundRef(argc > 0 ? args[0].toInt() : 1);
    }
    if (nameSym == Sym::k_xtra) {
        return LVal::makeXtraRef(argc > 0 ? args[0].toString(this) : "");
    }

    // List / PropList free-function forms (count(ls), getAt(ls, i), getProp(pl, k), etc.)
    if (nameSym == Sym::k_count) {
        if (argc == 0 || args[0].isVoid()) return LVal::makeInt(0);
        if (args[0].type == LVal::Type::List) return callListMethod(args[0], Sym::k_count, nullptr, 0);
        if (args[0].type == LVal::Type::PropList) return callPropListMethod(args[0], Sym::k_count, nullptr, 0);
        return LVal::makeInt(0);
    }
    if (argc >= 1 && (args[0].type == LVal::Type::List || args[0].type == LVal::Type::PropList)) {
        if (nameSym == Sym::k_count || nameSym == Sym::k_getat || nameSym == Sym::k_setat ||
            nameSym == Sym::k_add || nameSym == Sym::k_append || nameSym == Sym::k_addat ||
            nameSym == Sym::k_deleteat || nameSym == Sym::k_deleteone || nameSym == Sym::k_deleteall ||
            nameSym == Sym::k_deleteprop || nameSym == Sym::k_findpos || nameSym == Sym::k_findposnear ||
            nameSym == Sym::k_getone || nameSym == Sym::k_getpos || nameSym == Sym::k_getprop ||
            nameSym == Sym::k_getaprop || nameSym == Sym::k_setprop || nameSym == Sym::k_setaprop ||
            nameSym == Sym::k_getpropat || nameSym == Sym::k_duplicate || nameSym == Sym::k_sort) {
            return (args[0].type == LVal::Type::List)
                       ? callListMethod(args[0], nameSym, argc > 1 ? args + 1 : nullptr, argc - 1)
                       : callPropListMethod(args[0], nameSym, argc > 1 ? args + 1 : nullptr, argc - 1);
        }
    }

    // String builtins
    if (nameSym == internSymbol("length")) return LVal::makeInt(argc > 0 ? static_cast<int32_t>(args[0].toString(this).size()) : 0);
    if (nameSym == internSymbol("chars")) {
        if (argc < 3) return LVal::makeString("");
        std::string s = args[0].toString(this);
        int a = std::max(1, args[1].toInt());
        int b = args[2].toInt();
        if (a > static_cast<int>(s.size()) || b < a) return LVal::makeString("");
        b = std::min(b, static_cast<int>(s.size()));
        return LVal::makeString(s.substr(static_cast<size_t>(a - 1), static_cast<size_t>(b - a + 1)));
    }
    if (nameSym == Sym::k_offset) {
        if (argc >= 2 && args[0].type == LVal::Type::Rect) {
            return callRectMethod(args[0], Sym::k_offset, args + 1, argc - 1);
        }
        if (argc < 2) return LVal::makeInt(0);
        std::string needle = toLowerAscii(args[0].toString(this));
        std::string hay = toLowerAscii(args[1].toString(this));
        if (needle.empty()) return LVal::makeInt(0);
        size_t pos = hay.find(needle);
        return LVal::makeInt(pos == std::string::npos ? 0 : static_cast<int32_t>(pos + 1));
    }
    if (nameSym == internSymbol("chartonum")) {
        std::string s = argc > 0 ? args[0].toString(this) : "";
        return LVal::makeInt(s.empty() ? 0 : static_cast<unsigned char>(s[0]));
    }
    if (nameSym == internSymbol("numtochar")) {
        int c = argc > 0 ? (args[0].toInt() & 0xFF) : 0;
        return LVal::makeString(std::string(1, static_cast<char>(c)));
    }

    // Math builtins
    if (nameSym == internSymbol("random")) {
        int lim = argc > 0 ? args[0].toInt() : 1;
        if (lim <= 1) return LVal::makeInt(1);
        std::uniform_int_distribution<int32_t> dist(1, lim);
        return LVal::makeInt(dist(rng_));
    }
    if (nameSym == internSymbol("abs")) {
        if (argc == 0) return LVal::makeInt(0);
        return args[0].type == LVal::Type::Int ? LVal::makeInt(std::abs(args[0].iVal)) : LVal::makeFloat(std::fabs(args[0].toFloat()));
    }
    if (nameSym == internSymbol("min")) {
        if (argc == 0) return LVal::makeInt(0);
        if (argc == 1 && args[0].type == LVal::Type::List && args[0].listPtr && !args[0].listPtr->items.empty()) {
            LVal best = args[0].listPtr->items[0];
            for (const auto& x : args[0].listPtr->items) if (opCmp(x, best) < 0) best = x;
            return best;
        }
        LVal best = args[0];
        for (int i = 1; i < argc; ++i) if (opCmp(args[i], best) < 0) best = args[i];
        return best;
    }
    if (nameSym == internSymbol("max")) {
        if (argc == 0) return LVal::makeInt(0);
        if (argc == 1 && args[0].type == LVal::Type::List && args[0].listPtr && !args[0].listPtr->items.empty()) {
            LVal best = args[0].listPtr->items[0];
            for (const auto& x : args[0].listPtr->items) if (opCmp(x, best) > 0) best = x;
            return best;
        }
        LVal best = args[0];
        for (int i = 1; i < argc; ++i) if (opCmp(args[i], best) > 0) best = args[i];
        return best;
    }
    if (nameSym == internSymbol("sin")) return LVal::makeFloat(std::sin(argc > 0 ? args[0].toFloat() : 0.0));
    if (nameSym == internSymbol("cos")) return LVal::makeFloat(std::cos(argc > 0 ? args[0].toFloat() : 0.0));
    if (nameSym == internSymbol("sqrt")) return LVal::makeFloat(std::sqrt(std::max(0.0, argc > 0 ? args[0].toFloat() : 0.0)));
    if (nameSym == internSymbol("atan")) return LVal::makeFloat(std::atan(argc > 0 ? args[0].toFloat() : 0.0));
    if (nameSym == internSymbol("power")) return LVal::makeFloat(std::pow(argc > 0 ? args[0].toFloat() : 0.0, argc > 1 ? args[1].toFloat() : 1.0));
    if (nameSym == internSymbol("bitand")) return LVal::makeInt((argc >= 2) ? (args[0].toInt() & args[1].toInt()) : 0);
    if (nameSym == internSymbol("bitor")) return LVal::makeInt((argc >= 2) ? (args[0].toInt() | args[1].toInt()) : 0);
    if (nameSym == Sym::k_inside && argc >= 2 && args[0].type == LVal::Type::Point && args[1].type == LVal::Type::Rect) {
        const auto& p = args[0].pt;
        const auto& r = args[1].rect;
        return LVal::makeInt((p.h >= r.left && p.h < r.right && p.v >= r.top && p.v < r.bottom) ? 1 : 0);
    }
    if (nameSym == Sym::k_intersect && argc >= 2 && args[0].type == LVal::Type::Rect && args[1].type == LVal::Type::Rect) {
        return callRectMethod(args[0], Sym::k_intersect, args + 1, 1);
    }
    if (nameSym == Sym::k_union && argc >= 2 && args[0].type == LVal::Type::Rect && args[1].type == LVal::Type::Rect) {
        return callRectMethod(args[0], Sym::k_union, args + 1, 1);
    }

    // Dynamic dispatch: call, callAncestor, sendSprite, sendAllSprites
    if (nameSym == Sym::k_call && argc >= 2) {
        uint32_t hsym = (args[0].type == LVal::Type::Symbol) ? args[0].symId : internSymbol(args[0].toString(this));
        LVal* cargs = argc > 2 ? args + 2 : nullptr;
        int cargc = argc - 2;
        if (args[1].type == LVal::Type::Instance) {
            return invokeInstanceHandler(args[1].instPtr, hsym, cargs, cargc);
        }
        if (args[1].type == LVal::Type::List && args[1].listPtr) {
            auto copy = args[1].listPtr->items;
            LVal last = LVal::voidVal();
            for (const auto& item : copy) {
                if (item.type == LVal::Type::Instance) last = invokeInstanceHandler(item.instPtr, hsym, cargs, cargc);
            }
            return last;
        }
        if (args[1].type == LVal::Type::PropList && args[1].propListPtr) {
            auto copy = args[1].propListPtr->entries;
            LVal last = LVal::voidVal();
            for (const auto& kv : copy) {
                if (kv.second.type == LVal::Type::Instance) last = invokeInstanceHandler(kv.second.instPtr, hsym, cargs, cargc);
            }
            return last;
        }
        if (args[1].type == LVal::Type::ScriptRef) {
            if (const LingoHandlerDesc* h = findHandler(args[1].scriptDesc, hsym)) {
                return invokeHandler(args[1].scriptDesc, nullptr, h, cargs, cargc);
            }
        }
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_sendsprite && argc >= 2 && engine_) {
        int ch = args[0].toInt();
        uint32_t hsym = (args[1].type == LVal::Type::Symbol) ? args[1].symId : internSymbol(args[1].toString(this));
        engine_->sendSprite(ch, hsym, argc > 2 ? args + 2 : nullptr, argc - 2);
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_sendallsprites && argc >= 1 && engine_) {
        uint32_t hsym = (args[0].type == LVal::Type::Symbol) ? args[0].symId : internSymbol(args[0].toString(this));
        engine_->sendAllSprites(hsym, argc > 1 ? args + 1 : nullptr, argc - 1);
        return LVal::voidVal();
    }

    // Score & Movie commands
    if (nameSym == internSymbol("marker") && engine_) {
        if (argc == 0) return LVal::makeInt(engine_->currentFrame());
        if (args[0].type == LVal::Type::String) {
            return LVal::makeInt(engine_->labelToFrame(args[0].str));
        }
        return LVal::makeInt(engine_->currentFrame() + args[0].toInt());
    }
    if (nameSym == Sym::k_go && engine_) {
        if (argc == 1) {
            if (args[0].type == LVal::Type::Int) engine_->goToFrame(args[0].iVal);
            else if (args[0].type == LVal::Type::String) engine_->goToLabel(args[0].str);
            else if (args[0].type == LVal::Type::Symbol) {
                std::string s = toLowerAscii(symbolName(args[0].symId));
                if (s == "next") engine_->goToMarkerOffset(1);
                else if (s == "previous") engine_->goToMarkerOffset(-1);
                else if (s == "loop") engine_->goToMarkerOffset(0);
                else engine_->goToLabel(s);
            }
        }
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_puppettempo && engine_ && argc >= 1) {
        engine_->setTempo(args[0].toInt());
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_puppetsprite && engine_ && argc >= 2) {
        engine_->sprite(args[0].toInt()).puppet = args[1].isTruthy();
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_updatestage || nameSym == Sym::k_clearcaches || nameSym == internSymbol("nothing")) {
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_cursor) {
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_halt || nameSym == Sym::k_quit) {
        quitRequested_ = true;
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_put) {
        if (verboseLog && argc > 0) {
            std::fprintf(stderr, "[Lingo put] %s\n", args[0].toString(this).c_str());
        }
        return LVal::voidVal();
    }
    if (nameSym == Sym::k_alert) {
        if (argc > 0) std::fprintf(stderr, "[Lingo alert] %s\n", args[0].toString(this).c_str());
        return LVal::voidVal();
    }

    // Savegames (getPref / setPref)
    if (nameSym == Sym::k_getpref) {
        return argc > 0 ? getPref(args[0].toString(this)) : LVal::voidVal();
    }
    if (nameSym == Sym::k_setpref) {
        if (argc >= 2) setPref(args[0].toString(this), args[1].toString(this));
        return LVal::voidVal();
    }

    // Date & Time
    if (nameSym == internSymbol("date") || nameSym == internSymbol("systemdate")) {
        std::time_t t = std::time(nullptr);
        std::tm tmBuf{};
        localtime_r(&t, &tmBuf);
        return LVal::makeInt((tmBuf.tm_year + 1900) * 10000 + (tmBuf.tm_mon + 1) * 100 + tmBuf.tm_mday);
    }

    // Unused BuddyAPI/authoring calls -> safe no-ops
    if (nameSym == internSymbol("baregister") || nameSym == internSymbol("basetdisplay") ||
        nameSym == internSymbol("bascreeninfo") || nameSym == internSymbol("bafileexists")) {
        return LVal::makeInt(0);
    }

    handled = false;
    return LVal::voidVal();
}

// ============================================================================
// List / PropList / Image / Sound / Rect Methods
// ============================================================================

LVal DirectorVM::callListMethod(LVal& target, uint32_t m, LVal* args, int argc) {
    if (!target.listPtr) return LVal::voidVal();
    auto& items = target.listPtr->items;

    if (m == Sym::k_count) return LVal::makeInt(static_cast<int32_t>(items.size()));
    if (m == Sym::k_getat && argc >= 1) {
        int idx = args[0].toInt() - 1;
        return (idx >= 0 && idx < static_cast<int>(items.size())) ? items[static_cast<size_t>(idx)] : LVal::voidVal();
    }
    if (m == Sym::k_setat && argc >= 2) {
        int idx = args[0].toInt() - 1;
        if (idx >= 0) {
            if (idx >= static_cast<int>(items.size())) items.resize(static_cast<size_t>(idx + 1), LVal::voidVal());
            items[static_cast<size_t>(idx)] = args[1];
        }
        return LVal::voidVal();
    }
    if (m == Sym::k_add && argc >= 1) {
        if (target.listPtr->sorted) {
            auto it = std::lower_bound(items.begin(), items.end(), args[0],
                [this](const LVal& a, const LVal& b) { return opCmp(a, b) < 0; });
            items.insert(it, args[0]);
        } else {
            items.push_back(args[0]);
        }
        return LVal::voidVal();
    }
    if (m == Sym::k_append && argc >= 1) {
        items.push_back(args[0]);
        return LVal::voidVal();
    }
    if (m == Sym::k_addat && argc >= 2) {
        int idx = std::clamp(args[0].toInt() - 1, 0, static_cast<int>(items.size()));
        items.insert(items.begin() + idx, args[1]);
        return LVal::voidVal();
    }
    if (m == Sym::k_deleteat && argc >= 1) {
        int idx = args[0].toInt() - 1;
        if (idx >= 0 && idx < static_cast<int>(items.size())) items.erase(items.begin() + idx);
        return LVal::voidVal();
    }
    if (m == Sym::k_deleteone && argc >= 1) {
        for (size_t i = 0; i < items.size(); ++i) {
            if (opEq(items[i], args[0])) {
                items.erase(items.begin() + static_cast<ptrdiff_t>(i));
                return LVal::makeInt(1);
            }
        }
        return LVal::makeInt(0);
    }
    if (m == Sym::k_deleteall) {
        items.clear();
        return LVal::voidVal();
    }
    if ((m == Sym::k_getone || m == Sym::k_getpos || m == Sym::k_findpos) && argc >= 1) {
        for (size_t i = 0; i < items.size(); ++i) {
            if (opEq(items[i], args[0])) return LVal::makeInt(static_cast<int32_t>(i + 1));
        }
        return LVal::makeInt(0);
    }
    if (m == Sym::k_duplicate) {
        LVal cp = LVal::makeList();
        cp.listPtr->items = items;
        return cp;
    }
    if (m == Sym::k_sort) {
        std::sort(items.begin(), items.end(), [this](const LVal& a, const LVal& b) { return opCmp(a, b) < 0; });
        target.listPtr->sorted = true;
        return LVal::voidVal();
    }
    return LVal::voidVal();
}

LVal DirectorVM::callPropListMethod(LVal& target, uint32_t m, LVal* args, int argc) {
    if (!target.propListPtr) return LVal::voidVal();
    auto& ents = target.propListPtr->entries;

    auto findKey = [&](const LVal& k) -> int {
        for (size_t i = 0; i < ents.size(); ++i) {
            if (opEq(ents[i].first, k)) return static_cast<int>(i);
            if (ents[i].first.type == LVal::Type::Symbol && k.type == LVal::Type::Symbol && ents[i].first.symId == k.symId)
                return static_cast<int>(i);
            if (ents[i].first.type == LVal::Type::String && k.type == LVal::Type::Symbol &&
                cmpCaseInsensitive(ents[i].first.str, symbolName(k.symId)) == 0)
                return static_cast<int>(i);
            if (ents[i].first.type == LVal::Type::Symbol && k.type == LVal::Type::String &&
                cmpCaseInsensitive(symbolName(ents[i].first.symId), k.str) == 0)
                return static_cast<int>(i);
        }
        return -1;
    };

    if (m == Sym::k_count) {
        if (argc >= 1) {
            int idx = findKey(args[0]);
            if (idx < 0) return LVal::makeInt(0);
            const LVal& v = ents[static_cast<size_t>(idx)].second;
            if (v.type == LVal::Type::List && v.listPtr) return LVal::makeInt(static_cast<int32_t>(v.listPtr->items.size()));
            if (v.type == LVal::Type::PropList && v.propListPtr) return LVal::makeInt(static_cast<int32_t>(v.propListPtr->entries.size()));
            return LVal::makeInt(0);
        }
        return LVal::makeInt(static_cast<int32_t>(ents.size()));
    }
    if (m == Sym::k_getat && argc >= 1) {
        if (args[0].type == LVal::Type::Int) {
            int idx = args[0].toInt() - 1;
            return (idx >= 0 && idx < static_cast<int>(ents.size())) ? ents[static_cast<size_t>(idx)].second : LVal::voidVal();
        }
        int idx = findKey(args[0]);
        return idx >= 0 ? ents[static_cast<size_t>(idx)].second : LVal::voidVal();
    }
    if (m == Sym::k_getpropat && argc >= 1) {
        int idx = args[0].toInt() - 1;
        return (idx >= 0 && idx < static_cast<int>(ents.size())) ? ents[static_cast<size_t>(idx)].first : LVal::voidVal();
    }
    if ((m == Sym::k_getprop || m == Sym::k_getaprop || m == Sym::k_getpropref) && argc >= 1) {
        int idx = findKey(args[0]);
        if (idx < 0 && args[0].type == LVal::Type::Int) {
            int pos = args[0].toInt() - 1;
            if (pos >= 0 && pos < static_cast<int>(ents.size())) idx = pos;
        }
        if (idx < 0) return LVal::voidVal();
        LVal cur = ents[static_cast<size_t>(idx)].second;
        for (int i = 1; i < argc; ++i) {
            if (cur.type == LVal::Type::PropList) cur = callPropListMethod(cur, Sym::k_getprop, &args[i], 1);
            else if (cur.type == LVal::Type::List) cur = callListMethod(cur, Sym::k_getat, &args[i], 1);
            else if (cur.type == LVal::Type::Point) {
                int idx = args[i].toInt();
                cur = (idx == 1) ? LVal::makeFloat(cur.pt.h) : ((idx == 2) ? LVal::makeFloat(cur.pt.v) : LVal::voidVal());
            } else if (cur.type == LVal::Type::Vec3) {
                int idx = args[i].toInt();
                cur = (idx == 1) ? LVal::makeFloat(cur.vec.x)
                    : ((idx == 2) ? LVal::makeFloat(cur.vec.y)
                    : ((idx == 3) ? LVal::makeFloat(cur.vec.z) : LVal::voidVal()));
            } else if (cur.type == LVal::Type::Rect) {
                cur = callRectMethod(cur, Sym::k_getat, &args[i], 1);
            } else if (cur.type == LVal::Type::Instance) {
                uint32_t ksym = (args[i].type == LVal::Type::Symbol) ? args[i].symId : internSymbol(args[i].toString(this));
                LVal pv = getSelfProp(cur.instPtr.get(), ksym);
                if (!pv.isVoid()) {
                    cur = std::move(pv);
                } else {
                    bool handled = false;
                    LVal r = invokeInstanceHandler(cur.instPtr, Sym::k_getat, &args[i], 1, &handled);
                    cur = handled ? std::move(r) : LVal::voidVal();
                }
            } else {
                return LVal::voidVal();
            }
        }
        return cur;
    }
    if ((m == Sym::k_setprop || m == Sym::k_setaprop || m == Sym::k_setat || m == Sym::k_add) && argc >= 2) {
        if ((m == Sym::k_setprop || m == Sym::k_setaprop) && argc >= 3) {
            int idx = findKey(args[0]);
            if (idx < 0 && args[0].type == LVal::Type::Int) {
                int pos = args[0].toInt() - 1;
                if (pos >= 0 && pos < static_cast<int>(ents.size())) idx = pos;
            }
            if (idx < 0) return LVal::voidVal();
            LVal cur = ents[static_cast<size_t>(idx)].second;
            for (int i = 1; i + 2 < argc; ++i) {
                if (cur.type == LVal::Type::PropList) cur = callPropListMethod(cur, Sym::k_getprop, &args[i], 1);
                else if (cur.type == LVal::Type::List) cur = callListMethod(cur, Sym::k_getat, &args[i], 1);
                else if (cur.type == LVal::Type::Instance) {
                    uint32_t ksym = (args[i].type == LVal::Type::Symbol) ? args[i].symId : internSymbol(args[i].toString(this));
                    cur = getSelfProp(cur.instPtr.get(), ksym);
                } else {
                    return LVal::voidVal();
                }
            }
            LVal pair[2] = { args[argc - 2], args[argc - 1] };
            if (cur.type == LVal::Type::PropList) {
                callPropListMethod(cur, m, pair, 2);
            } else if (cur.type == LVal::Type::List) {
                callListMethod(cur, Sym::k_setat, pair, 2);
            } else if (cur.type == LVal::Type::Instance && cur.instPtr) {
                uint32_t ksym = (pair[0].type == LVal::Type::Symbol) ? pair[0].symId : internSymbol(pair[0].toString(this));
                setSelfProp(cur.instPtr.get(), ksym, pair[1]);
            }
            return LVal::voidVal();
        }
        if (m == Sym::k_setat && args[0].type == LVal::Type::Int) {
            int idx = args[0].toInt() - 1;
            if (idx >= 0 && idx < static_cast<int>(ents.size())) {
                ents[static_cast<size_t>(idx)].second = args[1];
                return LVal::voidVal();
            }
        }
        int idx = findKey(args[0]);
        if (idx >= 0) ents[static_cast<size_t>(idx)].second = args[1];
        else ents.emplace_back(args[0], args[1]);
        return LVal::voidVal();
    }
    if (m == internSymbol("addprop") && argc >= 2) {
        ents.emplace_back(args[0], args[1]);
        return LVal::voidVal();
    }
    if ((m == Sym::k_findpos || m == Sym::k_findposnear) && argc >= 1) {
        int idx = findKey(args[0]);
        return idx >= 0 ? LVal::makeInt(idx + 1) : LVal::voidVal();
    }
    if (m == Sym::k_getone && argc >= 1) {
        for (size_t i = 0; i < ents.size(); ++i) {
            if (opEq(ents[i].second, args[0])) return ents[i].first;
        }
        return LVal::makeInt(0);
    }
    if (m == Sym::k_getpos && argc >= 1) {
        for (size_t i = 0; i < ents.size(); ++i) {
            if (opEq(ents[i].second, args[0])) return LVal::makeInt(static_cast<int32_t>(i + 1));
        }
        return LVal::makeInt(0);
    }
    if (m == Sym::k_deleteat && argc >= 1) {
        int idx = args[0].toInt() - 1;
        if (idx >= 0 && idx < static_cast<int>(ents.size())) ents.erase(ents.begin() + idx);
        return LVal::voidVal();
    }
    if (m == Sym::k_deleteprop && argc >= 1) {
        int idx = findKey(args[0]);
        if (idx >= 0) {
            ents.erase(ents.begin() + idx);
            return LVal::makeInt(1);
        }
        return LVal::makeInt(0);
    }
    if (m == Sym::k_deleteone && argc >= 1) {
        for (size_t i = 0; i < ents.size(); ++i) {
            if (opEq(ents[i].second, args[0])) {
                ents.erase(ents.begin() + static_cast<ptrdiff_t>(i));
                return LVal::makeInt(1);
            }
        }
        return LVal::makeInt(0);
    }
    if (m == Sym::k_deleteall) {
        ents.clear();
        return LVal::voidVal();
    }
    if (m == Sym::k_duplicate) {
        LVal cp = LVal::makePropList();
        cp.propListPtr->entries = ents;
        return cp;
    }
    if (m == Sym::k_sort) {
        std::sort(ents.begin(), ents.end(), [this](const auto& a, const auto& b) { return opCmp(a.first, b.first) < 0; });
        return LVal::voidVal();
    }
    return LVal::voidVal();
}

LVal DirectorVM::callImageMethod(LVal& target, uint32_t m, LVal* args, int argc) {
    if (!target.imgPtr) return LVal::voidVal();
    auto& img = *target.imgPtr;

    if (m == Sym::k_duplicate) return LVal::makeImage(img.duplicate());
    if (m == Sym::k_crop && argc >= 1 && args[0].type == LVal::Type::Rect) {
        const auto& r = args[0].rect;
        return LVal::makeImage(img.crop(int(r.left), int(r.top), int(r.right), int(r.bottom)));
    }
    if (m == Sym::k_fill) {
        // fill(rect, color) or fill(l, t, r, b, color)
        LRect r{0, 0, double(img.width), double(img.height)};
        LColor c{0, 0, 0, false, 0};
        if (argc >= 2 && args[0].type == LVal::Type::Rect) {
            r = args[0].rect;
            if (args[1].type == LVal::Type::Color) c = args[1].col;
        } else if (argc >= 5) {
            r = {args[0].toFloat(), args[1].toFloat(), args[2].toFloat(), args[3].toFloat()};
            if (args[4].type == LVal::Type::Color) c = args[4].col;
        }
        img.fillRect(int(r.left), int(r.top), int(r.right), int(r.bottom), c.r, c.g, c.b, 255);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_setpixel && argc >= 3) {
        int x = args[0].toInt(), y = args[1].toInt();
        LColor c = (args[2].type == LVal::Type::Color) ? args[2].col : LColor{0, 0, 0, false, 0};
        img.setPixel(x, y, c.r, c.g, c.b, 255);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_getpixel && argc >= 2) {
        uint32_t px = img.getPixel(args[0].toInt(), args[1].toInt());
        return LVal::makeColor(uint8_t((px >> 16) & 0xFF), uint8_t((px >> 8) & 0xFF), uint8_t(px & 0xFF));
    }
    if (m == Sym::k_copypixels && argc >= 3) {
        if (args[0].type != LVal::Type::Image || !args[0].imgPtr) return LVal::makeInt(0);
        LRect dstR = (args[1].type == LVal::Type::Rect) ? args[1].rect : LRect{0, 0, double(img.width), double(img.height)};
        LRect srcR = (args[2].type == LVal::Type::Rect) ? args[2].rect : LRect{0, 0, double(args[0].imgPtr->width), double(args[0].imgPtr->height)};
        int blend = 100, ink = 0;
        LColor fg{0, 0, 0, false, 0}, bg{255, 255, 255, false, 0};
        bool hasFg = false, hasBg = false;
        const ImageBuffer* mask = nullptr;
        if (argc >= 4 && args[3].type == LVal::Type::PropList && args[3].propListPtr) {
            for (const auto& kv : args[3].propListPtr->entries) {
                uint32_t k = (kv.first.type == LVal::Type::Symbol) ? kv.first.symId : internSymbol(kv.first.toString(this));
                if (k == Sym::k_blend || k == Sym::k_blendlevel) blend = kv.second.toInt();
                else if (k == Sym::k_ink) ink = kv.second.toInt();
                else if (k == Sym::k_color || k == Sym::k_forecolor) { fg = kv.second.col; hasFg = true; }
                else if (k == Sym::k_bgcolor) { bg = kv.second.col; hasBg = true; }
                else if (k == internSymbol("maskimage") && kv.second.type == LVal::Type::Image) mask = kv.second.imgPtr.get();
            }
        }
        img.copyPixels(*args[0].imgPtr, dstR, srcR, blend, ink, hasFg ? &fg : nullptr, hasBg ? &bg : nullptr, hasFg, mask);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_trimwhitespace) {
        return LVal::makeImage(img.duplicate());
    }
    return LVal::voidVal();
}

LVal DirectorVM::callSoundMethod(int ch, uint32_t m, LVal* args, int argc) {
    if (!engine_) return LVal::voidVal();

    auto buildItem = [&](const LVal& v) -> SoundQueueItem {
        SoundQueueItem it{};
        MemberRef mr{};
        if (v.type == LVal::Type::MemberRef) {
            mr = v.mem;
        } else if (v.type == LVal::Type::PropList && v.propListPtr) {
            for (const auto& kv : v.propListPtr->entries) {
                uint32_t k = (kv.first.type == LVal::Type::Symbol) ? kv.first.symId : internSymbol(kv.first.toString(this));
                if (k == Sym::k_member && kv.second.type == LVal::Type::MemberRef) mr = kv.second.mem;
                else if (k == Sym::k_loopcount) it.loopCount = kv.second.toInt();
                else if (k == Sym::k_starttime) it.startTimeMs = kv.second.toInt();
                else if (k == Sym::k_endtime) it.endTimeMs = kv.second.toInt();
                else if (k == Sym::k_loopstarttime) it.loopStartTimeMs = kv.second.toInt();
                else if (k == Sym::k_loopendtime) it.loopEndTimeMs = kv.second.toInt();
            }
        }
        CastMember* cm = engine_->assets().findMember(mr.castLib, mr.memberNum);
        if (!cm && !mr.name.empty()) cm = engine_->assets().findMemberByName(mr.name, mr.castLib);
        if (cm && engine_->assets().ensureSoundDecoded(cm)) {
            it.castLib = cm->castLibNum;
            it.memberNum = cm->memberNum;
            it.memberName = cm->name;
            it.pcm = cm->sound.pcm.data();
            it.sampleRate = cm->sound.sampleRate;
            it.channels = cm->sound.channels;
            it.frameCount = cm->sound.pcm.size() / static_cast<size_t>(std::max(1, cm->sound.channels));
        }
        return it;
    };

    if (m == Sym::k_play) {
        if (argc == 0) {
            engine_->audio().playQueued(ch);
        } else {
            engine_->audio().play(ch, buildItem(args[0]));
        }
        return LVal::makeInt(1);
    }
    if (m == Sym::k_queue && argc >= 1) {
        SoundQueueItem it = buildItem(args[0]);
        if (it.pcm && it.frameCount > 0) engine_->audio().queue(ch, it);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_stop) {
        engine_->audio().stop(ch);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_pause) {
        engine_->audio().pause(ch);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_fadeout) {
        engine_->audio().fadeOut(ch, argc >= 1 ? args[0].toInt() : 500);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_fadeto && argc >= 1) {
        engine_->audio().fadeTo(ch, args[0].toInt(), argc >= 2 ? args[1].toInt() : 500);
        return LVal::makeInt(1);
    }
    if (m == Sym::k_isbusy) return LVal::makeInt(engine_->audio().isBusy(ch) ? 1 : 0);
    if (m == Sym::k_getplaylist) {
        LVal ls = LVal::makeList();
        for (const auto& q : engine_->audio().getPlayList(ch)) {
            LVal pl = LVal::makePropList();
            pl.propListPtr->entries.emplace_back(LVal::makeSym(Sym::k_member), LVal::makeMemberRef(q.castLib, q.memberNum, q.memberName));
            pl.propListPtr->entries.emplace_back(LVal::makeSym(Sym::k_loopcount), LVal::makeInt(q.loopCount));
            ls.listPtr->items.push_back(std::move(pl));
        }
        return ls;
    }
    if (m == Sym::k_setplaylist && argc >= 1) {
        if (args[0].type == LVal::Type::List && args[0].listPtr) {
            std::vector<SoundQueueItem> items;
            for (const auto& el : args[0].listPtr->items) {
                SoundQueueItem it = buildItem(el);
                if (it.pcm && it.frameCount > 0) items.push_back(std::move(it));
            }
            engine_->audio().setPlayList(ch, std::move(items));
            return LVal::makeInt(1);
        }
        if (args[0].type == LVal::Type::PropList && args[0].propListPtr) {
            std::vector<SoundQueueItem> items;
            if (!args[0].propListPtr->entries.empty()) {
                SoundQueueItem it = buildItem(args[0]);
                if (it.pcm && it.frameCount > 0) items.push_back(std::move(it));
            }
            engine_->audio().setPlayList(ch, std::move(items));
            return LVal::makeInt(1);
        }
    }
    return LVal::voidVal();
}

LVal DirectorVM::callRectMethod(const LVal& target, uint32_t m, LVal* args, int argc) {
    const LRect& a = target.rect;
    if (m == Sym::k_count) return LVal::makeInt(4);
    if (m == Sym::k_duplicate) return target;
    if (m == Sym::k_getat && argc >= 1) {
        int idx = args[0].toInt();
        if (idx == 1) return LVal::makeFloat(a.left);
        if (idx == 2) return LVal::makeFloat(a.top);
        if (idx == 3) return LVal::makeFloat(a.right);
        if (idx == 4) return LVal::makeFloat(a.bottom);
    }
    if (m == Sym::k_intersect && argc >= 1 && args[0].type == LVal::Type::Rect) {
        const LRect& b = args[0].rect;
        double l = std::max(a.left, b.left), t = std::max(a.top, b.top);
        double r = std::min(a.right, b.right), bt = std::min(a.bottom, b.bottom);
        if (r <= l || bt <= t) return LVal::makeRect(0, 0, 0, 0);
        return LVal::makeRect(l, t, r, bt);
    }
    if (m == Sym::k_union && argc >= 1 && args[0].type == LVal::Type::Rect) {
        const LRect& b = args[0].rect;
        return LVal::makeRect(std::min(a.left, b.left), std::min(a.top, b.top),
                              std::max(a.right, b.right), std::max(a.bottom, b.bottom));
    }
    if (m == Sym::k_offset && argc >= 2) {
        double dx = args[0].toFloat(), dy = args[1].toFloat();
        return LVal::makeRect(a.left + dx, a.top + dy, a.right + dx, a.bottom + dy);
    }
    if (m == Sym::k_inflate && argc >= 2) {
        double dx = args[0].toFloat(), dy = args[1].toFloat();
        return LVal::makeRect(a.left - dx, a.top - dy, a.right + dx, a.bottom + dy);
    }
    return LVal::voidVal();
}

// ============================================================================
// Recursive-Descent Lingo Literal Parser for value(str)
// ============================================================================

namespace {
struct LiteralParser {
    DirectorVM& vm;
    std::string_view s;
    size_t pos = 0;

    void skipWs() {
        while (pos < s.size() && (std::isspace(static_cast<unsigned char>(s[pos])) || s[pos] == '\r' || s[pos] == '\n')) ++pos;
    }

    LVal parseExpr() {
        skipWs();
        if (pos >= s.size()) return LVal::voidVal();
        char c = s[pos];
        if (c == '(') return parseParen();
        if (c == '[') return parseListOrPropList();
        if (c == '"') return parseString();
        if (c == '#') return parseSymbol();
        if (c == '-' || c == '+' || std::isdigit(static_cast<unsigned char>(c)) || c == '.') return parseNumber();
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') return parseIdentOrCall();
        return LVal::voidVal();
    }

    LVal parseParen() {
        ++pos; // skip '('
        skipWs();
        // Check for "(member M of castLib C)"
        size_t save = pos;
        std::string kw;
        while (pos < s.size() && std::isalpha(static_cast<unsigned char>(s[pos]))) kw.push_back(char(std::tolower(static_cast<unsigned char>(s[pos++]))));
        if (kw == "member") {
            skipWs();
            LVal mVal = parseExpr();
            skipWs();
            int clNum = 1;
            // optional "of castLib C"
            size_t p2 = pos;
            std::string w1;
            while (pos < s.size() && std::isalpha(static_cast<unsigned char>(s[pos]))) w1.push_back(char(std::tolower(static_cast<unsigned char>(s[pos++]))));
            if (w1 == "of") {
                skipWs();
                std::string w2;
                while (pos < s.size() && std::isalpha(static_cast<unsigned char>(s[pos]))) w2.push_back(char(std::tolower(static_cast<unsigned char>(s[pos++]))));
                if (w2 == "castlib") {
                    LVal cVal = parseExpr();
                    clNum = cVal.toInt();
                }
            } else {
                pos = p2;
            }
            skipWs();
            if (pos < s.size() && s[pos] == ')') ++pos;
            return LVal::makeMemberRef(clNum, mVal.toInt());
        }
        pos = save;
        LVal inner = parseExpr();
        skipWs();
        if (pos < s.size() && s[pos] == ')') ++pos;
        return inner;
    }

    LVal parseString() {
        ++pos; // skip '"'
        std::string out;
        while (pos < s.size() && s[pos] != '"') {
            out.push_back(s[pos++]);
        }
        if (pos < s.size() && s[pos] == '"') ++pos;
        return LVal::makeString(std::move(out));
    }

    LVal parseSymbol() {
        ++pos; // skip '#'
        size_t start = pos;
        while (pos < s.size() && (std::isalnum(static_cast<unsigned char>(s[pos])) || s[pos] == '_' || s[pos] == '.' || s[pos] == '-')) ++pos;
        return LVal::makeSym(vm.internSymbol(s.substr(start, pos - start)));
    }

    LVal parseNumber() {
        size_t start = pos;
        bool isFloat = false;
        if (s[pos] == '-' || s[pos] == '+') ++pos;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
        if (pos < s.size() && s[pos] == '.') {
            isFloat = true;
            ++pos;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
        }
        if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
            isFloat = true;
            ++pos;
            if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) ++pos;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
        }
        std::string tok(s.substr(start, pos - start));
        if (isFloat) return LVal::makeFloat(std::strtod(tok.c_str(), nullptr));
        return LVal::makeInt(static_cast<int32_t>(std::strtol(tok.c_str(), nullptr, 10)));
    }

    LVal parseIdentOrCall() {
        size_t start = pos;
        while (pos < s.size() && (std::isalnum(static_cast<unsigned char>(s[pos])) || s[pos] == '_')) ++pos;
        std::string id = toLowerAscii(s.substr(start, pos - start));
        skipWs();
        if (pos < s.size() && s[pos] == '(') {
            ++pos;
            std::vector<LVal> args;
            skipWs();
            while (pos < s.size() && s[pos] != ')') {
                args.push_back(parseExpr());
                skipWs();
                if (pos < s.size() && s[pos] == ',') ++pos;
                skipWs();
            }
            if (pos < s.size() && s[pos] == ')') ++pos;
            if (id == "point" && args.size() >= 2) return LVal::makePoint(args[0].toFloat(), args[1].toFloat());
            if (id == "vector") return LVal::makeVec3(args.size() >= 1 ? args[0].toFloat() : 0.0,
                                                      args.size() >= 2 ? args[1].toFloat() : 0.0,
                                                      args.size() >= 3 ? args[2].toFloat() : 0.0);
            if (id == "rect" && args.size() >= 4) return LVal::makeRect(args[0].toFloat(), args[1].toFloat(), args[2].toFloat(), args[3].toFloat());
            if (id == "rgb" && args.size() >= 3)
                return LVal::makeColor(uint8_t(args[0].toInt()), uint8_t(args[1].toInt()), uint8_t(args[2].toInt()));
            if (id == "paletteindex" && args.size() >= 1) {
                int idx = args[0].toInt();
                uint32_t pal[256];
                getStandardPalette(-101, pal);
                uint32_t c = pal[idx & 0xFF];
                return LVal::makeColor(uint8_t((c >> 16) & 0xFF), uint8_t((c >> 8) & 0xFF), uint8_t(c & 0xFF), true, idx);
            }
            return LVal::voidVal();
        }
        if (id == "void") return LVal::voidVal();
        if (id == "true") return LVal::makeInt(1);
        if (id == "false") return LVal::makeInt(0);
        if (id == "empty") return LVal::makeString("");
        if (id == "return") return LVal::makeString("\r");
        if (id == "space") return LVal::makeString(" ");
        if (id == "tab") return LVal::makeString("\t");
        if (id == "quote") return LVal::makeString("\"");
        return LVal::voidVal();
    }

    LVal parseListOrPropList() {
        ++pos; // skip '['
        skipWs();
        if (pos < s.size() && s[pos] == ']') {
            ++pos;
            return LVal::makeList();
        }
        if (pos < s.size() && s[pos] == ':') {
            ++pos;
            skipWs();
            if (pos < s.size() && s[pos] == ']') ++pos;
            return LVal::makePropList();
        }
        LVal first = parseExpr();
        skipWs();
        if (pos < s.size() && s[pos] == ':') {
            ++pos;
            LVal pl = LVal::makePropList();
            LVal firstVal = parseExpr();
            pl.propListPtr->entries.emplace_back(std::move(first), std::move(firstVal));
            skipWs();
            while (pos < s.size() && s[pos] == ',') {
                ++pos;
                skipWs();
                if (pos < s.size() && s[pos] == ']') break;
                LVal k = parseExpr();
                skipWs();
                if (pos < s.size() && s[pos] == ':') ++pos;
                LVal v = parseExpr();
                pl.propListPtr->entries.emplace_back(std::move(k), std::move(v));
                skipWs();
            }
            if (pos < s.size() && s[pos] == ']') ++pos;
            return pl;
        }
        LVal ls = LVal::makeList();
        ls.listPtr->items.push_back(std::move(first));
        while (pos < s.size() && s[pos] == ',') {
            ++pos;
            skipWs();
            if (pos < s.size() && s[pos] == ']') break;
            ls.listPtr->items.push_back(parseExpr());
            skipWs();
        }
        if (pos < s.size() && s[pos] == ']') ++pos;
        return ls;
    }
};
} // namespace

LVal DirectorVM::parseValueLiteral(std::string_view src) {
    LiteralParser p{*this, src, 0};
    return p.parseExpr();
}

// ============================================================================
// Time & Preferences (Savegames)
// ============================================================================

uint64_t DirectorVM::nowMs() const {
    if (useVirtualTime_) return virtualMs_;
    return steadyMs() - startEpochMs_;
}

static std::string sanitizePrefName(const std::string& name) {
    std::string out;
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.') out.push_back(c);
        else out.push_back('_');
    }
    if (out.empty()) out = "prefs";
    return out + ".pref";
}

LVal DirectorVM::getPref(const std::string& name) {
    std::filesystem::path p = std::filesystem::path(saveDir_) / sanitizePrefName(name);
    std::ifstream f(p, std::ios::binary);
    if (!f) return LVal::voidVal();
    std::ostringstream ss;
    ss << f.rdbuf();
    return LVal::makeString(ss.str());
}

void DirectorVM::setPref(const std::string& name, const std::string& content) {
    std::error_code ec;
    std::filesystem::create_directories(saveDir_, ec);
    std::filesystem::path p = std::filesystem::path(saveDir_) / sanitizePrefName(name);
    std::filesystem::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    std::filesystem::rename(tmp, p, ec);
}

} // namespace dd
