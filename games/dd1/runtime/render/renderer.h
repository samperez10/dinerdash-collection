#pragma once

#include "score_stage.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dd {

// Software 800x600 RGBA8888 compositor (used by headless host tests & PNG snapshots)
class SoftRenderer {
public:
    SoftRenderer();
    void render(DirectorEngine& engine);
    const std::vector<uint8_t>& framebuffer() const { return fb_; }
    bool savePng(const std::string& path) const;
    uint32_t nonBlackPixelCount() const;

private:
    std::vector<uint8_t> fb_; // 800 * 600 * 4 RGBA8888
};

#ifdef DD_ANDROID_APP
// OpenGL ES 2.0 batched 2D compositor for Android
class Gles2Renderer {
public:
    Gles2Renderer();
    ~Gles2Renderer();

    bool initSurface(void* nativeWindow, int surfW, int surfH, bool aspectFill);
    void resize(int surfW, int surfH, bool aspectFill);
    void destroySurface();
    void renderAndSwap(DirectorEngine& engine);

    bool mapTouchToStage(float sx, float sy, int& outX, int& outY) const;
    void getViewport(int& x, int& y, int& w, int& h) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
#endif

} // namespace dd
