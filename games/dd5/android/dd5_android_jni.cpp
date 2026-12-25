// Android JNI native runtime for Diner Dash 5: BOOM! (libdinerdash5.so).
// Hosts the statically recompiled x86->C DD5 binary + Playground 5.0 runtime
// (Win32 Fibers, cooperative workers, DirectDraw 7 / Direct3D 7 software renderer, DirectSound 8)
// on a dedicated game thread, streaming deduplicated assets via AAssetManager with
// O(1) case-insensitive dir_index.txt resolution, presenting 800x600 frames via
// EGL+GLES2, and outputting real-time mixed audio via miniaudio.
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <jni.h>
#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <pthread.h>
#include <setjmp.h>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#include "miniaudio.h"

extern "C" {
#include "dd5_images.h"
#include "pg50.h"
}

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "DinerDash5", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "DinerDash5", __VA_ARGS__)

namespace {

constexpr int kGameW = 800;
constexpr int kGameH = 600;
constexpr uint32_t kAudioRate = 44100;

// UI state bitmask constants matching DD1/DD2/DD3 activities.
constexpr int kUiTextInput = 1 << 2;
constexpr int kUiDraggingParty = 1 << 3;
constexpr int kUiQuitRequested = 1 << 5;

struct InputEv {
    enum class Kind { MouseMove, MouseBtn, Key, SetHideCursor, SetMuted, SetCheatFlags, TriggerCheatAction } kind;
    int a = 0, b = 0, c = 0;
    bool down = false;
};

static inline void applyCheatFlags(DD2Process* proc, int mask) {
    if (!proc) return;
    proc->cheats.freeze_patience = (mask & (1 << 0)) != 0;
    proc->cheats.turbo_flo = (mask & (1 << 1)) != 0;
    proc->cheats.instant_cook = (mask & (1 << 2)) != 0;
    proc->cheats.instant_refills = (mask & (1 << 3)) != 0;
    proc->cheats.double_score = (mask & (1 << 4)) != 0;
    proc->cheats.unlock_all = (mask & (1 << 5)) != 0;
}

static inline int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct GlesPresenter {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLConfig config = nullptr;
    ANativeWindow* window = nullptr;
    GLuint program = 0;
    GLuint texture = 0;
    GLint posLoc = -1;
    GLint uvLoc = -1;
    GLint texLoc = -1;
    int surfW = 1, surfH = 1;
    int vpX = 0, vpY = 0, vpW = 1, vpH = 1;
    bool aspectFill = true;

    void computeViewport() {
        if (surfW <= 0 || surfH <= 0) {
            vpX = vpY = 0;
            vpW = vpH = 1;
            return;
        }
        if (aspectFill) {
            vpX = 0;
            vpY = 0;
            vpW = surfW;
            vpH = surfH;
            return;
        }
        const float target = static_cast<float>(kGameW) / static_cast<float>(kGameH);
        const float cur = static_cast<float>(surfW) / static_cast<float>(surfH);
        if (cur > target) {
            vpH = surfH;
            vpW = std::max(1, static_cast<int>(surfH * target + 0.5f));
            vpX = (surfW - vpW) / 2;
            vpY = 0;
        } else {
            vpW = surfW;
            vpH = std::max(1, static_cast<int>(surfW / target + 0.5f));
            vpX = 0;
            vpY = (surfH - vpH) / 2;
        }
    }

    static GLuint compileShader(GLenum type, const char* src) {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[512];
            glGetShaderInfoLog(s, sizeof(log), nullptr, log);
            LOGE("DD5 shader compile error: %s", log);
            glDeleteShader(s);
            return 0;
        }
        return s;
    }

    bool initSurface(ANativeWindow* win, int w, int h, bool fill) {
        destroySurface();
        if (!win) return false;
        window = win;
        surfW = std::max(1, w);
        surfH = std::max(1, h);
        aspectFill = fill;
        computeViewport();

        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY) return false;
        if (!eglInitialize(display, nullptr, nullptr)) return false;

        const EGLint cfgAttribs[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_NONE
        };
        EGLint numCfg = 0;
        if (!eglChooseConfig(display, cfgAttribs, &config, 1, &numCfg) || numCfg < 1) return false;

