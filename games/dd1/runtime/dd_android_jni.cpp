#ifdef DD_ANDROID_APP

#include "renderer.h"
#include "score_stage.h"

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "DinerDash", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "DinerDash", __VA_ARGS__)

namespace {

constexpr int kUiInPlay = 1 << 0;
constexpr int kUiInCareer = 1 << 1;
constexpr int kUiTextInput = 1 << 2;
constexpr int kUiDraggingParty = 1 << 3;
constexpr int kUiInPause = 1 << 4;
constexpr int kUiQuitRequested = 1 << 5;
constexpr int kUiInMenu = 1 << 6;

struct InputEv {
    enum class Kind {
        MouseMove,
        MouseBtn,
        Key,
        SetHideCursor,
        CancelFloQueue,
        TriggerPause,
        SetCheatMode,
        CheatWinLevel,
        CheatUnlockAll,
        SetFreezePatience,
        SetTurboFlo,
        SetInstantCook,
        SetDoubleScore,
        SetMuted
    } kind;
    int a = 0, b = 0, c = 0;
    bool down = false;
};

struct BridgeState {
    std::mutex mu;
    AAssetManager* assetMgr = nullptr;
    std::string saveDir;
    ANativeWindow* pendingWindow = nullptr;
    bool surfaceDirty = false;
    bool surfaceDestroyed = false;
    int surfW = 1, surfH = 1;
    bool aspectFill = true;

    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    std::atomic<uint64_t> frames{0};
    std::atomic<int> uiStateMask{0};
    std::atomic<bool> quitRequested{false};
    std::thread gameThread;

