#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dd {

struct LVal;
struct LList;
struct LPropList;
struct ScriptInstance;
struct ImageBuffer;
struct ChunkRef;
struct LingoScriptDesc;
class DirectorVM;

struct LPoint {
    double h = 0.0;
    double v = 0.0;
};

struct LVec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct LRect {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    double width() const { return right - left; }
    double height() const { return bottom - top; }
};

struct LColor {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    bool isPaletteIndex = false;
    int32_t paletteIdx = 0;
};

struct MemberRef {
    int32_t castLib = 0; // 1-based; 0 = search all
    int32_t memberNum = 0; // 1-based
    std::string name; // fallback if unresolved
};

struct ImageBuffer {
    int width = 0;
    int height = 0;
    int depth = 32;
    bool useAlpha = true;
    int regX = 0;
    int regY = 0;
    std::vector<uint8_t> rgba; // width * height * 4, straight RGBA8888
    uint64_t version = 1; // incremented on mutation for GL texture upload

    ImageBuffer() = default;
    ImageBuffer(int w, int h, int d = 32);
    void fill(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255);
    void fillRect(int l, int t, int r, int b, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca = 255);
    void setPixel(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255);
    uint32_t getPixel(int x, int y) const;
    std::shared_ptr<ImageBuffer> duplicate() const;
    std::shared_ptr<ImageBuffer> crop(int l, int t, int r, int b) const;
    void copyPixels(const ImageBuffer& src, const LRect& dstRect, const LRect& srcRect,
                    int blend = 100, int ink = 0, const LColor* foreColor = nullptr,
                    const LColor* bgColor = nullptr, bool hasColorize = false,
                    const ImageBuffer* mask = nullptr);
};

struct LVal {
    enum class Type : uint8_t {
        Void = 0,
        Int,
        Float,
        Symbol,
        String,
        List,
        PropList,
        Point,
        Vec3,
        Rect,
        Color,
        Instance,
        ScriptRef,
        MemberRef,
        SpriteRef,
        CastLibRef,
        Image,
        SoundRef,
        WindowRef,
        XtraRef,
        ArgList,
        VarRef,
        ChunkRef,
        TopObj,
    };

    Type type = Type::Void;
    int32_t iVal = 0;
    double fVal = 0.0;
    uint32_t symId = 0;
    bool flag = false; // ArgList retExpected / Color isPaletteIndex
    std::string str;
    LPoint pt{};
    LVec3 vec{};
    LRect rect{};
    LColor col{};
    MemberRef mem{};
    const LingoScriptDesc* scriptDesc = nullptr;
    LVal* varPtr = nullptr;

    std::shared_ptr<LList> listPtr;
    std::shared_ptr<LPropList> propListPtr;
    std::shared_ptr<ScriptInstance> instPtr;
    std::shared_ptr<ImageBuffer> imgPtr;
    std::shared_ptr<ChunkRef> chunkPtr;
    std::shared_ptr<std::vector<LVal>> argVec;

    static LVal voidVal() { return LVal{}; }
    static LVal makeInt(int32_t v) { LVal x; x.type = Type::Int; x.iVal = v; return x; }
    static LVal makeFloat(double v) { LVal x; x.type = Type::Float; x.fVal = v; return x; }
    static LVal makeSym(uint32_t sid) { LVal x; x.type = Type::Symbol; x.symId = sid; return x; }
    static LVal makeString(std::string s) { LVal x; x.type = Type::String; x.str = std::move(s); return x; }
    static LVal makePoint(double h, double v) { LVal x; x.type = Type::Point; x.pt = {h, v}; return x; }
    static LVal makeVec3(double vx, double vy, double vz) { LVal x; x.type = Type::Vec3; x.vec = {vx, vy, vz}; return x; }
    static LVal makeRect(double l, double t, double r, double b) { LVal x; x.type = Type::Rect; x.rect = {l, t, r, b}; return x; }
    static LVal makeColor(uint8_t r, uint8_t g, uint8_t b, bool pal = false, int32_t idx = 0) {
        LVal x; x.type = Type::Color; x.col = {r, g, b, pal, idx}; return x;
    }
    static LVal makeList();
    static LVal makePropList();
    static LVal makeInstance(std::shared_ptr<ScriptInstance> inst) {
        LVal x; x.type = Type::Instance; x.instPtr = std::move(inst); return x;
    }
    static LVal makeScriptRef(const LingoScriptDesc* sd) {
        LVal x; x.type = Type::ScriptRef; x.scriptDesc = sd; return x;
    }
    static LVal makeMemberRef(int32_t clib, int32_t mnum, std::string nm = {}) {
        LVal x; x.type = Type::MemberRef; x.mem = {clib, mnum, std::move(nm)}; return x;
    }
    static LVal makeSpriteRef(int32_t ch) { LVal x; x.type = Type::SpriteRef; x.iVal = ch; return x; }
    static LVal makeCastLibRef(int32_t clib) { LVal x; x.type = Type::CastLibRef; x.iVal = clib; return x; }
    static LVal makeImage(std::shared_ptr<ImageBuffer> img) {
        LVal x; x.type = Type::Image; x.imgPtr = std::move(img); return x;
    }
    static LVal makeSoundRef(int32_t ch) { LVal x; x.type = Type::SoundRef; x.iVal = ch; return x; }
    static LVal makeWindowRef(std::string nm) { LVal x; x.type = Type::WindowRef; x.str = std::move(nm); return x; }
    static LVal makeXtraRef(std::string nm) { LVal x; x.type = Type::XtraRef; x.str = std::move(nm); return x; }
    static LVal makeTopObj(uint32_t sid) { LVal x; x.type = Type::TopObj; x.symId = sid; return x; }
    static LVal makeVarRef(LVal* ptr) { LVal x; x.type = Type::VarRef; x.varPtr = ptr; return x; }
    static LVal makeArgList(std::vector<LVal> args, bool retExpected) {
        LVal x; x.type = Type::ArgList; x.flag = retExpected;
        x.argVec = std::make_shared<std::vector<LVal>>(std::move(args));
        return x;
    }