        const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctxAttribs);
        if (context == EGL_NO_CONTEXT) return false;

        surface = eglCreateWindowSurface(display, config, window, nullptr);
        if (surface == EGL_NO_SURFACE) return false;
        if (!eglMakeCurrent(display, surface, surface, context)) return false;
        eglSwapInterval(display, 1);

        static const char* kVert =
            "attribute vec2 aPos;\n"
            "attribute vec2 aUv;\n"
            "varying vec2 vUv;\n"
            "void main() {\n"
            "  vUv = aUv;\n"
            "  gl_Position = vec4(aPos, 0.0, 1.0);\n"
            "}\n";
        static const char* kFrag =
            "precision mediump float;\n"
            "varying vec2 vUv;\n"
            "uniform sampler2D uTex;\n"
            "void main() {\n"
            "  vec4 c = texture2D(uTex, vUv);\n"
            "  gl_FragColor = vec4(c.b, c.g, c.r, 1.0);\n"
            "}\n";
        GLuint vs = compileShader(GL_VERTEX_SHADER, kVert);
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFrag);
        if (!vs || !fs) return false;
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        glDeleteShader(vs);
        glDeleteShader(fs);
        posLoc = glGetAttribLocation(program, "aPos");
        uvLoc = glGetAttribLocation(program, "aUv");
        texLoc = glGetUniformLocation(program, "uTex");

        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kGameW, kGameH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        return true;
    }

    void resize(int w, int h, bool fill) {
        surfW = std::max(1, w);
        surfH = std::max(1, h);
        aspectFill = fill;
        computeViewport();
    }

    void destroySurface() {
        if (display != EGL_NO_DISPLAY) {
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (texture) {
                glDeleteTextures(1, &texture);
                texture = 0;
            }
            if (program) {
                glDeleteProgram(program);
                program = 0;
            }
            if (surface != EGL_NO_SURFACE) {
                eglDestroySurface(display, surface);
                surface = EGL_NO_SURFACE;
            }
            if (context != EGL_NO_CONTEXT) {
                eglDestroyContext(display, context);
                context = EGL_NO_CONTEXT;
            }
            eglTerminate(display);
            display = EGL_NO_DISPLAY;
        }
        window = nullptr;
    }

    void presentPixels(const uint8_t* bgraPixels) {
        if (display == EGL_NO_DISPLAY || surface == EGL_NO_SURFACE || !program || !texture || !bgraPixels)
            return;
        EGLint ew = 0, eh = 0;
        eglQuerySurface(display, surface, EGL_WIDTH, &ew);
        eglQuerySurface(display, surface, EGL_HEIGHT, &eh);
        if (ew > 0 && eh > 0 && (ew != surfW || eh != surfH)) {
            surfW = ew;
            surfH = eh;
            computeViewport();
        }
        glViewport(0, 0, surfW, surfH);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glViewport(vpX, vpY, vpW, vpH);
        glUseProgram(program);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kGameW, kGameH, GL_RGBA, GL_UNSIGNED_BYTE, bgraPixels);
        glUniform1i(texLoc, 0);

        static const GLfloat kVerts[] = {
            -1.0f, -1.0f, 0.0f, 1.0f,
             1.0f, -1.0f, 1.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 0.0f,
        };
        glEnableVertexAttribArray(posLoc);
        glEnableVertexAttribArray(uvLoc);
        glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), kVerts);
        glVertexAttribPointer(uvLoc, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), kVerts + 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        eglSwapBuffers(display, surface);
    }

    int mapTouch(float sx, float sy) const {
        if (vpW <= 0 || vpH <= 0) return -1;
        float topY = static_cast<float>(surfH - (vpY + vpH));
        float gx = (sx - static_cast<float>(vpX)) * static_cast<float>(kGameW) / static_cast<float>(vpW);
        float gy = (sy - topY) * static_cast<float>(kGameH) / static_cast<float>(vpH);
        int ix = std::clamp(static_cast<int>(gx), 0, kGameW - 1);
        int iy = std::clamp(static_cast<int>(gy), 0, kGameH - 1);
        return (ix << 16) | iy;
    }
};

struct DD5Bridge {
    std::mutex mu;
    std::mutex presentMu;
    std::condition_variable presentCv;
    std::mutex audioMu;
    jobject assetMgrGlobalRef = nullptr;
    AAssetManager* assetMgr = nullptr;
    std::string saveDir;
    std::string lastError;

    // Owned by presentMu; consumed exclusively by presenterThread (single EGL owner).
    ANativeWindow* pendingWindow = nullptr;
    bool surfaceDirty = false;
    bool surfaceDestroyed = false;
    bool redrawNeeded = false;
    bool presenterStop = false;
    int surfW = 1, surfH = 1;
    int cachedVpX = 0, cachedVpY = 0, cachedVpW = 1, cachedVpH = 1;
    bool aspectFill = true;
    std::vector<uint8_t> stagingFrame;
    bool hasStagingFrame = false;
    uint64_t frameSeq = 0;

    bool hideCursor = true;
    bool muted = false;
    int cheatFlags = 0;

    std::atomic<uint64_t> activeSessionId{0};
    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> quitRequested{false};
    std::atomic<int> uiStateMask{0};
    std::atomic<uint64_t> frames{0};
    std::atomic<int64_t> lastPresentMs{0};
    pthread_t gamePthread{};
    bool gameThreadStarted = false;
    std::thread presenterThread;

    std::deque<InputEv> events;
    DD2Rect tfRects[DD2_MAX_TEXTFIELDS]{};
    uint32_t tfCount = 0;
    std::chrono::steady_clock::time_point quitPostedAt{};
    bool quitTimerArmed = false;

    DD2Process* activeProcess = nullptr;
    ma_device* audioDev = nullptr;
    jmp_buf exitJump;
};

DD5Bridge& bridge() {
    static DD5Bridge b;
    return b;
}

void presenterThreadMain() {
    auto& b = bridge();
    GlesPresenter presenter;
    ANativeWindow* activeWindow = nullptr;
    std::vector<uint8_t> localFrame;
    uint64_t lastPresentedSeq = 0;

    for (;;) {
        bool doDestroy = false;
        bool doInit = false;
        bool doPresent = false;
        ANativeWindow* nextWin = nullptr;
        int w = 1, h = 1;
        bool fill = true;

        {
            std::unique_lock<std::mutex> lk(b.presentMu);
            b.presentCv.wait(lk, [&]() {
                return b.presenterStop || b.surfaceDestroyed || b.surfaceDirty ||
                       (b.frameSeq != lastPresentedSeq && b.hasStagingFrame) ||
                       (b.redrawNeeded && (!localFrame.empty() || b.hasStagingFrame));
            });
            if (b.presenterStop)
                break;

            w = b.surfW;
            h = b.surfH;
            fill = b.aspectFill;

            if (b.surfaceDestroyed) {
                doDestroy = true;
                b.surfaceDestroyed = false;
            }
            if (b.surfaceDirty && b.pendingWindow) {
                doInit = true;
                nextWin = b.pendingWindow;
                ANativeWindow_acquire(nextWin);
                b.surfaceDirty = false;
            }
            if (b.frameSeq != lastPresentedSeq && b.hasStagingFrame) {
                std::swap(localFrame, b.stagingFrame);
                b.hasStagingFrame = false;
                lastPresentedSeq = b.frameSeq;
                b.redrawNeeded = false;
                doPresent = !localFrame.empty();
            } else if (b.redrawNeeded && !localFrame.empty()) {
                b.redrawNeeded = false;
                doPresent = true;
            }
        }

        if (doDestroy) {
            presenter.destroySurface();
            if (activeWindow) {
                ANativeWindow_release(activeWindow);
                activeWindow = nullptr;
            }
        }
        if (doInit && nextWin) {
            presenter.destroySurface();
            if (activeWindow) {
                ANativeWindow_release(activeWindow);
                activeWindow = nullptr;
            }
            activeWindow = nextWin;
            if (!presenter.initSurface(activeWindow, w, h, fill)) {
                LOGE("DD5 GlesPresenter::initSurface failed (%dx%d)", w, h);
            }
            std::lock_guard<std::mutex> lk(b.presentMu);
            b.cachedVpX = presenter.vpX;
            b.cachedVpY = presenter.vpY;
            b.cachedVpW = presenter.vpW;
            b.cachedVpH = presenter.vpH;
        }
        if (doPresent && !localFrame.empty()) {
            presenter.resize(w, h, fill);
            presenter.presentPixels(localFrame.data());
            std::lock_guard<std::mutex> lk(b.presentMu);
            b.cachedVpX = presenter.vpX;
            b.cachedVpY = presenter.vpY;
            b.cachedVpW = presenter.vpW;
            b.cachedVpH = presenter.vpH;
        }
    }

    presenter.destroySurface();
    if (activeWindow) {
        ANativeWindow_release(activeWindow);
        activeWindow = nullptr;
    }
}