    std::deque<InputEv> events;
    dd::DirectorEngine engine;
    dd::Gles2Renderer renderer;
};

BridgeState& bridge() {
    static BridgeState s;
    return s;
}

bool readAndroidAsset(AAssetManager* mgr, const std::string& relPath, std::vector<uint8_t>& out) {
    if (!mgr) return false;
    std::string full = "game/" + relPath;
    AAsset* a = AAssetManager_open(mgr, full.c_str(), AASSET_MODE_BUFFER);
    if (!a) return false;
    off_t len = AAsset_getLength(a);
    if (len <= 0) {
        AAsset_close(a);
        return false;
    }
    out.resize(static_cast<size_t>(len));
    int rd = AAsset_read(a, out.data(), static_cast<size_t>(len));
    AAsset_close(a);
    return rd == len;
}

void gameLoop() {
    auto& b = bridge();
    auto reader = [&](const std::string& rel, std::vector<uint8_t>& out) -> bool {
        return readAndroidAsset(b.assetMgr, rel, out);
    };

    if (!b.engine.init(reader, b.saveDir, true)) {
        LOGE("DirectorEngine::init failed!");
        b.running.store(false);
        return;
    }
    LOGI("DirectorEngine initialized (%d castLibs)", b.engine.assets().castLibCount());
    b.engine.startMovie();

    using clock = std::chrono::steady_clock;
    auto lastTick = clock::now();

    while (b.running.load(std::memory_order_acquire)) {
        // Handle surface lifecycle
        {
            std::lock_guard<std::mutex> lk(b.mu);
            if (b.surfaceDestroyed) {
                b.renderer.destroySurface();
                b.surfaceDestroyed = false;
            }
            if (b.surfaceDirty && b.pendingWindow) {
                b.renderer.initSurface(b.pendingWindow, b.surfW, b.surfH, b.aspectFill);
                b.surfaceDirty = false;
            }
        }

        if (b.paused.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            lastTick = clock::now();
            continue;
        }

        // Drain queued events with 1-frame tap pacing: if MouseBtn(down) and MouseBtn(up)
        // arrive inside the same frame, defer MouseBtn(up) and any trailing jitter moves
        // between down and up to the next frame so Director observes a clean full tick.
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
        bool sawMouseDown = false;
        std::deque<InputEv> deferred;
        for (const auto& ev : batch) {
            if (sawMouseDown &&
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
                    b.engine.onMouseMove(ev.a, ev.b);
                    break;
                case InputEv::Kind::MouseBtn:
                    if (ev.down) sawMouseDown = true;
                    b.engine.onMouseButton(ev.a, ev.down, ev.b, ev.c);
                    break;
                case InputEv::Kind::Key:
                    b.engine.onKey(ev.a, ev.b, ev.down);
                    break;
                case InputEv::Kind::SetHideCursor:
                    b.engine.setHideCursor(ev.down);
                    break;
                case InputEv::Kind::CancelFloQueue:
                    b.engine.cancelFloQueue();
                    break;
                case InputEv::Kind::TriggerPause:
                    b.engine.triggerPause();
                    break;
                case InputEv::Kind::SetCheatMode:
                    b.engine.setCheatMode(ev.down);
                    break;
                case InputEv::Kind::CheatWinLevel:
                    b.engine.cheatWinLevel();
                    break;
                case InputEv::Kind::CheatUnlockAll:
                    b.engine.cheatUnlockAll();
                    break;
                case InputEv::Kind::SetFreezePatience:
                    b.engine.setFreezePatience(ev.down);
                    break;
                case InputEv::Kind::SetTurboFlo:
                    b.engine.setTurboFlo(ev.down);
                    break;
                case InputEv::Kind::SetInstantCook:
                    b.engine.setInstantCook(ev.down);
                    break;
                case InputEv::Kind::SetDoubleScore:
                    b.engine.setDoubleScore(ev.down);
                    break;
                case InputEv::Kind::SetMuted:
                    b.engine.audio().setMuted(ev.down);
                    break;
            }
        }
        if (!deferred.empty()) {
            std::lock_guard<std::mutex> lk(b.mu);
            for (auto it = deferred.rbegin(); it != deferred.rend(); ++it) {
                b.events.push_front(*it);
            }
        }

        auto now = clock::now();
        auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count();
        lastTick = now;
        b.engine.stepFrame(static_cast<uint32_t>(std::clamp<long long>(dt, 1, 100)));
        b.frames.store(b.engine.frameCount(), std::memory_order_relaxed);

        int mask = 0;
        std::string mode = b.engine.currentModeName();
        if (mode == "play") mask |= kUiInPlay;
        else if (mode == "career") mask |= kUiInCareer;
        else if (mode == "pause") mask |= kUiInPause;
        else if (mode == "menu") mask |= kUiInMenu;
        if (b.engine.isTextInputLikelyActive()) mask |= kUiTextInput;
        if (b.engine.isDraggingParty()) mask |= kUiDraggingParty;
        if (b.engine.vm().quitRequested()) {
            b.quitRequested.store(true, std::memory_order_release);
            b.engine.vm().clearQuitRequest();
        }
        if (b.quitRequested.load(std::memory_order_relaxed)) mask |= kUiQuitRequested;
        b.uiStateMask.store(mask, std::memory_order_relaxed);

        {
            std::lock_guard<std::mutex> lk(b.mu);
            b.renderer.renderAndSwap(b.engine);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.renderer.destroySurface();
        if (b.pendingWindow) {
            ANativeWindow_release(b.pendingWindow);
            b.pendingWindow = nullptr;
        }
    }
    b.engine.shutdown();
}

} // namespace

extern "C" {

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeStartGame(
    JNIEnv* env, jobject, jobject assetManager, jstring jSaveDir, jint surfW, jint surfH, jboolean aspectFill) {
    auto& b = bridge();
    if (b.running.load()) return;

    const char* s = env->GetStringUTFChars(jSaveDir, nullptr);
    std::string saveDir = s ? s : "";
    env->ReleaseStringUTFChars(jSaveDir, s);

    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.assetMgr = AAssetManager_fromJava(env, assetManager);
        b.saveDir = saveDir;
        b.surfW = std::max(1, static_cast<int>(surfW));
        b.surfH = std::max(1, static_cast<int>(surfH));
        b.aspectFill = (aspectFill != JNI_FALSE);
    }
    b.running.store(true);
    b.gameThread = std::thread(gameLoop);
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSurfaceCreated(
    JNIEnv* env, jobject, jobject surface, jint width, jint height) {
    auto& b = bridge();
    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    std::lock_guard<std::mutex> lk(b.mu);
    if (b.pendingWindow) ANativeWindow_release(b.pendingWindow);
    b.pendingWindow = win;
    b.surfW = std::max(1, static_cast<int>(width));
    b.surfH = std::max(1, static_cast<int>(height));
    b.surfaceDestroyed = false;
    b.surfaceDirty = true;
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSurfaceChanged(
    JNIEnv*, jobject, jint width, jint height) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.surfW = std::max(1, static_cast<int>(width));
    b.surfH = std::max(1, static_cast<int>(height));
    b.renderer.resize(b.surfW, b.surfH, b.aspectFill);
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSurfaceDestroyed(JNIEnv*, jobject) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.surfaceDestroyed = true;
    b.surfaceDirty = false;
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetPaused(JNIEnv*, jobject, jboolean paused) {
    auto& b = bridge();
    bool p = (paused != JNI_FALSE);
    b.paused.store(p, std::memory_order_release);
    b.engine.audio().setPaused(p);
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetAspectFill(JNIEnv*, jobject, jboolean fill) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.aspectFill = (fill != JNI_FALSE);
    b.renderer.resize(b.surfW, b.surfH, b.aspectFill);
}

JNIEXPORT jint JNICALL Java_com_dinerdash_android_GameActivity_nativeMapTouch(
    JNIEnv*, jobject, jfloat sx, jfloat sy) {
    auto& b = bridge();
    int gx = 0, gy = 0;
    {
        std::lock_guard<std::mutex> lk(b.mu);
        b.renderer.mapTouchToStage(sx, sy, gx, gy);
    }
    return ((gx & 0xFFFF) << 16) | (gy & 0xFFFF);
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeGetViewportRect(
    JNIEnv* env, jobject, jintArray out4) {
    if (!out4 || env->GetArrayLength(out4) < 4) return;
    auto& b = bridge();
    jint vals[4] = {0, 0, 1, 1};
    {
        std::lock_guard<std::mutex> lk(b.mu);
        int x = 0, y = 0, w = 1, h = 1;
        b.renderer.getViewport(x, y, w, h);
        if (w <= 1 || h <= 1) {
            // Fallback before GL surface init finishes
            w = std::max(1, b.surfW);
            h = std::max(1, b.surfH);
            if (!b.aspectFill) {
                float stageAspect = float(dd::DirectorEngine::kStageW) / float(dd::DirectorEngine::kStageH);
                float surfAspect = float(w) / std::max(1.0f, float(h));
                if (surfAspect >= stageAspect) {
                    int vw = std::max(1, static_cast<int>(std::lround(h * stageAspect)));
                    x = (w - vw) / 2;
                    w = vw;
                } else {
                    int vh = std::max(1, static_cast<int>(std::lround(w / stageAspect)));
                    y = (h - vh) / 2;
                    h = vh;
                }
            }
        }
        vals[0] = x;
        vals[1] = y;
        vals[2] = w;
        vals[3] = h;
    }
    env->SetIntArrayRegion(out4, 0, 4, vals);
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSendMouseMove(JNIEnv*, jobject, jint gx, jint gy) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::MouseMove, gx, gy, 0, false});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSendMouseButton(
    JNIEnv*, jobject, jint btn, jboolean down, jint gx, jint gy) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::MouseBtn, btn, gx, gy, down != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSendKey(
    JNIEnv*, jobject, jint keyCode, jboolean down, jint ch) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::Key, keyCode, ch, 0, down != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetHideCursor(JNIEnv*, jobject, jboolean hide) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::SetHideCursor, 0, 0, 0, hide != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeCancelFloQueue(JNIEnv*, jobject) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::CancelFloQueue, 0, 0, 0, false});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeTriggerPause(JNIEnv*, jobject) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::TriggerPause, 0, 0, 0, false});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetCheatMode(JNIEnv*, jobject, jboolean enabled) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::SetCheatMode, 0, 0, 0, enabled != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeCheatWinLevel(JNIEnv*, jobject) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::CheatWinLevel, 0, 0, 0, false});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeCheatUnlockAll(JNIEnv*, jobject) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::CheatUnlockAll, 0, 0, 0, false});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetFreezePatience(JNIEnv*, jobject, jboolean enabled) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::SetFreezePatience, 0, 0, 0, enabled != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetTurboFlo(JNIEnv*, jobject, jboolean enabled) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::SetTurboFlo, 0, 0, 0, enabled != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetInstantCook(JNIEnv*, jobject, jboolean enabled) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::SetInstantCook, 0, 0, 0, enabled != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetDoubleScore(JNIEnv*, jobject, jboolean enabled) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::SetDoubleScore, 0, 0, 0, enabled != JNI_FALSE});
}

