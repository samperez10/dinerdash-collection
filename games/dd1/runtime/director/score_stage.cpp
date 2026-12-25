#include "score_stage.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dd {

static uint16_t rdU16BE(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
static int16_t rdI16BE(const uint8_t* p) { return static_cast<int16_t>(rdU16BE(p)); }
static uint32_t rdU32BE(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

DirectorEngine::DirectorEngine() {
    sprites_.resize(kMaxSprites + 1);
    for (int i = 0; i <= kMaxSprites; ++i) {
        sprites_[static_cast<size_t>(i)].channel = i;
        sprites_[static_cast<size_t>(i)].locZ = i;
    }
    stageImg_ = std::make_shared<ImageBuffer>(kStageW, kStageH, 32);
    stageImg_->fill(0, 0, 0, 255);
}

DirectorEngine::~DirectorEngine() {
    shutdown();
}

bool DirectorEngine::init(AssetReadFn assetReader, const std::string& saveDir, bool enableAudio) {
    vm_.attachEngine(this);
    vm_.setSaveDir(saveDir);
    vm_.registerLiftedScripts();
    vm_.resetState();

    if (!assets_.loadAll(std::move(assetReader))) {
        return false;
    }
    audio_.init(enableAudio);
    parseScoreAndLabels();
    return true;
}

void DirectorEngine::shutdown() {
    audio_.shutdown();
}

void DirectorEngine::parseScoreAndLabels() {
    labels_.clear();
    scoreFrames_.clear();
    const AfterburnerArchive* mainArc = assets_.mainMovieArchive();
    if (!mainArc) return;

    // 1. Parse VWLB frame labels
    for (uint32_t rid : mainArc->findChunksByTag("VWLB")) {
        std::vector<uint8_t> raw;
        if (!mainArc->getChunk(rid, raw) || raw.size() < 6) continue;
        uint16_t cnt = rdU16BE(raw.data());
        size_t strBase = 2 + size_t(cnt + 1) * 4;
        if (strBase > raw.size()) continue;
        for (uint16_t i = 0; i < cnt; ++i) {
            uint16_t fnum = rdU16BE(raw.data() + 2 + i * 4);
            uint16_t off0 = rdU16BE(raw.data() + 2 + i * 4 + 2);
            uint16_t off1 = rdU16BE(raw.data() + 2 + (i + 1) * 4 + 2);
            if (strBase + off1 <= raw.size() && off1 >= off0) {
                std::string lbl(reinterpret_cast<const char*>(raw.data() + strBase + off0), off1 - off0);
                labels_[toLowerAscii(lbl)] = static_cast<int>(fnum);
            }
        }
    }

    // 2. Parse D6+/D10 VWSC notation stream
    for (uint32_t rid : mainArc->findChunksByTag("VWSC")) {
        std::vector<uint8_t> raw;
        if (!mainArc->getChunk(rid, raw) || raw.size() < 28) continue;
        // Header: 0:totalSize, 4:hdrType(-3), 8:listOff(12), 12:entryCount, 16:offsetsCount(entryCount+1), 20:dataSize
        uint32_t offsetsCount = rdU32BE(raw.data() + 16);
        size_t tableStart = 24;
        size_t dataStart = tableStart + size_t(offsetsCount) * 4;
        if (dataStart >= raw.size() || offsetsCount < 2) continue;

        uint32_t off0 = rdU32BE(raw.data() + tableStart);
        uint32_t off1 = rdU32BE(raw.data() + tableStart + 4);
        if (dataStart + off1 > raw.size() || off1 <= off0) continue;

        // Entry 0: frame delta stream
        const uint8_t* fstream = raw.data() + dataStart + off0;
        size_t flen = off1 - off0;
        if (flen < 20) continue;
        uint32_t numFrames = rdU32BE(fstream + 8);
        uint16_t spriteSize = rdU16BE(fstream + 14);
        uint16_t numChannels = rdU16BE(fstream + 16);
        if (spriteSize == 0) spriteSize = 48;
        if (numChannels > 6) lastChannel_ = std::min<int>(kMaxSprites, int(numChannels) - 6);

        size_t chBufSize = size_t(std::max<int>(numChannels, 64)) * spriteSize;
        std::vector<uint8_t> chBuf(chBufSize, 0);
        size_t pos = 20;
        scoreFrames_.resize(std::max<size_t>(numFrames + 1, 64));

        for (uint32_t f = 1; f <= numFrames && pos + 2 <= flen; ++f) {
            uint16_t frameSize = rdU16BE(fstream + pos);
            pos += 2;
            if (frameSize < 2 || pos + frameSize - 2 > flen) break;
            size_t frameEnd = pos + frameSize - 2;
            while (pos + 4 <= frameEnd) {
                uint16_t dLen = rdU16BE(fstream + pos);
                uint16_t dOff = rdU16BE(fstream + pos + 2);
                pos += 4;
                if (pos + dLen > frameEnd) break;
                if (size_t(dOff) + dLen <= chBuf.size()) {
                    std::memcpy(chBuf.data() + dOff, fstream + pos, dLen);
                }
                pos += dLen;
            }
            pos = frameEnd;

            ScoreFrame sf{};
            sf.frameNum = static_cast<int>(f);
            // In D6+ 48-byte notation: slots 0..5 are frame channels; slot 6+ are sprite channels 1..N
            int maxCh = std::min<int>(lastChannel_, static_cast<int>(chBuf.size() / spriteSize) - 6);
            for (int ch = 1; ch <= maxCh; ++ch) {
                const uint8_t* sp = chBuf.data() + size_t(ch + 5) * spriteSize;
                uint16_t clib = rdU16BE(sp + 4);
                uint16_t mnum = rdU16BE(sp + 6);
                if (mnum == 0) continue;
                ScoreFrameSprite sfs{};
                sfs.channel = ch;
                sfs.castLib = (clib > 0) ? clib : 1;
                sfs.memberNum = mnum;
                sfs.ink = sp[1] & 0x3F;
                sfs.hasStretch = (sp[1] & 0x80) != 0;
                sfs.foreColor = sp[2];
                sfs.backColor = sp[3];
                sfs.locV = rdI16BE(sp + 12);
                sfs.locH = rdI16BE(sp + 14);
                sfs.height = rdI16BE(sp + 16);
                sfs.width = rdI16BE(sp + 18);
                uint8_t blendByte = sp[21];
                sfs.blend = (blendByte == 0) ? 100 : std::clamp<int>(100 - (blendByte * 100) / 255, 0, 100);
                sfs.flipH = (sp[20] & 0x04) != 0;
                sfs.flipV = (sp[20] & 0x08) != 0;
                sf.sprites.push_back(sfs);
            }
            if (f < scoreFrames_.size()) scoreFrames_[f] = std::move(sf);
        }

        // Parse interval entries (44-byte span descriptor followed by 8-byte behavior script entry)
        for (uint32_t i = 2; i + 2 < offsetsCount; ++i) {
            uint32_t a0 = rdU32BE(raw.data() + tableStart + size_t(i) * 4);
            uint32_t a1 = rdU32BE(raw.data() + tableStart + size_t(i + 1) * 4);
            uint32_t b1 = rdU32BE(raw.data() + tableStart + size_t(i + 2) * 4);
            if (a1 <= a0 || dataStart + b1 > raw.size()) continue;
            size_t lenA = a1 - a0;
            size_t lenB = b1 - a1;
            if (lenA >= 44 && lenB >= 8) {
                const uint8_t* desc = raw.data() + dataStart + a0;
                const uint8_t* beh = raw.data() + dataStart + a1;
                uint32_t startF = rdU32BE(desc + 0);
                uint32_t endF = rdU32BE(desc + 4);
                uint32_t channel = rdU32BE(desc + 16);
                uint16_t bCastLib = rdU16BE(beh + 0);
                uint16_t bMember = rdU16BE(beh + 2);
                if (channel == 0 && bMember > 0) {
                    for (uint32_t f = startF; f <= endF && f < scoreFrames_.size(); ++f) {
                        scoreFrames_[f].scriptCastLib = bCastLib;
                        scoreFrames_[f].scriptMemberNum = bMember;
                    }
                }
            }
        }
    }
}

int DirectorEngine::labelToFrame(std::string_view label) const {
    auto it = labels_.find(toLowerAscii(label));
    return (it != labels_.end()) ? it->second : 0;
}

void DirectorEngine::goToFrame(int frameNum) {
    if (frameNum < 1) frameNum = 1;
    nextFrame_ = frameNum;
    frameChanged_ = true;
}

void DirectorEngine::goToLabel(std::string_view label) {
    int f = labelToFrame(label);
    if (f > 0) goToFrame(f);
}

void DirectorEngine::goToMarkerOffset(int delta) {
    std::vector<int> frames;
    frames.reserve(labels_.size());
    for (const auto& kv : labels_) frames.push_back(kv.second);
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    if (frames.empty()) {
        goToFrame(currentFrame_ + (delta > 0 ? 1 : 0));
        return;
    }
    if (delta > 0) {
        for (int f : frames) {
            if (f > currentFrame_) { goToFrame(f); return; }
        }
        goToFrame(frames.back());
    } else if (delta < 0) {
        for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
            if (*it < currentFrame_) { goToFrame(*it); return; }
        }
        goToFrame(frames.front());
    } else {
        int best = frames.front();
        for (int f : frames) if (f <= currentFrame_) best = f;
        goToFrame(best);
    }
}

SpriteState& DirectorEngine::sprite(int ch) {
    if (ch < 0 || ch > kMaxSprites) return sprites_[0];
    return sprites_[static_cast<size_t>(ch)];
}

const SpriteState& DirectorEngine::sprite(int ch) const {
    if (ch < 0 || ch > kMaxSprites) return sprites_[0];
    return sprites_[static_cast<size_t>(ch)];
}

LRect DirectorEngine::spriteRect(int ch) const {
    const SpriteState& sp = sprite(ch);
    if (sp.memberNum <= 0) return {sp.locH, sp.locV, sp.locH, sp.locV};
    double w = sp.width;
    double h = sp.height;
    double rx = 0.0, ry = 0.0;
    CastMember* cm = const_cast<AssetManager&>(assets_).findMember(sp.castLib, sp.memberNum);
    if (cm) {
        auto img = const_cast<AssetManager&>(assets_).getMemberImage(cm);
        double natW = img ? double(img->width) : double(cm->bmWidth);
        double natH = img ? double(img->height) : double(cm->bmHeight);
        if (!sp.hasCustomSize || w <= 0.0 || h <= 0.0) {
            w = natW;
            h = natH;
            rx = double(cm->regX);
            ry = double(cm->regY);
        } else if (natW > 0.0 && natH > 0.0) {
            rx = (double(cm->regX) / natW) * w;
            ry = (double(cm->regY) / natH) * h;
        }
    }
    return {sp.locH - rx, sp.locV - ry, sp.locH - rx + w, sp.locV - ry + h};
}

void DirectorEngine::applyScoreFrame(int frameNum) {
    if (frameNum < 1 || frameNum >= static_cast<int>(scoreFrames_.size())) return;
    const ScoreFrame& sf = scoreFrames_[static_cast<size_t>(frameNum)];
    if (sf.tempo > 0) tempo_ = sf.tempo;

    // Reset non-puppeted sprites not present in this score frame
    std::vector<bool> present(kMaxSprites + 1, false);
    for (const auto& sfs : sf.sprites) {
        if (sfs.channel < 1 || sfs.channel > kMaxSprites) continue;
        present[static_cast<size_t>(sfs.channel)] = true;
        SpriteState& sp = sprites_[static_cast<size_t>(sfs.channel)];
        if (sp.puppet) continue;
        sp.castLib = sfs.castLib;
        sp.memberNum = sfs.memberNum;
        sp.locH = sfs.locH;
        sp.locV = sfs.locV;
        sp.width = sfs.width;
        sp.height = sfs.height;
        sp.hasCustomSize = (sfs.hasStretch && sfs.width > 0 && sfs.height > 0);
        sp.blend = sfs.blend;
        sp.ink = sfs.ink;
        sp.flipH = sfs.flipH;
        sp.flipV = sfs.flipV;
        sp.visible = true;
    }
    for (int ch = 1; ch <= lastChannel_; ++ch) {
        SpriteState& sp = sprites_[static_cast<size_t>(ch)];
        if (!sp.puppet && !present[static_cast<size_t>(ch)]) {
            sp.memberNum = 0;
        }
    }
}

void DirectorEngine::startMovie() {
    currentFrame_ = 1;
    nextFrame_ = 0;
    frameChanged_ = false;
    applyScoreFrame(currentFrame_);
    vm_.invokeMovieHandler(Sym::k_preparemovie, nullptr, 0);
    if (frameChanged_ && nextFrame_ > 0) {
        currentFrame_ = nextFrame_;
        nextFrame_ = 0;
        frameChanged_ = false;
        applyScoreFrame(currentFrame_);
    }
    vm_.invokeMovieHandler(Sym::k_startmovie, nullptr, 0);
    if (frameChanged_ && nextFrame_ > 0) {
        currentFrame_ = nextFrame_;
        nextFrame_ = 0;
        frameChanged_ = false;
        applyScoreFrame(currentFrame_);
    }
}

void DirectorEngine::stepFrame(uint32_t dtMs) {
    (void)dtMs;
    ++frameCount_;

    // 1. prepareFrame
    vm_.invokeMovieHandler(Sym::k_prepareframe, nullptr, 0);
    sendAllSprites(Sym::k_prepareframe, nullptr, 0);

    // 2. enterFrame
    vm_.invokeMovieHandler(Sym::k_enterframe, nullptr, 0);
    sendAllSprites(Sym::k_enterframe, nullptr, 0);

    // 3. actorList stepFrame
    if (vm_.actorList().type == LVal::Type::List && vm_.actorList().listPtr) {
        auto copy = vm_.actorList().listPtr->items;
        for (const auto& item : copy) {
            if (item.type == LVal::Type::Instance && item.instPtr) {
                vm_.invokeInstanceHandler(item.instPtr, Sym::k_stepframe, nullptr, 0);
            }
        }
    }

    // 4. mouseWithin on hovered sprite
    if (hoveredSprite_ > 0) {
        sendSprite(hoveredSprite_, Sym::k_mousewithin, nullptr, 0);
    }

    // 5. exitFrame (stateful frame script instance + sprite behaviors + movie script)
    if (currentFrame_ >= 1 && currentFrame_ < static_cast<int>(scoreFrames_.size())) {
        const ScoreFrame& sf = scoreFrames_[static_cast<size_t>(currentFrame_)];
        if (sf.scriptCastLib != activeFrameScriptCl_ || sf.scriptMemberNum != activeFrameScriptMem_) {
            if (activeFrameScriptInst_) {
                vm_.invokeInstanceHandler(activeFrameScriptInst_, Sym::k_endsprite, nullptr, 0);
                activeFrameScriptInst_.reset();
            }
            activeFrameScriptCl_ = sf.scriptCastLib;
            activeFrameScriptMem_ = sf.scriptMemberNum;
            if (sf.scriptMemberNum > 0) {
                if (const LingoScriptDesc* sd = vm_.findScriptByCastMember(sf.scriptCastLib, sf.scriptMemberNum)) {
                    activeFrameScriptInst_ = vm_.instantiateScript(sd, nullptr, 0, false);
                    if (activeFrameScriptInst_) {
                        vm_.invokeInstanceHandler(activeFrameScriptInst_, Sym::k_beginsprite, nullptr, 0);
                    }
                }
            }
        }
        if (activeFrameScriptInst_) {
            vm_.invokeInstanceHandler(activeFrameScriptInst_, Sym::k_exitframe, nullptr, 0);
        }
    }
    sendAllSprites(Sym::k_exitframe, nullptr, 0);
    vm_.invokeMovieHandler(Sym::k_exitframe, nullptr, 0);
    applyRuntimeCheatsTick();

    // 6. Advance frame if `go` wasn't called
    if (frameChanged_ && nextFrame_ > 0) {
        currentFrame_ = nextFrame_;
        nextFrame_ = 0;
        frameChanged_ = false;
        applyScoreFrame(currentFrame_);
    } else if (currentFrame_ + 1 < static_cast<int>(scoreFrames_.size())) {
        ++currentFrame_;
        applyScoreFrame(currentFrame_);
    }
}

void DirectorEngine::sendSprite(int ch, uint32_t handlerSym, LVal* args, int argc) {
    if (ch < 1 || ch > kMaxSprites) return;
    auto& sp = sprites_[static_cast<size_t>(ch)];
    if (sp.scriptInstanceList.type != LVal::Type::List || !sp.scriptInstanceList.listPtr) return;
    auto behaviorsCopy = sp.scriptInstanceList.listPtr->items;
    for (const auto& b : behaviorsCopy) {
        if (b.type == LVal::Type::Instance && b.instPtr) {
            b.instPtr->spriteNum = ch;
            vm_.invokeInstanceHandler(b.instPtr, handlerSym, args, argc);
        }
    }
}

void DirectorEngine::sendAllSprites(uint32_t handlerSym, LVal* args, int argc) {
    for (int ch = 1; ch <= lastChannel_; ++ch) {
        auto& sl = sprites_[static_cast<size_t>(ch)].scriptInstanceList;
        if (sl.type == LVal::Type::List && sl.listPtr && !sl.listPtr->items.empty()) {
            sendSprite(ch, handlerSym, args, argc);
        }
    }
}

std::vector<int> DirectorEngine::collectDrawOrder() const {
    std::vector<int> active;
    active.reserve(128);
    for (int ch = 1; ch <= kMaxSprites; ++ch) {
        const SpriteState& sp = sprites_[static_cast<size_t>(ch)];
        if (!sp.active()) continue;
        if (hideCursor_) {
            CastMember* cm = const_cast<AssetManager&>(assets_).findMember(sp.castLib, sp.memberNum);
            if (cm && cm->name.rfind("cursor_", 0) == 0) continue;
        }
        active.push_back(ch);
    }
    std::stable_sort(active.begin(), active.end(), [this](int a, int b) {
        const auto& sa = sprites_[static_cast<size_t>(a)];
        const auto& sb = sprites_[static_cast<size_t>(b)];
        int za = sa.locZ ? sa.locZ : sa.channel;
        int zb = sb.locZ ? sb.locZ : sb.channel;
        return za < zb;
    });
    return active;
}

namespace {

bool isUiTouchSlopMode(const std::string& mode) {
    return mode == "options" || mode == "menu" || mode == "pause" || mode == "login" ||
           mode == "career" || mode == "endless" || mode == "help" || mode == "hiscore" ||
           mode == "quit" || mode == "startlevel" || mode == "endlevel" || mode == "endless_shop";
}

double rectDistSq(const LRect& r, double x, double y) {
    double dx = 0.0;
    if (x < r.left) dx = r.left - x;
    else if (x > r.right) dx = x - r.right;
    double dy = 0.0;
    if (y < r.top) dy = r.top - y;
    else if (y > r.bottom) dy = y - r.bottom;
    return dx * dx + dy * dy;
}

} // namespace

bool DirectorEngine::isSpriteListenerActive(int ch) const {
    if (ch < 1 || ch > kMaxSprites) return false;
    const SpriteState& sp = sprites_[static_cast<size_t>(ch)];
    if (sp.scriptInstanceList.type != LVal::Type::List || !sp.scriptInstanceList.listPtr ||
        sp.scriptInstanceList.listPtr->items.empty()) {
        return false;
    }
    auto& vm = const_cast<DirectorVM&>(vm_);
    uint32_t symML = vm.internSymbol("mouseListeners");
    uint32_t symCB = vm.internSymbol("callbacks");
    uint32_t symPaused = vm.internSymbol("paused");
    for (const auto& bhv : sp.scriptInstanceList.listPtr->items) {
        if (bhv.type != LVal::Type::Instance || !bhv.instPtr) continue;
        LVal ml = vm.getSelfProp(bhv.instPtr.get(), symML);
        if (ml.type != LVal::Type::List || !ml.listPtr) {
            return true; // direct sprite behavior (not a node2d_leaf wrapper)
        }
        for (const auto& listener : ml.listPtr->items) {
            if (listener.type != LVal::Type::Instance || !listener.instPtr) continue;
            if (vm.getSelfProp(listener.instPtr.get(), symPaused).isTruthy()) continue;
            LVal cbs = vm.getSelfProp(listener.instPtr.get(), symCB);
            if (cbs.type == LVal::Type::PropList && cbs.propListPtr) {
                for (const auto& kv : cbs.propListPtr->entries) {
                    if (!kv.second.isVoid()) return true;
                }
            }
        }
    }
    return false;
}

void DirectorEngine::ensureOptionsMusicResumed() {
    if (currentModeName() != "options") return;
    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal sg = vm_.getObjProp(mgrs, vm_.internSymbol("savegame"));
    LVal opts = vm_.getObjProp(sg, vm_.internSymbol("options"));
    if (!vm_.getObjProp(opts, vm_.internSymbol("music")).isTruthy()) return;
    if (vm_.getObjProp(g, vm_.internSymbol("musicIsPlaying")).isTruthy() || audio_.isBusy(1)) return;

    LVal mm = vm_.getObjProp(mgrs, vm_.internSymbol("mode"));
    LVal cmode = vm_.getObjProp(mm, vm_.internSymbol("currentMode"));
    std::string lastMode = vm_.getObjProp(cmode, vm_.internSymbol("lastMode")).toString(&vm_);
    if (lastMode == "menu") {
        LVal track = LVal::makeString("music_intro");
        vm_.invokeMovieHandler(vm_.internSymbol("SndMusicStart"), &track, 1);
    }
}

int DirectorEngine::hitTestSprite(int x, int y) const {
    // In Macromedia Director, sprites with visible == true and blend == 0 still receive
    // mouse events (Diner Dash uses blend=0 mouserect sprites for chair/table drop targets).
    std::vector<int> candidates;
    candidates.reserve(64);
    for (int ch = 1; ch <= kMaxSprites; ++ch) {
        const SpriteState& sp = sprites_[static_cast<size_t>(ch)];
        if (sp.memberNum <= 0 || !sp.visible) continue;
        if (sp.scriptInstanceList.type != LVal::Type::List || !sp.scriptInstanceList.listPtr ||
            sp.scriptInstanceList.listPtr->items.empty()) continue;
        candidates.push_back(ch);
    }
    std::stable_sort(candidates.begin(), candidates.end(), [this](int a, int b) {
        const auto& sa = sprites_[static_cast<size_t>(a)];
        const auto& sb = sprites_[static_cast<size_t>(b)];
        int za = sa.locZ ? sa.locZ : sa.channel;
        int zb = sb.locZ ? sb.locZ : sb.channel;
        return za < zb;
    });

    std::string mode = currentModeName();
    bool inOptions = (mode == "options");

    // Pass 1: exact hit-test (highest locZ first). In Options, skip disabled toggle halves
    // so pressing on the already-selected ON/OFF state doesn't block nearby taps or swipes.
    for (auto it = candidates.rbegin(); it != candidates.rend(); ++it) {
        int ch = *it;
        if (inOptions && !isSpriteListenerActive(ch)) continue;
        const SpriteState& sp = sprites_[static_cast<size_t>(ch)];
        LRect r = spriteRect(ch);
        if (x < r.left || x >= r.right || y < r.top || y >= r.bottom) continue;
        // Director only does pixel-alpha hit-testing on Matte ink (8); Copy (0), Mask (9),
        // and Background Transparent (36) hit-test on their full bounding rectangle.
        if (sp.ink == 8) {
            CastMember* cm = const_cast<AssetManager&>(assets_).findMember(sp.castLib, sp.memberNum);
            if (cm) {
                auto img = const_cast<AssetManager&>(assets_).getMemberImageForInk(cm, sp.ink);
                if (img && img->useAlpha && img->width > 0 && img->height > 0 && r.width() > 0 && r.height() > 0) {
                    int ix = std::clamp(int(((x - r.left) / r.width()) * img->width), 0, img->width - 1);
                    int iy = std::clamp(int(((y - r.top) / r.height()) * img->height), 0, img->height - 1);
                    uint8_t a = img->rgba[static_cast<size_t>(iy * img->width + ix) * 4 + 3];
                    if (a < 16) continue;
                }
            }
        }
        return ch;
    }

    // Pass 2: touch-slop expansion for small UI buttons (e.g. 44x22 / 50x22 Options ON/OFF)
    // in non-gameplay modes, choosing the nearest enabled button with zero cross-row overlap.
    if (isUiTouchSlopMode(mode)) {
        constexpr double kPadX = 12.0;
        constexpr double kPadY = 9.0;
        int bestCh = 0;
        double bestDistSq = 1e18;
        int bestZ = -1000000000;
        for (int ch : candidates) {
            if (!isSpriteListenerActive(ch)) continue;
            LRect r = spriteRect(ch);
            if (r.width() <= 0.0 || r.height() <= 0.0) continue;
            if (r.width() >= 64.0 && r.height() >= 48.0) continue;
            if (x < r.left - kPadX || x >= r.right + kPadX ||
                y < r.top - kPadY || y >= r.bottom + kPadY) {
                continue;
            }
            double d2 = rectDistSq(r, static_cast<double>(x), static_cast<double>(y));
            const auto& sp = sprites_[static_cast<size_t>(ch)];
            int z = sp.locZ ? sp.locZ : sp.channel;
            if (bestCh == 0 || d2 < bestDistSq - 1e-6 || (std::abs(d2 - bestDistSq) <= 1e-6 && z > bestZ)) {
                bestCh = ch;
                bestDistSq = d2;
                bestZ = z;
            }
        }
        if (bestCh > 0) return bestCh;
    }
    return 0;
}

void DirectorEngine::updateHover(int x, int y) {
    int hit = hitTestSprite(x, y);
    if (hit != hoveredSprite_) {
        if (vm_.verboseLog) {
            std::fprintf(stderr, "[Mouse] hover (%d,%d): %d -> %d\n", x, y, hoveredSprite_, hit);
        }
        if (hoveredSprite_ > 0) sendSprite(hoveredSprite_, Sym::k_mouseleave, nullptr, 0);
        hoveredSprite_ = hit;
        if (hoveredSprite_ > 0) sendSprite(hoveredSprite_, Sym::k_mouseenter, nullptr, 0);
    }
}

void DirectorEngine::onMouseMove(int x, int y) {
    mouseX_ = std::clamp(x, 0, kStageW - 1);
    mouseY_ = std::clamp(y, 0, kStageH - 1);
    updateHover(mouseX_, mouseY_);
}

void DirectorEngine::onMouseButton(int button, bool down, int x, int y) {
    mouseX_ = std::clamp(x, 0, kStageW - 1);
    mouseY_ = std::clamp(y, 0, kStageH - 1);
    updateHover(mouseX_, mouseY_);
    if (vm_.verboseLog) {
        std::fprintf(stderr, "[Mouse] btn=%d down=%d at (%d,%d) hovered=%d pressed=%d\n",
                     button, down ? 1 : 0, mouseX_, mouseY_, hoveredSprite_, pressedSprite_);
    }

    if (button == 0) {
        mouseDown_ = down;
        if (down) {
            pressedSprite_ = hoveredSprite_;
            if (pressedSprite_ > 0) sendSprite(pressedSprite_, Sym::k_mousedown, nullptr, 0);
            vm_.invokeMovieHandler(Sym::k_mousedown, nullptr, 0);
        } else {
            std::string mode = currentModeName();
            if (pressedSprite_ > 0) {
                if (pressedSprite_ == hoveredSprite_) {
                    sendSprite(pressedSprite_, Sym::k_mouseup, nullptr, 0);
                } else {
                    // Forgiving touch-release slop: small finger-lift drift (<= 24 stage px)
                    // off a button should still complete the tap unless released on another button.
                    constexpr double kReleaseSlop = 24.0;
                    bool releasedOnOtherActive = (hoveredSprite_ > 0 && isSpriteListenerActive(hoveredSprite_));
                    double d2 = rectDistSq(spriteRect(pressedSprite_), static_cast<double>(mouseX_), static_cast<double>(mouseY_));
                    if (!isDraggingParty() && !releasedOnOtherActive && d2 <= kReleaseSlop * kReleaseSlop) {
                        sendSprite(pressedSprite_, Sym::k_mouseup, nullptr, 0);
                    } else {
                        sendSprite(pressedSprite_, Sym::k_mouseupoutside, nullptr, 0);
                        if (mode == "options" && releasedOnOtherActive) {
                            sendSprite(hoveredSprite_, Sym::k_mousedown, nullptr, 0);
                            sendSprite(hoveredSprite_, Sym::k_mouseup, nullptr, 0);
                        }
                    }
                }
            } else if (hoveredSprite_ > 0) {
                if (mode == "options" && isSpriteListenerActive(hoveredSprite_)) {
                    // Support sliding from the active/disabled side or label onto the enabled toggle.
                    sendSprite(hoveredSprite_, Sym::k_mousedown, nullptr, 0);
                    sendSprite(hoveredSprite_, Sym::k_mouseup, nullptr, 0);
                } else {
                    sendSprite(hoveredSprite_, Sym::k_mouseup, nullptr, 0);
                }
            }
            pressedSprite_ = 0;
            vm_.invokeMovieHandler(Sym::k_mouseup, nullptr, 0);
            ensureOptionsMusicResumed();
        }
    } else if (button == 1) {
        rightMouseDown_ = down;
        if (down) {
            if (hoveredSprite_ > 0) sendSprite(hoveredSprite_, Sym::k_rightmousedown, nullptr, 0);
            vm_.invokeMovieHandler(Sym::k_rightmousedown, nullptr, 0);
        } else {
            if (hoveredSprite_ > 0) sendSprite(hoveredSprite_, Sym::k_rightmouseup, nullptr, 0);
            vm_.invokeMovieHandler(Sym::k_rightmouseup, nullptr, 0);
        }
    }
}

void DirectorEngine::onKey(int keyCode, int charCode, bool down) {
    lastKeyCode_ = keyCode;
    if (charCode > 0 && charCode < 128) lastKeyChar_.assign(1, static_cast<char>(charCode));
    else if (keyCode == 51 || keyCode == 8) lastKeyChar_.assign(1, '\b');
    else if (keyCode == 36 || keyCode == 13) lastKeyChar_.assign(1, '\r');
    else lastKeyChar_.clear();

    if (down) {
        sendAllSprites(Sym::k_keydown, nullptr, 0);
        vm_.invokeMovieHandler(Sym::k_keydown, nullptr, 0);
    } else {
        sendAllSprites(Sym::k_keyup, nullptr, 0);
        vm_.invokeMovieHandler(Sym::k_keyup, nullptr, 0);
    }
}

bool DirectorEngine::isTextInputLikelyActive() const {
    auto& vm = const_cast<DirectorVM&>(vm_);
    LVal g = vm.getGlobal(vm.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return false;
    LVal mgrs = vm.getObjProp(g, vm.internSymbol("managers"));
    LVal mm = vm.getObjProp(mgrs, vm.internSymbol("mode"));
    LVal cmode = vm.getObjProp(mm, vm.internSymbol("currentMode"));
    if (cmode.type != LVal::Type::Instance) return false;
    LVal editing = vm.getObjProp(cmode, vm.internSymbol("editing"));
    return editing.isTruthy();
}

std::string DirectorEngine::currentModeName() const {
    auto& vm = const_cast<DirectorVM&>(vm_);
    LVal g = vm.getGlobal(vm.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return "";
    LVal mgrs = vm.getObjProp(g, vm.internSymbol("managers"));
    LVal mm = vm.getObjProp(mgrs, vm.internSymbol("mode"));
    LVal cmode = vm.getObjProp(mm, vm.internSymbol("currentMode"));
    if (cmode.type != LVal::Type::Instance) return "";
    return vm.getObjProp(cmode, Sym::k_name).toString(&vm);
}

bool DirectorEngine::isDraggingParty() const {
    auto& vm = const_cast<DirectorVM&>(vm_);
    LVal g = vm.getGlobal(vm.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return false;
    LVal mgrs = vm.getObjProp(g, vm.internSymbol("managers"));
    LVal gm = vm.getObjProp(mgrs, vm.internSymbol("game"));
    if (gm.type != LVal::Type::Instance) return false;
    LVal rm = vm.getObjProp(gm, vm.internSymbol("room"));
    LVal di = vm.getObjProp(rm, vm.internSymbol("dragicon"));
    if (di.type != LVal::Type::Instance) return false;
    return vm.getObjProp(di, vm.internSymbol("dragging")).isTruthy();
}

void DirectorEngine::cancelFloQueue() {
    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal gm = vm_.getObjProp(mgrs, vm_.internSymbol("game"));
    LVal rm = vm_.getObjProp(gm, vm_.internSymbol("room"));
    LVal w = vm_.getObjProp(rm, vm_.internSymbol("waiter"));
    if (w.type == LVal::Type::Instance && w.instPtr) {
        vm_.invokeInstanceHandler(w.instPtr, vm_.internSymbol("stopMoving"), nullptr, 0);
    }
}

void DirectorEngine::triggerPause() {
    std::string mode = currentModeName();
    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal mm = vm_.getObjProp(mgrs, vm_.internSymbol("mode"));
    if (mm.type != LVal::Type::Instance || !mm.instPtr) return;
    if (mode == "play") {
        LVal arg = LVal::makeSym(vm_.internSymbol("pause"));
        vm_.invokeInstanceHandler(mm.instPtr, vm_.internSymbol("setMode"), &arg, 1);
    } else if (mode == "pause") {
        LVal cmode = vm_.getObjProp(mm, vm_.internSymbol("currentMode"));
        if (cmode.type == LVal::Type::Instance && cmode.instPtr) {
            LVal arg = LVal::makeSym(vm_.internSymbol("play"));
            vm_.invokeInstanceHandler(cmode.instPtr, vm_.internSymbol("clickButton"), &arg, 1);
        }
    }
}

void DirectorEngine::setCheatMode(bool enabled) {
    cheatMode_ = enabled;
    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal cfg = vm_.getObjProp(mgrs, vm_.internSymbol("config"));
    LVal overall = vm_.getObjProp(cfg, vm_.internSymbol("overall"));
    if (overall.type == LVal::Type::PropList) {
        vm_.setObjProp(overall, vm_.internSymbol("cheat"), LVal::makeInt(enabled ? 1 : 0));
    }
    LVal gm = vm_.getObjProp(mgrs, vm_.internSymbol("game"));
    if (gm.type == LVal::Type::Instance) {
        LVal iface = vm_.getObjProp(gm, vm_.internSymbol("interface_node"));
        if (iface.type == LVal::Type::Instance && iface.instPtr) {
            LVal key = LVal::makeString("skipLevel");
            LVal skipNode = vm_.invokeInstanceHandler(iface.instPtr, Sym::k_getat, &key, 1);
            if (skipNode.type == LVal::Type::Instance && skipNode.instPtr) {
                LVal vis = LVal::makeInt(enabled ? 1 : 0);
                vm_.invokeInstanceHandler(skipNode.instPtr, vm_.internSymbol("setVisible"), &vis, 1);
            }
        }
    }
}

void DirectorEngine::cheatWinLevel() {
    if (currentModeName() != "play") return;
    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal gm = vm_.getObjProp(mgrs, vm_.internSymbol("game"));
    if (gm.type == LVal::Type::Instance && gm.instPtr) {
        vm_.invokeInstanceHandler(gm.instPtr, vm_.internSymbol("winLevel"), nullptr, 0);
    }
}

void DirectorEngine::cheatUnlockAll() {
    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal mm = vm_.getObjProp(mgrs, vm_.internSymbol("mode"));
    if (currentModeName() == "career" && mm.type == LVal::Type::Instance) {
        LVal cmode = vm_.getObjProp(mm, vm_.internSymbol("currentMode"));
        if (cmode.type == LVal::Type::Instance && cmode.instPtr) {
            vm_.invokeInstanceHandler(cmode.instPtr, vm_.internSymbol("unlockAll"), nullptr, 0);
            return;
        }
    }
    LVal sg = vm_.getObjProp(mgrs, vm_.internSymbol("savegame"));
    if (sg.type == LVal::Type::Instance && sg.instPtr) {
        vm_.invokeInstanceHandler(sg.instPtr, vm_.internSymbol("unlockAll"), nullptr, 0);
    }
}

void DirectorEngine::setTurboFlo(bool enabled) {
    turboFlo_ = enabled;
    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal gm = vm_.getObjProp(mgrs, vm_.internSymbol("game"));
    LVal rm = vm_.getObjProp(gm, vm_.internSymbol("room"));
    LVal w = vm_.getObjProp(rm, vm_.internSymbol("waiter"));
    if (w.type != LVal::Type::Instance || !w.instPtr) return;
    if (enabled) {
        LVal cfg = vm_.getObjProp(mgrs, vm_.internSymbol("config"));
        LVal overall = vm_.getObjProp(cfg, vm_.internSymbol("overall"));
        int baseSpd = vm_.getObjProp(overall, vm_.internSymbol("waiterSpeedMS")).toInt();
        if (baseSpd <= 0) baseSpd = 120;
        LVal fast = LVal::makeInt(std::max(40, baseSpd / 2));
        vm_.invokeInstanceHandler(w.instPtr, vm_.internSymbol("setSpeed"), &fast, 1);
    } else {
        vm_.invokeInstanceHandler(w.instPtr, vm_.internSymbol("resetSpeed"), nullptr, 0);
    }
}

void DirectorEngine::setDoubleScore(bool enabled) {
    doubleScore_ = enabled;
    if (enabled && currentModeName() == "play") {
        LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
        if (g.type == LVal::Type::Instance) {
            LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
            LVal gm = vm_.getObjProp(mgrs, vm_.internSymbol("game"));
            if (gm.type == LVal::Type::Instance) {
                lastLevelScore_ = vm_.getObjProp(gm, vm_.internSymbol("levelScore")).toInt();
                return;
            }
        }
    }
    lastLevelScore_ = 0;
}

void DirectorEngine::applyRuntimeCheatsTick() {
    if (currentModeName() != "play") {
        lastLevelScore_ = 0;
        return;
    }
    if (!freezePatience_ && !turboFlo_ && !instantCook_ && !doubleScore_) {
        lastLevelScore_ = -1;
        return;
    }

    LVal g = vm_.getGlobal(vm_.internSymbol("glob"));
    if (g.type != LVal::Type::Instance) return;
    LVal mgrs = vm_.getObjProp(g, vm_.internSymbol("managers"));
    LVal gm = vm_.getObjProp(mgrs, vm_.internSymbol("game"));
    LVal rm = vm_.getObjProp(gm, vm_.internSymbol("room"));
    if (rm.type != LVal::Type::Instance) return;

    if (turboFlo_) {
        LVal w = vm_.getObjProp(rm, vm_.internSymbol("waiter"));
        if (w.type == LVal::Type::Instance && w.instPtr) {
            LVal cfg = vm_.getObjProp(mgrs, vm_.internSymbol("config"));
            LVal overall = vm_.getObjProp(cfg, vm_.internSymbol("overall"));
            int baseSpd = vm_.getObjProp(overall, vm_.internSymbol("waiterSpeedMS")).toInt();
            if (baseSpd <= 0) baseSpd = 120;
            int targetSpd = std::max(40, baseSpd / 2);
            int curSpd = vm_.getObjProp(w, vm_.internSymbol("speed")).toInt();
            if (curSpd > targetSpd) {
                LVal fast = LVal::makeInt(targetSpd);
                vm_.invokeInstanceHandler(w.instPtr, vm_.internSymbol("setSpeed"), &fast, 1);
            }
        }
    }

    if (freezePatience_) {
        auto resetGroupMood = [&](const LVal& sg) {
            if (sg.type != LVal::Type::Instance) return;
            LVal mt = vm_.getObjProp(sg, vm_.internSymbol("moodTimer"));
            if (mt.type == LVal::Type::Instance && mt.instPtr) {
                LVal period = vm_.getObjProp(mt, vm_.internSymbol("period"));
                if (!period.isVoid() && period.toFloat() > 0.0) {
                    vm_.setSelfProp(mt.instPtr.get(), vm_.internSymbol("timeleft"), period);
                }
            }
        };
        LVal tbls = vm_.getObjProp(rm, vm_.internSymbol("tables"));
        if (tbls.type == LVal::Type::List && tbls.listPtr) {
            for (const auto& t : tbls.listPtr->items) {
                resetGroupMood(vm_.getObjProp(t, vm_.internSymbol("sitterGroup")));
            }
        }
        LVal wg = vm_.getObjProp(gm, vm_.internSymbol("waitingGroups"));
        if (wg.type == LVal::Type::List && wg.listPtr) {
            for (const auto& sg : wg.listPtr->items) resetGroupMood(sg);
        }
    }

    if (instantCook_) {
        LVal kitchen = vm_.getObjProp(rm, vm_.internSymbol("kitchen"));
        if (kitchen.type == LVal::Type::Instance) {
            LVal timers = vm_.getObjProp(kitchen, vm_.internSymbol("timers"));
            uint32_t tlSym = vm_.internSymbol("timeleft");
            auto fastTimer = [&](const LVal& tm) {
                if (tm.type == LVal::Type::Instance && tm.instPtr) {
                    double tl = vm_.getObjProp(tm, tlSym).toFloat();
                    if (tl > 250.0) {
                        vm_.setSelfProp(tm.instPtr.get(), tlSym, LVal::makeInt(250));
                    }
                }
            };
            if (timers.type == LVal::Type::PropList && timers.propListPtr) {
                for (const auto& kv : timers.propListPtr->entries) fastTimer(kv.second);
            } else if (timers.type == LVal::Type::List && timers.listPtr) {
                for (const auto& item : timers.listPtr->items) fastTimer(item);
            }
        }
    }

    if (doubleScore_ && gm.type == LVal::Type::Instance && gm.instPtr) {
        int curScore = vm_.getObjProp(gm, vm_.internSymbol("levelScore")).toInt();
        if (lastLevelScore_ < 0 || curScore < lastLevelScore_) {
            lastLevelScore_ = curScore;
        } else if (curScore > lastLevelScore_) {
            int prev = lastLevelScore_;
            int delta = curScore - prev;
            int doubled = curScore + delta;
            LVal scoreArg = LVal::makeInt(doubled);
            vm_.invokeInstanceHandler(gm.instPtr, vm_.internSymbol("setLevelScore"), &scoreArg, 1);
            LVal prevArg = LVal::makeInt(prev);
            vm_.invokeInstanceHandler(gm.instPtr, vm_.internSymbol("showTipProgress"), &prevArg, 1);
            lastLevelScore_ = doubled;
        }
    }
}

} // namespace dd