void stopPresenterThread(DD5Bridge& b) {
    {
        std::lock_guard<std::mutex> lk(b.presentMu);
        b.presenterStop = true;
    }
    b.presentCv.notify_all();
    if (b.presenterThread.joinable()) {
        b.presenterThread.join();
    }
}

void audioCallback(ma_device* pDevice, void* pOutput, const void* /*pInput*/, ma_uint32 frameCount) {
    auto* b = static_cast<DD5Bridge*>(pDevice->pUserData);
    DD2Process* proc = b ? b->activeProcess : nullptr;
    if (proc && !b->paused.load(std::memory_order_relaxed)) {
        dd2_audio_mix(proc, static_cast<int16_t*>(pOutput), frameCount, kAudioRate);
    } else {
        std::memset(pOutput, 0, static_cast<size_t>(frameCount) * 2u * sizeof(int16_t));
    }
}

bool startOrReinitAudio(DD5Bridge& b) {
    std::lock_guard<std::mutex> lk(b.audioMu);
    if (b.audioDev) {
        if (ma_device_get_state(b.audioDev) == ma_device_state_started) return true;
        if (ma_device_start(b.audioDev) == MA_SUCCESS) return true;
        ma_device_uninit(b.audioDev);
        delete b.audioDev;
        b.audioDev = nullptr;
    }
    auto* dev = new ma_device();
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_s16;
    cfg.playback.channels = 2;
    cfg.sampleRate = kAudioRate;
    cfg.dataCallback = audioCallback;
    cfg.pUserData = &b;
    if (ma_device_init(nullptr, &cfg, dev) == MA_SUCCESS) {
        if (ma_device_start(dev) == MA_SUCCESS) {
            b.audioDev = dev;
            return true;
        }
        ma_device_uninit(dev);
    }
    delete dev;
    return false;
}

void stopAudio(DD5Bridge& b, bool destroy) {
    std::lock_guard<std::mutex> lk(b.audioMu);
    if (!b.audioDev) return;
    ma_device_stop(b.audioDev);
    if (destroy) {
        ma_device_uninit(b.audioDev);
        delete b.audioDev;
        b.audioDev = nullptr;
    }
}

std::string toLowerCopy(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string normalizeRelKey(const std::string& raw) {
    std::string s = toLowerCopy(raw);
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    while (!s.empty() && s.back() == '/') s.pop_back();
    // Collapse duplicate slashes and "/./" segments
    std::string clean;
    clean.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('/', i);
        if (j == std::string::npos) j = s.size();
        size_t len = j - i;
        if (len > 0 && !(len == 1 && s[i] == '.')) {
            if (!clean.empty()) clean.push_back('/');
            clean.append(s, i, len);
        }
        i = j + 1;
    }
    return clean;
}

struct DirEntry {
    std::string name;
    bool isDir = false;
};

struct DirIndex {
    bool loaded = false;
    std::unordered_map<std::string, std::vector<DirEntry>> byDir;
    std::unordered_map<std::string, std::string> fileByLowerRel;
    std::unordered_set<std::string> dirKeys;
};

struct DirIter {
    const std::vector<DirEntry>* entries = nullptr;
    size_t idx = 0;
    AAssetDir* fallbackDir = nullptr;
};

DirIndex& dd5DirIndex() {
    static DirIndex idx;
    return idx;
}

void ensureDirIndexLoaded(AAssetManager* mgr) {
    auto& idx = dd5DirIndex();
    if (idx.loaded || !mgr) return;
    idx.loaded = true;
    idx.byDir.clear();
    idx.fileByLowerRel.clear();
    idx.dirKeys.clear();
    idx.dirKeys.insert("");
    AAsset* a = AAssetManager_open(mgr, "dd5/dir_index.txt", AASSET_MODE_BUFFER);
    if (!a) return;
    off64_t len = AAsset_getLength64(a);
    if (len > 0) {
        std::string text(static_cast<size_t>(len), '\0');
        size_t got = 0;
        while (got < text.size()) {
            int r = AAsset_read(a, text.data() + got, text.size() - got);
            if (r <= 0) break;
            got += static_cast<size_t>(r);
        }
        text.resize(got);
        size_t pos = 0;
        while (pos < text.size()) {
            size_t eol = text.find('\n', pos);
            if (eol == std::string::npos) eol = text.size();
            size_t end = (eol > pos && text[eol - 1] == '\r') ? eol - 1 : eol;
            if (end > pos + 2 && text[pos + 1] == '\t') {
                bool isDir = (text[pos] == 'D');
                size_t tab2 = text.find('\t', pos + 2);
                if (tab2 != std::string::npos && tab2 < end) {
                    std::string actualDir = text.substr(pos + 2, tab2 - (pos + 2));
                    std::string name = text.substr(tab2 + 1, end - (tab2 + 1));
                    if (!name.empty()) {
                        std::string dirKey = normalizeRelKey(actualDir);
                        std::string actualRel = actualDir.empty() ? name : (actualDir + "/" + name);
                        std::string lowerRel = normalizeRelKey(actualRel);
                        idx.byDir[dirKey].push_back(DirEntry{name, isDir});
                        if (isDir) {
                            idx.dirKeys.insert(lowerRel);
                        } else {
                            idx.fileByLowerRel[lowerRel] = std::move(actualRel);
                        }
                    }
                }
            }
            pos = eol + 1;
        }
    }
    AAsset_close(a);
}

