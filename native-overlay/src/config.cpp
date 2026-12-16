#include "config.h"
#include "ui_strings.h"
#include "json_mini.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace lmap {

namespace {
std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool parseBool(const std::string& v, bool def) {
    std::string l = toLower(trim(v));
    if (l == "1" || l == "true" || l == "yes" || l == "on") return true;
    if (l == "0" || l == "false" || l == "no" || l == "off") return false;
    return def;
}
}  // namespace

UINT Config::parseKeyName(const std::string& name, UINT fallback) {
    std::string u = trim(name);
    for (char& c : u) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (u.empty() || u == "NONE") return 0;
    if (u.size() == 1 && ((u[0] >= 'A' && u[0] <= 'Z') || (u[0] >= '0' && u[0] <= '9'))) {
        return static_cast<UINT>(u[0]);
    }
    if (u.size() >= 2 && u[0] == 'F') {
        int n = std::atoi(u.c_str() + 1);
        if (n >= 1 && n <= 12) return static_cast<UINT>(VK_F1 + n - 1);
    }
    if (u == "HOME") return VK_HOME;
    if (u == "END") return VK_END;
    if (u == "PGUP" || u == "PAGEUP") return VK_PRIOR;
    if (u == "PGDN" || u == "PAGEDOWN") return VK_NEXT;
    if (u == "TAB") return VK_TAB;
    if (u == "DELETE" || u == "DEL") return VK_DELETE;
    if (u == "INSERT" || u == "INS") return VK_INSERT;
    if (u == "[" || u == "OEM_4" || u == "LBRACKET") return VK_OEM_4;
    if (u == "]" || u == "OEM_6" || u == "RBRACKET") return VK_OEM_6;
    if (u.size() == 7 && u.rfind("NUMPAD", 0) == 0 && u[6] >= '0' && u[6] <= '9') {
        return static_cast<UINT>(VK_NUMPAD0 + (u[6] - '0'));
    }
    if (u.rfind("0X", 0) == 0) {
        return static_cast<UINT>(std::strtoul(u.c_str() + 2, nullptr, 16));
    }
    return fallback;
}

void Config::parseKeys() {
    menuKey          = parseKeyName(menuKeyName, 'N');
    overlayToggleKey = parseKeyName(overlayToggleKeyName, 'O');
    quickCollectKey  = parseKeyName(quickCollectKeyName, 'C');
    quickTeleportKey = parseKeyName(quickTeleportKeyName, 'G');
    quickSourceKey   = parseKeyName(quickSourceKeyName, VK_TAB);
    syncMinusKey     = parseKeyName(syncMinusKeyName, VK_OEM_4);
    syncPlusKey      = parseKeyName(syncPlusKeyName, VK_OEM_6);
}

std::string Config::normalizeLanguage(const std::string& value) {
    std::string v = value;
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
    std::string l = v;
    std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (l == "en" || l == "english") return "en";
    if (l == "fr" || l == "french") return "fr";
    if (l == "ru" || l == "russian") return "ru";
    if (l == "zh" || l == "cn" || l == "chinese") return "zh";
    return v;
}

void Config::resolveLanguage(const std::filesystem::path& langDir) {
    if (uiLanguage.empty()) uiLanguage = chooseInitialLanguage(langDir);
    if (!sourceInIni && isChinese()) source = MapSource::Gamersky;
}

