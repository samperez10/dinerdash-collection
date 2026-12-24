#include "renderer.h"

#ifdef DD_ANDROID_APP

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace dd {

struct Gles2Renderer::Impl {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    GLuint prog = 0;
    GLint aPos = -1, aUv = -1;
    GLint uProj = -1, uTex = -1, uColor = -1, uBgTrans = -1, uBgColor = -1;

    int surfW = 1, surfH = 1;
    bool aspectFill = true;
    int vpX = 0, vpY = 0, vpW = 1, vpH = 1;

    struct TexEntry {
        GLuint texId = 0;
        uint64_t version = 0;
        int w = 0, h = 0;
        bool nearest = false;
        std::weak_ptr<ImageBuffer> owner;
    };
    std::unordered_map<const ImageBuffer*, TexEntry> texCache;

    void updateViewport() {
        if (aspectFill) {
            // Same edge-to-edge fullscreen mapping as tumblebugs-recomp
            vpX = 0; vpY = 0; vpW = surfW; vpH = surfH;
        } else {
            float stageAspect = float(DirectorEngine::kStageW) / float(DirectorEngine::kStageH);
            float surfAspect = float(surfW) / std::max(1.0f, float(surfH));
            if (surfAspect >= stageAspect) {
                vpH = surfH;
                vpW = std::max(1, static_cast<int>(std::lround(surfH * stageAspect)));
                vpX = (surfW - vpW) / 2;
                vpY = 0;
            } else {
                vpW = surfW;
                vpH = std::max(1, static_cast<int>(std::lround(surfW / stageAspect)));
                vpX = 0;
                vpY = (surfH - vpH) / 2;
            }
        }
    }

    GLuint compileShader(GLenum type, const char* src) {
        GLuint sh = glCreateShader(type);
        glShaderSource(sh, 1, &src, nullptr);
        glCompileShader(sh);
        return sh;
    }

    bool initShaders() {
        static const char* kVs = R"(
            attribute vec2 aPos;
            attribute vec2 aUv;
            uniform mat4 uProj;
            varying vec2 vUv;
            void main() {
                vUv = aUv;
                gl_Position = uProj * vec4(aPos, 0.0, 1.0);
            }
        )";
        static const char* kFs = R"(
            precision mediump float;
            varying vec2 vUv;
            uniform sampler2D uTex;
            uniform vec4 uColor;
            uniform float uBgTrans;
            uniform vec3 uBgColor;
            void main() {
                vec4 c = texture2D(uTex, vUv);
                if (uBgTrans > 0.5 && length(c.rgb - uBgColor) < 0.025) discard;
                gl_FragColor = vec4(c.rgb * uColor.rgb, c.a * uColor.a);
            }
        )";
        GLuint vs = compileShader(GL_VERTEX_SHADER, kVs);
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFs);
        prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        glDeleteShader(vs);
        glDeleteShader(fs);
        aPos = glGetAttribLocation(prog, "aPos");
        aUv = glGetAttribLocation(prog, "aUv");
        uProj = glGetUniformLocation(prog, "uProj");
        uTex = glGetUniformLocation(prog, "uTex");
        uColor = glGetUniformLocation(prog, "uColor");
        uBgTrans = glGetUniformLocation(prog, "uBgTrans");
        uBgColor = glGetUniformLocation(prog, "uBgColor");
        return prog != 0;
    }

    GLuint getOrUploadTexture(const std::shared_ptr<ImageBuffer>& img, bool nearest) {
        auto& ent = texCache[img.get()];
        bool rebindOwner = ent.owner.expired() || ent.owner.lock().get() != img.get();
        if (ent.texId == 0) {
            glGenTextures(1, &ent.texId);
            glBindTexture(GL_TEXTURE_2D, ent.texId);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            GLint f = nearest ? GL_NEAREST : GL_LINEAR;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
            ent.nearest = nearest;
        } else {
            glBindTexture(GL_TEXTURE_2D, ent.texId);
            if (ent.nearest != nearest) {
                GLint f = nearest ? GL_NEAREST : GL_LINEAR;
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
                ent.nearest = nearest;
            }
        }
        if (rebindOwner || ent.version != img->version || ent.w != img->width || ent.h != img->height) {
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img->width, img->height, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, img->rgba.data());
            ent.version = img->version;
            ent.w = img->width;
            ent.h = img->height;
            ent.owner = img;
        }
        return ent.texId;
    }
};

Gles2Renderer::Gles2Renderer() : impl_(std::make_unique<Impl>()) {}
Gles2Renderer::~Gles2Renderer() { destroySurface(); }

bool Gles2Renderer::initSurface(void* nativeWindow, int surfW, int surfH, bool aspectFill) {
    destroySurface();
    impl_->surfW = std::max(1, surfW);
    impl_->surfH = std::max(1, surfH);
    impl_->aspectFill = aspectFill;
    impl_->updateViewport();

    impl_->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (impl_->display == EGL_NO_DISPLAY) return false;
    if (!eglInitialize(impl_->display, nullptr, nullptr)) return false;

    static const EGLint kAttribs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = nullptr;
    EGLint numCfg = 0;
    if (!eglChooseConfig(impl_->display, kAttribs, &cfg, 1, &numCfg) || numCfg < 1) return false;

    impl_->surface = eglCreateWindowSurface(impl_->display, cfg, static_cast<ANativeWindow*>(nativeWindow), nullptr);
    if (impl_->surface == EGL_NO_SURFACE) return false;

    static const EGLint kCtxAttribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    impl_->context = eglCreateContext(impl_->display, cfg, EGL_NO_CONTEXT, kCtxAttribs);
    if (impl_->context == EGL_NO_CONTEXT) return false;

    if (!eglMakeCurrent(impl_->display, impl_->surface, impl_->surface, impl_->context)) return false;
    eglSwapInterval(impl_->display, 1);
    return impl_->initShaders();
}

