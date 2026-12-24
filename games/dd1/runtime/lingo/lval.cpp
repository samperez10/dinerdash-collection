#include "lval.h"
#include "lingo_vm.h"
#include "lingo_symbols.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace dd {

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

int cmpCaseInsensitive(std::string_view a, std::string_view b) {
    size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return 0;
}

// ============================================================================
// ImageBuffer (Imaging Lingo CPU surface)
// ============================================================================

ImageBuffer::ImageBuffer(int w, int h, int d)
    : width(std::max(0, w)), height(std::max(0, h)), depth(d), useAlpha(d == 32),
      regX(w / 2), regY(h / 2), rgba(static_cast<size_t>(std::max(0, w) * std::max(0, h) * 4), 0) {}

void ImageBuffer::fill(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        rgba[i] = r; rgba[i + 1] = g; rgba[i + 2] = b; rgba[i + 3] = a;
    }
    ++version;
}

void ImageBuffer::fillRect(int l, int t, int r, int b, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    int x0 = std::max(0, std::min(l, r));
    int x1 = std::min(width, std::max(l, r));
    int y0 = std::max(0, std::min(t, b));
    int y1 = std::min(height, std::max(t, b));
    for (int y = y0; y < y1; ++y) {
        uint8_t* row = rgba.data() + static_cast<size_t>(y * width) * 4;
        for (int x = x0; x < x1; ++x) {
            row[x * 4 + 0] = cr;
            row[x * 4 + 1] = cg;
            row[x * 4 + 2] = cb;
            row[x * 4 + 3] = ca;
        }
    }
    ++version;
}

void ImageBuffer::setPixel(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x < 0 || y < 0 || x >= width || y >= height) return;
    size_t idx = static_cast<size_t>(y * width + x) * 4;
    rgba[idx + 0] = r; rgba[idx + 1] = g; rgba[idx + 2] = b; rgba[idx + 3] = a;
    ++version;
}

uint32_t ImageBuffer::getPixel(int x, int y) const {
    if (x < 0 || y < 0 || x >= width || y >= height) return 0;
    size_t idx = static_cast<size_t>(y * width + x) * 4;
    return (uint32_t(rgba[idx + 3]) << 24) | (uint32_t(rgba[idx + 0]) << 16) |
           (uint32_t(rgba[idx + 1]) << 8) | uint32_t(rgba[idx + 2]);
}

std::shared_ptr<ImageBuffer> ImageBuffer::duplicate() const {
    auto cp = std::make_shared<ImageBuffer>();
    *cp = *this;
    cp->version = 1;
    return cp;
}

std::shared_ptr<ImageBuffer> ImageBuffer::crop(int l, int t, int r, int b) const {
    int x0 = std::max(0, l);
    int y0 = std::max(0, t);
    int x1 = std::min(width, r);
    int y1 = std::min(height, b);
    int nw = std::max(0, x1 - x0);
    int nh = std::max(0, y1 - y0);
    auto out = std::make_shared<ImageBuffer>(nw, nh, depth);
    out->useAlpha = useAlpha;
    for (int y = 0; y < nh; ++y) {
        std::memcpy(
            out->rgba.data() + static_cast<size_t>(y * nw) * 4,
            rgba.data() + static_cast<size_t>((y0 + y) * width + x0) * 4,
            static_cast<size_t>(nw) * 4);
    }
    return out;
}