bool Config::load(const std::filesystem::path& iniPath) {
    parseKeys();
    std::ifstream f(iniPath);
    if (!f.is_open()) {
        save(iniPath);
        return false;
    }
    std::string line;
    while (std::getline(f, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string k = toLower(trim(t.substr(0, eq)));
        std::string v = trim(t.substr(eq + 1));

        if (k == "menu_key") menuKeyName = v;
        else if (k == "overlay_toggle_key") overlayToggleKeyName = v;
        else if (k == "quick_collect_key") quickCollectKeyName = v;
        else if (k == "quick_teleport_key") quickTeleportKeyName = v;
        else if (k == "quick_source_key") quickSourceKeyName = v;
        else if (k == "sync_minus_key") syncMinusKeyName = v;
        else if (k == "sync_plus_key") syncPlusKeyName = v;
        else if (k == "ui_language" || k == "language") {
            uiLanguage = normalizeLanguage(v);
        } else if (k == "source") {
            sourceInIni = true;
            std::string l = toLower(v);
            if (l == "mapgenie" || l == "en") source = MapSource::MapGenie;
            else if (l == "both" || l == "all") source = MapSource::Both;
            else source = MapSource::Gamersky;
        } else if (k == "overlay_enabled") {
            overlayEnabled = parseBool(v, true);
        } else if (k == "show_detail_on_hover") {
            showDetailOnHover = parseBool(v, true);
        } else if (k == "hide_collected") {
            hideCollected = parseBool(v, false);
        } else if (k == "show_nearby_hud") {
            showNearbyHud = parseBool(v, false);
        } else if (k == "show_map_banner") {
            showMapBanner = parseBool(v, true);
        } else if (k == "show_tracker") {
            showTracker = parseBool(v, true);
        } else if (k == "minimap_blips") {
            minimapBlips = std::clamp(std::atoi(v.c_str()), 0, 40);
        } else if (k == "minimap_blip_range") {
            minimapBlipRange = std::clamp(std::atoi(v.c_str()), 20, 5000);
        } else if (k == "minimap_blip_style") {
            if (!v.empty()) minimapBlipStyle = v;
        } else if (k == "minimap_overlay") {
            minimapOverlay = parseBool(v, true);
        } else if (k == "minimap_overlay_range") {
            minimapOverlayRange = std::clamp(std::atoi(v.c_str()), 80, 600);
        } else if (k == "minimap_rect_x") {
            minimapRectX = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
        } else if (k == "minimap_rect_y") {
            minimapRectY = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.0f, 1.0f);
        } else if (k == "minimap_rect_w") {
            minimapRectW = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.05f, 0.40f);
        } else if (k == "minimap_rect_h") {
            minimapRectH = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.05f, 0.40f);
        } else if (k == "minimap_icon_scale") {
            minimapIconScale = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.5f, 1.5f);
        } else if (k == "minimap_max_icons") {
            minimapMaxIcons = std::clamp(std::atoi(v.c_str()), 5, 40);
        } else if (k == "cursor_probe") {
            cursorProbe = std::clamp(std::atoi(v.c_str()), 0, 2);
        } else if (k == "stat_probe") {
            statProbe = parseBool(v, false);
        } else if (k == "minimap_blip_catalog") {
            minimapBlipCatalog = parseBool(v, false);
        } else if (k == "game_sync") {
            gameSync = parseBool(v, true);
        } else if (k == "tracker_x") {
            trackerX = std::clamp(static_cast<float>(std::atof(v.c_str())), -1.0f, 16384.0f);
        } else if (k == "tracker_y") {
            trackerY = std::clamp(static_cast<float>(std::atof(v.c_str())), -1.0f, 16384.0f);
        } else if (k == "tracker_corner") {
            if (v == "top-left") trackerCorner = 0;
            else if (v == "bottom-left") trackerCorner = 2;
            else if (v == "bottom-right") trackerCorner = 3;
            else trackerCorner = 1;
        } else if (k == "icon_scale") {
            iconScale = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.5f, 2.0f);
        } else if (k == "overlay_opacity") {
            overlayOpacity = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.3f, 1.0f);
        } else if (k == "menu_opacity") {
            menuOpacity = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.4f, 1.0f);
        } else if (k == "sync_delay_ms") {
            syncDelayMs = std::clamp(std::atoi(v.c_str()), -50, 150);
        } else if (k == "auto_sync") {
            autoSync = parseBool(v, true);
        } else if (k == "offset_wx") {
            offsetWx = std::clamp(std::atof(v.c_str()), -500.0, 500.0);
        } else if (k == "offset_wy") {
            offsetWy = std::clamp(std::atof(v.c_str()), -500.0, 500.0);
        } else if (k == "cal_ax") {
            double val = std::atof(v.c_str());
            if (std::fabs(val) > 1e-9) cal.ax = val;
        } else if (k == "cal_bx") {
            cal.bx = std::atof(v.c_str());
        } else if (k == "cal_ay") {
            double val = std::atof(v.c_str());
            if (std::fabs(val) > 1e-9) cal.ay = val;
        } else if (k == "cal_by") {
            cal.by = std::atof(v.c_str());
        }
    }
    parseKeys();
    return true;
}

