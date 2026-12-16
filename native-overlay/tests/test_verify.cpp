#include <windows.h>
#include <d3d11.h>
#include <d2d1_1.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <tuple>
#include <algorithm>
#include <atomic>
#include <thread>
#include "../src/game_sync.h"
#include "../src/ui_strings.h"
#include "../src/json_mini.h"
#include <sstream>
#include "../src/app_state.h"
#include "../src/input_controller.h"
#include "../src/native_map_cam.h"
#include "../src/overlay_style.h"
#include "../src/tile_manager.h"
#include "../src/ui_renderer.h"

#define CHECK(expr) do { \
    if (!(expr)) { \
        std::fprintf(stderr, "[FAIL] Line %d: %s\n", __LINE__, #expr); \
        return 1; \
    } \
} while (0)

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

#ifdef LEONIDA_ASSETS_DIR
    std::filesystem::path assetsDir = std::filesystem::u8path(LEONIDA_ASSETS_DIR);
#else
    std::filesystem::path assetsDir = std::filesystem::current_path() / "assets";
#endif
    if (argc > 1 && argv[1] && argv[1][0]) {
        assetsDir = std::filesystem::u8path(argv[1]);
    }
    std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / "leonidanativemap_test.ini";

    // 1. Config INI, ui_language & sync_delay_ms round-trip tests (pure KB/M, no gamepad)
    lmap::Config cfg;
    cfg.parseKeys();
    CHECK(cfg.menuKey == 'N');
    CHECK(cfg.overlayToggleKey == 'O');
    CHECK(cfg.quickCollectKey == 'C');
    CHECK(cfg.quickTeleportKey == 'G');
    CHECK(cfg.quickSourceKey == VK_TAB);
    CHECK(cfg.syncMinusKey == VK_OEM_4 && cfg.syncPlusKey == VK_OEM_6);
    CHECK(lmap::Config::parseKeyName("Insert", 0) == VK_INSERT);
    CHECK(lmap::Config::parseKeyName("INS", 0) == VK_INSERT);
    CHECK(lmap::Config::parseKeyName("Numpad0", 0) == VK_NUMPAD0);
    CHECK(lmap::Config::parseKeyName("NUMPAD9", 0) == VK_NUMPAD9);
    CHECK(lmap::Config::parseKeyName("[", 0) == VK_OEM_4);
    CHECK(lmap::Config::parseKeyName("]", 0) == VK_OEM_6);
    CHECK(lmap::Config::parseKeyName("OEM_4", 0) == VK_OEM_4);
    CHECK(lmap::Config::parseKeyName("OEM_6", 0) == VK_OEM_6);
    CHECK(lmap::Config::parseKeyName("none", 'X') == 0);
    CHECK(cfg.syncDelayMs == 40);
    CHECK(cfg.minimapOverlay && cfg.minimapMaxIcons == 10 && cfg.minimapBlips == 0);
    cfg.syncDelayMs = 55;
    {
        CHECK(cfg.showTracker && cfg.trackerCorner == 1);
        lmap::Config tracker = cfg;
        tracker.showTracker = false;
        tracker.trackerCorner = 3;
        CHECK(tracker.trackerX < 0.0f && tracker.trackerY < 0.0f);
        tracker.trackerX = 1830.5f;
        tracker.trackerY = 212.0f;
        CHECK(tracker.save(tmpIni));
        lmap::Config savedTracker;
        CHECK(savedTracker.load(tmpIni));
        CHECK(!savedTracker.showTracker && savedTracker.trackerCorner == 3);
        CHECK(savedTracker.trackerX == 1830.5f && savedTracker.trackerY == 212.0f);
    }
    for (const char* lang : {"en", "zh", "fr", "es", "pt-BR"}) {
        cfg.uiLanguage = lang;
        CHECK(cfg.save(tmpIni));
        lmap::Config saved;
        saved.uiLanguage = std::string(lang) == "en" ? "zh" : "en";
        CHECK(saved.load(tmpIni));
        CHECK(saved.menuKey == 'N');
        CHECK(saved.syncDelayMs == 55);
        CHECK(saved.uiLanguage == lang);
    }
    {
        // Older values of the setting are still understood
        const std::pair<const char*, const char*> legacy[] = {
            {"english", "en"}, {"french", "fr"}, {"chinese", "zh"}, {"cn", "zh"}, {"FR", "fr"}};
        for (const auto& [written, code] : legacy) {
            { std::ofstream f(tmpIni); f << "ui_language=" << written << "\n"; }
            lmap::Config old;
            CHECK(old.load(tmpIni));
            CHECK(old.uiLanguage == code);
            CHECK(old.isChinese() == (std::string(code) == "zh"));
        }
    }
    {
        // stat_probe=1 (research) is read, and written back only while set
        { std::ofstream f(tmpIni); f << "stat_probe=1\n"; }
        lmap::Config probe;
        CHECK(probe.load(tmpIni) && probe.statProbe);
        CHECK(probe.save(tmpIni));
        lmap::Config again;
        CHECK(again.load(tmpIni) && again.statProbe);
        again.statProbe = false;
        CHECK(again.save(tmpIni));
        lmap::Config off;
        CHECK(off.load(tmpIni) && !off.statProbe);
    }
    std::filesystem::remove(tmpIni);
    std::printf("[PASS] Config INI, ui_language & sync_delay_ms persistence (KB/M only)\n");

    // 1b. Language files: parsing, fallback on the built-in English, format checks
    {
        const auto langDir = std::filesystem::temp_directory_path() / "leonida_lang_test";
        std::filesystem::remove_all(langDir);
        std::filesystem::create_directories(langDir);
        auto writeFile = [&](const char* name, const std::string& bytes) {
            std::ofstream f(langDir / name, std::ios::binary);
            f << bytes;
        };
        // CRLF, BOM, a duplicate key, a line without '=', an escaped line break
        writeFile("xx.txt", "\xEF\xBB\xBF# test\r\n@name = Test\r\na.b = Bonjour\\nmonde\r\na.b = Salut\r\n"
                            "sans egal\r\nfmt = %s sur %d\r\n");
        lmap::LanguageFile file;
        CHECK(lmap::parseLanguageFile(langDir / "xx.txt", file));
        CHECK(file.code == "xx" && file.name == L"Test" && file.locale == L"xx");
        CHECK(file.entries.at("a.b") == L"Salut");
        CHECK(file.problems.size() == 2);
        CHECK(!lmap::parseLanguageFile(langDir / "absent.txt", file));
        writeFile("yy.txt", "@name = Autre\n@locale = fr-FR\nline = Bonjour\\nmonde \\\\ fin\n"
                            "spaced = \" Collecté : \"\nquote = \"\n");
        CHECK(lmap::parseLanguageFile(langDir / "yy.txt", file));
        CHECK(file.locale == L"fr-FR" && file.entries.at("line") == L"Bonjour\nmonde \\ fin" && file.problems.empty());
        CHECK(file.entries.at("spaced") == L" Collecté : ");  // quotes keep the outer spaces
        CHECK(file.entries.at("quote") == L"\"");             // a lone quote stays a quote

        CHECK((lmap::formatSpecs(L"%d / %.0f %% %ls") == std::vector<std::string>{"%d", "%.0f", "%ls"}));
        CHECK(lmap::formatSpecs(L"aucun").empty());

        static const lmap::UiStringDef table[] = {{"a.b", L"Hello"}, {"fmt", L"%d of %s"}, {"only.en", L"English only"}};
        lmap::Translations tr;
        tr.load(langDir, "xx", table, 3);
        CHECK(tr.fileFound() && tr.code() == "xx" && tr.displayName() == L"Test");
        CHECK(std::wstring(tr.text("a.b")) == L"Salut");
        CHECK(std::wstring(tr.text("fmt")) == L"%d of %s");          // specs swapped: English kept
        CHECK(std::wstring(tr.text("only.en")) == L"English only");  // missing key: English
        CHECK(std::wstring(tr.text("no.such.key")) == L"no.such.key");
        writeFile("xx.txt", "@name = Test\nfmt = %d sur %s\n");
        tr.load(langDir, "xx", table, 3);
        CHECK(std::wstring(tr.text("fmt")) == L"%d sur %s");
        tr.load(langDir, "es", table, 3);  // no es.txt: setting kept, English shown
        CHECK(!tr.fileFound() && tr.code() == "es" && tr.displayName() == L"[es]");
        CHECK(std::wstring(tr.text("a.b")) == L"Hello");
        CHECK((lmap::Translations::availableCodes(langDir) == std::vector<std::string>{"xx", "yy"}));
        CHECK(lmap::Translations::availableCodes(langDir / "missing").empty());
        tr.load(langDir / "missing", "fr", table, 3);
        CHECK(std::wstring(tr.text("a.b")) == L"Hello");
        // A file whose name is not a plain code is ignored, never a crash
        { std::ofstream f(langDir / L"русский.txt"); f << "@name = R\n"; }
        { std::ofstream f(langDir / L"日本語.txt"); f << "@name = J\n"; }
        CHECK((lmap::Translations::availableCodes(langDir) == std::vector<std::string>{"xx", "yy"}));
        // An empty translation shows the English; "" asks for an empty text on purpose
        writeFile("zz.txt", "@name = Z\na.b =\nonly.en = \"\"\n");
        tr.load(langDir, "zz", table, 3);
        CHECK(std::wstring(tr.text("a.b")) == L"Hello");
        CHECK(std::wstring(tr.text("only.en")).empty());
        lmap::LanguageFile empty;
        CHECK(lmap::parseLanguageFile(langDir / "zz.txt", empty));
        const auto emptyErrors = lmap::checkLanguageFile(empty, table, 3);
        CHECK(emptyErrors.size() == 1 && emptyErrors[0].find("a.b") != std::string::npos);
        // First run: the Windows display language, full code first, then its primary code
        CHECK(lmap::chooseLanguageFor(langDir, L"yy-ZZ") == "yy");
        CHECK(lmap::chooseLanguageFor(langDir, L"xx") == "xx");
        writeFile("pt-BR.txt", "@name = P\n");
        CHECK(lmap::chooseLanguageFor(langDir, L"pt-BR") == "pt-BR");
        CHECK(lmap::chooseLanguageFor(langDir, L"de-DE") == "en");
        CHECK(lmap::chooseLanguageFor(langDir, L"") == "en");
        // Bytes that are not UTF-8 are reported, as scripts/check_translations.py does
        writeFile("ww.txt", "@name = W\na.b = caf\xE9\n");
        lmap::LanguageFile latin;
        CHECK(lmap::parseLanguageFile(langDir / "ww.txt", latin));
        CHECK(latin.problems.size() == 1 && latin.problems[0].find("UTF-8") != std::string::npos);
        // The language button shows the code itself when the file is missing
        static const lmap::UiStringDef shortTable[] = {{"language.short", L"EN"}};
        tr.load(langDir, "es", shortTable, 1);
        CHECK(lmap::languageShortLabel(tr) == L"ES");
        tr.load(langDir, "xx", shortTable, 1);
        CHECK(lmap::languageShortLabel(tr) == L"EN");  // xx.txt has no language.short: English
        // The teleport message is never cut, even inside a long accented title
        std::string longTitle;
        for (int i = 0; i < 200; ++i) longTitle += "\xC3\xA9";  // "é" x 200
        const std::string done = lmap::formatTeleportDone("Téléportation vers %s (%.0f, %.0f, Z=%.1f)", longTitle, 1.0, 2.0, 3.5);
        CHECK(done.find(longTitle) != std::string::npos && done.size() > 400);
        CHECK(done.size() > 18 && done.compare(done.size() - 14, 14, " (1, 2, Z=3.5)") == 0);
        // Language cycling ignores case: "pt-BR" in the .ini, "pt-br.txt" on disk
        {
            const auto root = std::filesystem::temp_directory_path() / "leonida_cycle_test";
            std::filesystem::remove_all(root);
            std::filesystem::create_directories(root / "data" / "lang");
            { std::ofstream(root / "data" / "lang" / "en.txt") << "@name = English\n"; }
            { std::ofstream(root / "data" / "lang" / "pt-br.txt") << "@name = Português\n"; }
            lmap::OverlayAppState cycle;
            cycle.baseDir = root;
            cycle.cfg.uiLanguage = "pt-BR";
            CHECK(cycle.nextLanguage() == "en");
            cycle.cfg.uiLanguage = "en";
            CHECK(cycle.nextLanguage() == "pt-br");
            cycle.cfg.uiLanguage = "es";  // not on disk: the first one after it
            CHECK(cycle.nextLanguage() == "pt-br");
            std::filesystem::remove_all(root);
        }
        std::filesystem::remove_all(langDir);
    }
    std::printf("[PASS] Language files: parsing, fallback, format checks\n");

    // 1c. The shipped interface languages: en.txt is the built-in table, fr.txt complete, and the
    // texts shown are those of version 1.4 (native-overlay/tests/data/ui_texts_1.4.tsv)
    {
        const auto langDir = assetsDir / "data" / "lang";
        lmap::LanguageFile en, fr, zh;
        CHECK(lmap::parseLanguageFile(langDir / "en.txt", en));
        CHECK(lmap::parseLanguageFile(langDir / "fr.txt", fr));
        CHECK(lmap::parseLanguageFile(langDir / "zh.txt", zh));
        CHECK(en.problems.empty() && fr.problems.empty() && zh.problems.empty());
        CHECK(en.name == L"English" && fr.name == L"Français" && zh.name == L"简体中文");
        CHECK(fr.locale == L"fr-FR" && zh.locale == L"zh-CN");
        CHECK(en.entries.size() == lmap::kUiStringCount && lmap::kUiStringCount > 90);
        for (const auto& [key, text] : en.entries) CHECK(text.find(L"GTA") == std::wstring::npos);
        for (size_t i = 0; i < lmap::kUiStringCount; ++i) {
            const auto& def = lmap::kUiStrings[i];
            CHECK(en.entries.count(def.key) == 1 && en.entries.at(def.key) == def.en);
            CHECK(fr.entries.count(def.key) == 1);
            CHECK(lmap::formatSpecs(fr.entries.at(def.key)) == lmap::formatSpecs(def.en));
            if (zh.entries.count(def.key)) CHECK(lmap::formatSpecs(zh.entries.at(def.key)) == lmap::formatSpecs(def.en));
        }
        const auto snapshot = std::filesystem::current_path() / "native-overlay" / "tests" / "data" / "ui_texts_1.4.tsv";
        std::ifstream tsv(snapshot, std::ios::binary);
        if (!tsv.is_open()) {
            std::printf("[SKIP] Interface texts of 1.4: %s not found (run from the repository root)\n",
                        snapshot.string().c_str());
        } else {
            auto unescapeTsv = [](const std::string& s) {
                std::string out;
                for (size_t i = 0; i < s.size(); ++i) {
                    if (s[i] == '\\' && i + 1 < s.size()) {
                        const char c = s[++i];
                        out.push_back(c == 'n' ? '\n' : c == 't' ? '\t' : c);
                    } else {
                        out.push_back(s[i]);
                    }
                }
                return lmap::MapDataStore::utf8ToWide(out);
            };
            std::string line;
            size_t checked = 0;
            // English texts reworded on purpose since 1.4 (the game is no longer named): old -> new
            const std::map<std::wstring, std::wstring> reworded = {
                {L"○ Open GTA VI world map (M / Pause Map) to project pins", L"○ Open the game's world map (M / Pause Map) to project pins"},
                {L"● Synced to GTA VI Native Map  (", L"● Synced to the game's map  ("},
            };
            size_t rewordedSeen = 0;
            while (std::getline(tsv, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
                CHECK(t1 != std::string::npos && t2 != std::string::npos);
                const std::wstring wen = unescapeTsv(line.substr(0, t1));
                const std::wstring wzh = unescapeTsv(line.substr(t1 + 1, t2 - t1 - 1));
                const std::wstring wfr = unescapeTsv(line.substr(t2 + 1));
                const auto newEn = reworded.find(wen);
                const std::wstring expectedEn = newEn == reworded.end() ? wen : newEn->second;
                rewordedSeen += newEn == reworded.end() ? 0 : 1;
                bool found = en.name == wen && zh.name == wzh && fr.name == wfr;
                for (const auto& [key, text] : en.entries) {
                    if (found) break;
                    found = text == expectedEn && zh.entries.count(key) && zh.entries.at(key) == wzh && fr.entries.at(key) == wfr;
                }
                if (!found) std::fprintf(stderr, "[FAIL] 1.4 text not reproduced: %s\n", line.c_str());
                CHECK(found);
                ++checked;
            }
            CHECK(checked >= 100);
            CHECK(rewordedSeen == reworded.size());
        }
    }
    std::printf("[PASS] Interface languages: en.txt = built-in table, fr.txt complete, 1.4 texts unchanged\n");

    // 1d. Every language file shipped or contributed passes the same checks as scripts/check_translations.py
    {
        const auto langDir = assetsDir / "data" / "lang";
        for (const auto& code : lmap::Translations::availableCodes(langDir)) {
            lmap::LanguageFile file;
            CHECK(lmap::parseLanguageFile(langDir / (code + ".txt"), file));
            const auto errors = lmap::checkLanguageFile(file, lmap::kUiStrings, lmap::kUiStringCount);
            for (const auto& e : errors) std::fprintf(stderr, "[FAIL] %s.txt: %s\n", code.c_str(), e.c_str());
            CHECK(errors.empty());
            size_t missing = 0;
            for (size_t i = 0; i < lmap::kUiStringCount; ++i) missing += file.entries.count(lmap::kUiStrings[i].key) ? 0 : 1;
            if (missing) std::printf("[INFO] %s: %zu keys missing, English shown\n", code.c_str(), missing);
        }
        // A broken contribution is caught
        static const lmap::UiStringDef table[] = {{"sync.toast", L"Synced: +%d"}, {"menu.title", L"Menu"}};
        lmap::LanguageFile broken;
        broken.code = "es";
        broken.entries = {{"sync.toast", L"Sincronizado: +%s"}, {"menu.titel", L"Menú"}};
        broken.problems = {"line 4: no '='"};
        const auto errors = lmap::checkLanguageFile(broken, table, 2);
        CHECK(errors.size() == 4);  // the bad line, no @name, an unknown key, the %-codes
    }
    std::printf("[PASS] Language files pass the contribution checks\n");

    // 2. Native MapCam 4-matrix FullComposite projection math test (matches 0x144F1D350 + 0x142A7D600)
    lmap::Mat4Col id{};
    for (int i = 0; i < 4; ++i) id.c[i][i] = 1.0f;

    auto makePanSnap = [&](float cx, float cy) {
        lmap::Mat4Col mView = id;
        mView.c[3][0] = -cx;
        mView.c[3][1] = -cy;
        lmap::Mat4Col mProj = id;
        mProj.c[0][0] = 0.25f;
        mProj.c[1][1] = -0.25f;
        lmap::Mat4Col mScr = id;
        mScr.c[3][0] = 960.0f;
        mScr.c[3][1] = 540.0f;

        lmap::NativeMapSnapshot s{};
        s.active = true;
        s.vpW = 1920.0f;
        s.vpH = 1080.0f;
        s.zPlane = 10.0f;
        s.camCenterX = cx;
        s.camCenterY = cy;
        s.fullComposite = lmap::NativeMapCamReader::computeFullComposite(id, mView, mProj, mScr);
        return s;
    };

    lmap::NativeMapSnapshot snap = makePanSnap(1000.0f, 500.0f);
    float nx = 0.0f, ny = 0.0f;
    CHECK(snap.projectWorldToNorm(1000.0, 500.0, 10.0, nx, ny));
    CHECK(std::fabs(nx - 0.5f) < 1e-5f && std::fabs(ny - 0.5f) < 1e-5f);
    CHECK(snap.projectWorldToNorm(1400.0, 900.0, 10.0, nx, ny));
    CHECK(std::fabs(nx - (1060.0f / 1920.0f)) < 1e-5f);
    CHECK(std::fabs(ny - (440.0f / 1080.0f)) < 1e-5f);
    std::printf("[PASS] Native grcViewport 4-matrix projection math verified (exact match)\n");

    // VODKA at 150% DPI reports 5160x2160, but its matrix projects into 3440x1440.
    auto vodkawide = snap;
    vodkawide.vpW = 5160.0f;
    vodkawide.vpH = 2160.0f;
    vodkawide.fullComposite.c[3][0] += 760.0f;
    vodkawide.fullComposite.c[3][1] += 180.0f;
    CHECK(vodkawide.projectWorldToNorm(1000.0, 500.0, 10.0, nx, ny));
    CHECK(std::abs(nx - 1.0f / 3.0f) < 1e-5f && std::abs(ny - 1.0f / 3.0f) < 1e-5f);
    CHECK(vodkawide.resolveProjectionExtent(3439.0f, 1440.0f));
    float sx = 0.0f, sy = 0.0f;
    CHECK(vodkawide.projectWorldToDip(1400.0, 900.0, 3439.0f / 1.5f, 1440.0f / 1.5f, sx, sy));
    CHECK(std::abs(sx * 1.5f - 1820.0f) < 0.01f && std::abs(sy * 1.5f - 620.0f) < 0.01f);
    auto matchingViewport = snap;
    CHECK(!matchingViewport.resolveProjectionExtent(1920.0f, 1080.0f));
    auto scaledProjection = snap;
    scaledProjection.vpW = 2880.0f;
    scaledProjection.vpH = 1620.0f;
    scaledProjection.fullComposite.c[3][0] += 480.0f;
    scaledProjection.fullComposite.c[3][1] += 270.0f;
    CHECK(!scaledProjection.resolveProjectionExtent(1920.0f, 1080.0f));

    // Forcing 3440x1440 in the launcher: the 4K map matrix and the 5160x2160 UI coexist.
    auto forcedOutput = snap;
    forcedOutput.vpW = 5160.0f;
    forcedOutput.vpH = 2160.0f;
    forcedOutput.fullComposite.c[3][0] += 960.0f;
    forcedOutput.fullComposite.c[3][1] += 540.0f;
    CHECK(forcedOutput.projectWorldToNorm(1000.0, 500.0, 10.0, nx, ny));
    CHECK(std::abs(nx - 1920.0f / 5160.0f) < 1e-5f && std::abs(ny - 0.5f) < 1e-5f);
    CHECK(forcedOutput.resolveProjectionExtent(3439.0f, 1440.0f));
    CHECK(forcedOutput.vpW == 3840.0f && forcedOutput.vpH == 2160.0f);
    CHECK(forcedOutput.projectWorldToDip(1400.0, 900.0, 3439.0f / 1.5f, 1440.0f / 1.5f, sx, sy));
    CHECK(std::abs(sx - (2020.0f / 3840.0f) * (3439.0f / 1.5f)) < 0.01f);
    CHECK(std::abs(sy - (980.0f / 2160.0f) * (1440.0f / 1.5f)) < 0.01f);
    lmap::MapProjectionExtent projection;
    auto movingCamera = forcedOutput;
    movingCamera.vpW = 5160.0f;
    projection.apply(movingCamera, 3439, 1440);
    CHECK(movingCamera.vpW == 3840.0f);
    movingCamera.vpW = 5160.0f;
    movingCamera.fullComposite.c[3][0] += 20.0f;
    projection.apply(movingCamera, 3439, 1440);
    CHECK(movingCamera.vpW == 3840.0f);
    movingCamera.vpW = 5160.0f;
    projection.apply(movingCamera, 2560, 1440);
    CHECK(movingCamera.vpW == 5160.0f);
    std::printf("[PASS] VODKA ultrawide projection at 150%% DPI and with forced output resolution\n");

    // 3. CameraSyncBuffer motion-sync tests (keyframe dedup, positive delay lerp, resting anchor, negative extrap + stop decay)
    {
        lmap::CameraSyncBuffer buf;
        // Game pans at 45 FPS (~22ms/frame), +100m in X per game frame; overlay polls every 8ms
        auto s0 = makePanSnap(1000.0f, 500.0f);
        auto s1 = makePanSnap(1100.0f, 500.0f);
        auto s2 = makePanSnap(1200.0f, 500.0f);
        auto s3 = makePanSnap(1300.0f, 500.0f);

        buf.push(1.000, s0);
        buf.push(1.008, s0);  // duplicate same game frame -> must NOT create staircase entry
        buf.push(1.016, s0);
        buf.push(1.022, s1);
        buf.push(1.030, s1);
        buf.push(1.044, s2);
        buf.push(1.066, s3);
        CHECK(buf.size() == 4);
        lmap::NativeMapSnapshot held{};
        CHECK(buf.holdLast(1.140, 33, held));
        CHECK(held.camCenterX == s3.camCenterX);
        // A capture missed mid-pan stays on the delayed timeline (targetT=1.047, between s2@1.044 and s3@1.066)
        CHECK(buf.holdLast(1.080, 33, held));
        CHECK(std::fabs(held.camCenterX - (1200.0f + 100.0f * 3.0f / 22.0f)) < 0.5f);
        CHECK(buf.holdLast(1.080, 0, held));
        CHECK(held.camCenterX == s3.camCenterX);
        CHECK(!buf.holdLast(1.170, 33, held));

        // Positive delay: at now=1.066 with delay=33ms -> targetT=1.033 (exact midpoint between s1@1.022 and s2@1.044)
        lmap::NativeMapSnapshot out{};
        CHECK(buf.sample(1.066, 33, out));
        CHECK(std::fabs(out.camCenterX - 1150.0f) < 0.5f);
        CHECK(out.projectWorldToNorm(1150.0, 500.0, 10.0, nx, ny));
        CHECK(std::fabs(nx - 0.5f) < 1e-4f);

        // Zero delay: returns freshest keyframe immediately
        CHECK(buf.sample(1.066, 0, out));
        CHECK(std::fabs(out.camCenterX - 1300.0f) < 1e-4f);

        // Negative delay (-11ms) while actively moving: extrapolates half a frame ahead (1350.0)
        CHECK(buf.sample(1.066, -11, out));
        CHECK(std::fabs(out.camCenterX - 1350.0f) < 1.0f);

        // Once stopped (age > 2.6 * dt), negative delay settles cleanly to exact resting position (1300.0)
        CHECK(buf.sample(1.140, -11, out));
        CHECK(std::fabs(out.camCenterX - 1300.0f) < 1e-4f);

        // Resting anchor test: idle for 2 seconds, then starts panning to s4@3.140
        buf.push(3.124, s3);  // last seen stationary
        auto s4 = makePanSnap(1400.0f, 500.0f);
        buf.push(3.140, s4);
        // Sample at now=3.172 with delay=40ms -> targetT=3.132 (midpoint between anchor@3.124 and s4@3.140)
        CHECK(buf.sample(3.172, 40, out));
        CHECK(std::fabs(out.camCenterX - 1350.0f) < 1.0f);
    }
    std::printf("[PASS] CameraSyncBuffer latency compensation, dedup, resting anchor & stop-decay verified\n");

    {
        // The mouse over the map: Windows sends the wheel to the window under the cursor, so the
        // overlay must let it through to the game's window (another thread) while the menu is closed,
        // and keep it while the menu is open. Two small real windows, no input sent.
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"LeonidaVerifyMouseWnd";
        RegisterClassW(&wc);
        std::atomic<HWND> game{nullptr};
        std::atomic<bool> created{false};
        std::thread gameThread([&] {
            HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"",
                                     WS_POPUP, 0, 0, 40, 40, nullptr, nullptr, wc.hInstance, nullptr);
            ShowWindow(h, SW_SHOWNOACTIVATE);
            game = h;
            created = true;
            MSG m;
            while (GetMessageW(&m, nullptr, 0, 0) > 0) {
                if (m.message == WM_APP) break;
                DispatchMessageW(&m);
            }
            if (h) DestroyWindow(h);
        });
        while (!created) Sleep(1);
        HWND overlay = CreateWindowExW(lmap::overlayExStyle(false), wc.lpszClassName, L"", WS_POPUP,
                                       0, 0, 40, 40, nullptr, nullptr, wc.hInstance, nullptr);
        HWND under[4] = {};
        const bool menu[4] = {false, true, false, true};
        for (int i = 0; i < 4; ++i) {
            lmap::applyOverlayStyle(overlay, menu[i]);
            ShowWindow(overlay, SW_SHOWNOACTIVATE);
            SetWindowPos(overlay, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            under[i] = WindowFromPoint(POINT{20, 20});
        }
        const HWND gameWnd = game;
        DestroyWindow(overlay);
        PostMessageW(gameWnd, WM_APP, 0, 0);
        gameThread.join();
        CHECK(gameWnd && overlay);
        CHECK(under[1] == overlay && under[3] == overlay);  // menu open: its list scrolls
        CHECK(under[0] == gameWnd && under[2] == gameWnd);  // menu closed: the map zooms
    }
    std::printf("[PASS] Overlay window: the mouse wheel goes to the game, to the menu while it is open\n");

    // 4. Load Gamersky + MapGenie datasets
    lmap::OverlayAppState st;
    st.baseDir = assetsDir;
    st.cfg = cfg;
    st.nativeMap = snap;
    CHECK(st.data.loadAll(assetsDir));
    CHECK(st.data.gamersky.markers.size() > 4000);
    CHECK(st.data.mapgenie.markers.size() > 4000);
    {
        // Filters kept between sessions (filters.txt next to progress.json), by group and category name
        CHECK(st.data.filtersPath == assetsDir / "filters.txt");
        auto& mg = st.data.mapgenie;
        auto& gs = st.data.gamersky;
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        int onIdx = -1, offIdx = -1;
        for (int i = 0; i < static_cast<int>(mg.categories.size()); ++i) {
            if (mg.categories[i].enabled && onIdx < 0) onIdx = i;
            if (!mg.categories[i].enabled && offIdx < 0) offIdx = i;
        }
        CHECK(onIdx >= 0 && offIdx >= 0 && !gs.categories.empty());
        for (const auto* ds : {&mg, &gs}) {
            // The file names a category by its group and its name: each pair must be unique
            std::set<std::string> keys;
            for (const auto& c : ds->categories) {
                CHECK(c.groupIndex >= 0 && c.groupIndex < static_cast<int>(ds->groups.size()));
                const std::string key = ds->groups[c.groupIndex].name + '\t' + c.name;
                CHECK(key.find('\n') == std::string::npos && std::count(key.begin(), key.end(), '\t') == 1);
                CHECK(keys.insert(key).second);
            }
        }
        mg.categories[onIdx].enabled = false;
        mg.categories[offIdx].enabled = true;
        const bool gsFirst = !gs.categories[0].enabled;
        gs.categories[0].enabled = gsFirst;
        std::vector<bool> expectedMg, expectedGs;
        for (const auto& c : mg.categories) expectedMg.push_back(c.enabled);
        for (const auto& c : gs.categories) expectedGs.push_back(c.enabled);

        const auto tmpFilters = std::filesystem::temp_directory_path() / "leonidanativemap_filters_test.txt";
        std::filesystem::remove(tmpFilters);
        CHECK(!st.data.loadFilters(tmpFilters));  // no file: nothing changes
        CHECK(st.data.saveFilters(tmpFilters));
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        CHECK(mg.categories[onIdx].enabled && !mg.categories[offIdx].enabled);
        CHECK(st.data.loadFilters(tmpFilters));
        for (size_t i = 0; i < mg.categories.size(); ++i) CHECK(mg.categories[i].enabled == expectedMg[i]);
        for (size_t i = 0; i < gs.categories.size(); ++i) CHECK(gs.categories[i].enabled == expectedGs[i]);
        {
            // Everything hidden is remembered too (not mistaken for "no filters saved")
            mg.setAllCategories(false);
            gs.setAllCategories(false);
            CHECK(st.data.saveFilters(tmpFilters));
            mg.applyPresetCoreCollectibles();
            gs.applyPresetCoreCollectibles();
            CHECK(st.data.loadFilters(tmpFilters));
            for (const auto& c : mg.categories) CHECK(!c.enabled);
            for (const auto& c : gs.categories) CHECK(!c.enabled);
        }
        {
            // A category missing from the file (added by a data update) keeps the default;
            // unknown names, other sources and broken lines are ignored
            const auto& group = mg.groups[mg.categories[onIdx].groupIndex];
            std::ofstream f(tmpFilters, std::ios::binary);
            f << "# comment\n"
              << "mapgenie\t0\t" << group.name << "\t" << mg.categories[onIdx].name << "\n"
              << "mapgenie\t1\tNo such group\tNo such category\n"
              << "elsewhere\t1\t" << group.name << "\t" << mg.categories[onIdx].name << "\n"
              << "mapgenie\t1\n"
              << "broken line\n";
        }
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        std::vector<bool> preset;
        for (const auto& c : mg.categories) preset.push_back(c.enabled);
        CHECK(st.data.loadFilters(tmpFilters));
        for (size_t i = 0; i < mg.categories.size(); ++i) {
            CHECK(mg.categories[i].enabled == (static_cast<int>(i) == onIdx ? false : static_cast<bool>(preset[i])));
        }
        std::filesystem::remove(tmpFilters);
        // The rest of the checks run on the default filters, whatever the installed filters.txt holds
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        std::printf("[PASS] Filters kept between sessions: saved, restored, defaults for new categories\n");
    }
    {
        // The user's own filter presets (presets.txt): the shown categories under a name
        using Store = lmap::MapDataStore;
        auto& data = st.data;
        auto& mg = data.mapgenie;
        auto& gs = data.gamersky;
        CHECK(data.presetsPath == assetsDir / "presets.txt");
        data.presets.clear();  // the installed ones, only in memory
        const auto tmpPresets = std::filesystem::temp_directory_path() / "leonidanativemap_presets_test.txt";
        std::filesystem::remove(tmpPresets);
        CHECK(!data.loadPresets(tmpPresets) && data.presets.empty());

        mg.setAllCategories(false);
        gs.setAllCategories(false);
        mg.categories[0].enabled = true;
        gs.categories[2].enabled = true;
        CHECK(data.storePreset(L"  Chasse été  ") == Store::PresetStored::Added);
        CHECK(data.presets.size() == 1 && data.presets[0].name == L"Chasse été");
        CHECK(data.presetShown(0));
        mg.categories[1].enabled = true;
        CHECK(!data.presetShown(0));
        CHECK(data.storePreset(L"Braquages") == Store::PresetStored::Added);
        CHECK(data.presetShown(1) && !data.presetShown(0));

        CHECK(data.applyPreset(0));
        CHECK(mg.categories[0].enabled && !mg.categories[1].enabled && gs.categories[2].enabled && data.presetShown(0));
        CHECK(!data.applyPreset(2) && !data.applyPreset(-1) && !data.presetShown(2));

        // Same name whatever the case: replaced in place
        mg.categories[3].enabled = true;
        CHECK(data.storePreset(L"CHASSE ÉTÉ") == Store::PresetStored::Replaced);
        CHECK(data.presets.size() == 2 && data.presets[0].name == L"CHASSE ÉTÉ" && data.presetShown(0));
        CHECK(data.storePreset(L"   ") == Store::PresetStored::Invalid);

        // Back from the file, names and choices; a category this version does not know is kept
        CHECK(data.savePresets(tmpPresets));
        { std::ofstream f(tmpPresets, std::ios::binary | std::ios::app); f << "mapgenie\tFuture group\tFuture category\nbroken\n"; }
        data.presets.clear();
        mg.setAllCategories(true);
        CHECK(data.loadPresets(tmpPresets) && data.presets.size() == 2);
        CHECK(data.presets[0].name == L"CHASSE ÉTÉ" && data.presets[1].name == L"Braquages");
        CHECK(data.applyPreset(0) && mg.categories[0].enabled && mg.categories[3].enabled && !mg.categories[1].enabled);
        CHECK(data.savePresets(tmpPresets));
        {
            std::ifstream f(tmpPresets, std::ios::binary);
            std::stringstream all;
            all << f.rdbuf();
            CHECK(all.str().find("mapgenie\tFuture group\tFuture category\n") != std::string::npos);
            CHECK(all.str().find("broken") == std::string::npos);
        }

        // A full list refuses a new name, still replaces an existing one
        while (data.presets.size() < Store::kMaxPresets) {
            CHECK(data.storePreset(L"P" + std::to_wstring(data.presets.size())) == Store::PresetStored::Added);
        }
        CHECK(data.storePreset(L"One more") == Store::PresetStored::Full && data.presets.size() == Store::kMaxPresets);
        CHECK(data.storePreset(L"braquages") == Store::PresetStored::Replaced);
        CHECK(data.removePreset(0) && data.presets[0].name == L"braquages" && !data.removePreset(99));

        std::filesystem::remove(tmpPresets);
        data.presets.clear();
        mg.applyPresetCoreCollectibles();
        gs.applyPresetCoreCollectibles();
        std::printf("[PASS] Own filter presets: stored, applied, replaced, removed, back from the file\n");
    }
    {
        // Marker texts per language (data/markers.<code>.json), switched while running
        const auto dataDir = assetsDir / "data";
        {
            std::ifstream raw(dataDir / "mapgenie.json", std::ios::binary);
            std::ostringstream all;
            all << raw.rdbuf();
            const std::string text = all.str();
            CHECK(text.find("\"titleFr\"") == std::string::npos && text.find("\"descFr\"") == std::string::npos &&
                  text.find("\"nameFr\"") == std::string::npos);
        }
        const lmap::Marker* otis = nullptr;
        for (const auto& marker : st.data.mapgenie.markers) {
            if (marker.id == 1098212) otis = &marker;
        }
        CHECK(otis != nullptr && otis->progressKey == "mg:1098212");
        CHECK(st.data.applyMarkerLanguage(dataDir, "fr"));
        CHECK(otis->displayTitle() == L"Otis Adams – Bleu sarcelle");
        CHECK(otis->displayDescription().find(L"chaise noire") != std::wstring::npos);
        std::vector<lmap::MarkerRef> hits;
        st.data.search(lmap::MapSource::MapGenie, "BLEU SARCELLE", otis->wx, otis->wy, false, hits, 120, L"fr-FR");
        CHECK(!hits.empty() && st.data.getMarker(hits.front())->id == otis->id);
        st.data.search(lmap::MapSource::MapGenie, "fresque", otis->wx, otis->wy, false, hits, 120, L"fr-FR");
        CHECK(!hits.empty());
        // Every French text of 1.4 comes back, and only those
        {
            std::ifstream snapFile(std::filesystem::current_path() / "native-overlay" / "tests" / "data" / "marker_texts_1.4.json",
                               std::ios::binary);
            if (!snapFile.is_open()) {
                std::printf("[SKIP] Marker texts of 1.4: snapshot not found (run from the repository root)\n");
            } else {
                std::ostringstream all;
                all << snapFile.rdbuf();
                lmap::Json snapshot;
                CHECK(lmap::Json::parse(all.str(), snapshot));
                const auto& snapMarkers = snapshot.get("markers")->obj;
                size_t titles = 0, descs = 0;
                for (const auto& marker : st.data.mapgenie.markers) {
                    auto it = snapMarkers.find(std::to_string(marker.id));
                    const std::wstring title = it == snapMarkers.end() ? L"" : lmap::MapDataStore::utf8ToWide(it->second.getString("title"));
                    const std::wstring desc = it == snapMarkers.end() ? L"" : lmap::MapDataStore::utf8ToWide(it->second.getString("desc"));
                    CHECK(marker.wtitleLocal == title && marker.wdescLocal == desc);
                    titles += title.empty() ? 0 : 1;
                    descs += desc.empty() ? 0 : 1;
                }
                CHECK(titles == 1597 && descs == 3155);
                size_t names = 0;
                for (const auto& g : st.data.mapgenie.groups) {
                    const auto* fr = snapshot.get("groups")->get(g.name);
                    CHECK(g.wnameLocal == (fr ? lmap::MapDataStore::utf8ToWide(fr->str) : L""));
                    names += fr ? 1 : 0;
                }
                for (const auto& c : st.data.mapgenie.categories) {
                    const auto* fr = snapshot.get("categories")->get(c.name);
                    CHECK(c.wnameLocal == (fr ? lmap::MapDataStore::utf8ToWide(fr->str) : L""));
                }
                CHECK(names > 0);
            }
        }
        // English: no file, the data's own text; switching back gives the same French again
        CHECK(!st.data.applyMarkerLanguage(dataDir, "en"));
        CHECK(otis->displayTitle() == L"Otis Adams - Teal");
        CHECK(otis->displayDescription().find(L"black chair") != std::wstring::npos);
        st.data.search(lmap::MapSource::MapGenie, "mural", otis->wx, otis->wy, false, hits, 120, L"");
        CHECK(!hits.empty());
        for (const auto& marker : st.data.mapgenie.markers) CHECK(marker.wtitleLocal.empty() && marker.wdescLocal.empty());
        CHECK(st.data.applyMarkerLanguage(dataDir, "fr"));
        CHECK(otis->displayTitle() == L"Otis Adams – Bleu sarcelle");
        CHECK(!st.data.applyMarkerLanguage(dataDir, "es"));
        CHECK(otis->displayTitle() == L"Otis Adams - Teal");
        // Every id of every markers.<code>.json exists in mapgenie.json
        {
            std::unordered_set<std::string> ids;
            for (const auto& marker : st.data.mapgenie.markers) ids.insert(std::to_string(marker.id));
            size_t files = 0;
            for (const auto& entry : std::filesystem::directory_iterator(dataDir)) {
                const std::wstring name = entry.path().filename().wstring();
                if (name.rfind(L"markers.", 0) != 0 || entry.path().extension() != L".json") continue;
                std::ifstream raw(entry.path(), std::ios::binary);
                std::ostringstream all;
                all << raw.rdbuf();
                lmap::Json texts;
                CHECK(lmap::Json::parse(all.str(), texts) && texts.isObject());
                if (const auto* markers = texts.get("markers")) {
                    for (const auto& [markerId, value] : markers->obj) CHECK(ids.count(markerId) == 1);
                }
                ++files;
            }
            CHECK(files >= 1);
        }
        CHECK(st.data.applyMarkerLanguage(dataDir, "fr"));
        std::printf("[PASS] French MapGenie card, original text, search, and progress key\n");
        std::printf("[PASS] Marker texts per language: 1.4 French unchanged, live switch, English fallback\n");
    }
    {
        // Collection tracker: one row per group, enabled categories only, started first, completed last
        // (in-memory counts only, restored afterwards)
        auto& ds = st.data.mapgenie;
        std::vector<lmap::MapDataStore::TrackerEntry> entries;
        int coll = 0, total = 0;
        std::vector<int> saved;
        int expectedTotal = 0, enabledCats = 0;
        for (auto& c : ds.categories) {
            saved.push_back(c.collectedCount);
            c.collectedCount = 0;
            if (c.enabled) { expectedTotal += c.totalCount; ++enabledCats; }
        }
        st.data.trackerEntries(lmap::MapSource::MapGenie, entries, coll, total);
        CHECK(entries.size() >= 3 && static_cast<int>(entries.size()) < enabledCats);
        CHECK(coll == 0 && total == expectedTotal);
        int rowsTotal = 0;
        for (const auto& e : entries) {
            CHECK(ds.categories[e.catIdx].enabled && ds.categories[e.catIdx].groupIndex == e.groupIdx);
            rowsTotal += e.total;
        }
        CHECK(rowsTotal == expectedTotal);
        const auto startedEntry = entries.back();
        const auto doneEntry = entries.front();
        CHECK(startedEntry.total >= 2);
        ds.categories[startedEntry.catIdx].collectedCount = 1;
        for (int ci : ds.groups[doneEntry.groupIdx].categoryIndices) {
            if (ds.categories[ci].enabled) ds.categories[ci].collectedCount = ds.categories[ci].totalCount;
        }
        st.data.trackerEntries(lmap::MapSource::MapGenie, entries, coll, total);
        CHECK(entries.front().groupIdx == startedEntry.groupIdx && entries.front().collected == 1);
        CHECK(entries.back().groupIdx == doneEntry.groupIdx && entries.back().collected == doneEntry.total);
        CHECK(coll == 1 + doneEntry.total && total == expectedTotal);
        for (size_t i = 0; i < saved.size(); ++i) ds.categories[i].collectedCount = saved[i];
        std::printf("[PASS] Collection tracker: %zu tracked groups, %d markers\n", entries.size(), total);
    }
    {
        // Game progress sync: hash table, add-only marking (in memory, restored afterwards)
        lmap::GameItemMap items;
        CHECK(items.load(assetsDir / "data" / "game_items.txt"));
        CHECK(items.items().size() >= 600);
        CHECK(items.find(0x12345678u) == nullptr);
        const lmap::GameItem* fresh = nullptr;
        size_t resolved = 0;
        for (const auto& item : items.items()) {
            CHECK(items.find(item.hash) == &item);
            CHECK(item.kind == 'c' || item.kind == 'g' || item.kind == 'k' || item.kind == 's' ||
                  item.kind == 'n' || item.kind == 't' || item.kind == 'r' || item.kind == 'd' ||
                  item.kind == 'h' || item.kind == 'v' || lmap::isCounterKind(item.kind) || item.kind == 'a' || lmap::isPoolKind(item.kind));
            if (lmap::isSetKind(item.kind)) {
                CHECK(items.sets().count(item.progressKey) == 1);
                ++resolved;
                continue;
            }
            if (lmap::isPoolKind(item.kind) || item.kind == 'n' || lmap::isCounterKind(item.kind)) {
                CHECK(items.pool(item.progressKey) != nullptr && !items.pool(item.progressKey)->empty());
                ++resolved;
                continue;
            }
            bool known = false;
            for (const auto& m : st.data.mapgenie.markers) {
                if (m.progressKey == item.progressKey) { known = true; break; }
            }
            if (known) ++resolved;
            if (known && !fresh && !st.data.progress.isCollected(item.progressKey)) fresh = &item;
        }
        CHECK(resolved == items.items().size());
        CHECK(fresh != nullptr);
        int collBefore = 0, totalBefore = 0, collAfter = 0, totalAfter = 0;
        st.data.totalsFor(lmap::MapSource::MapGenie, collBefore, totalBefore);
        const std::vector<std::string> keys = {fresh->progressKey, "mg:0-unknown", fresh->progressKey};
        CHECK(st.data.markCollectedKeys(keys, false) == 1);
        CHECK(st.data.progress.isCollected(fresh->progressKey));
        CHECK(st.data.markCollectedKeys(keys, false) == 0);
        st.data.totalsFor(lmap::MapSource::MapGenie, collAfter, totalAfter);
        CHECK(collAfter == collBefore + 1 && totalAfter == totalBefore);
        st.data.progress.collected.erase(fresh->progressKey);
        st.data.mapgenie.recountCollected(st.data.progress);
        st.data.totalsFor(lmap::MapSource::MapGenie, collAfter, totalAfter);
        CHECK(collAfter == collBefore);
        // Sets: nothing until every member is found, then all the set's markers at once, only once
        CHECK(items.sets().count("kenton_wrecks") == 1);
        const auto& kenton = items.sets().at("kenton_wrecks");
        CHECK(kenton.memberCount == 30 && kenton.progressKeys.size() == 35);
        for (const auto& key : kenton.progressKeys) {
            bool known = false;
            for (const auto& m : st.data.mapgenie.markers) {
                if (m.progressKey == key) { known = true; break; }
            }
            CHECK(known);
        }
        std::vector<uint32_t> members;
        for (const auto& item : items.items()) {
            if (item.kind == 's' && item.progressKey == "kenton_wrecks") members.push_back(item.hash);
        }
        CHECK(members.size() == 30);
        lmap::GameSyncResolver resolver;
        std::vector<std::string> resolvedKeys;
        std::vector<uint32_t> partial(members.begin(), members.end() - 1);
        partial.push_back(fresh->hash);
        partial.push_back(members.front());  // duplicate member must not count twice
        resolver.resolve(items, partial, resolvedKeys);
        CHECK(resolvedKeys.size() == 1 && resolvedKeys[0] == fresh->progressKey);
        resolvedKeys.clear();
        resolver.resolve(items, {members.back()}, resolvedKeys);
        CHECK(resolvedKeys.size() == 35);
        resolvedKeys.clear();
        resolver.resolve(items, members, resolvedKeys);
        CHECK(resolvedKeys.empty());

        // Position pools: the nearest uncollected marker of the pool, never one already collected
        {
            const auto* ahol = items.pool("ahol");
            CHECK(ahol != nullptr && ahol->size() == 112);
            CHECK(items.pool("watch") != nullptr && items.pool("watch")->size() == 34);
            const lmap::Marker* target = nullptr;
            for (const auto& m : st.data.mapgenie.markers) {
                if (m.progressKey == ahol->front()) { target = &m; break; }
            }
            CHECK(target != nullptr);
            const bool wasCollected = st.data.progress.isCollected(target->progressKey);
            st.data.progress.collected.erase(target->progressKey);
            double dist = -1.0;
            CHECK(st.data.nearestUncollectedKey(*ahol, target->wx + 3.0, target->wy - 4.0, 60.0, &dist) == target->progressKey);
            CHECK(std::fabs(dist - 5.0) < 0.01);
            CHECK(st.data.nearestUncollectedKey(*ahol, target->wx + 3.0, target->wy - 4.0, 4.0).empty());
            // Along a path (a base jump is reported at the landing, its marker is the take-off): the
            // uncollected marker nearest to any point of the path
            {
                const std::vector<std::pair<double, double>> path = {
                    {target->wx + 900.0, target->wy}, {target->wx + 6.0, target->wy + 8.0}, {target->wx + 500.0, target->wy}};
                double along = -1.0;
                CHECK(st.data.nearestUncollectedKeyAlong(*ahol, path, 60.0, &along) == target->progressKey);
                CHECK(std::fabs(along - 10.0) < 0.01);
                CHECK(st.data.nearestUncollectedKeyAlong(*ahol, {{target->wx + 900.0, target->wy}}, 60.0).empty());
                CHECK(st.data.nearestUncollectedKeyAlong(*ahol, {}, 60.0).empty());
            }
            {
                // Minimap targets: nearest first, only enabled categories, never collected ones
                auto& ds = st.data.mapgenie;
                const bool wasEnabled = ds.categories[target->catIndex].enabled;
                ds.categories[target->catIndex].enabled = true;
                std::vector<lmap::MapDataStore::NearbyMarker> nearby;
                st.data.nearestUncollected(lmap::MapSource::MapGenie, target->wx, target->wy, 300.0, 5, nearby);
                CHECK(!nearby.empty() && nearby.size() <= 5 && nearby.front().progressKey == target->progressKey);
                for (size_t i = 1; i < nearby.size(); ++i) CHECK(nearby[i - 1].dist <= nearby[i].dist && nearby[i].dist <= 300.0);
                st.data.nearestUncollected(lmap::MapSource::Gamersky, target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                ds.categories[target->catIndex].enabled = false;
                st.data.nearestUncollected(lmap::MapSource::MapGenie, target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                ds.categories[target->catIndex].enabled = true;
                st.data.progress.collected.insert(target->progressKey);
                st.data.nearestUncollected(lmap::MapSource::MapGenie, target->wx, target->wy, 300.0, 5, nearby);
                for (const auto& n : nearby) CHECK(n.progressKey != target->progressKey);
                st.data.progress.collected.erase(target->progressKey);
                ds.categories[target->catIndex].enabled = wasEnabled;
            }
            st.data.progress.collected.insert(target->progressKey);
            CHECK(st.data.nearestUncollectedKey(*ahol, target->wx, target->wy, 1.0).empty());
            if (!wasCollected) st.data.progress.collected.erase(target->progressKey);
            st.data.mapgenie.recountCollected(st.data.progress);
            // A 'p' hash alone never yields a key through the plain resolver
            uint32_t poolHash = 0;
            for (const auto& item : items.items()) {
                if (item.kind == 'p') { poolHash = item.hash; break; }
            }
            std::vector<std::string> none;
            lmap::GameSyncResolver plain;
            plain.resolve(items, {poolHash}, none);
            CHECK(poolHash != 0 && none.empty());
            // Category counters (kind 'n'): the reading category points at the reading markers
            // (one per title of the 45 the game counts, so it can never be reported complete;
            // a counter reported without a position is tested below)
            const lmap::GameItem* reading = items.find(0xF00DFD81u);
            CHECK(reading != nullptr && reading->kind == 'n' && reading->progressKey == "reading");
            CHECK(items.pool("reading") != nullptr && items.pool("reading")->size() == 60);
            // Minimap icon rules: a category rule wins over its group's rule
            lmap::MinimapIconRules iconRules;
            CHECK(iconRules.load(assetsDir / "data" / "minimap_icons.txt"));
            const lmap::MinimapIconRule* weaponRule = iconRules.match("Unique Weapon Variant", "Exploration");
            CHECK(weaponRule != nullptr && weaponRule->sprite == "blip_weapon_pistol" &&
                  weaponRule->spriteHash == lmap::joaat("blip_weapon_pistol"));
            const lmap::MinimapIconRule* bookRule = iconRules.match("Magazine, Book, or Comic", "Exploration");
            CHECK(bookRule != nullptr && bookRule->sprite.empty() && bookRule->spriteHash == 0 &&
                  bookRule->styleHash == lmap::joaat("blip_style_investigation"));
            CHECK(iconRules.match("ATM", "Points of Interest") == nullptr);
            // Style family (watches, clothes, magazine looks): clean colored dot (no emoji sprite)
            const lmap::MinimapIconRule* watchRule = iconRules.match("Watch", "Style");
            CHECK(watchRule != nullptr && watchRule->sprite.empty() && watchRule->spriteHash == 0 &&
                  watchRule->styleHash == lmap::joaat("blip_style_pickup_object"));
            for (const auto& rule : iconRules.rules()) {
                bool named = false;
                for (const auto& c : st.data.mapgenie.categories) named = named || c.name == rule.name;
                for (const auto& g : st.data.mapgenie.groups) named = named || g.name == rule.name;
                CHECK(named);
            }
            CHECK(iconRules.labelFor('k', 0xCB1AC53u) == 0xCB1AC53u);   // weapon kit: its own name
            CHECK(iconRules.labelFor('c', 0x00F01FA2u) == 0x33E2E9FDu);  // anything else: "Pick-up"
            CHECK(iconRules.labelFor(0, 0) == 0x33E2E9FDu);
            CHECK(iconRules.labelFor('k', 0) == 0x33E2E9FDu);
            lmap::MinimapIconRules defaults;
            defaults.loadDefaults();
            CHECK(defaults.match("Unique Weapon Variant", "") != nullptr && defaults.match("Safe", "Robberies") == nullptr);
            size_t counters = 0;
            for (const auto& item : items.items()) counters += item.kind == 'n' ? 1 : 0;
            CHECK(counters == 6);

            // Statistic ids as the game reads them: 32-bit {base, qualifier, owner}
            {
                uint64_t statIdBuf[4];
                lmap::makeStatId(0x7B9F9321u, 0, 0x2E7A0F25u, statIdBuf);  // gang location: the location is the owner
                CHECK(statIdBuf[0] == 0x7B9F9321ull && statIdBuf[1] == 0x2E7A0F25ull && statIdBuf[2] == 0 && statIdBuf[3] == 0);
                lmap::makeStatId(0x11111111u, 0x0C900C07u, lmap::joaat("story000"), statIdBuf);
                CHECK(statIdBuf[0] == 0x0C900C0711111111ull && statIdBuf[1] == lmap::joaat("story000"));
            }
            // Stunts (kind t: exact marker; kind j: by position) and meditation spots (kind m: by position)
            {
                size_t stunts = 0, baseJumps = 0, meditations = 0;
                for (const auto& item : items.items()) {
                    stunts += item.kind == 't' ? 1 : 0;
                    baseJumps += item.kind == 'j' ? 1 : 0;
                    meditations += item.kind == 'm' ? 1 : 0;
                }
                CHECK(stunts == 372 && baseJumps == 25 && meditations == 18);
                CHECK(items.pool("base_jump") != nullptr && items.pool("base_jump")->size() == 25);
                CHECK(items.pool("meditation") != nullptr && items.pool("meditation")->size() == 11);
                CHECK(items.poolItemCount("base_jump") == 25 && items.poolItemCount("meditation") == 18);
                // The stunt jump the game reported done in the probe is the marker ticked by hand
                const lmap::GameItem* jump = items.find(0x0C900C07u);
                CHECK(jump != nullptr && jump->kind == 't');
                std::vector<std::string> stuntKeys;
                lmap::GameSyncResolver stuntResolver;
                stuntResolver.resolve(items, {0x0C900C07u}, stuntKeys);
                CHECK(stuntKeys.size() == 1 && stuntKeys[0] == jump->progressKey);
                // Position kinds give a key only once learnt or when their pool is complete
                stuntKeys.clear();
                stuntResolver.resolve(items, {0x8335543Eu}, stuntKeys);
                CHECK(stuntKeys.empty());
                std::vector<uint32_t> allBase;
                for (const auto& item : items.items()) if (item.kind == 'j') allBase.push_back(item.hash);
                stuntResolver.resolve(items, allBase, stuntKeys);
                CHECK(stuntKeys.size() == 25);
            }
            // Robbery locations (stat robbed.<location>, owner story000): kind r with an exact marker,
            // kind q for the three names used twice (position pools of two markers)
            {
                size_t exactRob = 0, pairRob = 0;
                for (const auto& item : items.items()) {
                    exactRob += item.kind == 'r' ? 1 : 0;
                    pairRob += item.kind == 'q' ? 1 : 0;
                }
                CHECK(exactRob == 160 && pairRob == 8);
                CHECK(lmap::isPoolKind('q') && !lmap::isPoolKind('r'));
                for (const auto& item : items.items()) {
                    if (item.kind != 'q') continue;
                    CHECK(items.pool(item.progressKey) != nullptr && items.pool(item.progressKey)->size() == 2);
                    CHECK(items.poolItemCount(item.progressKey) == 2);
                }
                // Donovan Banks & Co., robbed in the probe of 1.8, is its own marker
                const lmap::GameItem* donovan = items.find(0xCBAC4A98u);
                CHECK(donovan != nullptr && donovan->kind == 'r');
                bool titled = false;
                for (const auto& m : st.data.mapgenie.markers) {
                    if (m.progressKey == donovan->progressKey) titled = m.title == "Donovan Banks & Co.";
                }
                CHECK(titled);
                std::vector<std::string> robKeys;
                lmap::GameSyncResolver robResolver;
                robResolver.resolve(items, {0xCBAC4A98u}, robKeys);
                CHECK(robKeys.size() == 1 && robKeys[0] == donovan->progressKey);
            }
            // Activities (1.12): drone routes (kind d), race challenges (kind h), shooting ranges (kind a: one
            // id per course, the range's marker once every course has a medal)
            {
                size_t routes = 0, challenges = 0, courses = 0;
                std::unordered_map<std::string, int> perMarker;
                for (const auto& item : items.items()) {
                    routes += item.kind == 'd' ? 1 : 0;
                    challenges += item.kind == 'h' ? 1 : 0;
                    courses += item.kind == 'a' ? 1 : 0;
                    if (item.kind == 'd' || item.kind == 'h') perMarker[item.progressKey]++;
                }
                CHECK(routes == 42 && challenges == 13 && courses == 42);
                CHECK(perMarker.size() == 55);  // one marker each
                auto titleOf = [&](const std::string& key) {
                    for (const auto& m : st.data.mapgenie.markers) if (m.progressKey == key) return m.title;
                    return std::string();
                };
                // What the game answered in the session of 15 December
                const lmap::GameItem* draper = items.find(lmap::joaat("draperisland.routea"));
                CHECK(draper != nullptr && draper->kind == 'd' && draper->progressKey == "mg:1091790");
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*draper, stat));
                CHECK(stat.base == lmap::joaat("completionstate") && stat.qualifier == lmap::joaat("routea") &&
                      stat.owner == lmap::joaat("draperisland") && !stat.isBool);
                CHECK(!stat.done(0) && stat.done(1) && stat.done(3));  // flown, then flown under par
                const lmap::GameItem* dirt = items.find(lmap::joaat("mudclubmxambienttimetrial"));
                CHECK(dirt != nullptr && dirt->kind == 'h' && titleOf(dirt->progressKey) == "Thrillbilly Mud Club - Dirt Track Trial");
                const lmap::GameItem* oval = items.find(0x5F1C728Du);
                CHECK(oval != nullptr && titleOf(oval->progressKey) == "Thrillbilly Mud Club - Oval Trial");
                CHECK(lmap::gameStatOf(*dirt, stat));
                CHECK(stat.base == lmap::joaat("highestmedal") && stat.qualifier == dirt->hash && stat.owner == lmap::joaat("story000"));
                CHECK(!stat.done(0) && !stat.done(1) && stat.done(2) && stat.done(3) && stat.done(4));  // bronze at least
                const lmap::GameItem* zombie = items.find(lmap::joaat("rodgersundeadrange.beginner"));
                CHECK(zombie != nullptr && zombie->kind == 'a' && zombie->progressKey == "rodgersundeadrange");
                CHECK(lmap::gameStatOf(*zombie, stat));
                CHECK(stat.base == lmap::joaat("highestmedal") && stat.qualifier == lmap::joaat("beginner") &&
                      stat.owner == lmap::joaat("rodgersundeadrange") && !stat.done(1) && stat.done(2));
                // The zombie range waits for its four courses; a range has three or four
                const auto& range = items.sets().at("rodgersundeadrange");
                CHECK(range.memberCount == 4 && range.progressKeys.size() == 1 &&
                      titleOf(range.progressKeys[0]) == "Rodgers Ranch Zombie Range");
                CHECK(items.sets().at("griffin3pointrange").memberCount == 3);
                lmap::GameSyncResolver ranges;
                std::vector<std::string> rangeKeys;
                ranges.resolve(items, {zombie->hash, lmap::joaat("rodgersundeadrange.intermediate"),
                                       lmap::joaat("rodgersundeadrange.advanced")}, rangeKeys);
                CHECK(rangeKeys.empty());
                ranges.resolve(items, {lmap::joaat("rodgersundeadrange.master")}, rangeKeys);
                CHECK(rangeKeys.size() == 1 && rangeKeys[0] == range.progressKeys[0]);
                // The statistics of the earlier kinds are unchanged
                CHECK(lmap::gameStatOf(*items.find(0x0C900C07u), stat));
                CHECK(stat.base == lmap::joaat("completionstate") && stat.qualifier == 0x0C900C07u &&
                      stat.owner == lmap::joaat("story000") && !stat.isBool && stat.done(1));
                CHECK(lmap::gameStatOf(*items.find(0xCBAC4A98u), stat) && stat.base == lmap::joaat("robbed") && stat.done(1));
                for (const auto& item : items.items()) {
                    const bool read = lmap::gameStatOf(item, stat);
                    CHECK(read == (std::string("tjmrqdhavxy").find(item.kind) != std::string::npos));
                    if (item.kind == 'm') CHECK(stat.isBool && stat.base == 0xA74BEE3Du && stat.done(1) && !stat.done(0));
                }
                std::printf("[PASS] Activities: 42 drone routes, 13 race challenges, 12 shooting ranges\n");
            }
            // Safes (1.13): ticked with the illegal operation they belong to. Circuits (kind v): the races of a
            // circuit, once the game counts as many different races won as the map has markers
            {
                size_t operations = 0, circuits = 0;
                for (const auto& item : items.items()) {
                    operations += item.kind == 'g' ? 1 : 0;
                    circuits += item.kind == 'v' ? 1 : 0;
                }
                CHECK(operations == 40 && circuits == 6);
                lmap::GameSyncResolver safes;
                std::vector<std::string> ticked;
                const uint32_t rvPark = lmap::joaat("compoundkingfishersbreedingcamp");
                safes.resolve(items, {rvPark}, ticked);
                CHECK(ticked.size() == 3);  // the operation and its two safes
                CHECK(std::find(ticked.begin(), ticked.end(), "mg:1090292") != ticked.end());
                CHECK(std::find(ticked.begin(), ticked.end(), "mg:1090293") != ticked.end());
                // An operation without a safe ticks its own marker only
                ticked.clear();
                safes.resolve(items, {lmap::joaat("compoundkingfishersfishingshacks")}, ticked);
                CHECK(ticked.size() == 1);
                std::vector<uint32_t> every;
                for (const auto& item : items.items()) if (item.kind == 'g') every.push_back(item.hash);
                ticked.clear();
                safes.resolve(items, every, ticked);
                CHECK(std::set<std::string>(ticked.begin(), ticked.end()).size() == 80);  // 40 operations, 40 safes

                const lmap::GameItem* mudClub = items.find(lmap::joaat("thrillbillymudclubgroup"));
                CHECK(mudClub != nullptr && mudClub->kind == 'v');
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*mudClub, stat));
                CHECK(stat.base == lmap::joaat("uniqueraceswon") && stat.qualifier == mudClub->hash &&
                      stat.owner == lmap::joaat("story000") && !stat.isBool);
                CHECK(!stat.done(0) && !stat.done(7) && stat.done(8));
                ticked.clear();
                safes.resolve(items, {mudClub->hash}, ticked);
                CHECK(ticked.size() == 8);
                std::printf("[PASS] Safes with their operation, race circuits\n");
            }
            // Towed ATMs (1.13, kind x): the game only counts them (stat robbed.atmrobberylocations), each rise
            // ticks the towable ATM the player was at. Positions and path of the session of 15 December
            {
                const lmap::GameItem* atm = items.find(lmap::joaat("atmrobberylocations"));
                CHECK(atm != nullptr && atm->kind == 'x');
                const auto* pool = items.pool(atm->progressKey);
                CHECK(pool != nullptr && pool->size() == 127);
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*atm, stat) && stat.base == lmap::joaat("robbed") && stat.owner == lmap::joaat("story000"));
                // Never from a hash alone: what was towed before the mod has no place
                std::vector<std::string> placed;
                lmap::GameSyncResolver atms;
                atms.resolve(items, {atm->hash}, placed);
                CHECK(placed.empty());

                const std::vector<std::pair<double, double>> first = {
                    {-6306, 4064}, {-6334, 3919}, {-6385, 3928}, {-6389, 3921}, {-6380, 3915}, {-6381, 3917}, {-6360, 3946}};
                const std::vector<std::pair<double, double>> second = {
                    {-6418, 3494}, {-6421, 3495}, {-6337, 2740}, {-6322, 2750}, {-6314, 2731}, {-6324, 2736}};
                double away = 0.0;
                CHECK(st.data.nearestKeyAlong(*pool, first, -6360, 3946, 150.0, 30.0, &away) == "mg:1090121" && away < 10.0);
                CHECK(st.data.nearestKeyAlong(*pool, second, -6324, 2736, 150.0, 30.0) == "mg:1090119");
                // A marker met on the way but left far behind is not the one
                CHECK(st.data.nearestKeyAlong(*pool, first, -6360, 4946, 150.0, 30.0).empty());
                CHECK(st.data.nearestKeyAlong(*pool, {}, -6360, 3946, 150.0, 30.0).empty());
                // Towed again: the same marker comes back, not its neighbour, even once collected
                const bool had = st.data.progress.isCollected("mg:1090121");
                st.data.progress.collected.insert("mg:1090121");
                CHECK(st.data.nearestKeyAlong(*pool, first, -6360, 3946, 150.0, 30.0) == "mg:1090121");
                if (!had) st.data.progress.collected.erase("mg:1090121");

                // One find per rise of one; the first reading and another save's value are only remembered
                lmap::CounterRise rise;
                CHECK(!rise.next(4) && !rise.next(4) && rise.next(5) && !rise.next(5));
                CHECK(!rise.next(0) && rise.next(1) && !rise.next(12) && rise.next(13));
                std::printf("[PASS] Towed ATMs: counter rises, nearest towable ATM of the path\n");
            }
            // Labs (1.13, kind y): the game only counts the optional tasks as a whole, so a rise ticks a lab
            // only when the player is right there. Position of the session of 15 December
            {
                const lmap::GameItem* lab = items.find(lmap::joaat("sidetaskscompleted"));
                CHECK(lab != nullptr && lab->kind == 'y' && lmap::isCounterKind('y') && lmap::isCounterKind('x'));
                const auto* pool = items.pool(lab->progressKey);
                CHECK(pool != nullptr && pool->size() == 20);
                lmap::GameStat stat;
                CHECK(lmap::gameStatOf(*lab, stat) && stat.base == lmap::joaat("sidetaskscompleted") &&
                      stat.qualifier == 0 && stat.owner == lmap::joaat("story000"));
                const lmap::CounterReach reach = lmap::counterReach('y');
                CHECK(reach.seconds == 10 && reach.fromPath < 66.0 &&  // two labs are 66 m apart at least
                       lmap::counterReach('x').seconds == 60);
                CHECK(st.data.nearestKeyAlong(*pool, {{-615, 1061}, {-631, 1066}}, -631, 1066, reach.fromPlayer, reach.fromPath) == "mg:1097658");
                // The lockup is larger than its marker: missed by 70 cm in game with a reach of 25 m
                CHECK(st.data.nearestKeyAlong(*pool, {{-721, 943}}, -721, 943, reach.fromPlayer, reach.fromPath) == "mg:1097654");
                // Another optional task ended a street away ticks nothing
                CHECK(st.data.nearestKeyAlong(*pool, {{-657, 970}}, -657, 970, reach.fromPlayer, reach.fromPath).empty());
                std::vector<std::string> placed;
                lmap::GameSyncResolver labs;
                labs.resolve(items, {lab->hash}, placed);
                CHECK(placed.empty());
                std::printf("[PASS] Labs: optional tasks counter, only right at a lab\n");
            }
            // Research probe of game statistics (stat_probe=1): one line per statistic
            {
                lmap::StatProbeEntry e;
                CHECK(lmap::parseStatProbeLine("stunt.jump.011ee08f int 0x1A2B3C4D 0x011EE08F", e));
                CHECK(e.label == "stunt.jump.011ee08f" && !e.isBool && e.base == 0x1A2B3C4Du && e.qualifier == 0x011EE08Fu);
                CHECK(lmap::parseStatProbeLine("meditation.2eeb9ddd bool 0xA74BEE3D 0x2EEB9DDD\r", e));
                CHECK(e.isBool && e.base == 0xA74BEE3Du && e.qualifier == 0x2EEB9DDDu);
                CHECK(lmap::parseStatProbeLine("count.meditations int 0x12345678 0x00000000", e) && e.qualifier == 0);
                CHECK(!lmap::parseStatProbeLine("# comment", e));
                CHECK(!lmap::parseStatProbeLine("", e));
                CHECK(!lmap::parseStatProbeLine("label float 0x1 0x2", e));
                CHECK(!lmap::parseStatProbeLine("label int 12 0x2", e));
                CHECK(!lmap::parseStatProbeLine("label int 0x1", e));
                CHECK(lmap::statProbeGroup("stunt.jump.011ee08f") == "stunt.jump");
                CHECK(lmap::statProbeGroup("count.meditations") == "count.meditations");

                // An owner of its own (a shooting range, a drone venue) as an optional last field
                CHECK(lmap::parseStatProbeLine("stunt.jump.011ee08f int 0x1A2B3C4D 0x011EE08F", e) && !e.hasOwner);
                CHECK(lmap::parseStatProbeLine("act.drone_route.capri.routea int 0x9164BFEF 0x00000012 0x00000034", e));
                CHECK(e.hasOwner && e.owner == 0x34u && e.qualifier == 0x12u);
                CHECK(!lmap::parseStatProbeLine("act.x int 0x1 0x2 nothex", e));
                CHECK(lmap::statProbeGroup("act.drone_route.capri.routea") == "act.drone_route");
                CHECK(lmap::statProbeGroup("act.race_won.063f3aef") == "act.race_won");

                // Activities are watched while playing: only a change after the first reading counts
                lmap::StatWatch watch;
                CHECK(lmap::StatWatch::watched("act.race_won.063f3aef") && !lmap::StatWatch::watched("stunt.jump.011ee08f"));
                int before = -1;
                CHECK(!watch.changed(7, 0, before));
                CHECK(!watch.changed(7, 0, before));
                CHECK(watch.changed(7, 1, before) && before == 0);
                CHECK(!watch.changed(7, 1, before));
                CHECK(!watch.changed(8, 5, before));

                // The list shipped: every activity, each statistic once
                std::ifstream list(assetsDir / "data" / "stat_probe.txt");
                CHECK(list.is_open());
                std::map<std::string, int> groups;
                std::set<std::tuple<uint32_t, uint32_t, uint32_t, bool>> ids;
                std::string text;
                while (std::getline(list, text)) {
                    if (text.empty() || text[0] == '#') continue;
                    CHECK(lmap::parseStatProbeLine(text, e));
                    ++groups[lmap::statProbeGroup(e.label)];
                    if (lmap::StatWatch::watched(e.label)) CHECK(ids.insert({e.base, e.qualifier, e.owner, e.hasOwner}).second);
                }
                CHECK(groups["act.race_won"] == 41 && groups["act.race_played"] == 41 && groups["act.challenge"] == 13);
                CHECK(groups["act.range"] == 42 && groups["act.range_runs"] == 42);
                CHECK(groups["act.drone_route"] == 42 && groups["act.drone_tries"] == 42 && groups["act.drone_found"] == 14);
                std::printf("[PASS] Research probe: activities with their own owner, changes watched while playing\n");
            }

            // Catch-up at load for 'p' items: the learnt marker of an id, kept on disk
            auto poolHashes = [&](const std::string& pool) {
                std::vector<uint32_t> out;
                for (const auto& item : items.items()) {
                    if (item.kind == 'p' && item.progressKey == pool) out.push_back(item.hash);
                }
                return out;
            };
            const std::vector<uint32_t> aholIds = poolHashes("ahol");
            const std::vector<uint32_t> watchIds = poolHashes("watch");
            CHECK(aholIds.size() == 112 && items.poolItemCount("ahol") == 112);
            CHECK(watchIds.size() == 34 && items.poolItemCount("watch") == 34);
            const std::filesystem::path learnedPath = std::filesystem::temp_directory_path() / "leonidanativemap_learned_test.txt";
            std::filesystem::remove(learnedPath);
            {
                lmap::LearnedItems learned;
                learned.load(learnedPath);
                CHECK(learned.size() == 0 && learned.find(aholIds[0]) == nullptr);
                CHECK(learned.add(aholIds[0], ahol->front()));
                CHECK(!learned.add(aholIds[0], ahol->back()));
                CHECK(learned.add(watchIds[0], ahol->front()));  // a marker of another pool: never used
            }
            lmap::LearnedItems learned;
            learned.load(learnedPath);
            CHECK(learned.size() == 2 && learned.find(aholIds[0]) && *learned.find(aholIds[0]) == ahol->front());
            std::vector<std::string> caught;
            lmap::GameSyncResolver catchUp;
            catchUp.resolve(items, {aholIds[0], watchIds[0]}, caught, &learned);
            CHECK(caught.size() == 1 && caught[0] == ahol->front());
            std::filesystem::remove(learnedPath);
            // A pool with as many ids as markers: all its markers once every id is found, only once
            caught.clear();
            std::vector<uint32_t> watchAllButOne(watchIds.begin(), watchIds.end() - 1);
            catchUp.resolve(items, watchAllButOne, caught, nullptr);
            CHECK(caught.empty());
            catchUp.resolve(items, {watchIds.back()}, caught, nullptr);
            CHECK(caught.size() == 34 && caught == *items.pool("watch"));
            caught.clear();
            catchUp.resolve(items, watchIds, caught, nullptr);
            CHECK(caught.empty());
            // ...never for a pool with fewer ids than markers
            CHECK(items.poolItemCount("hoop") < items.pool("hoop")->size());
            catchUp.resolve(items, poolHashes("hoop"), caught, nullptr);
            CHECK(caught.empty());
            // A category counter reported without a position means the whole category is found
            uint32_t catId = 0;
            for (const auto& item : items.items()) {
                if (item.kind == 'n' && item.progressKey == "cat_37aacdeb") catId = item.hash;
            }
            CHECK(catId == 0x37AACDEBu);
            catchUp.resolve(items, {catId}, caught, nullptr);
            CHECK(caught.size() == 24 && caught == *items.pool("cat_37aacdeb"));
            caught.clear();
            catchUp.resolve(items, {catId}, caught, nullptr);
            CHECK(caught.empty());
            std::printf("[PASS] Catch-up at load: learnt markers, complete pools and categories\n");
        }

        std::printf("[PASS] Game sync: %zu game items resolve to markers, add-only marking\n", items.items().size());
    }
    std::printf("[PASS] Datasets loaded: Gamersky=%zu markers, MapGenie=%zu markers\n",
                st.data.gamersky.markers.size(), st.data.mapgenie.markers.size());

    // 5. Headless Direct2D + WIC IconAtlas + Native Overlay + 3-Tab Control Menu render test
    Microsoft::WRL::ComPtr<ID3D11Device> d3dDev;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dCtx;
    D3D_FEATURE_LEVEL fl{};
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                      D3D11_SDK_VERSION, &d3dDev, &fl, &d3dCtx)));
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
    CHECK(SUCCEEDED(d3dDev.As(&dxgiDev)));
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory;
    D2D1_FACTORY_OPTIONS opts{};
    CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                      &opts, reinterpret_cast<void**>(d2dFactory.GetAddressOf()))));
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDev;
    CHECK(SUCCEEDED(d2dFactory->CreateDevice(dxgiDev.Get(), &d2dDev)));
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dCtx;
    CHECK(SUCCEEDED(d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dCtx)));

    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> rt;
    CHECK(SUCCEEDED(d2dCtx->CreateBitmap(D2D1::SizeU(1920, 1080), nullptr, 0, bp, &rt)));
    d2dCtx->SetTarget(rt.Get());

    lmap::IconAtlasManager icons;
    CHECK(icons.init(assetsDir, d2dCtx.Get()));
    CHECK(icons.gamerskyAtlas() != nullptr && icons.mapgenieAtlas() != nullptr);
    std::printf("[PASS] WIC decoded Gamersky & MapGenie icon atlases\n");

    lmap::UiRenderer ui;
    CHECK(ui.init(d2dFactory.Get(), d2dCtx.Get()));

    lmap::PlayerTelemetry tel{};
    tel.valid = true;
    tel.wx = 1000.0;
    tel.wy = 500.0;
    tel.wz = 12.0;

    // Test passive native-map pin projection & hover card
    st.menuOpen = false;
    st.hoveredMarker = {lmap::MapSource::Gamersky, 0};
    ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f);
    CHECK(!st.visiblePins.empty());
    std::printf("[PASS] Native map projection rendered %zu visible markers in viewport\n", st.visiblePins.size());

    // Test every language across all 3 tabs, including the language and sync delay buttons.
    st.menuOpen = true;
    st.pinnedMarker = {lmap::MapSource::Gamersky, 0};
    bool foundSyncMinus = false, foundSyncPlus = false, foundLangBtn = false;
    bool foundMinimapBlips = false, foundMinimapOverlay = false;
    bool foundMinimapMaxMinus = false, foundMinimapMaxPlus = false;
    for (const char* lang : {"zh", "en", "fr", "ru", "es"}) {  // es: no file, English shown
        st.cfg.uiLanguage = lang;
        st.texts.load(assetsDir / "data" / "lang", lang);
        for (int t = 0; t < 3; ++t) {
            st.activeTab = static_cast<lmap::MenuTab>(t);
            ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f);
            CHECK(!st.buttons.empty());
            for (const auto& r : st.menuRows) {
                if (t == 2 && r.kind == lmap::MenuListRow::Kind::SettingItem) {
                    if (r.settingId == lmap::SET_MINIMAP_BLIPS) foundMinimapBlips = true;
                    if (r.settingId == lmap::SET_MINIMAP_OVERLAY) foundMinimapOverlay = true;
                }
            }
            for (const auto& b : st.buttons) {
                if (b.id == lmap::BTN_LANG_TOGGLE) foundLangBtn = true;
                if (t == 2 && b.id == lmap::SET_SYNC_DELAY_MINUS) foundSyncMinus = true;
                if (t == 2 && b.id == lmap::SET_SYNC_DELAY_PLUS) foundSyncPlus = true;
                if (t == 2 && b.id == lmap::SET_MINIMAP_MAX_ICONS_MINUS) foundMinimapMaxMinus = true;
                if (t == 2 && b.id == lmap::SET_MINIMAP_MAX_ICONS_PLUS) foundMinimapMaxPlus = true;
            }
        }
    }
    CHECK(foundSyncMinus && foundSyncPlus && foundLangBtn &&
          foundMinimapBlips && foundMinimapOverlay && foundMinimapMaxMinus && foundMinimapMaxPlus);

    {
        // Own presets in the menu, with real clicks and keys (files in the temporary folder)
        const auto tmpDir = std::filesystem::temp_directory_path() / "leonidanativemap_menu_test";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir);
        const auto oldFilters = st.data.filtersPath, oldPresets = st.data.presetsPath, oldIni = st.iniPath;
        st.data.filtersPath = tmpDir / "filters.txt";
        st.data.presetsPath = tmpDir / "presets.txt";
        st.iniPath = tmpDir / "test.ini";
        auto& mg = st.data.mapgenie;
        lmap::SharedBridge bridge;
        lmap::InputController input;
        bool menuClosed = false;
        input.setCallbacks([&](bool open) { menuClosed = !open; });
        auto draw = [&] { ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f); };
        auto rectOf = [&](int id, D2D1_RECT_F& r) {
            for (const auto& b : st.buttons) if (b.id == id) { r = b.rect; return true; }
            return false;
        };
        auto shown = [&](int id) { D2D1_RECT_F r{}; draw(); return rectOf(id, r); };
        auto hover = [&](int id) {
            D2D1_RECT_F r{};
            draw();
            if (!rectOf(id, r)) return false;
            input.onMouseMove(st, (r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f);
            draw();
            return true;
        };
        auto click = [&](int id) {
            D2D1_RECT_F r{};
            if (!hover(id) || !rectOf(id, r)) return false;
            input.onLButtonDown(st, bridge, tel, (r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f);
            draw();
            return true;
        };
        // As Windows sends them: the key, then its character
        auto type = [&](const wchar_t* text) {
            for (const wchar_t* c = text; *c; ++c) { input.onKeyDown(st, bridge, tel, towupper(*c)); input.onChar(st, *c); }
        };
        const int P0 = lmap::BTN_USER_PRESET_0, D0 = lmap::BTN_USER_PRESET_DEL_0;

        st.pinnedMarker = {};
        st.activeTab = lmap::MenuTab::Filters;
        mg.setAllCategories(false);
        mg.categories[0].enabled = true;
        CHECK(shown(lmap::BTN_USER_PRESET_ADD) && !shown(P0));
        CHECK(click(lmap::BTN_USER_PRESET_ADD) && st.presetNaming && st.typingText());
        type(L"Banana");  // N is the menu key: it must be typed, not close the menu
        CHECK(!menuClosed && st.presetName == L"Banana");
        input.onKeyDown(st, bridge, tel, VK_BACK);
        CHECK(st.presetName == L"Banan");
        input.onKeyDown(st, bridge, tel, VK_RETURN);
        CHECK(!st.presetNaming && st.data.presets.size() == 1 && st.data.presets[0].name == L"Banan");
        CHECK(std::filesystem::exists(st.data.presetsPath));

        CHECK(click(lmap::BTN_PRESET_ALL) && mg.categories[1].enabled);
        CHECK(click(P0) && mg.categories[0].enabled && !mg.categories[1].enabled && st.data.presetShown(0));
        {
            // The preset applied is also the selection found at the next start
            mg.setAllCategories(true);
            CHECK(st.data.loadFilters(st.data.filtersPath) && st.data.presetShown(0));
        }

        // Escape leaves the naming, not the menu; an empty name saves nothing
        CHECK(click(lmap::BTN_USER_PRESET_ADD));
        input.onKeyDown(st, bridge, tel, VK_RETURN);
        CHECK(st.data.presets.size() == 1 && st.presetNaming);
        input.onKeyDown(st, bridge, tel, VK_ESCAPE);
        CHECK(!st.presetNaming && !menuClosed && st.data.presets.size() == 1);

        // Deleting takes two clicks, and another click gives up
        CHECK(hover(P0) && click(D0) && st.data.presets.size() == 1 && st.presetDeleteArmed == 0);
        CHECK(click(lmap::BTN_PRESET_NONE) && st.presetDeleteArmed < 0 && st.data.presets.size() == 1);
        CHECK(hover(P0) && click(D0) && click(D0) && st.data.presets.empty());

        // A full list stays inside the menu, above a usable list of categories
        for (size_t i = 0; i < lmap::MapDataStore::kMaxPresets; ++i) st.data.storePreset(std::to_wstring(i) + L" A rather long preset name");
        CHECK(st.data.presets[0].name.size() <= lmap::MapDataStore::kMaxPresetName);
        CHECK(shown(P0 + static_cast<int>(lmap::MapDataStore::kMaxPresets) - 1) && shown(lmap::BTN_USER_PRESET_ADD));
        for (const auto& b : st.buttons) {
            if (b.id < lmap::BTN_USER_PRESET_ADD) continue;
            CHECK(b.rect.left >= st.menuRect.left && b.rect.right <= st.menuRect.right && b.rect.bottom <= st.menuRect.bottom);
        }
        CHECK(st.listRect.bottom - st.listRect.top > 300.0f);

        st.data.presets.clear();
        st.data.filtersPath = oldFilters;
        st.data.presetsPath = oldPresets;
        st.iniPath = oldIni;
        mg.applyPresetCoreCollectibles();
        st.data.gamersky.applyPresetCoreCollectibles();
        std::filesystem::remove_all(tmpDir);
        std::printf("[PASS] Own filter presets in the menu: name typed, applied, deleted in two clicks\n");
    }

    // Test optional nearby gameplay HUD
    st.nativeMap.active = false;
    st.menuOpen = false;
    st.cfg.showNearbyHud = true;
    ui.render(d2dCtx.Get(), st, icons, tel, 1920.0f, 1080.0f);

    ui.shutdown();
    icons.shutdown();
    CoUninitialize();
    std::printf("[PASS] All Direct2D render passes succeeded (NativeMap + 3-Tab Menu + DetailCard + NearbyHUD)\n");
    return 0;
}