void ImageBuffer::copyPixels(const ImageBuffer& src, const LRect& dstRect, const LRect& srcRect,
                             int blend, int ink, const LColor* foreColor, const LColor* bgColor,
                             bool hasColorize, const ImageBuffer* mask) {
    if (width <= 0 || height <= 0 || src.width <= 0 || src.height <= 0) return;
    double dw = dstRect.right - dstRect.left;
    double dh = dstRect.bottom - dstRect.top;
    double sw = srcRect.right - srcRect.left;
    double sh = srcRect.bottom - srcRect.top;
    if (dw <= 0.0 || dh <= 0.0 || sw <= 0.0 || sh <= 0.0) return;

    int dx0 = std::max(0, static_cast<int>(std::floor(dstRect.left)));
    int dy0 = std::max(0, static_cast<int>(std::floor(dstRect.top)));
    int dx1 = std::min(width, static_cast<int>(std::ceil(dstRect.right)));
    int dy1 = std::min(height, static_cast<int>(std::ceil(dstRect.bottom)));
    float blendF = std::clamp(blend, 0, 100) / 100.0f;
    bool bgTrans = (ink == 36 || ink == 8); // BackgroundTransparent or Matte

    for (int y = dy0; y < dy1; ++y) {
        double v = (y + 0.5 - dstRect.top) / dh;
        int sy = std::clamp(static_cast<int>(std::floor(srcRect.top + v * sh)), 0, src.height - 1);
        for (int x = dx0; x < dx1; ++x) {
            double u = (x + 0.5 - dstRect.left) / dw;
            int sx = std::clamp(static_cast<int>(std::floor(srcRect.left + u * sw)), 0, src.width - 1);
            const uint8_t* sp = src.rgba.data() + static_cast<size_t>(sy * src.width + sx) * 4;
            uint8_t sr = sp[0], sg = sp[1], sb = sp[2], sa = sp[3];

            if (bgTrans && !src.useAlpha) {
                uint8_t br = bgColor ? bgColor->r : 255;
                uint8_t bg = bgColor ? bgColor->g : 255;
                uint8_t bb = bgColor ? bgColor->b : 255;
                if (sr == br && sg == bg && sb == bb) continue;
            }
            if (mask && sx < mask->width && sy < mask->height) {
                const uint8_t* mp = mask->rgba.data() + static_cast<size_t>(sy * mask->width + sx) * 4;
                sa = static_cast<uint8_t>((int(sa) * (255 - int(mp[0]))) / 255);
            }
            if (hasColorize && foreColor) {
                sr = static_cast<uint8_t>((int(sr) * int(foreColor->r)) / 255);
                sg = static_cast<uint8_t>((int(sg) * int(foreColor->g)) / 255);
                sb = static_cast<uint8_t>((int(sb) * int(foreColor->b)) / 255);
            }

            float a = (sa / 255.0f) * blendF;
            if (a <= 0.0f) continue;

            uint8_t* dp = rgba.data() + static_cast<size_t>(y * width + x) * 4;
            if (a >= 0.999f && ink == 0 && !useAlpha) {
                dp[0] = sr; dp[1] = sg; dp[2] = sb; dp[3] = 255;
            } else {
                float da = dp[3] / 255.0f;
                float outA = a + da * (1.0f - a);
                if (outA > 1e-5f) {
                    dp[0] = static_cast<uint8_t>(std::clamp((sr * a + dp[0] * da * (1.0f - a)) / outA, 0.0f, 255.0f));
                    dp[1] = static_cast<uint8_t>(std::clamp((sg * a + dp[1] * da * (1.0f - a)) / outA, 0.0f, 255.0f));
                    dp[2] = static_cast<uint8_t>(std::clamp((sb * a + dp[2] * da * (1.0f - a)) / outA, 0.0f, 255.0f));
                    dp[3] = static_cast<uint8_t>(std::clamp(outA * 255.0f, 0.0f, 255.0f));
                }
            }
        }
    }
    ++version;
}

// ============================================================================
// LVal conversions
// ============================================================================

LVal LVal::makeList() {
    LVal x;
    x.type = Type::List;
    x.listPtr = std::make_shared<LList>();
    return x;
}

LVal LVal::makePropList() {
    LVal x;
    x.type = Type::PropList;
    x.propListPtr = std::make_shared<LPropList>();
    return x;
}

