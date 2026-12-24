#include "afterburner_loader.h"
#include "audio_mixer.h"

#include <zlib.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#ifdef DD_HAS_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace dd {

// ============================================================================
// Endian & Varint Helpers
// ============================================================================

static uint16_t rdU16BE(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
static int16_t rdI16BE(const uint8_t* p) { return static_cast<int16_t>(rdU16BE(p)); }
static uint32_t rdU32BE(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
static uint32_t rdU32LE(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
static uint16_t rdU16LE(const uint8_t* p) { return uint16_t(p[0] | (uint16_t(p[1]) << 8)); }

static uint32_t readVarint(const uint8_t* buf, size_t len, size_t& pos) {
    uint32_t val = 0;
    while (pos < len) {
        uint8_t b = buf[pos++];
        val = (val << 7) | (b & 0x7Fu);
        if ((b & 0x80u) == 0) break;
    }
    return val;
}

static bool zlibDecompress(const uint8_t* src, size_t srcLen, size_t hintUncomp, std::vector<uint8_t>& out) {
    z_stream strm{};
    if (inflateInit(&strm) != Z_OK) return false;
    strm.next_in = const_cast<Bytef*>(src);
    strm.avail_in = static_cast<uInt>(srcLen);

    out.clear();
    out.resize(std::max<size_t>(hintUncomp, 4096));
    size_t totalOut = 0;
    int ret = Z_OK;
    while (ret != Z_STREAM_END) {
        if (totalOut >= out.size()) out.resize(out.size() * 2);
        strm.next_out = out.data() + totalOut;
        strm.avail_out = static_cast<uInt>(out.size() - totalOut);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&strm);
            return false;
        }
        totalOut = strm.total_out;
        if (strm.avail_in == 0 && ret != Z_STREAM_END && strm.avail_out > 0) break;
    }
    inflateEnd(&strm);
    out.resize(totalOut);
    return true;
}

static void readTag(const uint8_t* p, bool le, char out[5]) {
    if (le) {
        out[0] = char(p[3]); out[1] = char(p[2]); out[2] = char(p[1]); out[3] = char(p[0]);
    } else {
        out[0] = char(p[0]); out[1] = char(p[1]); out[2] = char(p[2]); out[3] = char(p[3]);
    }
    out[4] = '\0';
}

// ============================================================================
// Standard Director Palettes
// ============================================================================

void getStandardPalette(int clutId, uint32_t outPal[256]) {
    if (clutId == -2) {
        // Grayscale palette (0 = white, 255 = black in Director!)
        for (int i = 0; i < 256; ++i) {
            uint8_t v = static_cast<uint8_t>(255 - i);
            outPal[i] = 0xFF000000u | (uint32_t(v) << 16) | (uint32_t(v) << 8) | v;
        }
        return;
    }
    // Standard Director Windows System Palette (-101 / default)
    // 0 = white, 255 = black; 6x6x6 web/system color cube in middle + standard 16 VGA colors
    static const uint32_t kWinFirst10[10] = {
        0xFFFFFFFF, 0xFF800000, 0xFF008000, 0xFF808000, 0xFF000080,
        0xFF800080, 0xFF008080, 0xFFC0C0C0, 0xFFC0DCC0, 0xFFA6CAF0
    };
    static const uint32_t kWinLast10[10] = {
        0xFFFFFBF0, 0xFFA0A0A4, 0xFF808080, 0xFFFF0000, 0xFF00FF00,
        0xFFFFFF00, 0xFF0000FF, 0xFFFF00FF, 0xFF00FFFF, 0xFF000000
    };
    // Fill 6x6x6 cube (indices 0..215 inverted as in Mac/Win Director)
    static const uint8_t kCube[6] = {255, 204, 153, 102, 51, 0};
    int idx = 0;
    for (int r = 0; r < 6; ++r) {
        for (int g = 0; g < 6; ++g) {
            for (int b = 0; b < 6; ++b) {
                outPal[idx++] = 0xFF000000u | (uint32_t(kCube[r]) << 16) | (uint32_t(kCube[g]) << 8) | kCube[b];
            }
        }
    }
    // Fill ramps for 216..255
    for (int i = 216; i < 256; ++i) {
        uint8_t v = static_cast<uint8_t>(255 - ((i - 216) * 255) / 39);
        outPal[i] = 0xFF000000u | (uint32_t(v) << 16) | (uint32_t(v) << 8) | v;
    }
    if (clutId == -101 || clutId == -102) {
        // Windows system palette puts 10 static colors at start (with 0=white) and 10 at end (with 255=black)
        for (int i = 0; i < 10; ++i) outPal[i] = kWinFirst10[i];
        for (int i = 0; i < 10; ++i) outPal[246 + i] = kWinLast10[i];
        // Re-map 10..245 using standard 6x6x6 Director Win palette
        int wi = 10;
        for (int r = 0; r < 6; ++r) {
            for (int g = 0; g < 6; ++g) {
                for (int b = 0; b < 6; ++b) {
                    if (r == 0 && g == 0 && b == 0) continue;
                    if (r == 5 && g == 5 && b == 5) continue;
                    if (wi < 246) {
                        outPal[wi++] = 0xFF000000u | (uint32_t(kCube[r]) << 16) | (uint32_t(kCube[g]) << 8) | kCube[b];
                    }
                }
            }
        }
    }
    outPal[0] = 0xFFFFFFFFu;
    outPal[255] = 0xFF000000u;
}

// ============================================================================
// AfterburnerArchive
// ============================================================================

bool AfterburnerArchive::loadFromMemory(const uint8_t* data, size_t size, size_t baseOffset, std::string sourceName) {
    if (!data || baseOffset + 12 > size) return false;
    data_.assign(data, data + size);
    baseOffset_ = baseOffset;
    sourceName_ = std::move(sourceName);
    abmp_.clear();
    ils_.clear();

    const uint8_t* hdr = data_.data() + baseOffset_;
    if (std::memcmp(hdr, "XFIR", 4) == 0) le_ = true;
    else if (std::memcmp(hdr, "RIFX", 4) == 0) le_ = false;
    else return false;

    uint32_t contSize = le_ ? rdU32LE(hdr + 4) : rdU32BE(hdr + 4);
    char codec[5];
    readTag(hdr + 8, le_, codec);
    if (std::strcmp(codec, "FGDM") != 0 && std::strcmp(codec, "FGDC") != 0) return false;

    size_t pos = baseOffset_ + 12;
    size_t end = std::min(data_.size(), baseOffset_ + 8 + size_t(contSize));
    fgeiOffset_ = 0;

    while (pos + 8 <= end) {
        char tag[5];
        readTag(data_.data() + pos, le_, tag);
        pos += 4;
        uint32_t clen = readVarint(data_.data(), end, pos);
        if (std::strcmp(tag, "FGEI") == 0) {
            fgeiOffset_ = pos;
            break;
        }
        if (pos + clen > end) break;
        const uint8_t* cdata = data_.data() + pos;
        pos += clen;

        if (std::strcmp(tag, "ABMP") == 0) {
            size_t p = 0;
            (void)readVarint(cdata, clen, p);
            uint32_t ulen = readVarint(cdata, clen, p);
            std::vector<uint8_t> raw;
            if (!zlibDecompress(cdata + p, clen - p, ulen, raw)) return false;
            size_t rp = 0;
            (void)readVarint(raw.data(), raw.size(), rp);
            (void)readVarint(raw.data(), raw.size(), rp);
            uint32_t numRes = readVarint(raw.data(), raw.size(), rp);
            for (uint32_t i = 0; i < numRes && rp + 4 <= raw.size(); ++i) {
                AbmpEntry e{};
                e.resId = readVarint(raw.data(), raw.size(), rp);
                e.offset = readVarint(raw.data(), raw.size(), rp);
                e.compSize = readVarint(raw.data(), raw.size(), rp);
                e.uncompSize = readVarint(raw.data(), raw.size(), rp);
                e.compType = readVarint(raw.data(), raw.size(), rp);
                if (rp + 4 > raw.size()) break;
                readTag(raw.data() + rp, le_, e.tag);
                rp += 4;
                abmp_[e.resId] = e;
            }
        }
    }

    // Decompress ILS (resId == 2)
    auto it = abmp_.find(2);
    if (it != abmp_.end() && fgeiOffset_ > 0) {
        const AbmpEntry& e = it->second;
        if (fgeiOffset_ + e.offset + e.compSize <= data_.size()) {
            std::vector<uint8_t> rawIls;
            if (zlibDecompress(data_.data() + fgeiOffset_ + e.offset, e.compSize, e.uncompSize, rawIls)) {
                size_t rp = 0;
                while (rp < rawIls.size()) {
                    uint32_t rid = readVarint(rawIls.data(), rawIls.size(), rp);
                    auto eit = abmp_.find(rid);
                    if (eit == abmp_.end()) break;
                    size_t sz = eit->second.compSize;
                    if (rp + sz > rawIls.size()) break;
                    ils_[rid].assign(rawIls.begin() + static_cast<ptrdiff_t>(rp),
                                     rawIls.begin() + static_cast<ptrdiff_t>(rp + sz));
                    rp += sz;
                }
            }
        }
    }
    return !abmp_.empty();
}

bool AfterburnerArchive::loadFromFile(const std::string& path, size_t baseOffset) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    auto sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return false;
    return loadFromMemory(buf.data(), buf.size(), baseOffset, path);
}

