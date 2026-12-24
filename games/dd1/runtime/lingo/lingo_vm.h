#pragma once

#include "lval.h"
#include "lingo_symbols.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dd {

struct LingoLiteral {
    enum class Kind : uint8_t { Int = 0, Float, Str };
    Kind kind = Kind::Int;
    int32_t iVal = 0;
    double fVal = 0.0;
    const char* sVal = nullptr;
};

using LingoHandlerFn = LVal (*)(DirectorVM&, ScriptInstance*, const LingoScriptDesc*, LVal*, int);

struct LingoHandlerDesc {
    uint32_t nameSym;
    const char* name;
    LingoHandlerFn fn;
    int argCount;
};

struct LingoScriptDesc {
    int index;
    int resId;
    int scriptNum;
    int castMemberNum;
    uint32_t flags;
    uint32_t castLibSym;
    const char* castLibName;
    uint32_t castNameSym;
    const char* castName;
    const uint32_t* propSyms;
    int propCount;
    const uint32_t* lnamSyms;
    int lnamCount;
    const LingoHandlerDesc* handlers;
    int handlerCount;
};

// Provided by generated/lingo_dispatch.cpp (or weak empty fallback for unit tests)
const LingoScriptDesc* const* getLiftedScripts(size_t& outCount);

class DirectorEngine;

class DirectorVM {
public:
    DirectorVM();
    ~DirectorVM();

    void attachEngine(DirectorEngine* engine) { engine_ = engine; }
    DirectorEngine* engine() const { return engine_; }

    void registerLiftedScripts();
    void resetState();
    void setSaveDir(std::string dir) { saveDir_ = std::move(dir); }
    const std::string& saveDir() const { return saveDir_; }
    void setMoviePath(std::string path) { moviePath_ = std::move(path); }

    // Symbol interning (case-insensitive)
    uint32_t internSymbol(std::string_view name);
    std::string symbolName(uint32_t id) const;

    // Script lookup
    const LingoScriptDesc* findScriptByName(std::string_view name, std::string_view castLib = {}) const;
    const LingoScriptDesc* findScriptByCastMember(int castLibNum, int memberNum) const;
    const LingoScriptDesc* findScriptByResId(std::string_view castLib, int resId) const;
    const LingoHandlerDesc* findHandler(const LingoScriptDesc* script, uint32_t handlerSym) const;

    // Invocation
    LVal literalToVal(const LingoLiteral& lit) const;
    LVal callLocal(const LingoScriptDesc* script, ScriptInstance* self, int handlerIdx, const LVal& argList);
    LVal callExt(const LingoScriptDesc* script, ScriptInstance* self, uint32_t nameSym, const LVal& argList);
    LVal callObj(const LingoScriptDesc* script, ScriptInstance* self, uint32_t methodSym, const LVal& argList);
    LVal invokeHandler(const LingoScriptDesc* script, ScriptInstance* self, const LingoHandlerDesc* h, LVal* args, int argc);
    LVal invokeMovieHandler(uint32_t handlerSym, LVal* args, int argc);
    LVal invokeInstanceHandler(std::shared_ptr<ScriptInstance> inst, uint32_t handlerSym, LVal* args, int argc, bool* handled = nullptr);
    std::shared_ptr<ScriptInstance> instantiateScript(const LingoScriptDesc* script, LVal* args, int argc, bool callNew);

    // Globals & properties
    LVal getGlobal(uint32_t symId);
    void setGlobal(uint32_t symId, LVal v);
    LVal getSelfProp(ScriptInstance* self, uint32_t symId);
    void setSelfProp(ScriptInstance* self, uint32_t symId, LVal v);
    LVal getObjProp(const LVal& obj, uint32_t symId);
    void setObjProp(LVal& obj, uint32_t symId, LVal val);
    LVal getMovieProp(uint32_t symId);
    void setMovieProp(uint32_t symId, LVal val);
    LVal getTopLevelProp(uint32_t symId);
    LVal evalTheBuiltin(uint32_t symId, const LVal& argList, int callerArgc);
    void opGetLegacy(LingoStack& st, int propType);
    void opSetLegacy(LingoStack& st, int propType);

    LVal makeGlobalVarRef(const LingoScriptDesc* script, int lnamIdx);
    LVal makeSelfPropVarRef(ScriptInstance* self, const LingoScriptDesc* script, int lnamIdx);

    // Operators
    LVal opAdd(const LVal& a, const LVal& b);
    LVal opSub(const LVal& a, const LVal& b);
    LVal opMul(const LVal& a, const LVal& b);
    LVal opDiv(const LVal& a, const LVal& b);
    LVal opMod(const LVal& a, const LVal& b);
    LVal opNeg(const LVal& a);
    LVal opJoinStr(const LVal& a, const LVal& b, bool padSpace);
    bool opEq(const LVal& a, const LVal& b) const;
    int opCmp(const LVal& a, const LVal& b) const;
    bool opContains(const LVal& a, const LVal& b) const;
    LVal opGetChunk(const LVal& src, int fc, int lc, int fw, int lw, int fi, int li, int fl, int ll);
    LVal makeListFromArgList(const LVal& argList);
    LVal makePropListFromArgList(const LVal& argList);

    // Lingo literal parser (for value(str))
    LVal parseValueLiteral(std::string_view src);

    // Timing & input state
    uint64_t nowMs() const;
    void setVirtualMs(uint64_t ms) { useVirtualTime_ = true; virtualMs_ = ms; }
    void advanceVirtualMs(uint64_t delta) { useVirtualTime_ = true; virtualMs_ += delta; }
    char itemDelimiter() const { return itemDelim_; }
    LVal& actorList() { return actorList_; }

    // Prefs (savegames)
    LVal getPref(const std::string& name);
    void setPref(const std::string& name, const std::string& content);

    // Logging / diagnostics
    bool verboseLog = false;
    bool quitRequested() const { return quitRequested_; }
    void clearQuitRequest() { quitRequested_ = false; }

private:
    LVal callBuiltin(uint32_t nameSym, LVal* args, int argc, bool& handled);
    LVal callListMethod(LVal& target, uint32_t methodSym, LVal* args, int argc);
    LVal callPropListMethod(LVal& target, uint32_t methodSym, LVal* args, int argc);
    LVal callImageMethod(LVal& target, uint32_t methodSym, LVal* args, int argc);
    LVal callSoundMethod(int ch, uint32_t methodSym, LVal* args, int argc);
    LVal callRectMethod(const LVal& target, uint32_t methodSym, LVal* args, int argc);

    DirectorEngine* engine_ = nullptr;
    std::string saveDir_ = ".";
    std::string moviePath_ = "./";
    char itemDelim_ = ',';
    bool quitRequested_ = false;
    bool useVirtualTime_ = false;
    uint64_t virtualMs_ = 0;
    uint64_t startEpochMs_ = 0;
    std::mt19937 rng_{0xD14E8DA5u};

    std::vector<std::string> dynSymbols_;
    std::unordered_map<std::string, uint32_t> dynSymbolMap_;

    std::vector<const LingoScriptDesc*> scripts_;
    std::unordered_map<uint32_t, std::vector<const LingoScriptDesc*>> scriptsByName_;
    std::unordered_map<uint32_t, LVal> globals_;
    LVal actorList_ = LVal::makeList();
    LVal alertHook_ = LVal::voidVal();
};

} // namespace dd
