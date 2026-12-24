#include "lingo_vm.h"
#include "afterburner_loader.h"
#include "audio_mixer.h"
#include "lval.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

using namespace dd;

static void testChunks() {
    std::string s = "alpha beta gamma\rdelta,epsilon,zeta\rline3";
    assert(extractLingoChunk(s, ',', 0, 0, 0, 0, 0, 0, 1, 0) == "alpha beta gamma");
    assert(extractLingoChunk(s, ',', 0, 0, 2, 0, 0, 0, 1, 0) == "beta");
    assert(extractLingoChunk(s, ',', 0, 0, 0, 0, 2, 0, 2, 0) == "epsilon");
    assert(extractLingoChunk(s, ',', 1, 3, 0, 0, 0, 0, 3, 0) == "lin");

    std::string m = "1234567";
    mutateLingoChunk(m, ',', Sym::k_char, 2, 2, ",", 1); // before char 2
    assert(m == "1,234567");
    mutateLingoChunk(m, ',', Sym::k_char, 3, 4, "XX", 0); // replace chars 3..4
    assert(m == "1,XX4567");
}

static void testValueParser() {
    DirectorVM vm;
    LVal v = vm.parseValueLiteral("[#cheat: 0, \"minChain\": 2, #pos: point(10, 20), #list: [1, 2, 3]]");
    assert(v.type == LVal::Type::PropList);
    assert(v.propListPtr->entries.size() == 4);
    assert(vm.getObjProp(v, vm.internSymbol("cheat")).toInt() == 0);
    assert(vm.getObjProp(v, vm.internSymbol("minChain")).toInt() == 2);
    LVal pt = vm.getObjProp(v, vm.internSymbol("pos"));
    assert(pt.type == LVal::Type::Point && pt.pt.h == 10.0 && pt.pt.v == 20.0);
    LVal ls = vm.getObjProp(v, vm.internSymbol("list"));
    assert(ls.type == LVal::Type::List && ls.listPtr->items.size() == 3);
    assert(ls.listPtr->items[2].toInt() == 3);
}

static void testImaging() {
    ImageBuffer dst(16, 16, 32);
    dst.fill(0, 0, 0, 255);
    ImageBuffer src(4, 4, 32);
    src.fill(200, 100, 50, 255);
    dst.copyPixels(src, {2, 2, 6, 6}, {0, 0, 4, 4});
    uint32_t px = dst.getPixel(3, 3);
    assert(((px >> 16) & 0xFF) == 200);
    assert(((px >> 8) & 0xFF) == 100);
    assert((px & 0xFF) == 50);
}

static void testAudioMixerQueue() {
    AudioMixer mixer;
    mixer.init(false);
    std::vector<int16_t> tone(1024, 10000);
    SoundQueueItem it{};
    it.pcm = tone.data();
    it.frameCount = tone.size();
    it.sampleRate = 44100;
    it.channels = 1;
    it.loopCount = 1;

    mixer.queue(1, it);
    assert(mixer.getStatus(1) == 2); // queued
    mixer.playQueued(1);
    assert(mixer.getStatus(1) == 3); // playing

    std::vector<int16_t> out(512 * 2, 0);
    mixer.mixFrames(out.data(), 512);
    assert(out[0] > 5000);
    mixer.stop(1);
    assert(mixer.getStatus(1) == 0);
}

static void testChainedPropListSetProp() {
    DirectorVM vm;
    LVal inner = LVal::makePropList();
    inner.propListPtr->entries.emplace_back(LVal::makeSym(vm.internSymbol("poploc")), LVal::makePoint(300, 100));
    LVal outer = LVal::makePropList();
    outer.propListPtr->entries.emplace_back(LVal::makeSym(vm.internSymbol("Args")), inner);

    // Simulate Lingo: outer.setProp(#Args, #poploc, point(-300, -100))
    LingoStack st;
    st.push(outer);
    st.push(LVal::makeSym(vm.internSymbol("Args")));
    st.push(LVal::makeSym(vm.internSymbol("poploc")));
    st.push(LVal::makePoint(-300, -100));
    st.pushArgList(4, false);
    vm.callObj(nullptr, nullptr, Sym::k_setprop, st.pop());

    LVal gotInner = vm.getObjProp(outer, vm.internSymbol("Args"));
    assert(gotInner.type == LVal::Type::PropList);
    LVal gotLoc = vm.getObjProp(gotInner, vm.internSymbol("poploc"));
    assert(gotLoc.type == LVal::Type::Point);
    assert(gotLoc.pt.h == -300.0 && gotLoc.pt.v == -100.0);
}