    bool isVoid() const { return type == Type::Void; }
    bool isNumeric() const { return type == Type::Int || type == Type::Float; }
    bool isTruthy() const;
    int32_t toInt() const;
    double toFloat() const;
    std::string toString(const DirectorVM* vm = nullptr) const;
    std::string toRepr(const DirectorVM* vm = nullptr) const;

    bool argListRet() const { return flag; }
    int argCount() const { return (type == Type::ArgList && argVec) ? static_cast<int>(argVec->size()) : 0; }
    const LVal& argAt(int i) const { return (*argVec)[static_cast<size_t>(i)]; }
    LVal* argData() const { return (type == Type::ArgList && argVec && !argVec->empty()) ? argVec->data() : nullptr; }
};

struct LList {
    std::vector<LVal> items;
    bool sorted = false;
};

struct LPropList {
    std::vector<std::pair<LVal, LVal>> entries;
    bool sorted = false;
};

struct ScriptInstance {
    const LingoScriptDesc* script = nullptr;
    std::unordered_map<uint32_t, LVal> props;
    LVal ancestor = LVal::voidVal();
    int32_t spriteNum = 0; // non-zero if attached as a sprite behavior
};

struct ChunkRef {
    LVal target; // VarRef or MemberRef
    uint32_t chunkKind = 0; // Sym::k_char, k_word, k_item, k_line
    int32_t first = 1;
    int32_t last = 1;
};

class LingoStack {
public:
    void push(LVal v) { data_.push_back(std::move(v)); }
    LVal pop() {
        if (data_.empty()) return LVal::voidVal();
        LVal v = std::move(data_.back());
        data_.pop_back();
        return v;
    }
    void peek(int depth) {
        if (depth < 0 || static_cast<size_t>(depth) >= data_.size()) {
            data_.push_back(LVal::voidVal());
        } else {
            data_.push_back(data_[data_.size() - 1 - static_cast<size_t>(depth)]);
        }
    }
    void drop(int n) {
        while (n-- > 0 && !data_.empty()) data_.pop_back();
    }
    void swap() {
        if (data_.size() >= 2) {
            std::swap(data_[data_.size() - 1], data_[data_.size() - 2]);
        }
    }
    void pushArgList(int count, bool retExpected) {
        std::vector<LVal> args;
        if (count > 0) {
            size_t avail = std::min(static_cast<size_t>(count), data_.size());
            args.resize(static_cast<size_t>(count));
            for (size_t i = 0; i < avail; ++i) {
                args[avail - 1 - i] = std::move(data_.back());
                data_.pop_back();
            }
        }
        data_.push_back(LVal::makeArgList(std::move(args), retExpected));
    }
    size_t size() const { return data_.size(); }

private:
    std::vector<LVal> data_;
};

// Utility string helpers (Director case-insensitive semantics)
std::string toLowerAscii(std::string_view s);
int cmpCaseInsensitive(std::string_view a, std::string_view b);
std::string extractLingoChunk(const std::string& src, char itemDelim,
                              int fc, int lc, int fw, int lw, int fi, int li, int fl, int ll);
void mutateLingoChunk(std::string& s, char itemDelim, uint32_t chunkKind,
                      int first, int last, const std::string& replacement, int mode);
// mode: 0 = replace (setContents), 1 = before (setContentsBefore), 2 = after (setContentsAfter)

} // namespace dd