bool LVal::isTruthy() const {
    switch (type) {
        case Type::Void: return false;
        case Type::Int: return iVal != 0;
        case Type::Float: return fVal != 0.0;
        case Type::String: return !str.empty() && str != "0";
        case Type::Symbol: return symId != Sym::k_void;
        case Type::Instance: return instPtr != nullptr;
        case Type::List: return listPtr != nullptr;
        case Type::PropList: return propListPtr != nullptr;
        default: return true;
    }
}

int32_t LVal::toInt() const {
    switch (type) {
        case Type::Int: return iVal;
        case Type::Float: return static_cast<int32_t>(std::llround(fVal));
        case Type::String: {
            if (str.empty()) return 0;
            return static_cast<int32_t>(std::strtol(str.c_str(), nullptr, 10));
        }
        case Type::SpriteRef: return iVal;
        case Type::CastLibRef: return iVal;
        case Type::SoundRef: return iVal;
        case Type::Color: return col.isPaletteIndex ? col.paletteIdx : ((col.r << 16) | (col.g << 8) | col.b);
        default: return 0;
    }
}

double LVal::toFloat() const {
    switch (type) {
        case Type::Int: return static_cast<double>(iVal);
        case Type::Float: return fVal;
        case Type::String: {
            if (str.empty()) return 0.0;
            return std::strtod(str.c_str(), nullptr);
        }
        default: return 0.0;
    }
}

std::string LVal::toString(const DirectorVM* vm) const {
    switch (type) {
        case Type::Void: return "<Void>";
        case Type::Int: return std::to_string(iVal);
        case Type::Float: {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.4f", fVal);
            return std::string(buf);
        }
        case Type::String: return str;
        case Type::Symbol: return vm ? vm->symbolName(symId) : staticSymbolName(symId);
        case Type::List:
        case Type::PropList:
        case Type::Point:
        case Type::Rect:
        case Type::Color:
            return toRepr(vm);
        case Type::MemberRef:
            return "(member " + std::to_string(mem.memberNum) + " of castLib " + std::to_string(mem.castLib) + ")";
        case Type::SpriteRef:
            return "(sprite " + std::to_string(iVal) + ")";
        case Type::CastLibRef:
            return "(castLib " + std::to_string(iVal) + ")";
        case Type::Instance:
            return "<offspring>";
        default: return "";
    }
}

std::string LVal::toRepr(const DirectorVM* vm) const {
    switch (type) {
        case Type::Void: return "VOID";
        case Type::Int: return std::to_string(iVal);
        case Type::Float: {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.4f", fVal);
            return std::string(buf);
        }
        case Type::String: return "\"" + str + "\"";
        case Type::Symbol: return "#" + std::string(vm ? vm->symbolName(symId) : staticSymbolName(symId));
        case Type::Point: {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "point(%g, %g)", pt.h, pt.v);
            return std::string(buf);
        }
        case Type::Rect: {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "rect(%g, %g, %g, %g)", rect.left, rect.top, rect.right, rect.bottom);
            return std::string(buf);
        }
        case Type::Color: {
            char buf[64];
            if (col.isPaletteIndex) std::snprintf(buf, sizeof(buf), "paletteIndex(%d)", col.paletteIdx);
            else std::snprintf(buf, sizeof(buf), "rgb(%d, %d, %d)", col.r, col.g, col.b);
            return std::string(buf);
        }
        case Type::List: {
            std::string out = "[";
            if (listPtr) {
                for (size_t i = 0; i < listPtr->items.size(); ++i) {
                    if (i > 0) out += ", ";
                    out += listPtr->items[i].toRepr(vm);
                }
            }
            out += "]";
            return out;
        }
        case Type::PropList: {
            if (!propListPtr || propListPtr->entries.empty()) return "[:]";
            std::string out = "[";
            for (size_t i = 0; i < propListPtr->entries.size(); ++i) {
                if (i > 0) out += ", ";
                out += propListPtr->entries[i].first.toRepr(vm);
                out += ": ";
                out += propListPtr->entries[i].second.toRepr(vm);
            }
            out += "]";
            return out;
        }
        default: return toString(vm);
    }
}

