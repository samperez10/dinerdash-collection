#pragma once

#include "afterburner_loader.h"
#include "audio_mixer.h"
#include "lingo_vm.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace dd {

struct SpriteState {
    int channel = 0;
    int castLib = 0;
    int memberNum = 0;
    double locH = 0.0;
    double locV = 0.0;
    int locZ = 0; // defaults to channel
    double width = 0.0;
    double height = 0.0;
    bool hasCustomSize = false;
    bool visible = true;
    int blend = 100; // 0..100
    int ink = 0; // 0=copy, 8=matte, 36=bgTransparent, 32=blend
    double rotation = 0.0;
    double skew = 0.0;
    bool flipH = false;
    bool flipV = false;
    bool puppet = false;
    LColor foreColor{0, 0, 0, false, 255};
    LColor bgColor{255, 255, 255, false, 0};
    int cursor = 0;
    LVal scriptInstanceList = LVal::makeList();

    bool active() const { return memberNum > 0 && visible && blend > 0; }
};

struct ScoreFrameSprite {
    int channel = 0;
    int castLib = 0;
    int memberNum = 0;
    int locH = 0;
    int locV = 0;
    int width = 0;
    int height = 0;
    int blend = 100;
    int ink = 0;
    uint8_t foreColor = 255;
    uint8_t backColor = 0;
    bool flipH = false;
    bool flipV = false;
    bool hasStretch = false;
};

struct ScoreFrame {
    int frameNum = 1;
    int scriptCastLib = 0;
    int scriptMemberNum = 0;
    int tempo = 0;
    std::vector<ScoreFrameSprite> sprites;
};

class DirectorEngine {
public:
    static constexpr int kStageW = 800;
    static constexpr int kStageH = 600;
    static constexpr int kMaxSprites = 1024;

    DirectorEngine();
    ~DirectorEngine();

    bool init(AssetReadFn assetReader, const std::string& saveDir, bool enableAudio);
    void shutdown();

    // Frame stepping
    void startMovie();
    void stepFrame(uint32_t dtMs = 16);

    // Input injection (in 800x600 stage coordinates)
    void onMouseMove(int x, int y);
    void onMouseButton(int button, bool down, int x, int y);
    void onKey(int keyCode, int charCode, bool down);

    // Score navigation
    void goToFrame(int frameNum);
    void goToLabel(std::string_view label);
    void goToMarkerOffset(int delta); // +1 = #next, -1 = #previous, 0 = #loop
    int currentFrame() const { return currentFrame_; }
    int lastChannel() const { return lastChannel_; }
    int frameTempo() const { return tempo_; }
    void setTempo(int t) { if (t > 0) tempo_ = t; }
    int labelToFrame(std::string_view label) const;

    // Accessors for VM & Renderer
    DirectorVM& vm() { return vm_; }
    AssetManager& assets() { return assets_; }
    AudioMixer& audio() { return audio_; }
    SpriteState& sprite(int ch);
    const SpriteState& sprite(int ch) const;
    LRect spriteRect(int ch) const;
    std::shared_ptr<ImageBuffer> stageImage() { return stageImg_; }

    // Sprite event dispatch
    void sendSprite(int ch, uint32_t handlerSym, LVal* args, int argc);
    void sendAllSprites(uint32_t handlerSym, LVal* args, int argc);

    // Input queries for Lingo
    int mouseH() const { return mouseX_; }
    int mouseV() const { return mouseY_; }
    bool mouseDown() const { return mouseDown_; }
    bool rightMouseDown() const { return rightMouseDown_; }
    int lastKeyCode() const { return lastKeyCode_; }
    std::string lastKeyChar() const { return lastKeyChar_; }
    bool isTextInputLikelyActive() const;
    std::string currentModeName() const;
    bool isDraggingParty() const;

    // Android touch & floating menu runtime controls
    void setHideCursor(bool hide) { hideCursor_ = hide; }
    bool hideCursor() const { return hideCursor_; }
    void cancelFloQueue();
    void triggerPause();
    void setCheatMode(bool enabled);
    bool cheatMode() const { return cheatMode_; }
    void cheatWinLevel();
    void cheatUnlockAll();
    void setFreezePatience(bool enabled) { freezePatience_ = enabled; }
    bool freezePatience() const { return freezePatience_; }
    void setTurboFlo(bool enabled);
    bool turboFlo() const { return turboFlo_; }
    void setInstantCook(bool enabled) { instantCook_ = enabled; }
    bool instantCook() const { return instantCook_; }
    void setDoubleScore(bool enabled);
    bool doubleScore() const { return doubleScore_; }

    // Renderable sprite list sorted by locZ / channel
    std::vector<int> collectDrawOrder() const;

    uint64_t frameCount() const { return frameCount_; }

private:
    void parseScoreAndLabels();
    void applyScoreFrame(int frameNum);
    void applyRuntimeCheatsTick();
    bool isSpriteListenerActive(int ch) const;
    void ensureOptionsMusicResumed();
    int hitTestSprite(int x, int y) const;
    void updateHover(int x, int y);

    DirectorVM vm_;
    AssetManager assets_;
    AudioMixer audio_;
    std::shared_ptr<ImageBuffer> stageImg_;

    std::vector<SpriteState> sprites_;
    std::unordered_map<std::string, int> labels_; // lowercased label -> frameNum
    std::vector<ScoreFrame> scoreFrames_; // 1-based

    int currentFrame_ = 1;
    int nextFrame_ = 0; // non-zero if `go` called during frame
    bool frameChanged_ = false;
    int lastChannel_ = 150;
    int tempo_ = 60;
    uint64_t frameCount_ = 0;
    int activeFrameScriptCl_ = 0;
    int activeFrameScriptMem_ = 0;
    std::shared_ptr<ScriptInstance> activeFrameScriptInst_;

    int mouseX_ = 400;
    int mouseY_ = 300;
    bool mouseDown_ = false;
    bool rightMouseDown_ = false;
    int hoveredSprite_ = 0;
    int pressedSprite_ = 0;
    int lastKeyCode_ = 0;
    std::string lastKeyChar_;
    bool hideCursor_ = false;
    bool cheatMode_ = false;
    bool freezePatience_ = false;
    bool turboFlo_ = false;
    bool instantCook_ = false;
    bool doubleScore_ = false;
    int lastLevelScore_ = -1;
};

} // namespace dd