void* androidAssetOpen(void* userdata, const char* relPath) {
    auto* mgr = static_cast<AAssetManager*>(userdata);
    if (!mgr || !relPath) return nullptr;
    ensureDirIndexLoaded(mgr);
    auto& idx = dd5DirIndex();
    if (!idx.fileByLowerRel.empty()) {
        std::string key = normalizeRelKey(relPath);
        auto it = idx.fileByLowerRel.find(key);
        if (it != idx.fileByLowerRel.end()) {
            std::string full = std::string("dd5/assets/") + it->second;
            return AAssetManager_open(mgr, full.c_str(), AASSET_MODE_UNKNOWN);
        }
        return nullptr;
    }
    std::string full = std::string("dd5/assets/") + relPath;
    AAsset* a = AAssetManager_open(mgr, full.c_str(), AASSET_MODE_UNKNOWN);
    if (!a) {
        std::string low = std::string("dd5/assets/") + toLowerCopy(relPath);
        if (low != full) a = AAssetManager_open(mgr, low.c_str(), AASSET_MODE_UNKNOWN);
    }
    return a;
}

size_t androidAssetRead(void* handle, void* dst, size_t bytes) {
    auto* a = static_cast<AAsset*>(handle);
    auto* out = static_cast<uint8_t*>(dst);
    size_t total = 0;
    while (total < bytes) {
        int n = AAsset_read(a, out + total, bytes - total);
        if (n <= 0) break;
        total += static_cast<size_t>(n);
    }
    return total;
}

int64_t androidAssetSeek(void* handle, int64_t offset, int whence) {
    return static_cast<int64_t>(AAsset_seek64(static_cast<AAsset*>(handle), offset, whence));
}

int64_t androidAssetTell(void* handle) {
    return static_cast<int64_t>(AAsset_seek64(static_cast<AAsset*>(handle), 0, SEEK_CUR));
}

int64_t androidAssetSize(void* handle) {
    return static_cast<int64_t>(AAsset_getLength64(static_cast<AAsset*>(handle)));
}

void androidAssetClose(void* handle) {
    AAsset_close(static_cast<AAsset*>(handle));
}

void* androidAssetOpenDir(void* userdata, const char* relDir) {
    auto* mgr = static_cast<AAssetManager*>(userdata);
    if (!mgr) return nullptr;
    ensureDirIndexLoaded(mgr);
    std::string key = normalizeRelKey(relDir ? relDir : "");
    auto& idx = dd5DirIndex();
    if (!idx.byDir.empty()) {
        auto it = idx.byDir.find(key);
        if (it == idx.byDir.end() || it->second.empty()) return nullptr;
        auto* iter = new DirIter();
        iter->entries = &it->second;
        return iter;
    }
    std::string full = key.empty() ? std::string("dd5/assets") : (std::string("dd5/assets/") + key);
    AAssetDir* d = AAssetManager_openDir(mgr, full.c_str());
    if (!d) return nullptr;
    auto* iter = new DirIter();
    iter->fallbackDir = d;
    return iter;
}

bool androidAssetReadDir(void* dirHandle, char* nameOut, size_t nameCap, bool* isDir) {
    auto* iter = static_cast<DirIter*>(dirHandle);
    if (!iter || !nameOut || nameCap == 0) return false;
    if (iter->entries) {
        if (iter->idx >= iter->entries->size()) return false;
        const DirEntry& e = (*iter->entries)[iter->idx++];
        snprintf(nameOut, nameCap, "%s", e.name.c_str());
        if (isDir) *isDir = e.isDir;
        return true;
    }
    if (iter->fallbackDir) {
        const char* fn = AAssetDir_getNextFileName(iter->fallbackDir);
        if (!fn) return false;
        snprintf(nameOut, nameCap, "%s", fn);
        if (isDir) *isDir = false;
        return true;
    }
    return false;
}

void androidAssetCloseDir(void* dirHandle) {
    auto* iter = static_cast<DirIter*>(dirHandle);
    if (!iter) return;
    if (iter->fallbackDir) AAssetDir_close(iter->fallbackDir);
    delete iter;
}

int androidAssetStat(void* userdata, const char* relPath) {
    auto* mgr = static_cast<AAssetManager*>(userdata);
    if (!mgr || !relPath) return 0;
    ensureDirIndexLoaded(mgr);
    auto& idx = dd5DirIndex();
    if (!idx.fileByLowerRel.empty()) {
        std::string key = normalizeRelKey(relPath);
        if (idx.fileByLowerRel.count(key)) return 1;
        if (idx.dirKeys.count(key)) return 2;
        return 0;
    }
    void* f = androidAssetOpen(userdata, relPath);
    if (f) {
        AAsset_close(static_cast<AAsset*>(f));
        return 1;
    }
    std::string full = std::string("dd5/assets/") + relPath;
    AAssetDir* d = AAssetManager_openDir(mgr, full.c_str());
    if (d) {
        bool hasAny = AAssetDir_getNextFileName(d) != nullptr;
        AAssetDir_close(d);
        if (hasAny) return 2;
    }
    return 0;
}