JNIEXPORT void JNICALL Java_com_dinerdash_android_GameActivity_nativeSetMuted(JNIEnv*, jobject, jboolean muted) {
    auto& b = bridge();
    std::lock_guard<std::mutex> lk(b.mu);
    b.events.push_back({InputEv::Kind::SetMuted, 0, 0, 0, muted != JNI_FALSE});
}

JNIEXPORT jlong JNICALL Java_com_dinerdash_android_GameActivity_nativeFrameCount(JNIEnv*, jobject) {
    return static_cast<jlong>(bridge().frames.load(std::memory_order_relaxed));
}

JNIEXPORT jint JNICALL Java_com_dinerdash_android_GameActivity_nativeGetUiStateMask(JNIEnv*, jobject) {
    int mask = bridge().uiStateMask.load(std::memory_order_relaxed);
    if ((mask & kUiQuitRequested) != 0) {
        bridge().quitRequested.store(false, std::memory_order_release);
    }
    return static_cast<jint>(mask);
}

JNIEXPORT jboolean JNICALL Java_com_dinerdash_android_GameActivity_nativeIsTextInputActive(JNIEnv*, jobject) {
    return (bridge().uiStateMask.load(std::memory_order_relaxed) & kUiTextInput) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_com_dinerdash_android_GameActivity_nativeQuitRequested(JNIEnv*, jobject) {
    return bridge().quitRequested.exchange(false, std::memory_order_acq_rel) ? JNI_TRUE : JNI_FALSE;
}

} // extern "C"

#endif // DD_ANDROID_APP