bool AfterburnerArchive::getChunk(uint32_t resId, std::vector<uint8_t>& out, std::string* outTag) const {
    auto it = abmp_.find(resId);
    if (it == abmp_.end()) return false;
    const AbmpEntry& e = it->second;
    if (outTag) *outTag = e.tag;

    auto iit = ils_.find(resId);
    if (iit != ils_.end()) {
        out = iit->second;
        return true;
    }
    if (fgeiOffset_ == 0 || fgeiOffset_ + e.offset + e.compSize > data_.size()) return false;
    const uint8_t* ptr = data_.data() + fgeiOffset_ + e.offset;
    if (e.compType == 0) {
        return zlibDecompress(ptr, e.compSize, e.uncompSize, out);
    }
    out.assign(ptr, ptr + e.compSize);
    return true;
}

std::vector<uint32_t> AfterburnerArchive::findChunksByTag(const char* tag4) const {
    std::vector<uint32_t> out;
    for (const auto& kv : abmp_) {
        if (std::strcmp(kv.second.tag, tag4) == 0) out.push_back(kv.first);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<KeyEntry> AfterburnerArchive::parseKeyTable() const {
    std::vector<KeyEntry> out;
    for (uint32_t rid : findChunksByTag("KEY*")) {
        std::vector<uint8_t> raw;
        if (!getChunk(rid, raw) || raw.size() < 12) continue;
        uint16_t esize = le_ ? rdU16LE(raw.data()) : rdU16BE(raw.data());
        uint32_t ucnt = le_ ? rdU32LE(raw.data() + 8) : rdU32BE(raw.data() + 8);
        if (esize < 12) continue;
        for (uint32_t i = 0; i < ucnt; ++i) {
            size_t off = 12 + size_t(i) * esize;
            if (off + 12 > raw.size()) break;
            KeyEntry ke{};
            ke.sectionId = le_ ? rdU32LE(raw.data() + off) : rdU32BE(raw.data() + off);
            ke.castId = le_ ? rdU32LE(raw.data() + off + 4) : rdU32BE(raw.data() + off + 4);
            readTag(raw.data() + off + 8, le_, ke.tag);
            out.push_back(ke);
        }
    }
    return out;
}

std::vector<uint32_t> AfterburnerArchive::parseCasTable() const {
    std::vector<uint32_t> out;
    for (uint32_t rid : findChunksByTag("CAS*")) {
        std::vector<uint8_t> raw;
        if (!getChunk(rid, raw)) continue;
        size_t cnt = raw.size() / 4;
        if (cnt > out.size()) out.resize(cnt, 0);
        for (size_t i = 0; i < cnt; ++i) {
            uint32_t cid = rdU32BE(raw.data() + i * 4);
            if (cid != 0 && out[i] == 0) out[i] = cid;
        }
    }
    return out;
}

// ============================================================================
// Embedded FreeType 2 PFR1 Font Bank
// ============================================================================

class FontBank {
public:
    FontBank() {
#ifdef DD_HAS_FREETYPE
        FT_Init_FreeType(&ftLib_);
        loadFallbackSystemFonts();
#endif
    }
    ~FontBank() {
#ifdef DD_HAS_FREETYPE
        for (auto& kv : faces_) {
            if (kv.second.face) FT_Done_Face(kv.second.face);
        }
        if (ftLib_) FT_Done_FreeType(ftLib_);
#endif
    }

    void addPfrFont(const std::string& name, std::vector<uint8_t> pfrData) {
#ifdef DD_HAS_FREETYPE
        if (!ftLib_ || pfrData.empty()) return;
        std::string key = toLowerAscii(name);
        std::string keyClean = key;
        while (!keyClean.empty() && (keyClean.back() == '*' || keyClean.back() == ' ')) keyClean.pop_back();

        auto entry = std::make_unique<FaceEntry>();
        entry->buf = std::move(pfrData);
        if (FT_New_Memory_Face(ftLib_, entry->buf.data(), static_cast<FT_Long>(entry->buf.size()), 0, &entry->face) == 0) {
            faces_[key] = std::move(*entry);
            aliases_[keyClean] = key;
            if (defaultKey_.empty()) defaultKey_ = key;
        }
#else
        (void)name; (void)pfrData;
#endif
    }

    bool renderText(const std::string& text, const TextStyleInfo& style, ImageBuffer& outImg) {
        int boxW = std::max(16, style.boxWidth);
        int boxH = std::max(12, style.boxHeight);
#ifdef DD_HAS_FREETYPE
        FT_Face face = findFace(style.fontName);
        if (face) {
            int pxSize = std::clamp(style.fontSize, 8, 96);
            FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(pxSize));
            int lineH = std::max(pxSize + 2, int(face->size->metrics.height >> 6));
            int asc = std::max(pxSize * 4 / 5, int(face->size->metrics.ascender >> 6));

            auto measureStr = [&](const std::string& s) -> int {
                int lw = 0;
                for (unsigned char ch : s) {
                    if (FT_Load_Char(face, ch, FT_LOAD_DEFAULT) == 0) {
                        lw += int(face->glyph->advance.x >> 6);
                    }
                }
                return lw;
            };

            // Split explicit newlines and word-wrap to boxW when multi-word lines exceed boxW
            std::vector<std::string> lines;
            {
                std::string para;
                auto flushPara = [&]() {
                    if (para.empty()) {
                        lines.emplace_back();
                        return;
                    }
                    if (boxW <= 48 || measureStr(para) <= boxW) {
                        lines.push_back(para);
                        return;
                    }
                    std::string cur;
                    size_t i = 0;
                    while (i < para.size()) {
                        size_t j = i;
                        while (j < para.size() && para[j] != ' ') ++j;
                        std::string word = para.substr(i, j - i);
                        while (j < para.size() && para[j] == ' ') ++j;
                        std::string cand = cur.empty() ? word : (cur + " " + word);
                        if (!cur.empty() && measureStr(cand) > boxW) {
                            lines.push_back(cur);
                            cur = word;
                        } else {
                            cur = cand;
                        }
                        i = j;
                    }
                    if (!cur.empty()) lines.push_back(cur);
                };

                for (size_t i = 0; i < text.size(); ++i) {
                    if (text[i] == '\r' || text[i] == '\n') {
                        flushPara();
                        para.clear();
                        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
                    } else {
                        para.push_back(text[i]);
                    }
                }
                flushPara();
            }

            std::vector<int> lineWidths(lines.size(), 0);
            int maxW = boxW;
            for (size_t li = 0; li < lines.size(); ++li) {
                lineWidths[li] = measureStr(lines[li]);
                maxW = std::max(maxW, lineWidths[li] + 4);
            }
            int neededH = std::max(boxH, static_cast<int>(lines.size()) * lineH + 4);
            const uint64_t nextVersion = outImg.version + 1;
            outImg = ImageBuffer(maxW, neededH, 32);
            outImg.version = nextVersion;
            outImg.useAlpha = true;
            outImg.regX = 0;
            outImg.regY = 0;

            for (size_t li = 0; li < lines.size(); ++li) {
                int penX = 1;
                if (style.alignment == 1) penX = std::max(0, (maxW - lineWidths[li]) / 2);
                else if (style.alignment == 2) penX = std::max(0, maxW - lineWidths[li] - 1);
                int penY = asc + static_cast<int>(li) * lineH;

                for (unsigned char ch : lines[li]) {
                    if (FT_Load_Char(face, ch, FT_LOAD_RENDER) != 0) continue;
                    FT_Bitmap& bm = face->glyph->bitmap;
                    int gx0 = penX + face->glyph->bitmap_left;
                    int gy0 = penY - face->glyph->bitmap_top;
                    for (unsigned int by = 0; by < bm.rows; ++by) {
                        int dy = gy0 + static_cast<int>(by);
                        if (dy < 0 || dy >= outImg.height) continue;
                        for (unsigned int bx = 0; bx < bm.width; ++bx) {
                            int dx = gx0 + static_cast<int>(bx);
                            if (dx < 0 || dx >= outImg.width) continue;
                            uint8_t a = bm.buffer[by * static_cast<unsigned int>(std::abs(bm.pitch)) + bx];
                            if (a == 0) continue;
                            size_t idx = static_cast<size_t>(dy * outImg.width + dx) * 4;
                            if (a > outImg.rgba[idx + 3]) {
                                outImg.rgba[idx + 0] = style.r;
                                outImg.rgba[idx + 1] = style.g;
                                outImg.rgba[idx + 2] = style.b;
                                outImg.rgba[idx + 3] = a;
                            }
                        }
                    }
                    penX += int(face->glyph->advance.x >> 6);
                }
            }
            return true;
        }
#endif
        const uint64_t nextVersion = outImg.version + 1;
        outImg = ImageBuffer(boxW, boxH, 32);
        outImg.version = nextVersion;
        outImg.useAlpha = true;
        outImg.regX = 0;
        outImg.regY = 0;
        return false;
    }

private:
#ifdef DD_HAS_FREETYPE
    struct FaceEntry {
        std::vector<uint8_t> buf;
        FT_Face face = nullptr;
    };

    bool loadTtfFromPath(const std::string& key, const char* path) {
        if (!ftLib_ || faces_.count(key)) return false;
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) return false;
        auto sz = f.tellg();
        if (sz <= 0) return false;
        f.seekg(0, std::ios::beg);
        FaceEntry entry;
        entry.buf.resize(static_cast<size_t>(sz));
        if (!f.read(reinterpret_cast<char*>(entry.buf.data()), sz)) return false;
        if (FT_New_Memory_Face(ftLib_, entry.buf.data(), static_cast<FT_Long>(entry.buf.size()), 0, &entry.face) != 0) {
            return false;
        }
        faces_[key] = std::move(entry);
        if (defaultKey_.empty()) defaultKey_ = key;
        return true;
    }

    void loadFallbackSystemFonts() {
        static const char* kHandPaths[] = {
            "/system/fonts/ComingSoon.ttf",
            "/system/fonts/DancingScript-Regular.ttf",
            "/system/fonts/Roboto-Bold.ttf",
            "/system/fonts/DroidSans-Bold.ttf",
            "/data/data/com.termux/files/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
            nullptr
        };
        static const char* kBoldPaths[] = {
            "/system/fonts/Roboto-Bold.ttf",
            "/system/fonts/DroidSans-Bold.ttf",
            "/data/data/com.termux/files/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
            "/system/fonts/Roboto-Regular.ttf",
            nullptr
        };
        static const char* kRegPaths[] = {
            "/system/fonts/Roboto-Regular.ttf",
            "/system/fonts/DroidSans.ttf",
            "/data/data/com.termux/files/usr/share/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            nullptr
        };
        for (int i = 0; kBoldPaths[i]; ++i) {
            if (loadTtfFromPath("_sys_bold", kBoldPaths[i])) break;
        }
        for (int i = 0; kHandPaths[i]; ++i) {
            if (loadTtfFromPath("_sys_hand", kHandPaths[i])) break;
        }
        for (int i = 0; kRegPaths[i]; ++i) {
            if (loadTtfFromPath("_sys_regular", kRegPaths[i])) break;
        }
    }

    FT_Face findFace(const std::string& name) const {
        std::string lo = toLowerAscii(name);
        auto it = faces_.find(lo);
        if (it != faces_.end()) return it->second.face;
        while (!lo.empty() && (lo.back() == '*' || lo.back() == ' ')) lo.pop_back();
        auto ait = aliases_.find(lo);
        if (ait != aliases_.end()) {
            auto fit = faces_.find(ait->second);
            if (fit != faces_.end()) return fit->second.face;
        }
        for (const auto& kv : faces_) {
            if (!lo.empty() && kv.first[0] != '_' && kv.first.find(lo) != std::string::npos) {
                return kv.second.face;
            }
        }
        // Map Director embedded PFR1 fonts to matching system TTF style
        if (lo.find("komika") != std::string::npos || lo.find("black") != std::string::npos) {
            auto fit = faces_.find("_sys_bold");
            if (fit != faces_.end()) return fit->second.face;
        }
        if (lo.find("daniel") != std::string::npos || lo.find("mr.b") != std::string::npos) {
            auto fit = faces_.find("_sys_hand");
            if (fit != faces_.end()) return fit->second.face;
        }
        auto rfit = faces_.find("_sys_regular");
        if (rfit != faces_.end()) return rfit->second.face;
        if (!defaultKey_.empty()) {
            auto fit = faces_.find(defaultKey_);
            if (fit != faces_.end()) return fit->second.face;
        }
        return nullptr;
    }
    FT_Library ftLib_ = nullptr;
    std::unordered_map<std::string, FaceEntry> faces_;
    std::unordered_map<std::string, std::string> aliases_;
    std::string defaultKey_;
#endif
};