static void testPropListDeleteOneByValue() {
    DirectorVM vm;
    LVal pl = LVal::makePropList();
    LVal k1 = LVal::makeSym(vm.internSymbol("table1"));
    LVal k2 = LVal::makeSym(vm.internSymbol("table2"));
    LVal v1 = LVal::makeString("spotA");
    LVal v2 = LVal::makeString("spotB");
    pl.propListPtr->entries.emplace_back(k1, v1);
    pl.propListPtr->entries.emplace_back(k2, v2);

    // propList.getOne(val) returns matching key; getPos(val) returns 1-based index
    {
        LingoStack st;
        st.push(pl);
        st.push(v2);
        st.pushArgList(2, true);
        LVal gotKey = vm.callObj(nullptr, nullptr, Sym::k_getone, st.pop());
        assert(vm.opEq(gotKey, k2));
    }
    {
        LingoStack st;
        st.push(pl);
        st.push(v2);
        st.pushArgList(2, true);
        LVal gotPos = vm.callObj(nullptr, nullptr, Sym::k_getpos, st.pop());
        assert(gotPos.toInt() == 2);
    }

    // propList.deleteOne(val) must delete by VALUE (like kitchen.fullSpots.deleteOne(foodspot))
    {
        LingoStack st;
        st.push(pl);
        st.push(v1);
        st.pushArgList(2, true);
        LVal ok = vm.callObj(nullptr, nullptr, Sym::k_deleteone, st.pop());
        assert(ok.toInt() == 1);
        assert(pl.propListPtr->entries.size() == 1);
        assert(vm.opEq(pl.propListPtr->entries[0].first, k2));
    }

    // propList.deleteProp(key) deletes by KEY
    {
        LingoStack st;
        st.push(pl);
        st.push(k2);
        st.pushArgList(2, true);
        LVal ok = vm.callObj(nullptr, nullptr, Sym::k_deleteprop, st.pop());
        assert(ok.toInt() == 1);
        assert(pl.propListPtr->entries.empty());
    }
}

static void testSoundPlaylistEmptyLeadingEntry() {
    AudioMixer mixer;
    mixer.init(false);
    std::vector<int16_t> tone(1024, 12000);
    SoundQueueItem emptyItem{}; // simulates Director SndMusicFill's leading [:] entry
    SoundQueueItem validItem{};
    validItem.pcm = tone.data();
    validItem.frameCount = tone.size();
    validItem.sampleRate = 44100;
    validItem.channels = 1;
    validItem.loopCount = 1;

    mixer.setPlayList(1, {emptyItem, validItem});
    mixer.playQueued(1);
    assert(mixer.getStatus(1) == 3); // must skip emptyItem and play validItem

    std::vector<int16_t> out(256 * 2, 0);
    mixer.mixFrames(out.data(), 256);
    assert(out[0] > 5000);
    mixer.clearPlayList(1);
    mixer.stop(1);
    assert(mixer.getStatus(1) == 0);
}

static void testStringCharToNum() {
    DirectorVM vm;
    LVal s1 = LVal::makeString("[music_c1,music_c2]");
    assert(vm.getObjProp(s1, vm.internSymbol("chartonum")).toInt() == 91); // '['
    LVal s2 = LVal::makeString("");
    assert(vm.getObjProp(s2, vm.internSymbol("chartonum")).toInt() == 0);
}

static void testTextRenderVersionMonotonic() {
    AssetManager assets;
    CastMember cm{};
    cm.castType = 15;
    cm.textStyle.boxWidth = 150;
    cm.textStyle.boxHeight = 33;
    cm.textStyle.fontSize = 18;
    cm.text = "0";
    assets.renderTextMember(&cm);
    assert(cm.image != nullptr);
    uint64_t v1 = cm.image->version;
    int w1 = cm.image->width, h1 = cm.image->height;

    cm.text = "450";
    assets.renderTextMember(&cm);
    uint64_t v2 = cm.image->version;
    assert(cm.image->width == w1 && cm.image->height == h1);
    assert(v2 > v1);

    cm.text = "900";
    assets.renderTextMember(&cm);
    assert(cm.image->version > v2);
}

static void testGaplessQueueTransition() {
    AudioMixer mixer;
    mixer.init(false);
    // Two back-to-back 16kHz buffers with constant amplitude (simulates 2 SWA music bars)
    std::vector<int16_t> barA(160, 10000); // 10 ms at 16kHz -> ~441 frames at 44.1kHz
    std::vector<int16_t> barB(160, 12000);
    SoundQueueItem itA{}, itB{};
    itA.pcm = barA.data(); itA.frameCount = barA.size(); itA.sampleRate = 16000; itA.channels = 1; itA.loopCount = 1;
    itB.pcm = barB.data(); itB.frameCount = barB.size(); itB.sampleRate = 16000; itB.channels = 1; itB.loopCount = 1;

    mixer.setPlayList(1, {itA, itB});
    mixer.playQueued(1);
    std::vector<int16_t> out(800 * 2, 0); // spans cleanly across the ~441-frame boundary
    mixer.mixFrames(out.data(), 800);
    for (uint32_t f = 0; f < 800; ++f) {
        assert(out[f * 2] >= 9900 && out[f * 2] <= 12100);
        assert(out[f * 2 + 1] == out[f * 2]);
    }
}

static void testAudioPauseResume() {
    AudioMixer mixer;
    mixer.init(false);
    std::vector<int16_t> tone(2048, 9000);
    SoundQueueItem it{};
    it.pcm = tone.data(); it.frameCount = tone.size(); it.sampleRate = 44100; it.channels = 1; it.loopCount = 0;
    mixer.play(1, it);

    mixer.setPaused(true);
    std::vector<int16_t> muted(128 * 2, 123);
    mixer.mixFrames(muted.data(), 128);
    assert(muted[0] == 0 && muted[255] == 0);

    mixer.setPaused(false);
    std::vector<int16_t> resumed(128 * 2, 0);
    mixer.mixFrames(resumed.data(), 128);
    assert(resumed[0] > 8000);
}

int main() {
    testChunks();
    testValueParser();
    testImaging();
    testAudioMixerQueue();
    testChainedPropListSetProp();
    testPropListDeleteOneByValue();
    testSoundPlaylistEmptyLeadingEntry();
    testStringCharToNum();
    testTextRenderVersionMonotonic();
    testGaplessQueueTransition();
    testAudioPauseResume();
    std::printf("All runtime_unit_tests passed!\n");
    return 0;
}