bool loadImageFromAssets(AAssetManager* mgr, const char* assetPath, uint8_t* dst, size_t expectedSize) {
    AAsset* a = AAssetManager_open(mgr, assetPath, AASSET_MODE_BUFFER);
    if (!a) {
        LOGE("Failed to open DD5 image asset: %s", assetPath);
        return false;
    }
    off64_t len = AAsset_getLength64(a);
    if (static_cast<size_t>(len) != expectedSize) {
        LOGE("DD5 image %s size mismatch: got %lld expected %zu", assetPath, (long long)len, expectedSize);
        AAsset_close(a);
        return false;
    }
    size_t got = 0;
    while (got < expectedSize) {
        int r = AAsset_read(a, dst + got, expectedSize - got);
        if (r <= 0) break;
        got += static_cast<size_t>(r);
    }
    AAsset_close(a);
    return got == expectedSize;
}

void pumpInputAndSurface(DD2Process* process, bool allowSleep) {
    auto& b = bridge();

    // Allow up to 500ms after WM_QUIT so MetaKit flushes prefsdb.dat cleanly.
    if (b.stopRequested.load(std::memory_order_acquire)) {
        if (!process->quit_posted) {
            dd2_post_quit(process, 0);
            b.quitPostedAt = std::chrono::steady_clock::now();
            b.quitTimerArmed = true;
        } else if (process->exit_jump && b.quitTimerArmed) {
            auto elapsed = std::chrono::steady_clock::now() - b.quitPostedAt;
            if (elapsed >= std::chrono::milliseconds(500)) {
                pg50_abort_to_main(process, 1);
            }
        }
    }

    while (b.paused.load(std::memory_order_acquire) && !b.stopRequested.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }

    // Drain Android input queue with 1-frame tap pacing so quick taps register reliably.
    std::deque<InputEv> batch;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        batch.swap(b.events);
    }
    bool hasDownThenUp = false;
    {
        bool seenDown = false;
        for (const auto& ev : batch) {
            if (ev.kind == InputEv::Kind::MouseBtn && ev.down) seenDown = true;
            else if (seenDown && ev.kind == InputEv::Kind::MouseBtn && !ev.down) {
                hasDownThenUp = true;
                break;
            }
        }
    }
    bool sawDown = false;
    std::deque<InputEv> deferred;
    for (const auto& ev : batch) {
        if (sawDown &&
            ((ev.kind == InputEv::Kind::MouseBtn && !ev.down) ||
             (hasDownThenUp && ev.kind == InputEv::Kind::MouseMove))) {
            deferred.push_back(ev);
            continue;
        }
        if (!deferred.empty()) {
            deferred.push_back(ev);
            continue;
        }
        switch (ev.kind) {
            case InputEv::Kind::MouseMove:
                dd2_post_mouse_move(process, ev.a, ev.b);
                break;
            case InputEv::Kind::MouseBtn:
                if (ev.down) sawDown = true;
                dd2_post_mouse_button(process, ev.a, ev.down, ev.b, ev.c);
                break;
            case InputEv::Kind::Key:
                if (ev.a) dd2_post_key(process, static_cast<uint32_t>(ev.a), ev.down);
                if (ev.down && (ev.c == 8 || ev.c == 9 || ev.c == 13 || (ev.c >= 32 && ev.c <= 126)))
                    dd2_post_char(process, static_cast<uint32_t>(ev.c));
                break;
            case InputEv::Kind::SetHideCursor:
                process->hide_cursor = ev.down;
                break;
            case InputEv::Kind::SetMuted:
                dd2_audio_set_muted(process, ev.down);
                break;
            case InputEv::Kind::SetCheatFlags:
                applyCheatFlags(process, ev.a);
                break;
            case InputEv::Kind::TriggerCheatAction:
                if (ev.a == 1) {
                    process->cheats.pending_action = 1u;
                    process->cheats.pending_ticks = 3u;
                    dd2_post_key(process, 0x21u, true);
                    dd2_post_key(process, 0x21u, false);
                } else if (ev.a == 3) {
                    if (process->cheats.bonus_cash < 990000) {
                        process->cheats.bonus_cash += 10000;
                        if (process->cheats.bonus_cash > 990000) {
                            process->cheats.bonus_cash = 990000;
                        }
                    }
                }
                break;
        }
    }
    if (!deferred.empty()) {
        std::lock_guard<std::mutex> lk(b.mu);
        for (auto it = deferred.rbegin(); it != deferred.rend(); ++it) {
            b.events.push_front(*it);
        }
    }

    if (allowSleep && process->msg_count == 0) {
        const int64_t sincePresent = steadyNowMs() - b.lastPresentMs.load(std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::milliseconds(sincePresent <= 120 ? 2 : 8));
    }
}