// ============================================================================
// Lingo Chunk Expressions (line / item / word / char — 1-based)
// ============================================================================

static std::vector<std::pair<size_t, size_t>> splitLines(const std::string& s) {
    std::vector<std::pair<size_t, size_t>> spans;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r' || s[i] == '\n') {
            spans.emplace_back(start, i);
            if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
            start = i + 1;
        }
    }
    spans.emplace_back(start, s.size());
    return spans;
}

static std::vector<std::pair<size_t, size_t>> splitItems(const std::string& s, char delim) {
    std::vector<std::pair<size_t, size_t>> spans;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == delim) {
            spans.emplace_back(start, i);
            start = i + 1;
        }
    }
    spans.emplace_back(start, s.size());
    return spans;
}

static std::vector<std::pair<size_t, size_t>> splitWords(const std::string& s) {
    std::vector<std::pair<size_t, size_t>> spans;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) break;
        size_t start = i;
        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        spans.emplace_back(start, i);
    }
    return spans;
}

static std::string sliceSpans(const std::string& s, const std::vector<std::pair<size_t, size_t>>& spans, int first, int last) {
    if (first <= 0 || spans.empty()) return "";
    if (last <= 0) last = first;
    if (last < first) return "";
    if (first > static_cast<int>(spans.size())) return "";
    int l = std::min(last, static_cast<int>(spans.size()));
    size_t b = spans[static_cast<size_t>(first - 1)].first;
    size_t e = spans[static_cast<size_t>(l - 1)].second;
    return s.substr(b, e - b);
}

std::string extractLingoChunk(const std::string& src, char itemDelim,
                              int fc, int lc, int fw, int lw, int fi, int li, int fl, int ll) {
    std::string cur = src;
    if (fl > 0) cur = sliceSpans(cur, splitLines(cur), fl, ll);
    if (fi > 0) cur = sliceSpans(cur, splitItems(cur, itemDelim), fi, li);
    if (fw > 0) cur = sliceSpans(cur, splitWords(cur), fw, lw);
    if (fc > 0) {
        int l = (lc <= 0) ? fc : lc;
        if (l < fc || fc > static_cast<int>(cur.size())) return "";
        l = std::min(l, static_cast<int>(cur.size()));
        cur = cur.substr(static_cast<size_t>(fc - 1), static_cast<size_t>(l - fc + 1));
    }
    return cur;
}

void mutateLingoChunk(std::string& s, char itemDelim, uint32_t chunkKind,
                      int first, int last, const std::string& replacement, int mode) {
    if (last <= 0) last = first;
    size_t b = 0, e = 0;
    if (chunkKind == Sym::k_char) {
        if (first <= 1) b = 0;
        else b = std::min(s.size(), static_cast<size_t>(first - 1));
        if (last < first) e = b;
        else e = std::min(s.size(), static_cast<size_t>(last));
    } else {
        std::vector<std::pair<size_t, size_t>> spans;
        if (chunkKind == Sym::k_line) spans = splitLines(s);
        else if (chunkKind == Sym::k_item) spans = splitItems(s, itemDelim);
        else if (chunkKind == Sym::k_word) spans = splitWords(s);
        if (first <= 0 || spans.empty()) {
            b = e = s.size();
        } else if (first > static_cast<int>(spans.size())) {
            b = e = s.size();
        } else {
            int l = std::min(std::max(first, last), static_cast<int>(spans.size()));
            b = spans[static_cast<size_t>(first - 1)].first;
            e = spans[static_cast<size_t>(l - 1)].second;
        }
    }
    if (mode == 0) {
        s.replace(b, e - b, replacement);
    } else if (mode == 1) {
        s.insert(b, replacement);
    } else {
        s.insert(e, replacement);
    }
}

} // namespace dd