// ============================================================================
// AssetManager
// ============================================================================

AssetManager::AssetManager() : fontBank_(std::make_unique<FontBank>()) {}
AssetManager::~AssetManager() = default;

bool AssetManager::loadAll(AssetReadFn reader) {
    castLibs_.clear();
    castNameToNum_.clear();
    castLibs_.push_back(nullptr); // 1-based

    // Exact castLib order from main.dcr's MCsL table!
    struct CastDef {
        const char* name;
        const char* relPath;
    };
    static const CastDef kCastDefs[] = {
        {"Internal", "main.dcr"},
        {"gfx.room", "gfx/gfx.room.cct"},
        {"gfx.people", "gfx/gfx.people.cct"},
        {"gfx.screens", "gfx/gfx.screens.cct"},
        {"levelbuilder", ""},
        {"config", "config/config.cct"},
        {"gfx.people.red", "gfx/gfx.people.red.cct"},
        {"gfx.people.blue", "gfx/gfx.people.blue.cct"},
        {"gfx.people.green", "gfx/gfx.people.green.cct"},
        {"gfx.people.purple", "gfx/gfx.people.purple.cct"},
        {"gfx.people.yellow", "gfx/gfx.people.orange.cct"},
        {"sfx", "snd/sfx.cct"},
        {"gfx.family", "gfx/gfx.tiki.cct"},
        {"gfx.finedining", "gfx/gfx.seafood.cct"},
        {"gfx.chezflos", "gfx/gfx.chez.cct"},
        {"gfx.goddess", "gfx/gfx.goddess.cct"},
        {"gfx.people.none", "gfx/gfx.people.none.cct"},
        {"gfx.diner", "gfx/gfx.diner.cct"},
        {"ext_text_temp", ""},
        {"doodles", "gfx/doodles.cct"},
        {"gfx.numbers", "gfx/gfx.numbers.cct"},
        {"dynamic", ""},
        {"scripts.sprite", "ext/sprite.cct"},
        {"scripts.mode", "ext/mode.cct"},
        {"scripts.events", "ext/events.cct"},
        {"scripts.main", "ext/main.cct"},
        {"scripts.layout", "ext/layout.cct"},
        {"scripts.xml", "ext/xml.cct"},
        {"scripts.tutorial", "ext/tutorial.cct"},
        {"scripts.game", "ext/game.cct"},
        {"scripts.anim", "ext/anim.cct"},
        {"leveltext", "ext/leveltext.cct"},
        {"scripts.config", "ext/conf.cct"},
        {"gfx.intro", "gfx/gfx.intro.cct"},
    };

    // First pass: load main.dcr so we can read exact minMember per castLib from MCsL
    std::vector<int> mcslMinMembers(64, 1);
    {
        std::vector<uint8_t> mainRaw;
        bool ok = reader("main.dcr", mainRaw);
        size_t baseOff = 0;
        if (!ok) {
            ok = reader("Diner Dash.exe", mainRaw);
            baseOff = 0x1B28E;
        }
        if (ok) {
            AfterburnerArchive tmpMain;
            if (tmpMain.loadFromMemory(mainRaw.data(), mainRaw.size(), baseOff, "main.dcr")) {
                auto mcsls = tmpMain.findChunksByTag("MCsL");
                if (!mcsls.empty()) {
                    std::vector<uint8_t> mcsl;
                    if (tmpMain.getChunk(mcsls[0], mcsl) && mcsl.size() > 24) {
                        uint32_t hdrLen = rdU32BE(mcsl.data());
                        if (hdrLen + 2 <= mcsl.size()) {
                            uint16_t icnt = rdU16BE(mcsl.data() + hdrLen);
                            size_t offsPos = hdrLen + 2;
                            size_t baseD = offsPos + size_t(icnt + 1) * 4;
                            if (baseD <= mcsl.size()) {
                                // MCsL stores 4 items per castLib after an initial 1-item header:
                                // item 0 = header, then for cast c (1..N): name, path, preload, info(8B: minMember(u16), maxMember(u16), id(u32))
                                int castIdx = 1;
                                for (int idx = 1; idx + 3 < icnt && castIdx < 64; idx += 4, ++castIdx) {
                                    uint32_t o0 = rdU32BE(mcsl.data() + offsPos + size_t(idx + 3) * 4);
                                    uint32_t o1 = rdU32BE(mcsl.data() + offsPos + size_t(idx + 4) * 4);
                                    if (o1 >= o0 + 2 && baseD + o1 <= mcsl.size()) {
                                        uint16_t mm = rdU16BE(mcsl.data() + baseD + o0);
                                        if (mm >= 1 && mm < 10000) mcslMinMembers[static_cast<size_t>(castIdx)] = mm;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    for (const auto& def : kCastDefs) {
        auto cl = std::make_unique<CastLib>();
        cl->number = static_cast<int>(castLibs_.size());
        cl->minMember = (cl->number < static_cast<int>(mcslMinMembers.size())) ? mcslMinMembers[static_cast<size_t>(cl->number)] : 1;
        cl->name = def.name;
        cl->relPath = def.relPath;
        cl->members.push_back(nullptr); // 1-based

        if (def.relPath[0] != '\0') {
            std::vector<uint8_t> raw;
            bool ok = reader(def.relPath, raw);
            size_t baseOff = 0;
            if (!ok && std::strcmp(def.relPath, "main.dcr") == 0) {
                // Fallback: load embedded movie directly from Diner Dash.exe
                ok = reader("Diner Dash.exe", raw);
                baseOff = 0x1B28E;
            }
            if (ok) {
                cl->archive = std::make_unique<AfterburnerArchive>();
                if (cl->archive->loadFromMemory(raw.data(), raw.size(), baseOff, def.relPath)) {
                    indexCastLib(*cl);
                } else {
                    cl->archive.reset();
                }
            }
        }
        castNameToNum_[toLowerAscii(cl->name)] = cl->number;
        castLibs_.push_back(std::move(cl));
    }
    return castLibs_.size() > 1 && castLibs_[1]->archive != nullptr;
}

void AssetManager::indexCastLib(CastLib& cl) {
    if (!cl.archive) return;
    auto cas = cl.archive->parseCasTable();
    auto keys = cl.archive->parseKeyTable();

    std::unordered_map<uint32_t, std::vector<std::pair<std::string, uint32_t>>> castChunks;
    for (const auto& ke : keys) {
        if (cl.archive->hasChunk(ke.sectionId)) {
            castChunks[ke.castId].emplace_back(ke.tag, ke.sectionId);
        }
    }

    int minM = std::max(1, cl.minMember);
    // Ensure members vector covers all CAS* slots starting at minMember
    cl.members.resize(std::max<size_t>(cl.members.size(), size_t(minM) + cas.size() + 1));

    std::unordered_map<uint32_t, int> ridToSlot;
    for (size_t i = 0; i < cas.size(); ++i) {
        if (cas[i] != 0) ridToSlot[cas[i]] = minM + static_cast<int>(i);
    }

    int nextFallbackSlot = minM + static_cast<int>(cas.size());
    for (uint32_t castRid : cl.archive->findChunksByTag("CASt")) {
        std::vector<uint8_t> raw;
        if (!cl.archive->getChunk(castRid, raw) || raw.size() < 12) continue;
        int slot = ridToSlot.count(castRid) ? ridToSlot[castRid] : nextFallbackSlot++;
        if (slot >= static_cast<int>(cl.members.size())) cl.members.resize(static_cast<size_t>(slot + 1));

        auto m = std::make_unique<CastMember>();
        m->castLibNum = cl.number;
        m->memberNum = slot;
        m->castResId = castRid;
        m->castType = static_cast<int>(rdU32BE(raw.data()));
        uint32_t infoLen = rdU32BE(raw.data() + 4);
        uint32_t specLen = rdU32BE(raw.data() + 8);

        if (12 + infoLen <= raw.size() && infoLen >= 20) {
            const uint8_t* info = raw.data() + 12;
            uint32_t toff = rdU32BE(info);
            m->scriptId = static_cast<int>(rdU32BE(info + 16));
            if (toff + 2 <= infoLen) {
                uint16_t icnt = rdU16BE(info + toff);
                if (icnt >= 2 && toff + 2 + (icnt + 1) * 4 <= infoLen) {
                    uint32_t s0 = rdU32BE(info + toff + 2 + 4);
                    uint32_t s1 = rdU32BE(info + toff + 2 + 8);
                    size_t baseD = toff + 2 + (icnt + 1) * 4;
                    if (baseD + s1 <= infoLen && s1 > s0) {
                        uint8_t plen = info[baseD + s0];
                        if (s0 + 1 + plen <= s1) {
                            m->name.assign(reinterpret_cast<const char*>(info + baseD + s0 + 1), plen);
                        }
                    }
                }
            }
        }

        // Parse bitmap-specific metadata
        if (m->castType == 1 && 12 + infoLen + specLen <= raw.size() && specLen >= 24) {
            const uint8_t* sp = raw.data() + 12 + infoLen;
            m->bmPitch = rdU16BE(sp) & 0x7FFF;
            int16_t top = rdI16BE(sp + 2);
            int16_t left = rdI16BE(sp + 4);
            int16_t bot = rdI16BE(sp + 6);
            int16_t right = rdI16BE(sp + 8);
            m->bmWidth = std::max(0, int(right - left));
            m->bmHeight = std::max(0, int(bot - top));
            m->regY = rdI16BE(sp + 18) - top;
            m->regX = rdI16BE(sp + 20) - left;
            m->bmFlags = sp[22];
            m->bmDepth = sp[23];
            if (specLen >= 28) {
                m->clutCastLib = rdI16BE(sp + 24);
                m->clutId = rdI16BE(sp + 26);
            }
        }

        // Attach linked child chunks (BITD, ediM, ALFA, XMED, CLUT)
        auto cit = castChunks.find(castRid);
        if (cit != castChunks.end()) {
            for (const auto& tc : cit->second) {
                if (tc.first == "BITD") m->bitdResId = tc.second;
                else if (tc.first == "ediM") m->edimResId = tc.second;
                else if (tc.first == "ALFA") m->alfaResId = tc.second;
                else if (tc.first == "XMED") m->xmedResId = tc.second;
                else if (tc.first == "CLUT") {
                    std::vector<uint8_t> clutRaw;
                    if (cl.archive->getChunk(tc.second, clutRaw)) {
                        m->palette.resize(256, 0xFF000000u);
                        size_t entries = std::min<size_t>(256, clutRaw.size() / 6);
                        for (size_t pi = 0; pi < entries; ++pi) {
                            uint8_t r = clutRaw[pi * 6 + 0];
                            uint8_t g = clutRaw[pi * 6 + 2];
                            uint8_t b = clutRaw[pi * 6 + 4];
                            m->palette[pi] = 0xFF000000u | (uint32_t(r) << 16) | (uint32_t(g) << 8) | b;
                        }
                    }
                }
            }
        }

        // Immediately parse XMED text & register PFR1 fonts
        if (m->xmedResId != 0) {
            std::vector<uint8_t> xraw;
            if (cl.archive->getChunk(m->xmedResId, xraw)) {
                if (xraw.size() >= 4 && std::memcmp(xraw.data(), "PFR1", 4) == 0) {
                    m->isFont = true;
                    fontBank_->addPfrFont(m->name, std::move(xraw));
                } else {
                    parseXmedChunk(xraw, *m);
                }
            }
        }

        if (!m->name.empty()) {
            std::string lo = toLowerAscii(m->name);
            if (!cl.nameToNum.count(lo)) cl.nameToNum[lo] = slot;
        }
        cl.members[static_cast<size_t>(slot)] = std::move(m);
    }
}

static void decodeXmedTokens(const uint8_t* buf, size_t len,
                             std::vector<int64_t>& outInts,
                             std::vector<std::string>& outStrings) {
    size_t i = 0;
    int64_t last16 = 0;
    int64_t last32 = 0;
    while (i < len) {
        uint8_t b = buf[i++];
        if (b == 1 || b == 2) {
            bool neg = false;
            if (i < len && buf[i] == '-') { neg = true; ++i; }
            int64_t val = 0;
            while (i < len) {
                char c = static_cast<char>(buf[i]);
                int d = -1;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
                else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
                else break;
                val = (val << 4) | d;
                ++i;
            }
            int64_t signedVal = neg ? -val : val;
            if (b == 1) last16 = signedVal;
            else last32 = signedVal;
            outInts.push_back(signedVal);
        } else if (b == 0x81) {
            outInts.push_back(last16);
        } else if (b == 0x82) {
            outInts.push_back(last32);
        } else if (b == 0xC1) {
            uint8_t cnt = (i < len) ? buf[i++] : 0;
            for (uint8_t k = 0; k < cnt; ++k) outInts.push_back(last16);
        } else if (b == 0xC2) {
            uint8_t cnt = (i < len) ? buf[i++] : 0;
            for (uint8_t k = 0; k < cnt; ++k) outInts.push_back(last32);
        } else if (b == 0) {
            size_t p = i;
            unsigned long slen = 0;
            while (p < len && buf[p] != ',') {
                char c = static_cast<char>(buf[p]);
                int d = -1;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
                else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
                else break;
                slen = (slen << 4) | static_cast<unsigned long>(d);
                ++p;
            }
            if (p >= len || buf[p] != ',') break;
            ++p;
            if (p + slen > len) break;
            outStrings.emplace_back(reinterpret_cast<const char*>(buf + p), slen);
            outInts.push_back(-1);
            i = p + slen;
        } else {
            break;
        }
    }
}

void AssetManager::parseXmedChunk(const std::vector<uint8_t>& raw, CastMember& m) {
    std::string_view sv(reinterpret_cast<const char*>(raw.data()), raw.size());
    m.text.clear();

    // Walk length-delimited XMED sections: "\x03" + 4hex id + 8hex len + 8hex count + payload
    size_t pos = sv.find("\x03""0000");
    struct SecData {
        uint32_t count = 0;
        const uint8_t* ptr = nullptr;
        size_t len = 0;
    };
    SecData sec04{}, sec06{}, sec07{}, sec08{}, sec09{};

    while (pos != std::string_view::npos && pos + 21 <= raw.size() && raw[pos] == 0x03) {
        std::string sid(reinterpret_cast<const char*>(raw.data() + pos + 1), 4);
        std::string slenHex(reinterpret_cast<const char*>(raw.data() + pos + 5), 8);
        std::string scntHex(reinterpret_cast<const char*>(raw.data() + pos + 13), 8);
        unsigned long slen = std::strtoul(slenHex.c_str(), nullptr, 16);
        unsigned long scnt = std::strtoul(scntHex.c_str(), nullptr, 16);
        if (slen == 0 || pos + 20 + slen > raw.size()) break;
        const uint8_t* payload = raw.data() + pos + 21;
        size_t payLen = (slen >= 1) ? (slen - 1) : 0;

        if (sid == "0002") {
            size_t p = 0;
            if (p < payLen && payload[p] == 0) ++p;
            size_t comma = p;
            while (comma < payLen && payload[comma] != ',') ++comma;
            if (comma < payLen && comma > p && comma - p <= 8) {
                std::string hexLen(reinterpret_cast<const char*>(payload + p), comma - p);
                unsigned long tlen = std::strtoul(hexLen.c_str(), nullptr, 16);
                size_t tstart = comma + 1;
                if (tstart + tlen <= payLen) {
                    m.text.append(reinterpret_cast<const char*>(payload + tstart), tlen);
                }
            }
        } else if (sid == "0004" && !sec04.ptr) {
            sec04 = {static_cast<uint32_t>(scnt), payload, payLen};
        } else if (sid == "0006" && !sec06.ptr) {
            sec06 = {static_cast<uint32_t>(scnt), payload, payLen};
        } else if (sid == "0007" && !sec07.ptr) {
            sec07 = {static_cast<uint32_t>(scnt), payload, payLen};
        } else if (sid == "0008" && !sec08.ptr) {
            sec08 = {static_cast<uint32_t>(scnt), payload, payLen};
        } else if (sid == "0009" && !sec09.ptr) {
            sec09 = {static_cast<uint32_t>(scnt), payload, payLen};
        }

        pos = pos + 20 + slen;
    }

    // Extract font table from section 0008
    std::vector<std::string> fonts;
    if (sec08.ptr) {
        std::vector<int64_t> dummy;
        std::vector<std::string> strs;
        decodeXmedTokens(sec08.ptr, sec08.len, dummy, strs);
        for (const auto& s : strs) {
            if (s.size() == 64 && static_cast<uint8_t>(s[0]) > 0 && static_cast<uint8_t>(s[0]) < 64) {
                fonts.emplace_back(s.data() + 1, static_cast<uint8_t>(s[0]));
            }
        }
    }

    // Extract active style index from section 0004, then style entry from section 0006 (stride 77)
    int styleId = 0;
    if (sec04.ptr) {
        std::vector<int64_t> v4;
        std::vector<std::string> s4;
        decodeXmedTokens(sec04.ptr, sec04.len, v4, s4);
        if (v4.size() >= 2 && v4[1] >= 0) styleId = static_cast<int>(v4[1]);
    }
    if (sec06.ptr && sec06.count > 0) {
        std::vector<int64_t> v6;
        std::vector<std::string> s6;
        decodeXmedTokens(sec06.ptr, sec06.len, v6, s6);
        size_t stride = (v6.size() > 1) ? ((v6.size() - 1) / sec06.count) : 0;
        if (stride >= 12 && static_cast<uint32_t>(styleId) < sec06.count) {
            size_t base = 1 + static_cast<size_t>(styleId) * stride;
            int fid = static_cast<int>(v6[base + 0]);
            int fsz = static_cast<int>(v6[base + 3]);
            if (fid >= 0 && fid < static_cast<int>(fonts.size())) m.textStyle.fontName = fonts[static_cast<size_t>(fid)];
            if (fsz >= 6 && fsz <= 96) m.textStyle.fontSize = fsz;
            m.textStyle.r = static_cast<uint8_t>(std::clamp<int64_t>(v6[base + 9] >> 8, 0, 255));
            m.textStyle.g = static_cast<uint8_t>(std::clamp<int64_t>(v6[base + 10] >> 8, 0, 255));
            m.textStyle.b = static_cast<uint8_t>(std::clamp<int64_t>(v6[base + 11] >> 8, 0, 255));
        }
    }

    // Extract alignment from section 0007 (para[1][3]: 0=left, 2=center, 1=right)
    if (sec07.ptr && sec07.count >= 2) {
        std::vector<int64_t> v7;
        std::vector<std::string> s7;
        decodeXmedTokens(sec07.ptr, sec07.len, v7, s7);
        size_t pstride = v7.size() / sec07.count;
        if (pstride >= 4 && v7.size() >= pstride + 4) {
            int al = static_cast<int>(v7[pstride + 3]);
            if (al == 2) m.textStyle.alignment = 1;      // center
            else if (al == 1) m.textStyle.alignment = 2; // right
            else m.textStyle.alignment = 0;              // left
        }
    }

    // Extract bounding box from section 0009 (top, left, bottom, right)
    int boxW = 0, boxH = 0;
    if (sec09.ptr) {
        std::vector<int64_t> v9;
        std::vector<std::string> s9;
        decodeXmedTokens(sec09.ptr, sec09.len, v9, s9);
        if (v9.size() >= 4) {
            boxH = static_cast<int>(v9[2] - v9[0]);
            boxW = static_cast<int>(v9[3] - v9[1]);
        }
    }
    m.textStyle.boxWidth = (boxW > 8) ? boxW : std::max(32, static_cast<int>(std::min<size_t>(m.text.size(), 80)) * (m.textStyle.fontSize * 3 / 5) + 12);
    m.textStyle.boxHeight = (boxH > 8) ? boxH : std::max(14, m.textStyle.fontSize + 6);
    m.textDirty = true;
}

CastLib* AssetManager::getCastLib(int num) {
    if (num <= 0 || num >= static_cast<int>(castLibs_.size())) return nullptr;
    return castLibs_[static_cast<size_t>(num)].get();
}

CastLib* AssetManager::getCastLibByName(std::string_view name) {
    auto it = castNameToNum_.find(toLowerAscii(name));
    if (it == castNameToNum_.end()) return nullptr;
    return getCastLib(it->second);
}

CastMember* AssetManager::findMember(int castLibNum, int memberNum) {
    if (memberNum <= 0) return nullptr;
    if (castLibNum <= 0) castLibNum = 1;
    CastLib* cl = getCastLib(castLibNum);
    if (!cl || memberNum >= static_cast<int>(cl->members.size())) return nullptr;
    return cl->members[static_cast<size_t>(memberNum)].get();
}

CastMember* AssetManager::findMemberByName(std::string_view name, int castLibNum) {
    if (name.empty()) return nullptr;
    std::string lo = toLowerAscii(name);
    if (castLibNum > 0) {
        CastLib* cl = getCastLib(castLibNum);
        if (!cl) return nullptr;
        auto it = cl->nameToNum.find(lo);
        if (it != cl->nameToNum.end()) return findMember(castLibNum, it->second);
        // Embedded internal castLibs inside main.dcr (e.g. ext_text_temp, levelbuilder) have empty relPath
        // and their CASt chunks live inside castLib 1 (main.dcr).
        if (cl->relPath.empty() && castLibNum != 1) {
            if (CastLib* mainCl = getCastLib(1)) {
                auto mit = mainCl->nameToNum.find(lo);
                if (mit != mainCl->nameToNum.end()) return findMember(1, mit->second);
            }
        }
        return nullptr;
    }
    for (size_t i = 1; i < castLibs_.size(); ++i) {
        auto& cl = *castLibs_[i];
        auto it = cl.nameToNum.find(lo);
        if (it != cl.nameToNum.end()) return findMember(cl.number, it->second);
    }
    return nullptr;
}

CastMember* AssetManager::createDynamicMember(int castLibNum, int castType) {
    CastLib* cl = getCastLib(castLibNum);
    if (!cl) cl = getCastLibByName("dynamic");
    if (!cl) return nullptr;
    int slot = static_cast<int>(cl->members.size());
    auto m = std::make_unique<CastMember>();
    m->castLibNum = cl->number;
    m->memberNum = slot;
    m->castType = castType;
    m->image = std::make_shared<ImageBuffer>(1, 1, 32);
    m->imageDecoded = true;
    CastMember* raw = m.get();
    cl->members.push_back(std::move(m));
    return raw;
}

void AssetManager::loadPaletteForMember(CastLib& cl, const CastMember& m, uint32_t outPal[256]) {
    if (m.clutId < 0) {
        getStandardPalette(m.clutId, outPal);
        return;
    }
    CastLib* targetCl = (m.clutCastLib > 0) ? getCastLib(m.clutCastLib) : &cl;
    if (targetCl) {
        if (CastMember* palM = findMember(targetCl->number, m.clutId)) {
            if (palM->palette.size() == 256) {
                std::memcpy(outPal, palM->palette.data(), 256 * sizeof(uint32_t));
                return;
            }
        }
    }
    // External character color-variant casts (gfx.people.red/blue/green/purple/orange/none)
    // store clutCastLib=0 and reference palettes living in gfx.people (e.g., allchars_fuschia Palette #3).
    if (m.clutId > 0) {
        if (CastLib* peopleCl = getCastLibByName("gfx.people")) {
            if (CastMember* palM = findMember(peopleCl->number, m.clutId)) {
                if (palM->palette.size() == 256) {
                    std::memcpy(outPal, palM->palette.data(), 256 * sizeof(uint32_t));
                    return;
                }
            }
        }
        for (size_t i = 1; i < castLibs_.size(); ++i) {
            if (CastMember* palM = findMember(static_cast<int>(i), m.clutId)) {
                if (palM->palette.size() == 256) {
                    std::memcpy(outPal, palM->palette.data(), 256 * sizeof(uint32_t));
                    return;
                }
            }
        }
    }
    getStandardPalette(-101, outPal);
}

static void decodeRlePackBits(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t expected) {
    out.clear();
    out.reserve(expected);
    size_t i = 0;
    while (i < srcLen && out.size() < expected) {
        int8_t hdr = static_cast<int8_t>(src[i++]);
        if (hdr >= 0) {
            size_t cnt = static_cast<size_t>(hdr) + 1;
            size_t avail = std::min(cnt, srcLen - i);
            out.insert(out.end(), src + i, src + i + avail);
            i += avail;
        } else if (hdr != -128) {
            size_t cnt = static_cast<size_t>(1 - hdr);
            uint8_t val = (i < srcLen) ? src[i++] : 0;
            out.insert(out.end(), cnt, val);
        }
    }
    if (out.size() < expected) out.resize(expected, 0);
}

void AssetManager::decodeBitmapMember(CastLib& cl, CastMember& m) {
    m.imageDecoded = true;
    if (!cl.archive || m.bmWidth <= 0 || m.bmHeight <= 0) return;

    // Path A: ediM (JPEG/PNG) + optional ALFA (8-bit RLE/raw alpha channel)
    if (m.edimResId != 0) {
        std::vector<uint8_t> edim;
        if (cl.archive->getChunk(m.edimResId, edim) && !edim.empty()) {
            int jw = 0, jh = 0, jch = 0;
            stbi_uc* pixels = stbi_load_from_memory(edim.data(), static_cast<int>(edim.size()), &jw, &jh, &jch, 4);
            if (pixels) {
                auto img = std::make_shared<ImageBuffer>(jw, jh, 32);
                img->regX = m.regX;
                img->regY = m.regY;
                const bool applyAlfa = (m.alfaResId != 0) && ((m.bmFlags & 0x20) == 0);
                img->useAlpha = applyAlfa || (jch == 4);
                std::memcpy(img->rgba.data(), pixels, static_cast<size_t>(jw * jh * 4));
                stbi_image_free(pixels);

                if (applyAlfa) {
                    std::vector<uint8_t> alfaRaw;
                    if (cl.archive->getChunk(m.alfaResId, alfaRaw) && !alfaRaw.empty()) {
                        // Director ALFA uses 2-byte aligned rows ((jw + 1) & ~1), raw or PackBits RLE
                        int rowPitch = (jw + 1) & ~1;
                        size_t expectedTight = static_cast<size_t>(jw * jh);
                        size_t expectedPadded = static_cast<size_t>(rowPitch * jh);
                        std::vector<uint8_t> alphaBuf;
                        if (alfaRaw.size() == expectedPadded) {
                            alphaBuf = std::move(alfaRaw);
                        } else if (alfaRaw.size() == expectedTight) {
                            alphaBuf = std::move(alfaRaw);
                            rowPitch = jw;
                        } else {
                            decodeRlePackBits(alfaRaw.data(), alfaRaw.size(), alphaBuf, expectedPadded);
                        }
                        for (int y = 0; y < jh; ++y) {
                            for (int x = 0; x < jw; ++x) {
                                size_t aidx = static_cast<size_t>(y * rowPitch + x);
                                uint8_t a = (aidx < alphaBuf.size()) ? alphaBuf[aidx] : 255;
                                img->rgba[static_cast<size_t>(y * jw + x) * 4 + 3] = a;
                            }
                        }
                    }
                }
                m.image = std::move(img);
                return;
            }
        }
    }

    // Path B: BITD (1/2/4/8/16/32-bit RLE or uncompressed Director bitmap)
    if (m.bitdResId != 0) {
        std::vector<uint8_t> bitd;
        if (!cl.archive->getChunk(m.bitdResId, bitd) || bitd.empty()) return;

        int w = m.bmWidth;
        int h = m.bmHeight;
        int pitch = m.bmPitch > 0 ? m.bmPitch : ((w * m.bmDepth + 15) / 16) * 2;
        size_t expectedBytes = static_cast<size_t>(pitch) * static_cast<size_t>(h);

        std::vector<uint8_t> raw;
        if (bitd.size() == expectedBytes) {
            raw = std::move(bitd);
        } else {
            decodeRlePackBits(bitd.data(), bitd.size(), raw, expectedBytes);
        }

        auto img = std::make_shared<ImageBuffer>(w, h, m.bmDepth);
        img->regX = m.regX;
        img->regY = m.regY;
        img->useAlpha = (m.bmDepth == 32 && (m.bmFlags & 0x10));

        if (m.bmDepth == 32) {
            // Director 32-bit BITD is planar per scanline: [A...][R...][G...][B...] each w bytes (padded to pitch/4)
            int planeStride = pitch / 4;
            bool hasAlpha = (m.bmFlags & 0x10) != 0;
            for (int y = 0; y < h; ++y) {
                const uint8_t* row = raw.data() + static_cast<size_t>(y) * static_cast<size_t>(pitch);
                for (int x = 0; x < w; ++x) {
                    uint8_t a = hasAlpha ? row[x] : 255;
                    uint8_t r = row[planeStride + x];
                    uint8_t g = row[planeStride * 2 + x];
                    uint8_t b = row[planeStride * 3 + x];
                    size_t dst = static_cast<size_t>(y * w + x) * 4;
                    img->rgba[dst + 0] = r;
                    img->rgba[dst + 1] = g;
                    img->rgba[dst + 2] = b;
                    img->rgba[dst + 3] = a;
                }
            }
        } else if (m.bmDepth == 16) {
            // 16-bit big-endian X1R5G5B5 planar [hi...][lo...] or interleaved
            for (int y = 0; y < h; ++y) {
                const uint8_t* row = raw.data() + static_cast<size_t>(y) * static_cast<size_t>(pitch);
                for (int x = 0; x < w; ++x) {
                    uint16_t px = uint16_t((uint16_t(row[x * 2]) << 8) | row[x * 2 + 1]);
                    uint8_t r = uint8_t(((px >> 10) & 31) * 255 / 31);
                    uint8_t g = uint8_t(((px >> 5) & 31) * 255 / 31);
                    uint8_t b = uint8_t((px & 31) * 255 / 31);
                    size_t dst = static_cast<size_t>(y * w + x) * 4;
                    img->rgba[dst + 0] = r; img->rgba[dst + 1] = g; img->rgba[dst + 2] = b; img->rgba[dst + 3] = 255;
                }
            }
        } else {
            uint32_t pal[256];
            loadPaletteForMember(cl, m, pal);
            for (int y = 0; y < h; ++y) {
                const uint8_t* row = raw.data() + static_cast<size_t>(y) * static_cast<size_t>(pitch);
                for (int x = 0; x < w; ++x) {
                    uint8_t idx = 0;
                    if (m.bmDepth == 8) idx = row[x];
                    else if (m.bmDepth == 4) idx = (x & 1) ? (row[x >> 1] & 0x0F) : (row[x >> 1] >> 4);
                    else if (m.bmDepth == 2) idx = (row[x >> 2] >> (6 - 2 * (x & 3))) & 0x03;
                    else if (m.bmDepth == 1) idx = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
                    uint32_t c = pal[idx];
                    size_t dst = static_cast<size_t>(y * w + x) * 4;
                    img->rgba[dst + 0] = uint8_t((c >> 16) & 0xFF);
                    img->rgba[dst + 1] = uint8_t((c >> 8) & 0xFF);
                    img->rgba[dst + 2] = uint8_t(c & 0xFF);
                    img->rgba[dst + 3] = 255;
                }
            }
        }
        m.image = std::move(img);
    }
}

std::shared_ptr<ImageBuffer> AssetManager::getMemberImage(CastMember* m) {
    if (!m) return nullptr;
    if (m->castType == 1) {
        if (!m->imageDecoded) {
            if (CastLib* cl = getCastLib(m->castLibNum)) decodeBitmapMember(*cl, *m);
        }
        return m->image;
    }
    if (m->castType == 15 && !m->isFont) {
        if (!m->image || m->textDirty) renderTextMember(m);
        return m->image;
    }
    return m->image;
}

std::shared_ptr<ImageBuffer> AssetManager::getMemberImageForInk(CastMember* m, int ink) {
    auto base = getMemberImage(m);
    if (!base || ink != 9 || !m || m->castType != 1) return base;
    if (m->maskedImage) return m->maskedImage;

    // Director Ink 9 (Mask): memberNum + 1 is only an external mask when it is a 1-bit or
    // 8-bit bitmap (white=transparent, black=opaque). A 16/32-bit color bitmap or non-bitmap
    // member in slot memberNum + 1 is NOT a mask; Director renders `base` directly (using any
    // built-in 32-bit alpha channel, e.g. Options sfx_lbl / fs_lbl / opt_on / opt_off).
    CastMember* maskM = findMember(m->castLibNum, m->memberNum + 1);
    if (!maskM || maskM->castType != 1 || (maskM->bmDepth != 1 && maskM->bmDepth != 8)) {
        return base;
    }
    auto maskImg = getMemberImage(maskM);
    if (!maskImg || maskImg->width <= 0 || maskImg->height <= 0) return base;

    auto masked = base->duplicate();
    masked->useAlpha = true;
    int mw = std::min(masked->width, maskImg->width);
    int mh = std::min(masked->height, maskImg->height);
    for (int y = 0; y < masked->height; ++y) {
        for (int x = 0; x < masked->width; ++x) {
            uint8_t a = 0;
            if (x < mw && y < mh) {
                uint8_t gray = maskImg->rgba[static_cast<size_t>(y * maskImg->width + x) * 4];
                a = static_cast<uint8_t>(255 - gray);
            }
            masked->rgba[static_cast<size_t>(y * masked->width + x) * 4 + 3] = a;
        }
    }
    m->maskedImage = masked;
    return m->maskedImage;
}

void AssetManager::renderTextMember(CastMember* m) {
    if (!m) return;
    if (!m->image) m->image = std::make_shared<ImageBuffer>();
    fontBank_->renderText(m->text, m->textStyle, *m->image);
    m->bmWidth = m->image->width;
    m->bmHeight = m->image->height;
    m->textDirty = false;
}

bool AssetManager::ensureSoundDecoded(CastMember* m) {
    if (!m || m->castType != 6) return false;
    if (m->sound.decoded) return !m->sound.pcm.empty();
    m->sound.decoded = true;
    CastLib* cl = getCastLib(m->castLibNum);
    if (!cl || !cl->archive || m->edimResId == 0) return false;
    std::vector<uint8_t> raw;
    if (!cl->archive->getChunk(m->edimResId, raw)) return false;
    return AudioMixer::decodeSwaMp3(raw.data(), raw.size(), m->sound.pcm, m->sound.sampleRate, m->sound.channels);
}

const AfterburnerArchive* AssetManager::mainMovieArchive() const {
    if (castLibs_.size() > 1 && castLibs_[1]) return castLibs_[1]->archive.get();
    return nullptr;
}

} // namespace dd
