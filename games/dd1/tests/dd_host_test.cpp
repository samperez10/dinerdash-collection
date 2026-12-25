#include "renderer.h"
#include "score_stage.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace dd;

static bool readFileBytes(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    auto sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

int main(int argc, char** argv) {
    std::string gameDir = "game";
    std::string saveDir = "work/host_save";
    std::string dumpPng;
    std::string dumpDir;
    int frames = 120;
    bool verbose = false;
    bool playtest = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) gameDir = argv[++i];
        else if (std::strcmp(argv[i], "--save-dir") == 0 && i + 1 < argc) saveDir = argv[++i];
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--dump-png") == 0 && i + 1 < argc) dumpPng = argv[++i];
        else if (std::strcmp(argv[i], "--dump-dir") == 0 && i + 1 < argc) dumpDir = argv[++i];
        else if (std::strcmp(argv[i], "--verbose") == 0) verbose = true;
        else if (std::strcmp(argv[i], "--playtest") == 0) playtest = true;
    }

    auto reader = [&](const std::string& rel, std::vector<uint8_t>& out) -> bool {
        return readFileBytes((std::filesystem::path(gameDir) / rel).string(), out);
    };

    DirectorEngine eng;
    eng.vm().verboseLog = verbose;
    eng.vm().setVirtualMs(0);

    if (!eng.init(reader, saveDir, false)) {
        std::fprintf(stderr, "ERROR: Failed to initialize DirectorEngine from %s\n", gameDir.c_str());
        return 1;
    }

    std::printf("Initialized Diner Dash DirectorEngine: %d castLibs, frame labels: load=%d play=%d\n",
                eng.assets().castLibCount(), eng.labelToFrame("load"), eng.labelToFrame("play"));

    // Verify SWA MP3 decode on at least one sound in sfx cast
    if (CastLib* sfxCl = eng.assets().getCastLibByName("sfx")) {
        int decodedSounds = 0;
        for (size_t i = 1; i < sfxCl->members.size(); ++i) {
            auto* m = sfxCl->members[i].get();
            if (m && m->castType == 6) {
                if (eng.assets().ensureSoundDecoded(m)) ++decodedSounds;
                if (decodedSounds >= 3) break;
            }
        }
        std::printf("Verified SWA MP3 decoding on %d sound members\n", decodedSounds);
    }

    eng.startMovie();
    if (verbose) eng.vm().setGlobal(eng.vm().internSymbol("debug"), LVal::makeInt(1));
    SoftRenderer renderer;

    if (!dumpDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(dumpDir, ec);
    }

    auto getCurrentModeName = [&]() -> std::string {
        LVal g = eng.vm().getGlobal(eng.vm().internSymbol("glob"));
        LVal mgrs = eng.vm().getObjProp(g, eng.vm().internSymbol("managers"));
        LVal mm = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("mode"));
        LVal cmode = eng.vm().getObjProp(mm, eng.vm().internSymbol("currentMode"));
        return eng.vm().getObjProp(cmode, Sym::k_name).toString(&eng.vm());
    };

    auto printOnscreen = [&](const char* label) {
        auto order = eng.collectDrawOrder();
        std::printf("--- %s [mode=%s, scoreFrame=%d, active=%zu] ---\n",
                    label, getCurrentModeName().c_str(), eng.currentFrame(), order.size());
        for (int ch : order) {
            const auto& sp = eng.sprite(ch);
            if (sp.locH <= -1000 || sp.locV <= -1000) continue;
            CastMember* cm = eng.assets().findMember(sp.castLib, sp.memberNum);
            LRect r = eng.spriteRect(ch);
            if (r.right <= 0 || r.left >= 800 || r.bottom <= 0 || r.top >= 600) continue;
            std::printf("  ch=%3d z=%7d cl=%2d mem=%3d (%-26s) loc=(%.0f,%.0f) rect=(%.0f,%.0f,%.0f,%.0f) blend=%d ink=%d bhv=%d\n",
                        ch, sp.locZ, sp.castLib, sp.memberNum, cm ? cm->name.c_str() : "?",
                        sp.locH, sp.locV, r.left, r.top, r.right, r.bottom, sp.blend, sp.ink,
                        (sp.scriptInstanceList.type == LVal::Type::List && sp.scriptInstanceList.listPtr)
                            ? static_cast<int>(sp.scriptInstanceList.listPtr->items.size()) : 0);
        }
    };

    auto stepN = [&](int n) {
        for (int k = 0; k < n; ++k) {
            eng.vm().advanceVirtualMs(33);
            eng.stepFrame(33);
        }
    };

    auto clickAt = [&](int x, int y) {
        eng.onMouseMove(x, y);
        stepN(2);
        eng.onMouseButton(0, true, x, y);
        stepN(2);
        eng.onMouseButton(0, false, x, y);
        stepN(10);
    };

    auto findOnscreenMemberCenter = [&](const char* substr, int& outX, int& outY) -> bool {
        auto order = eng.collectDrawOrder();
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            int ch = *it;
            const auto& sp = eng.sprite(ch);
            if (sp.locH <= -1000 || sp.locV <= -1000) continue;
            CastMember* cm = eng.assets().findMember(sp.castLib, sp.memberNum);
            if (!cm) continue;
            if (cm->name.find(substr) != std::string::npos) {
                LRect r = eng.spriteRect(ch);
                outX = static_cast<int>((r.left + r.right) * 0.5);
                outY = static_cast<int>((r.top + r.bottom) * 0.5);
                return true;
            }
        }
        return false;
    };

    if (playtest) {
        std::string ptDir = dumpDir.empty() ? "work/playtest" : dumpDir;
        std::error_code ec;
        std::filesystem::create_directories(ptDir, ec);

        auto fail = [&](const char* msg) -> int {
            std::fprintf(stderr, "PLAYTEST ASSERTION FAILED: %s\n", msg);
            return 1;
        };

        auto hasOnscreenMember = [&](const char* substr) -> bool {
            int x = 0, y = 0;
            return findOnscreenMemberCenter(substr, x, y);
        };

        // 1. Boot through splashes -> Main Menu (verifying unstretched shockwave splash along the way)
        stepN(200);
        {
            auto order = eng.collectDrawOrder();
            for (int ch : order) {
                const auto& sp = eng.sprite(ch);
                CastMember* cm = eng.assets().findMember(sp.castLib, sp.memberNum);
                if (cm && cm->name == "shockwave") {
                    LRect r = eng.spriteRect(ch);
                    if (r.width() >= 750.0 || r.height() >= 400.0) {
                        return fail("shockwave splash stretched instead of natural bitmap dimensions");
                    }
                    renderer.render(eng);
                    renderer.savePng((std::filesystem::path(ptDir) / "00_shockwave_splash.png").string());
                }
            }
        }
        stepN(160);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "01_main_menu.png").string());
        printOnscreen("01_main_menu");
        if (getCurrentModeName() != "menu") return fail("Did not reach main menu");
        if (renderer.nonBlackPixelCount() < 400000) return fail("Main menu frame mostly black");
        if (!hasOnscreenMember("button_career")) return fail("Missing button_career on main menu");

        // Verify SWA gapless trimming (exact durations + immediate downbeat) & menu background music
        {
            LVal mC1 = LVal::makeMemberRef(0, 0, "music_c1");
            int durC1 = eng.vm().getObjProp(mC1, eng.vm().internSymbol("duration")).toInt();
            LVal mH1 = LVal::makeMemberRef(0, 0, "music_h1");
            int durH1 = eng.vm().getObjProp(mH1, eng.vm().internSymbol("duration")).toInt();
            if (durC1 != 6000) return fail("member(\"music_c1\").duration != 6000ms (SWA padding not trimmed)");
            if (durH1 != 5647) return fail("member(\"music_h1\").duration != 5647ms (SWA padding not trimmed)");

            // Verify music_c2 starts immediately on the downbeat (first 16 samples already non-silent)
            CastMember* c2 = eng.assets().findMemberByName("music_c2");
            if (!c2 || !eng.assets().ensureSoundDecoded(c2)) return fail("Could not decode music_c2");
            int earlyPeak = 0;
            for (size_t i = 0; i < std::min<size_t>(64, c2->sound.pcm.size()); ++i) {
                earlyPeak = std::max(earlyPeak, std::abs(int(c2->sound.pcm[i])));
            }
            if (earlyPeak < 500) return fail("music_c2 still has leading MP3 silence after SWA trim");

            // Verify help_CREDITS_PAGE ignores stale ALFA chunk (bmFlags & 0x20 -> useAlpha == false, all alpha == 255)
            CastMember* cred = eng.assets().findMemberByName("help_CREDITS_PAGE");
            if (!cred) return fail("Could not find help_CREDITS_PAGE");
            auto credImg = eng.assets().getMemberImage(cred);
            if (!credImg || credImg->useAlpha) return fail("help_CREDITS_PAGE unexpectedly enabled useAlpha (stale ALFA)");
            for (size_t i = 3; i < credImg->rgba.size(); i += 4) {
                if (credImg->rgba[i] != 255) return fail("help_CREDITS_PAGE has transparent holes in alpha channel");
            }

            if (eng.audio().getStatus(1) != 3) return fail("Menu background music channel 1 is not playing (status != 3)");
            int vol = eng.audio().getVolume(1);
            std::vector<int16_t> pcm(8192 * 2, 0);
            eng.audio().mixFrames(pcm.data(), 8192);
            int peak = 0;
            for (int16_t s : pcm) peak = std::max(peak, std::abs(int(s)));
            std::printf("Menu background music check: ch1 status=3, vol=%d, c1=%dms h1=%dms c2_earlyPeak=%d peak=%d\n",
                        vol, durC1, durH1, earlyPeak, peak);
            if (vol < 50) return fail("Menu background music volume unexpectedly low");
            if (peak < 50) return fail("Menu background music mixed PCM is silent");
        }

        // Verify hideCursor removes cursor_* sprites from render draw order
        eng.setHideCursor(true);
        if (hasOnscreenMember("cursor_")) return fail("setHideCursor(true) did not hide cursor sprite");
        eng.setHideCursor(false);

        // 1b. Open OPTIONS modal and verify touch-friendly Music & SFX controls:
        //   - Off-center tap (8 px above 22px rect) toggles Music OFF
        //   - Tap with 14 px vertical finger-lift drift toggles Music ON & immediately resumes music
        //   - Swipe starting on disabled ON and releasing on enabled OFF toggles Music OFF, and swipe back restores ON
        //   - SFX OFF/ON toggles cleanly and OK returns to Main Menu
        {
            int ox = 0, oy = 0;
            if (!findOnscreenMemberCenter("button_options", ox, oy)) {
                return fail("Missing button_options on main menu");
            }
            clickAt(ox, oy);
            stepN(20);
            if (getCurrentModeName() != "options") return fail("Clicking button_options did not enter options mode");
            renderer.render(eng);
            renderer.savePng((std::filesystem::path(ptDir) / "01b_options.png").string());

            // Verify Ink 9 (Mask) does NOT falsely mask 32-bit RGBA Options labels/toggles
            // with adjacent 32-bit/text members (sfx_lbl, fs_lbl, opt_on_hilite, opt_off).
            for (const char* mname : {"sfx_lbl", "fs_lbl", "opt_on_hilite", "opt_off", "opt_on", "opt_off_hilite"}) {
                CastMember* om = eng.assets().findMemberByName(mname);
                if (!om) return fail("Missing Options bitmap member");
                auto img = eng.assets().getMemberImageForInk(om, 9);
                if (!img || !img->useAlpha) return fail("Options 32-bit member lost alpha under Ink 9");
                int opaque = 0, transparent = 0;
                for (size_t i = 3; i < img->rgba.size(); i += 4) {
                    if (img->rgba[i] >= 128) ++opaque;
                    else if (img->rgba[i] < 16) ++transparent;
                }
                if (opaque < 25 || transparent < 25) {
                    std::fprintf(stderr, "Bad Ink 9 alpha on %s: opaque=%d transparent=%d\n", mname, opaque, transparent);
                    return fail("Options member corrupted by false Ink 9 external mask");
                }
            }

            auto getOptInt = [&](const char* key) -> int {
                LVal g = eng.vm().getGlobal(eng.vm().internSymbol("glob"));
                LVal mgrs = eng.vm().getObjProp(g, eng.vm().internSymbol("managers"));
                LVal sg = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("savegame"));
                LVal opts = eng.vm().getObjProp(sg, eng.vm().internSymbol("options"));
                return eng.vm().getObjProp(opts, eng.vm().internSymbol(key)).toInt();
            };
            auto isMusicPlaying = [&]() -> bool {
                LVal g = eng.vm().getGlobal(eng.vm().internSymbol("glob"));
                return eng.vm().getObjProp(g, eng.vm().internSymbol("musicIsPlaying")).isTruthy();
            };

            if (getOptInt("music") != 1) return fail("Expected options.music == 1 initially");

            // Off-center tap 8px above music_off rect (481..531, 274..296) -> y=266
            clickAt(506, 266);
            stepN(10);
            if (getOptInt("music") != 0) return fail("Off-center touch above music_off did not toggle music OFF");
            if (isMusicPlaying()) return fail("Music still marked playing after toggling OFF");

            // Tap on music_on (424..468, 274..296) with 14px downward finger-lift drift (y=285 -> y=299)
            eng.onMouseButton(0, true, 446, 285);
            stepN(2);
            eng.onMouseMove(446, 299);
            stepN(1);
            eng.onMouseButton(0, false, 446, 299);
            stepN(10);
            if (getOptInt("music") != 1) return fail("Finger-lift drift tap on music_on did not toggle music ON");
            if (!isMusicPlaying() || eng.audio().getStatus(1) != 3) {
                return fail("Toggling music ON inside Options did not immediately resume menu music");
            }

            // Swipe from active/disabled music_on (446, 285) -> enabled music_off (506, 285)
            eng.onMouseButton(0, true, 446, 285);
            stepN(2);
            eng.onMouseMove(506, 285);
            stepN(2);
            eng.onMouseButton(0, false, 506, 285);
            stepN(10);
            if (getOptInt("music") != 0) return fail("Swipe from music_on -> music_off did not toggle music OFF");

            // Swipe back from music_off (506, 285) -> music_on (446, 285)
            eng.onMouseButton(0, true, 506, 285);
            stepN(2);
            eng.onMouseMove(446, 285);
            stepN(2);
            eng.onMouseButton(0, false, 446, 285);
            stepN(10);
            if (getOptInt("music") != 1 || !isMusicPlaying()) {
                return fail("Swipe back from music_off -> music_on did not restore music ON + playback");
            }

            // Off-center tap on sfx_off (481..531, 314..336) at y=342 (+6px below), then back ON
            clickAt(506, 342);
            stepN(8);
            if (getOptInt("sfx") != 0) return fail("Off-center tap below sfx_off did not toggle SFX OFF");
            clickAt(446, 325);
            stepN(8);
            if (getOptInt("sfx") != 1) return fail("Tap on sfx_on did not toggle SFX ON");

            // Close Options via OK button
            int okx = 0, oky = 0;
            if (!findOnscreenMemberCenter("opt_ok", okx, oky)) return fail("Missing opt_ok in Options modal");
            clickAt(okx, oky);
            stepN(20);
            if (getCurrentModeName() != "menu") return fail("Clicking OK in Options did not return to main menu");
            std::printf("Options touch test passed (off-center tap, lift-drift tap, swipe ON<->OFF, instant music resume, SFX toggle)\n");
        }

        // 2. Click "FLO'S CAREER" (button_career)
        int bx = 211, by = 200;
        findOnscreenMemberCenter("button_career", bx, by);
        std::printf("Clicking button_career at (%d, %d)\n", bx, by);
        clickAt(bx, by);
        stepN(30);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "02_select_profile.png").string());
        printOnscreen("02_select_profile");

        // 3. If on login screen (fresh save), create profile "FLO" & verify IME active signal + save persistence
        if (getCurrentModeName() == "login") {
            if (eng.isTextInputLikelyActive()) return fail("IME active before clicking [New Player]");
            clickAt(387, 125);
            stepN(20);
            if (!eng.isTextInputLikelyActive()) return fail("IME not active after clicking [New Player]");
            renderer.render(eng);
            renderer.savePng((std::filesystem::path(ptDir) / "03_new_player_prompt.png").string());

            for (char c : std::string("FLO")) {
                eng.onKey(0, c, true);
                stepN(2);
                eng.onKey(0, c, false);
                stepN(2);
            }
            stepN(5);

            int ox = 573, oy = 125;
            findOnscreenMemberCenter("ok", ox, oy);
            clickAt(ox, oy);
            stepN(30);
            if (eng.isTextInputLikelyActive()) return fail("IME still active after confirming profile");
            renderer.render(eng);
            renderer.savePng((std::filesystem::path(ptDir) / "04_profile_created.png").string());

            int px = 620, py = 531;
            if (!findOnscreenMemberCenter("play", px, py)) return fail("Missing PLAY button on login screen");
            clickAt(px, py);
            stepN(35);
        }

        // 4. Career Map -> Intro Comic (3 panels) -> Level 1 Briefing -> Active Level 1 Gameplay
        if (getCurrentModeName() != "career") return fail("Did not reach career map");
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "05_career_map.png").string());
        printOnscreen("05_career_map");

        auto clickPattern = [&](const std::vector<const char*>& pats) -> bool {
            int cx = 0, cy = 0;
            for (const char* pat : pats) {
                if (findOnscreenMemberCenter(pat, cx, cy)) {
                    clickAt(cx, cy);
                    stepN(35);
                    return true;
                }
            }
            return false;
        };

        if (!clickPattern({"button_new_game", "button_play"})) return fail("Could not start new career game");
        for (int p = 0; p < 5 && getCurrentModeName() == "comic"; ++p) {
            char fn[64];
            std::snprintf(fn, sizeof(fn), "06_comic_%d.png", p + 1);
            renderer.render(eng);
            renderer.savePng((std::filesystem::path(ptDir) / fn).string());
            if (!clickPattern({"help_arrow", "arrow", "next", "skip"})) return fail("Could not advance comic panel");
        }
        if (getCurrentModeName() != "startLevel") return fail("Did not reach Level 1 briefing");
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "09_level1_briefing.png").string());
        if (!clickPattern({"play", "button_play", "ok"})) return fail("Could not start Level 1 from briefing");
        stepN(60);
        if (getCurrentModeName() != "play") return fail("Did not enter active Level 1 play mode");

        // Verify gameplay background music (music_game_*) is actively playing with non-zero PCM
        {
            if (eng.audio().getStatus(1) != 3) return fail("Gameplay background music channel 1 is not playing (status != 3)");
            int vol = eng.audio().getVolume(1);
            std::vector<int16_t> pcm(8192 * 2, 0);
            eng.audio().mixFrames(pcm.data(), 8192);
            int peak = 0;
            for (int16_t s : pcm) peak = std::max(peak, std::abs(int(s)));
            std::printf("Gameplay background music check: ch1 status=3, vol=%d, peak=%d\n", vol, peak);
            if (vol < 50) return fail("Gameplay background music volume unexpectedly low");
            if (peak < 50) return fail("Gameplay background music mixed PCM is silent");
        }

        CastMember* scoreMember = eng.assets().findMemberByName("interface_score_txt");
        if (!scoreMember) return fail("Could not find interface_score_txt member");
        renderer.render(eng);
        uint64_t scoreVerBefore = scoreMember->image ? scoreMember->image->version : 0;
        std::string scoreTextBefore = scoreMember->text;
        renderer.savePng((std::filesystem::path(ptDir) / "10_level1_start.png").string());
        if (!hasOnscreenMember("tutorial_1")) return fail("Missing tutorial_1 on Level 1 start");

        auto dragFromTo = [&](int x0, int y0, int x1, int y1) {
            eng.onMouseMove(x0, y0);
            stepN(2);
            eng.onMouseButton(0, true, x0, y0);
            stepN(2);
            for (int k = 1; k <= 8; ++k) {
                int mx = x0 + ((x1 - x0) * k) / 8;
                int my = y0 + ((y1 - y0) * k) / 8;
                eng.onMouseMove(mx, my);
                stepN(1);
            }
            eng.onMouseButton(0, false, x1, y1);
            stepN(10);
        };

        // 5. Drag party from doorway to Table 2 chair -> seat party
        dragFromTo(30, 483, 555, 285);
        stepN(40);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "11_seated.png").string());
        if (!hasOnscreenMember("chair_red")) return fail("Party did not seat on Table 2 (no chair_red)");
        if (!hasOnscreenMember("girl_state_reading")) return fail("Seated customers not reading menus");
        if (!hasOnscreenMember("tutorial_3")) return fail("Tutorial did not advance to tutorial_3");

        // 6. Wait for menu decision -> ready to order
        stepN(240);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "12_ready_to_order.png").string());
        if (!hasOnscreenMember("girl_state_callwaiter")) return fail("Customers did not raise hands to order");
        if (!hasOnscreenMember("tutorial_4")) return fail("Tutorial did not advance to tutorial_4");

        // 7. Click Table 2 -> Flo pathfinds via A* and picks up ticket
        clickAt(593, 281);
        stepN(45);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "13_order_taken.png").string());
        if (!hasOnscreenMember("ticket_payload")) return fail("Flo did not pick up order ticket");
        if (!hasOnscreenMember("tutorial_5")) return fail("Tutorial did not advance to tutorial_5");

        // 8. Click Ticket Station -> Flo returns and drops ticket off, chef starts cooking
        clickAt(302, 128);
        stepN(60);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "14_chef_cooking.png").string());
        if (hasOnscreenMember("ticket_payload")) return fail("Flo did not drop off order ticket");
        if (!hasOnscreenMember("tutorial_6")) return fail("Tutorial did not advance to tutorial_6 (chef cooking)");

        // Verify interface_score_txt updated AND monotonically incremented ImageBuffer::version for GLES2 upload
        {
            uint64_t scoreVerAfter = scoreMember->image ? scoreMember->image->version : 0;
            std::printf("Score text: \"%s\" (v%llu) -> \"%s\" (v%llu)\n",
                        scoreTextBefore.c_str(), (unsigned long long)scoreVerBefore,
                        scoreMember->text.c_str(), (unsigned long long)scoreVerAfter);
            if (scoreMember->text == scoreTextBefore) return fail("Score text did not update after taking order");
            if (scoreVerAfter <= scoreVerBefore) return fail("interface_score_txt ImageBuffer::version did not increment for GLES2 re-upload");
        }

        // Wait for chef to finish cooking, pick up Plate 2 from counter, and verify kitchen.fullSpots is cleanly cleared!
        stepN(210);
        int fx = 0, fy = 0;
        if (!findOnscreenMemberCenter("tablenum_2", fx, fy) && !findOnscreenMemberCenter("food_", fx, fy)) {
            return fail("Chef did not place Plate 2 on counter");
        }
        clickAt(fx, fy);
        stepN(50);
        {
            LVal g = eng.vm().getGlobal(eng.vm().internSymbol("glob"));
            LVal mgrs = eng.vm().getObjProp(g, eng.vm().internSymbol("managers"));
            LVal rm = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("room"));
            LVal kitchen = eng.vm().getObjProp(rm, eng.vm().internSymbol("kitchen"));
            LVal fullSpots = eng.vm().getObjProp(kitchen, eng.vm().internSymbol("fullSpots"));
            int fullCnt = eng.vm().getObjProp(fullSpots, Sym::k_count).toInt();
            std::printf("After counter pickup: kitchen.fullSpots.count = %d\n", fullCnt);
            if (fullCnt != 0) return fail("kitchen.fullSpots retained stale entry after food pickup (PropList::deleteOne bug)");
        }

        // 9. Verify runtime controls (instantCook, doubleScore, mute, cancelFloQueue, turboFlo, freezePatience, cheatMode, cheatWinLevel)
        // and confirm the end-of-level "Thank You" receipt completes its full tally & shows Continue/NEXT!
        {
            LVal g = eng.vm().getGlobal(eng.vm().internSymbol("glob"));
            LVal mgrs = eng.vm().getObjProp(g, eng.vm().internSymbol("managers"));
            LVal gm = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("game"));
            int scoreBefore = eng.vm().getObjProp(gm, eng.vm().internSymbol("levelScore")).toInt();
            eng.setDoubleScore(true);
            eng.setInstantCook(true);
            stepN(2);
            LVal pts = LVal::makeInt(100);
            eng.vm().invokeInstanceHandler(gm.instPtr, eng.vm().internSymbol("addPoints"), &pts, 1);
            stepN(2);
            int scoreAfter = eng.vm().getObjProp(gm, eng.vm().internSymbol("levelScore")).toInt();
            std::printf("DD1 2x Score check: %d + 100 -> %d (delta=%d)\n",
                        scoreBefore, scoreAfter, scoreAfter - scoreBefore);
            if (scoreAfter - scoreBefore != 200) {
                return fail("DD1 2x Score & Tips cheat did not double points");
            }
            eng.audio().setMuted(true);
            int16_t muteBuf[512] = {};
            eng.audio().mixFrames(muteBuf, 256);
            for (int i = 0; i < 512; ++i) {
                if (muteBuf[i] != 0) return fail("DD1 AudioMixer::setMuted(true) did not silence output");
            }
            eng.audio().setMuted(false);
        }
        eng.setTurboFlo(true);
        eng.setFreezePatience(true);
        eng.cancelFloQueue();
        eng.setCheatMode(true);
        eng.cheatWinLevel();
        stepN(210);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "15_endlevel_receipt.png").string());
        printOnscreen("15_endlevel_receipt");
        if (getCurrentModeName() != "endlevel") return fail("cheatWinLevel did not enter endlevel mode");

        int nx = 0, ny = 0;
        if (!findOnscreenMemberCenter("continue", nx, ny) && !findOnscreenMemberCenter("next", nx, ny)) {
            return fail("End-of-level receipt stuck: Continue/Next button never appeared");
        }
        std::printf("Clicking end-of-level Continue button at (%d, %d)\n", nx, ny);
        clickAt(nx, ny);
        stepN(180);
        renderer.render(eng);
        renderer.savePng((std::filesystem::path(ptDir) / "16_after_endlevel.png").string());
        printOnscreen("16_after_endlevel");
        if (getCurrentModeName() == "endlevel") return fail("Clicking Continue did not leave endlevel receipt");

        // Verify cheatUnlockAll works cleanly without crashing
        eng.cheatUnlockAll();
        stepN(10);

        if (!std::filesystem::exists(std::filesystem::path(saveDir) / "lunchprefs.pref")) {
            return fail("Profile save file lunchprefs.pref was not persisted");
        }

        std::printf("PLAYTEST PASSED: splash -> menu -> profile(IME+save) -> career -> comic -> Level 1 -> seat -> order -> chef -> endlevel receipt tally -> Level 1-2!\n");
        return 0;
    }

    int totalFrames = frames;
    int lastScoreF = -1;
    for (int f = 1; f <= totalFrames; ++f) {
        eng.vm().advanceVirtualMs(33); // ~30 fps virtual time
        eng.stepFrame(33);

        if (verbose && eng.currentFrame() != lastScoreF) {
            lastScoreF = eng.currentFrame();
            LVal g = eng.vm().getGlobal(eng.vm().internSymbol("glob"));
            LVal initd = eng.vm().getObjProp(g, eng.vm().internSymbol("initialized"));
            LVal mgrs = eng.vm().getObjProp(g, eng.vm().internSymbol("managers"));
            LVal sg = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("savegame"));
            LVal exp = eng.vm().getObjProp(sg, eng.vm().internSymbol("expired"));
            LVal unl = eng.vm().getObjProp(sg, eng.vm().internSymbol("unlocked"));
            std::printf("  [f=%3d ms=%llu] scoreFrame -> %d (glob.init=%d sg.expired=%d sg.unlocked=%d)\n",
                        f, (unsigned long long)eng.vm().nowMs(), lastScoreF, initd.toInt(), exp.toInt(), unl.toInt());
        }

        if (f == 1 || f == 30 || f == 60 || f == 120 || f == totalFrames) {
            auto drawOrder = eng.collectDrawOrder();
            renderer.render(eng);
            uint32_t nonBlack = renderer.nonBlackPixelCount();
            std::printf("Frame %4d: scoreFrame=%d activeSprites=%zu nonBlackPx=%u\n",
                        f, eng.currentFrame(), drawOrder.size(), nonBlack);
            if (!dumpDir.empty()) {
                char fn[64];
                std::snprintf(fn, sizeof(fn), "frame_%04d.png", f);
                renderer.savePng((std::filesystem::path(dumpDir) / fn).string());
            }
        }
    }

    renderer.render(eng);
    uint32_t finalNonBlack = renderer.nonBlackPixelCount();
    if (!dumpPng.empty()) {
        renderer.savePng(dumpPng);
        std::printf("Saved final frame PNG -> %s (nonBlackPx=%u)\n", dumpPng.c_str(), finalNonBlack);
    }

    // Print summary of ONSCREEN active sprites on final frame
    auto finalOrder = eng.collectDrawOrder();
    int onscreen = 0;
    for (int ch : finalOrder) {
        const auto& sp = eng.sprite(ch);
        if (sp.locH > -1000 && sp.locV > -1000) ++onscreen;
    }
    std::printf("Final frame active sprites (%zu total, %d onscreen):\n", finalOrder.size(), onscreen);
    for (int ch : finalOrder) {
        const auto& sp = eng.sprite(ch);
        if (sp.locH <= -1000 || sp.locV <= -1000) continue;
        CastMember* cm = eng.assets().findMember(sp.castLib, sp.memberNum);
        LRect r = eng.spriteRect(ch);
        std::printf("  ch=%3d z=%7d cl=%2d mem=%3d (%-26s) loc=(%.0f,%.0f) rect=(%.0f,%.0f,%.0f,%.0f) blend=%d ink=%d\n",
                    ch, sp.locZ, sp.castLib, sp.memberNum, cm ? cm->name.c_str() : "?",
                    sp.locH, sp.locV, r.left, r.top, r.right, r.bottom, sp.blend, sp.ink);
    }
    if (finalOrder.empty()) {
        LVal g = eng.vm().getGlobal(eng.vm().internSymbol("glob"));
        LVal nd = eng.vm().getObjProp(g, eng.vm().internSymbol("nodeData"));
        LVal mgrs = eng.vm().getObjProp(g, eng.vm().internSymbol("managers"));
        LVal mm = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("mode"));
        LVal cmode = eng.vm().getObjProp(mm, eng.vm().internSymbol("currentMode"));
        LVal sm = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("sprite"));
        LVal spList = eng.vm().getObjProp(sm, eng.vm().internSymbol("sprites"));
        int puppeted = 0, withMem = 0;
        for (int ch = 1; ch <= DirectorEngine::kMaxSprites; ++ch) {
            const auto& sp = eng.sprite(ch);
            if (sp.puppet) ++puppeted;
            if (sp.memberNum > 0) ++withMem;
        }
        LVal mnode = eng.vm().getObjProp(cmode, eng.vm().internSymbol("node"));
        LVal mch = eng.vm().getObjProp(mnode, eng.vm().internSymbol("children"));
        LVal memb = eng.vm().getObjProp(mnode, eng.vm().internSymbol("embodied"));
        LVal nmg = eng.vm().getObjProp(mgrs, eng.vm().internSymbol("node"));
        LVal ngroups = eng.vm().getObjProp(nmg, eng.vm().internSymbol("groups"));
        std::printf("  [diag] nodeData=%d currentMode=%s spritePool=%d puppeted=%d withMem=%d mnode.type=%d mnode.emb=%d mnode.children=%d ngroups=%d\n",
                    eng.vm().getObjProp(nd, Sym::k_count).toInt(),
                    eng.vm().getObjProp(cmode, Sym::k_name).toString(&eng.vm()).c_str(),
                    eng.vm().getObjProp(spList, Sym::k_count).toInt(),
                    puppeted, withMem, (int)mnode.type, memb.toInt(),
                    eng.vm().getObjProp(mch, Sym::k_count).toInt(),
                    eng.vm().getObjProp(ngroups, Sym::k_count).toInt());
        int shown = 0;
        for (int ch = 1; ch <= DirectorEngine::kMaxSprites && shown < 10; ++ch) {
            const auto& sp = eng.sprite(ch);
            if (sp.memberNum != 0) {
                std::printf("    non-zero mem ch=%d cl=%d mem=%d vis=%d blend=%d loc=(%.0f,%.0f)\n",
                            ch, sp.castLib, sp.memberNum, sp.visible ? 1 : 0, sp.blend, sp.locH, sp.locV);
                ++shown;
            }
        }
    }

    return 0;
}
