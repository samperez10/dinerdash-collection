#include "renderer.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace dd {

SoftRenderer::SoftRenderer()
    : fb_(static_cast<size_t>(DirectorEngine::kStageW * DirectorEngine::kStageH * 4), 0) {}

void SoftRenderer::render(DirectorEngine& engine) {
    const int W = DirectorEngine::kStageW;
    const int H = DirectorEngine::kStageH;
    // Clear stage to black (alpha 255)
    for (int i = 0; i < W * H; ++i) {
        fb_[static_cast<size_t>(i) * 4 + 0] = 0;
        fb_[static_cast<size_t>(i) * 4 + 1] = 0;
        fb_[static_cast<size_t>(i) * 4 + 2] = 0;
        fb_[static_cast<size_t>(i) * 4 + 3] = 255;
    }

    auto order = engine.collectDrawOrder();
    for (int ch : order) {
        const SpriteState& sp = engine.sprite(ch);
        CastMember* cm = engine.assets().findMember(sp.castLib, sp.memberNum);
        if (!cm) continue;
        auto img = engine.assets().getMemberImageForInk(cm, sp.ink);
        if (!img || img->width <= 0 || img->height <= 0) continue;

        LRect dst = engine.spriteRect(ch);
        double dw = dst.width();
        double dh = dst.height();
        if (dw <= 0.0 || dh <= 0.0) continue;

        int x0 = std::max(0, static_cast<int>(std::floor(dst.left)));
        int y0 = std::max(0, static_cast<int>(std::floor(dst.top)));
        int x1 = std::min(W, static_cast<int>(std::ceil(dst.right)));
        int y1 = std::min(H, static_cast<int>(std::ceil(dst.bottom)));

        float blendF = std::clamp(sp.blend, 0, 100) / 100.0f;
        bool bgTrans = (sp.ink == 36 || sp.ink == 8);

        for (int y = y0; y < y1; ++y) {
            double v = (y + 0.5 - dst.top) / dh;
            if (sp.flipV) v = 1.0 - v;
            int sy = std::clamp(static_cast<int>(std::floor(v * img->height)), 0, img->height - 1);
            for (int x = x0; x < x1; ++x) {
                double u = (x + 0.5 - dst.left) / dw;
                if (sp.flipH) u = 1.0 - u;
                int sx = std::clamp(static_cast<int>(std::floor(u * img->width)), 0, img->width - 1);

                const uint8_t* s = img->rgba.data() + static_cast<size_t>(sy * img->width + sx) * 4;
                uint8_t sr = s[0], sg = s[1], sb = s[2], sa = s[3];
                if (bgTrans && !img->useAlpha &&
                    sr == sp.bgColor.r && sg == sp.bgColor.g && sb == sp.bgColor.b) continue;

                float a = (sa / 255.0f) * blendF;
                if (a <= 0.001f) continue;

                uint8_t* d = fb_.data() + static_cast<size_t>(y * W + x) * 4;
                if (a >= 0.999f) {
                    d[0] = sr; d[1] = sg; d[2] = sb; d[3] = 255;
                } else {
                    float inv = 1.0f - a;
                    d[0] = static_cast<uint8_t>(std::clamp(sr * a + d[0] * inv, 0.0f, 255.0f));
                    d[1] = static_cast<uint8_t>(std::clamp(sg * a + d[1] * inv, 0.0f, 255.0f));
                    d[2] = static_cast<uint8_t>(std::clamp(sb * a + d[2] * inv, 0.0f, 255.0f));
                    d[3] = 255;
                }
            }
        }
    }
}

uint32_t SoftRenderer::nonBlackPixelCount() const {
    uint32_t cnt = 0;
    for (size_t i = 0; i + 3 < fb_.size(); i += 4) {
        if (fb_[i] > 4 || fb_[i + 1] > 4 || fb_[i + 2] > 4) ++cnt;
    }
    return cnt;
}

static void writeBE32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(uint8_t((v >> 24) & 0xFF));
    buf.push_back(uint8_t((v >> 16) & 0xFF));
    buf.push_back(uint8_t((v >> 8) & 0xFF));
    buf.push_back(uint8_t(v & 0xFF));
}

static void writePngChunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
    writeBE32(out, static_cast<uint32_t>(len));
    size_t typePos = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0) out.insert(out.end(), data, data + len);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, out.data() + typePos, static_cast<uInt>(4 + len));
    writeBE32(out, static_cast<uint32_t>(crc));
}

bool SoftRenderer::savePng(const std::string& path) const {
    const int W = DirectorEngine::kStageW;
    const int H = DirectorEngine::kStageH;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(H) * (1 + static_cast<size_t>(W) * 4));
    for (int y = 0; y < H; ++y) {
        raw.push_back(0); // filter type 0
        const uint8_t* row = fb_.data() + static_cast<size_t>(y * W) * 4;
        raw.insert(raw.end(), row, row + static_cast<size_t>(W) * 4);
    }

    uLongf compBound = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> comp(compBound);
    if (compress2(comp.data(), &compBound, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK) {
        return false;
    }
    comp.resize(compBound);

    std::vector<uint8_t> png;
    static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<uint8_t> ihdr;
    writeBE32(ihdr, W);
    writeBE32(ihdr, H);
    ihdr.push_back(8); // bit depth
    ihdr.push_back(6); // RGBA
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    writePngChunk(png, "IHDR", ihdr.data(), ihdr.size());
    writePngChunk(png, "IDAT", comp.data(), comp.size());
    writePngChunk(png, "IEND", nullptr, 0);

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

} // namespace dd