void Gles2Renderer::resize(int surfW, int surfH, bool aspectFill) {
    impl_->surfW = std::max(1, surfW);
    impl_->surfH = std::max(1, surfH);
    impl_->aspectFill = aspectFill;
    impl_->updateViewport();
}

void Gles2Renderer::destroySurface() {
    if (!impl_) return;
    if (impl_->display != EGL_NO_DISPLAY) {
        if (impl_->context != EGL_NO_CONTEXT) {
            eglMakeCurrent(impl_->display, impl_->surface, impl_->surface, impl_->context);
            for (auto& kv : impl_->texCache) {
                if (kv.second.texId) glDeleteTextures(1, &kv.second.texId);
            }
            impl_->texCache.clear();
            if (impl_->prog) {
                glDeleteProgram(impl_->prog);
                impl_->prog = 0;
            }
        }
        eglMakeCurrent(impl_->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (impl_->context != EGL_NO_CONTEXT) eglDestroyContext(impl_->display, impl_->context);
        if (impl_->surface != EGL_NO_SURFACE) eglDestroySurface(impl_->display, impl_->surface);
        eglTerminate(impl_->display);
    }
    impl_->display = EGL_NO_DISPLAY;
    impl_->surface = EGL_NO_SURFACE;
    impl_->context = EGL_NO_CONTEXT;
}

bool Gles2Renderer::mapTouchToStage(float sx, float sy, int& outX, int& outY) const {
    float rx = (sx - float(impl_->vpX)) / std::max(1.0f, float(impl_->vpW));
    float ry = (sy - float(impl_->vpY)) / std::max(1.0f, float(impl_->vpH));
    outX = std::clamp(static_cast<int>(std::lround(rx * DirectorEngine::kStageW)), 0, DirectorEngine::kStageW - 1);
    outY = std::clamp(static_cast<int>(std::lround(ry * DirectorEngine::kStageH)), 0, DirectorEngine::kStageH - 1);
    return true;
}

void Gles2Renderer::getViewport(int& x, int& y, int& w, int& h) const {
    x = impl_->vpX;
    y = impl_->vpY;
    w = impl_->vpW;
    h = impl_->vpH;
}

void Gles2Renderer::renderAndSwap(DirectorEngine& engine) {
    if (impl_->display == EGL_NO_DISPLAY || impl_->surface == EGL_NO_SURFACE) return;

    glViewport(0, 0, impl_->surfW, impl_->surfH);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glViewport(impl_->vpX, impl_->vpY, impl_->vpW, impl_->vpH);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(impl_->prog);

    // Orthographic projection: (0,0) top-left -> (800, 600) bottom-right
    const float W = float(DirectorEngine::kStageW);
    const float H = float(DirectorEngine::kStageH);
    const float proj[16] = {
        2.0f / W, 0.0f, 0.0f, 0.0f,
        0.0f, -2.0f / H, 0.0f, 0.0f,
        0.0f, 0.0f, -1.0f, 0.0f,
        -1.0f, 1.0f, 0.0f, 1.0f
    };
    glUniformMatrix4fv(impl_->uProj, 1, GL_FALSE, proj);
    glUniform1i(impl_->uTex, 0);
    glEnableVertexAttribArray(static_cast<GLuint>(impl_->aPos));
    glEnableVertexAttribArray(static_cast<GLuint>(impl_->aUv));

    auto order = engine.collectDrawOrder();
    for (int ch : order) {
        const SpriteState& sp = engine.sprite(ch);
        CastMember* cm = engine.assets().findMember(sp.castLib, sp.memberNum);
        if (!cm) continue;
        auto img = engine.assets().getMemberImageForInk(cm, sp.ink);
        if (!img || img->width <= 0 || img->height <= 0) continue;

        LRect dst = engine.spriteRect(ch);
        if (dst.width() <= 0.0 || dst.height() <= 0.0) continue;

        bool bgTrans = ((sp.ink == 36 || sp.ink == 8) && !img->useAlpha);
        glActiveTexture(GL_TEXTURE0);
        impl_->getOrUploadTexture(img, bgTrans);

        float alpha = std::clamp(sp.blend, 0, 100) / 100.0f;
        glUniform4f(impl_->uColor, 1.0f, 1.0f, 1.0f, alpha);
        glUniform1f(impl_->uBgTrans, bgTrans ? 1.0f : 0.0f);
        glUniform3f(impl_->uBgColor, sp.bgColor.r / 255.0f, sp.bgColor.g / 255.0f, sp.bgColor.b / 255.0f);

        float u0 = sp.flipH ? 1.0f : 0.0f;
        float u1 = sp.flipH ? 0.0f : 1.0f;
        float v0 = sp.flipV ? 1.0f : 0.0f;
        float v1 = sp.flipV ? 0.0f : 1.0f;

        float l = float(dst.left), t = float(dst.top), r = float(dst.right), b = float(dst.bottom);
        float verts[8] = { l, t, r, t, l, b, r, b };
        float uvs[8] = { u0, v0, u1, v0, u0, v1, u1, v1 };

        glVertexAttribPointer(static_cast<GLuint>(impl_->aPos), 2, GL_FLOAT, GL_FALSE, 0, verts);
        glVertexAttribPointer(static_cast<GLuint>(impl_->aUv), 2, GL_FLOAT, GL_FALSE, 0, uvs);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    eglSwapBuffers(impl_->display, impl_->surface);
}

} // namespace dd

#endif // DD_ANDROID_APP