void gameThreadMain(uint64_t mySessionId) {
    auto& b = bridge();
    const size_t arenaSize = static_cast<size_t>(DD2_ARENA_SIZE);
    uint8_t* arena = static_cast<uint8_t*>(
        mmap(nullptr, arenaSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (arena == MAP_FAILED) {
        LOGE("mmap(%zu) for DD5 guest arena failed", arenaSize);
        if (b.activeSessionId.load(std::memory_order_acquire) == mySessionId) {
            std::lock_guard<std::mutex> lk(b.mu);
            b.lastError = "Failed to allocate guest memory arena";
            b.quitRequested.store(true, std::memory_order_release);
        }
        b.running.store(false, std::memory_order_release);
        return;
    }

    if (!loadImageFromAssets(b.assetMgr, "dd5/exe/image.bin", arena + DD5_EXE_IMAGE_BASE, DD5_EXE_IMAGE_SIZE)) {
        munmap(arena, arenaSize);
        if (b.activeSessionId.load(std::memory_order_acquire) == mySessionId) {
            std::lock_guard<std::mutex> lk(b.mu);
            b.lastError = "Failed to load DD5 binary image from APK assets";
            b.quitRequested.store(true, std::memory_order_release);
        }
        b.running.store(false, std::memory_order_release);
        return;
    }

    DD2AssetOps ops{};
    ops.userdata = b.assetMgr;
    ops.open = androidAssetOpen;
    ops.read = androidAssetRead;
    ops.seek = androidAssetSeek;
    ops.tell = androidAssetTell;
    ops.size = androidAssetSize;
    ops.close = androidAssetClose;
    ops.stat = androidAssetStat;
    ops.opendir = androidAssetOpenDir;
    ops.readdir = androidAssetReadDir;
    ops.closedir = androidAssetCloseDir;

    auto* proc = static_cast<DD2Process*>(calloc(1, sizeof(DD2Process)));
    proc->cfg.custom_cfg = true;
    proc->cfg.exe_image_base = DD5_EXE_IMAGE_BASE;
    proc->cfg.dll_image_base = 0u;
    proc->cfg.exe_name = "Diner Dash 5 - BOOM.exe";
    proc->cfg.exe_path = "C:\\DD5\\Diner Dash 5 - BOOM.exe";
    proc->cfg.virtual_dir = "C:\\DD5";
    proc->cfg.virtual_save_dir = "C:\\DD5Save";
    proc->cfg.version_ms = 0x00010000u;
    proc->cfg.version_ls = 0x0001012eu; // 1.0.1.302
    proc->cfg.cursor_mgr_va = 0x006fd304u;
    proc->cfg.cursor_id_offset = 0x34u;
    proc->cfg.app_ptr_va = 0x006fe7ccu;
    proc->cfg.audio_worker_entry = 0x00557000u;
    proc->cfg.audio_get_app_va = 0x0052d1c0u;
    proc->cfg.audio_get_snd_va = 0x0052d190u;
    proc->cfg.audio_update_va = 0x00556c20u;
    proc->cfg.custom_import_call = pg50_import_call;
    proc->cfg.abort_to_main = pg50_abort_to_main;

    proc->heap_next = 0x01000000u;
    proc->sleep_ms_cap = 16u;
    proc->test_graphics = true;
    proc->audio_enabled = true;
    proc->hide_cursor = b.hideCursor;
    applyCheatFlags(proc, b.cheatFlags);
    proc->save_dir = b.saveDir.c_str();
    proc->asset_ops = &ops;
    proc->exit_jump = &b.exitJump;
    proc->cpu.mem = arena;
    proc->cpu.mxcsr = 0x1f80u;
    proc->cpu.esp = 0x100000u;
    proc->cpu.fpu_cw = 0x037fu;
    proc->cpu.fpu_tags = 0xffffu;
    proc->cpu.fs0 = UINT32_MAX;
    proc->cpu.teb_self = 0x50000u;
    proc->cpu.eflags = 2u;

    strcpy(reinterpret_cast<char*>(arena + 0x60000u), "C:\\DD5\\Diner Dash 5 - BOOM.exe");

    b.activeProcess = proc;
    b.quitTimerArmed = false;
    b.uiStateMask.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.tfCount = 0;
    }

    if (setjmp(b.exitJump) == 0) {
        startOrReinitAudio(b);

        // Single-EXE PlayFirst Playground 5.0 binary: launch WinMainCRTStartup directly.
        push32(&proc->cpu, 0);
        recomp_dispatch(&proc->cpu, DD5_EXE_ENTRY);
        LOGI("DD5 EXE entry returned cleanly");
    } else {
        LOGI("DD5 exited via exit_jump");
    }

    stopAudio(b, true);
    b.activeProcess = nullptr;
    pg50_destroy(proc);
    dd2_audio_destroy(proc);
    dd2_files_close_all(proc);
    free(proc);
    munmap(arena, arenaSize);

    if (b.activeSessionId.load(std::memory_order_acquire) == mySessionId) {
        {
            std::lock_guard<std::mutex> lk(b.mu);
            b.tfCount = 0;
        }
        {
            std::lock_guard<std::mutex> lk(b.presentMu);
            b.surfaceDestroyed = true;
            b.surfaceDirty = false;
            if (b.pendingWindow) {
                ANativeWindow_release(b.pendingWindow);
                b.pendingWindow = nullptr;
            }
        }
        b.presentCv.notify_all();
        b.uiStateMask.store(0, std::memory_order_release);
        b.quitRequested.store(true, std::memory_order_release);
    }
    b.running.store(false, std::memory_order_release);
}

void* gameThreadTrampoline(void* arg) {
    uint64_t sid = reinterpret_cast<uintptr_t>(arg);
    gameThreadMain(sid);
    return nullptr;
}

} // namespace