bool Config::save(const std::filesystem::path& iniPath) const {
    std::error_code ec;
    std::filesystem::create_directories(iniPath.parent_path(), ec);
    std::ofstream f(iniPath);
    if (!f.is_open()) return false;

    const char* srcStr = source == MapSource::MapGenie ? "mapgenie"
                       : (source == MapSource::Both ? "both" : "gamersky");

    f << "# LeonidaNativeMap configuration (Native World Map Overlay - Keyboard & Mouse)\n";
    f << "# Hotkeys: A-Z, 0-9, F1-F12, Insert, Delete, Home, End, PageUp, PageDown, Tab, Numpad0-Numpad9, [, ], 0xNN, or none\n";
    f << "# Live motion-sync tuning on native map defaults to '[' (-5ms) and ']' (+5ms)\n\n";
    f << "[keys]\n";
    f << "menu_key=" << menuKeyName << "\n";
    f << "overlay_toggle_key=" << overlayToggleKeyName << "\n";
    f << "quick_collect_key=" << quickCollectKeyName << "\n";
    f << "quick_teleport_key=" << quickTeleportKeyName << "\n";
    f << "quick_source_key=" << quickSourceKeyName << "\n";
    f << "sync_minus_key=" << syncMinusKeyName << "\n";
    f << "sync_plus_key=" << syncPlusKeyName << "\n\n";

    f << "[overlay]\n";
    f << "ui_language=" << (uiLanguage.empty() ? "en" : uiLanguage) << "\n";
    f << "source=" << srcStr << "\n";
    f << "overlay_enabled=" << (overlayEnabled ? 1 : 0) << "\n";
    f << "show_detail_on_hover=" << (showDetailOnHover ? 1 : 0) << "\n";
    f << "hide_collected=" << (hideCollected ? 1 : 0) << "\n";
    f << "show_nearby_hud=" << (showNearbyHud ? 1 : 0) << "\n";
    f << "show_map_banner=" << (showMapBanner ? 1 : 0) << "\n";
    f << "show_tracker=" << (showTracker ? 1 : 0) << "\n";
    {
        const char* corners[] = {"top-left", "top-right", "bottom-left", "bottom-right"};
        f << "tracker_corner=" << corners[std::clamp(trackerCorner, 0, 3)] << "\n";
    }
    f << "game_sync=" << (gameSync ? 1 : 0) << "\n";
    f << "minimap_blips=" << minimapBlips << "\n";
    f << "minimap_blip_range=" << minimapBlipRange << "\n";
    f << "minimap_blip_style=" << minimapBlipStyle << "\n";
    f << "minimap_overlay=" << (minimapOverlay ? 1 : 0) << "\n";
    f << "minimap_overlay_range=" << minimapOverlayRange << "\n";
    f << "minimap_rect_x=" << minimapRectX << "\n";
    f << "minimap_rect_y=" << minimapRectY << "\n";
    f << "minimap_rect_w=" << minimapRectW << "\n";
    f << "minimap_rect_h=" << minimapRectH << "\n";
    f << "minimap_icon_scale=" << minimapIconScale << "\n";
    f << "minimap_max_icons=" << minimapMaxIcons << "\n";
    if (minimapBlipCatalog) f << "minimap_blip_catalog=1\n";
    if (statProbe) f << "stat_probe=1\n";
    if (cursorProbe) f << "cursor_probe=" << cursorProbe << "\n";
    f << "tracker_x=" << trackerX << "\n";
    f << "tracker_y=" << trackerY << "\n";
    f << "icon_scale=" << iconScale << "\n";
    f << "overlay_opacity=" << overlayOpacity << "\n";
    f << "menu_opacity=" << menuOpacity << "\n";
    f << "sync_delay_ms=" << syncDelayMs << "\n";
    f << "auto_sync=" << (autoSync ? 1 : 0) << "\n\n";

    f << "[calibration]\n";
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "offset_wx=%.2f\noffset_wy=%.2f\ncal_ax=%.12e\ncal_bx=%.10f\ncal_ay=%.12e\ncal_by=%.10f\n",
                  offsetWx, offsetWy, cal.ax, cal.bx, cal.ay, cal.by);
    f << buf;
    return true;
}

bool ProgressStore::load(const std::filesystem::path& jsonPath) {
    std::ifstream f(jsonPath, std::ios::binary);
    if (!f.is_open()) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    Json root;
    if (!Json::parse(ss.str(), root)) return false;
    collected.clear();
    if (auto* arr = root.get("collected"); arr && arr->isArray()) {
        for (const auto& el : arr->arr) {
            if (el.isString()) collected.insert(el.str);
        }
    }
    return true;
}

bool ProgressStore::save(const std::filesystem::path& jsonPath) const {
    std::error_code ec;
    std::filesystem::create_directories(jsonPath.parent_path(), ec);
    std::ofstream f(jsonPath, std::ios::binary);
    if (!f.is_open()) return false;
    f << "{\"collected\":[";
    bool first = true;
    for (const auto& k : collected) {
        if (!first) f << ',';
        first = false;
        f << Json::escape(k);
    }
    f << "]}";
    return true;
}

}  // namespace lmap
