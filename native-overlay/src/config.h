#pragma once
#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include "coords.h"

namespace lmap {

enum class MapSource : int {
    Gamersky = 0,  // 游民星空 中文
    MapGenie = 1,  // MapGenie EN
    Both     = 2,  // 双源合并
};


struct Config {
    // Keyboard-only hotkeys (no gamepad bindings)
    UINT menuKey          = 'N';       // Open/close Control Menu
    UINT overlayToggleKey = 'O';       // Show/hide markers on native game map
    UINT quickCollectKey  = 'C';       // Toggle collected on hovered marker (on native map)
    UINT quickTeleportKey = 'G';       // Teleport to hovered marker (on native map)
    UINT quickSourceKey   = VK_TAB;    // Cycle marker source (Gamersky / MapGenie / Both)
    UINT syncMinusKey     = VK_OEM_4;  // Decrease motion sync delay (-5ms)
    UINT syncPlusKey      = VK_OEM_6;  // Increase motion sync delay (+5ms)
    std::string menuKeyName          = "N";
    std::string overlayToggleKeyName = "O";
    std::string quickCollectKeyName  = "C";
    std::string quickTeleportKeyName = "G";
    std::string quickSourceKeyName   = "Tab";
    std::string syncMinusKeyName     = "[";
    std::string syncPlusKeyName      = "]";

    // Overlay display & motion-sync settings
    // Code of a data/lang/<code>.txt file ("en", "fr", "zh", "pt-BR"…); empty until chosen
    std::string uiLanguage;
    MapSource source       = MapSource::MapGenie;
    bool sourceInIni       = false;  // "source" read from the .ini: the language does not choose it
    bool overlayEnabled    = true;
    bool showDetailOnHover = true;
    bool hideCollected     = false;
    bool showNearbyHud     = false;
    bool showMapBanner     = true;
    bool showTracker       = true;
    bool gameSync          = true;   // tick markers the game itself reports as found
    int minimapBlips       = 0;      // game blips on the nearest uncollected markers (0 = off, max 40)
    int minimapBlipRange   = 300;    // metres around the player
    std::string minimapBlipStyle = "blip_style_pickup_object";
    bool minimapOverlay    = true;   // PNG icon overlay on the in-game minimap
    int minimapOverlayRange = 220;   // metres around the player (80..600)
    float minimapRectX     = 0.0175f; // normalized minimap left (0..1), verified 16:9 HUD rect
    float minimapRectY     = 0.8220f; // normalized minimap top (0..1)
    float minimapRectW     = 0.1551f; // normalized minimap width (0.05..0.40)
    float minimapRectH     = 0.1564f; // normalized minimap height (0.05..0.40)
    float minimapIconScale = 0.78f;  // minimap PNG icon scale (0.5..1.5)
    int minimapMaxIcons    = 10;     // max minimap PNG icons (5..40)
    int cursorProbe = 0;  // research: 1 marks the map centre and pan target on the map, 2 also logs map object changes (cursor_probe.txt)
    bool statProbe = false;  // research: read the statistics of data/stat_probe.txt once, results to stat_probe_results.txt
    bool minimapBlipCatalog = false;  // research: show the candidates of data/minimap_catalog.txt around the player once
    float trackerX         = -1.0f;  // free position in DIPs after a mouse drag; negative = use trackerCorner
    float trackerY         = -1.0f;
    int trackerCorner      = 1;  // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    float iconScale        = 1.0f;
    float overlayOpacity   = 0.94f;
    float menuOpacity      = 0.94f;
    int syncDelayMs        = 40;     // Pipeline latency compensation in ms (-50..150, live-tunable via '[' / ']')
    bool autoSync          = true;   // Auto-estimate syncDelayMs from live map frame time + Frame Generation
    double offsetWx        = 0.0;
    double offsetWy        = 0.0;

    Calibration cal;

    void parseKeys();
    bool load(const std::filesystem::path& iniPath);
    // After load: the Windows language when none is set, and Gamersky by default for Chinese
    void resolveLanguage(const std::filesystem::path& langDir);
    bool isChinese() const { return uiLanguage == "zh"; }
    // "english", "French", "cn"… -> "en", "fr", "zh"; any other code kept as written
    static std::string normalizeLanguage(const std::string& value);
    bool save(const std::filesystem::path& iniPath) const;

    static UINT parseKeyName(const std::string& name, UINT fallback);
};

struct ProgressStore {
    std::unordered_set<std::string> collected;

    bool isCollected(const std::string& key) const {
        return collected.find(key) != collected.end();
    }

    bool toggle(const std::string& key) {
        auto it = collected.find(key);
        if (it != collected.end()) {
            collected.erase(it);
            return false;
        }
        collected.insert(key);
        return true;
    }

    bool load(const std::filesystem::path& jsonPath);
    bool save(const std::filesystem::path& jsonPath) const;
};

}  // namespace lmap