extern "C" {

void recomp_unimplemented(CpuContext* ctx, uint32_t va, const char* message) {
    LOGE("DD5 unimplemented at %08x (esp=%08x): %s", va, ctx->esp, message ? message : "(null)");
    auto& b = bridge();
    if (!b.stopRequested.load(std::memory_order_acquire)) {
        char buf[256];
        snprintf(buf, sizeof(buf), "Runtime error at 0x%08x: %s", va, message ? message : "(null)");
        std::lock_guard<std::mutex> lk(b.mu);
        b.lastError = buf;
    }
    auto* proc = reinterpret_cast<DD2Process*>(ctx);
    b.quitRequested.store(true, std::memory_order_release);
    if (proc && proc->exit_jump)
        pg50_abort_to_main(proc, 2);
}

void recomp_cpuid(CpuContext* ctx) {
    uint32_t leaf = ctx->eax;
    ctx->eax = ctx->ebx = ctx->ecx = ctx->edx = 0;
    if (leaf == 0) {
        ctx->eax = 1;
        ctx->ebx = 0x756e6547;
        ctx->edx = 0x49656e69;
        ctx->ecx = 0x6c65746e;
    } else if (leaf == 1) {
        ctx->eax = 0x00000520;
        ctx->edx = 1;
    }
}

void dd2_create_display(DD2Process* process) {
    LOGI("DD5 reached DirectDraw 7");
    dd2_display_init(process);
}

void dd2_present(DD2Process* process, const Surface* surface) {
    auto& b = bridge();
    if (!surface || surface->width != kGameW || surface->height != kGameH)
        return;

    const size_t bytes = static_cast<size_t>(kGameW) * static_cast<size_t>(kGameH) * 4u;
    const uint8_t* src = process->cpu.mem + surface->pixels;
    dd2_audio_set_muted(process, b.muted);
    const int mask =
        (process->text_input_active ? kUiTextInput : 0) |
        (process->dragging_party ? kUiDraggingParty : 0);
    b.uiStateMask.store(mask, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.tfCount = std::min<uint32_t>(process->tf_count, DD2_MAX_TEXTFIELDS);
        if (b.tfCount > 0) {
            std::memcpy(b.tfRects, process->tf_rects, b.tfCount * sizeof(DD2Rect));
        }
    }
    {
        std::lock_guard<std::mutex> lk(b.presentMu);
        if (b.stagingFrame.size() != bytes) b.stagingFrame.resize(bytes);
        std::memcpy(b.stagingFrame.data(), src, bytes);
        b.hasStagingFrame = true;
        b.frameSeq++;
    }
    b.lastPresentMs.store(steadyNowMs(), std::memory_order_relaxed);
    b.presentCv.notify_one();
    b.frames.fetch_add(1, std::memory_order_relaxed);
    pumpInputAndSurface(process, false);
}

void dd2_idle(DD2Process* process) {
    auto& b = bridge();
    if (process->msg_count == 0u && process->cheats.pending_ticks > 0u) {
        if (--process->cheats.pending_ticks == 0u) {
            process->cheats.pending_action = 0u;
        }
    }
    const int mask =
        (process->text_input_active ? kUiTextInput : 0) |
        (process->dragging_party ? kUiDraggingParty : 0);
    b.uiStateMask.store(mask, std::memory_order_release);
    pumpInputAndSurface(process, true);
}

JNIEXPORT jlong JNICALL Java_com_dinerdash_collection_DD5Activity_nativeStartGame(
    JNIEnv* env, jobject /*thiz*/, jobject assetManager, jstring saveDir,
    jobject surface, jint surfW, jint surfH, jboolean aspectFill, jboolean hideCursor) {
    auto& b = bridge();
    const uint64_t newSession = b.activeSessionId.fetch_add(1, std::memory_order_acq_rel) + 1;

    b.stopRequested.store(true, std::memory_order_release);
    b.paused.store(false, std::memory_order_release);
    if (b.gameThreadStarted) {
        pthread_join(b.gamePthread, nullptr);
        b.gameThreadStarted = false;
    }
    stopPresenterThread(b);

    ANativeWindow* win = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    const char* saveChars = env->GetStringUTFChars(saveDir, nullptr);
    {
        std::lock_guard<std::mutex> lk(b.mu);
        if (b.assetMgrGlobalRef) {
            env->DeleteGlobalRef(b.assetMgrGlobalRef);
            b.assetMgrGlobalRef = nullptr;
        }
        b.assetMgrGlobalRef = env->NewGlobalRef(assetManager);
        b.assetMgr = AAssetManager_fromJava(env, b.assetMgrGlobalRef);
        b.saveDir = saveChars ? saveChars : "";
        b.lastError.clear();
        b.hideCursor = hideCursor == JNI_TRUE;
        b.events.clear();
        b.tfCount = 0;
    }
    {
        std::lock_guard<std::mutex> lk(b.presentMu);
        if (b.pendingWindow) {
            ANativeWindow_release(b.pendingWindow);
            b.pendingWindow = nullptr;
        }
        b.pendingWindow = win;
        b.surfW = std::max(1, static_cast<int>(surfW));
        b.surfH = std::max(1, static_cast<int>(surfH));
        b.aspectFill = aspectFill == JNI_TRUE;
        b.surfaceDirty = (win != nullptr);
        b.surfaceDestroyed = false;
        b.redrawNeeded = false;
        b.presenterStop = false;
        b.stagingFrame.clear();
        b.hasStagingFrame = false;
        b.frameSeq = 0;
        b.cachedVpX = 0;
        b.cachedVpY = 0;
        b.cachedVpW = b.surfW;
        b.cachedVpH = b.surfH;
    }
    if (saveChars) env->ReleaseStringUTFChars(saveDir, saveChars);

    b.stopRequested.store(false, std::memory_order_release);
    b.quitRequested.store(false, std::memory_order_release);
    b.paused.store(false, std::memory_order_release);
    b.uiStateMask.store(0, std::memory_order_release);
    b.frames.store(0, std::memory_order_release);
    b.running.store(true, std::memory_order_release);

    b.presenterThread = std::thread(presenterThreadMain);
    b.presentCv.notify_all();

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8 * 1024 * 1024);
    int rc = pthread_create(&b.gamePthread, &attr, gameThreadTrampoline,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(newSession)));
    pthread_attr_destroy(&attr);
    if (rc == 0) {
        b.gameThreadStarted = true;
    } else {
        LOGE("pthread_create for DD5 game thread failed: %d", rc);
        b.running.store(false, std::memory_order_release);
        b.quitRequested.store(true, std::memory_order_release);
    }
    return static_cast<jlong>(newSession);
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSurfaceCreated(
    JNIEnv* env, jobject /*thiz*/, jlong sessionId, jobject surface, jint width, jint height) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    {
        std::lock_guard<std::mutex> lk(b.presentMu);
        if (b.pendingWindow) ANativeWindow_release(b.pendingWindow);
        b.pendingWindow = win;
        b.surfW = std::max(1, static_cast<int>(width));
        b.surfH = std::max(1, static_cast<int>(height));
        b.surfaceDirty = true;
        b.surfaceDestroyed = false;
        b.redrawNeeded = true;
    }
    b.presentCv.notify_all();
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSurfaceChanged(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jint width, jint height) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(b.presentMu);
        b.surfW = std::max(1, static_cast<int>(width));
        b.surfH = std::max(1, static_cast<int>(height));
        b.redrawNeeded = true;
    }
    b.presentCv.notify_all();
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSurfaceDestroyed(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(b.presentMu);
        b.surfaceDestroyed = true;
        b.surfaceDirty = false;
        if (b.pendingWindow) {
            ANativeWindow_release(b.pendingWindow);
            b.pendingWindow = nullptr;
        }
    }
    b.presentCv.notify_all();
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSetPaused(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jboolean paused) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    bool p = (paused == JNI_TRUE);
    b.paused.store(p, std::memory_order_release);
    if (b.activeProcess) dd2_audio_set_paused(b.activeProcess, p);
    if (p) {
        stopAudio(b, false);
    } else if (b.running.load(std::memory_order_acquire)) {
        startOrReinitAudio(b);
    }
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSetAspectFill(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jboolean fill) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(b.presentMu);
        b.aspectFill = (fill == JNI_TRUE);
        b.redrawNeeded = true;
    }
    b.presentCv.notify_all();
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSetHideCursor(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jboolean hide) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(b.mu);
    b.hideCursor = (hide == JNI_TRUE);
    b.events.push_back(InputEv{InputEv::Kind::SetHideCursor, 0, 0, 0, b.hideCursor});
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSetMuted(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jboolean muted) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    bool m = (muted == JNI_TRUE);
    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.muted = m;
        b.events.push_back(InputEv{InputEv::Kind::SetMuted, 0, 0, 0, m});
    }
    if (b.activeProcess) dd2_audio_set_muted(b.activeProcess, m);
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSetCheatFlags(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jint flags) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(b.mu);
    b.cheatFlags = static_cast<int>(flags);
    b.events.push_back(InputEv{InputEv::Kind::SetCheatFlags, b.cheatFlags, 0, 0, false});
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeTriggerCheatAction(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jint action) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back(InputEv{InputEv::Kind::TriggerCheatAction, static_cast<int>(action), 0, 0, false});
}

JNIEXPORT jint JNICALL Java_com_dinerdash_collection_DD5Activity_nativeMapTouch(
    JNIEnv* /*env*/, jobject /*thiz*/, jfloat sx, jfloat sy) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.presentMu);
    if (b.cachedVpW <= 0 || b.cachedVpH <= 0) return -1;
    float topY = static_cast<float>(b.surfH - (b.cachedVpY + b.cachedVpH));
    float gx = (sx - static_cast<float>(b.cachedVpX)) * static_cast<float>(kGameW) / static_cast<float>(b.cachedVpW);
    float gy = (sy - topY) * static_cast<float>(kGameH) / static_cast<float>(b.cachedVpH);
    int ix = std::clamp(static_cast<int>(gx), 0, kGameW - 1);
    int iy = std::clamp(static_cast<int>(gy), 0, kGameH - 1);
    return (ix << 16) | iy;
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSendMouseMove(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jint gx, jint gy) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back(InputEv{InputEv::Kind::MouseMove, gx, gy, 0, false});
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSendMouseButton(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jint btn, jboolean down, jint gx, jint gy) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back(InputEv{InputEv::Kind::MouseBtn, btn, gx, gy, down == JNI_TRUE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeSendKey(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jint vk, jboolean down, jint ch) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back(InputEv{InputEv::Kind::Key, vk, 0, ch, down == JNI_TRUE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_collection_DD5Activity_nativeRequestQuit(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return;
    b.stopRequested.store(true, std::memory_order_release);
    b.paused.store(false, std::memory_order_release);
    if (b.gameThreadStarted) {
        pthread_join(b.gamePthread, nullptr);
        b.gameThreadStarted = false;
    }
    stopPresenterThread(b);
}

JNIEXPORT jint JNICALL Java_com_dinerdash_collection_DD5Activity_nativeGetUiStateMask(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return 0;
    int mask = b.uiStateMask.load(std::memory_order_acquire);
    if (b.quitRequested.load(std::memory_order_acquire)) {
        mask |= kUiQuitRequested;
    }
    return static_cast<jint>(mask);
}

JNIEXPORT jboolean JNICALL Java_com_dinerdash_collection_DD5Activity_nativeIsPointInTextField(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong sessionId, jint gx, jint gy) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return JNI_FALSE;
    std::lock_guard<std::mutex> lk(b.mu);
    constexpr int kTouchPad = 16;
    for (uint32_t i = 0; i < b.tfCount; ++i) {
        const DD2Rect& r = b.tfRects[i];
        if (gx >= r.x0 - kTouchPad && gx <= r.x1 + kTouchPad &&
            gy >= r.y0 - kTouchPad && gy <= r.y1 + kTouchPad) {
            return JNI_TRUE;
        }
    }
    return JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_com_dinerdash_collection_DD5Activity_nativeGetLastError(
    JNIEnv* env, jobject /*thiz*/, jlong sessionId) {
    auto& b = bridge();
    if (static_cast<uint64_t>(sessionId) != b.activeSessionId.load(std::memory_order_acquire)) return nullptr;
    std::lock_guard<std::mutex> lk(b.mu);
    if (b.lastError.empty()) return nullptr;
    return env->NewStringUTF(b.lastError.c_str());
}

JNIEXPORT jlong JNICALL Java_com_dinerdash_collection_DD5Activity_nativeFrameCount(
    JNIEnv* /*env*/, jobject /*thiz*/) {
    return static_cast<jlong>(bridge().frames.load(std::memory_order_relaxed));
}

} // extern "C"
