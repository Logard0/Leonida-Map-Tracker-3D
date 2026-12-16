#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include "game_sync.h"

namespace lmap {

struct PlayerTelemetry {
    bool valid = false;
    double wx = 0.0;
    double wy = 0.0;
    double wz = 0.0;
    float pedHeadingRad = 0.0f;
    float camHeadingRad = 0.0f;
    float camHeadingDeg = 0.0f;  // Gameplay camera yaw in degrees [0, 360): 0 = North (+Y), +CCW (90 = West/-X)
    float speedMs = 0.0f;        // Smoothed speed in m/s
    bool headingValid = false;
    bool inVehicle = false;
    bool screenFadedOut = false;
    uint64_t tickCount = 0;
};

struct TeleportRequest {
    bool pending = false;
    double wx = 0.0;
    double wy = 0.0;
    std::string label;
    // Texts of the player's language (UTF-8), chosen by the overlay thread for the script thread
    std::string notReadyText;
    std::string doneFormat;  // "%s (%.0f, %.0f, Z=%.1f)" conversions, as the English one
};

struct SharedBridge {
    void* gameBase = nullptr;
    uint32_t gameVersion = 0;

    std::mutex telemetryMtx;
    PlayerTelemetry telemetry;

    std::mutex tpMtx;
    TeleportRequest tpReq;

    std::atomic<bool> menuOpen{false};
    std::atomic<bool> nativeMapOpen{false};
    std::atomic<bool> typingText{false};  // a text field of the menu has the keyboard: no hotkeys
    std::atomic<bool> toggleMenuRequested{false};
    std::atomic<bool> toggleOverlayRequested{false};
    std::atomic<bool> quickCollectRequested{false};
    std::atomic<bool> quickTeleportRequested{false};
    std::atomic<bool> quickSourceRequested{false};
    std::atomic<int>  syncDelayNudge{0};  // +/- steps from '[' and ']' hotkeys
    std::atomic<bool> shutdownRequested{false};

    // Game progress sync: the script thread queues hashes the game reports as found,
    // the overlay thread turns them into collected markers.
    std::atomic<bool> gameSyncEnabled{true};
    std::mutex foundMtx;
    std::vector<uint32_t> foundHashes;

    // Items matched by position: hash plus where the player stood when the game first reported it.
    struct FoundAt {
        uint32_t hash = 0;
        double wx = 0.0;
        double wy = 0.0;
        // Where the player went in the last minutes (base jumps: reported at the landing), oldest first
        std::vector<std::pair<double, double>> trail;
    };
    std::vector<FoundAt> foundAt;

    // Minimap blips: the overlay thread publishes the nearest uncollected
    // markers, the script thread keeps one game blip on each.
    struct MinimapTarget {
        uint64_t id = 0;
        double wx = 0.0;
        double wy = 0.0;
        uint32_t style = 0;   // style hash, 0: the default style
        uint32_t sprite = 0;  // sprite hash, 0: the style's own icon
        int rule = -1;        // index of the icon rule, for the log
        uint32_t label = 0;   // text key of the game's card, 0: none
    };
    std::mutex minimapMtx;
    std::vector<MinimapTarget> minimapTargets;
    uint64_t minimapVersion = 0;

    void setMinimapTargets(std::vector<MinimapTarget>&& targets) {
        std::lock_guard<std::mutex> lk(minimapMtx);
        minimapTargets = std::move(targets);
        ++minimapVersion;
    }

    // True (and out filled) when the list changed since seenVersion.
    bool takeMinimapTargets(uint64_t& seenVersion, std::vector<MinimapTarget>& out) {
        std::lock_guard<std::mutex> lk(minimapMtx);
        if (seenVersion == minimapVersion) return false;
        seenVersion = minimapVersion;
        out = minimapTargets;
        return true;
    }

    void pushFoundAt(uint32_t hash, double wx, double wy, std::vector<std::pair<double, double>> trail = {}) {
        std::lock_guard<std::mutex> lk(foundMtx);
        foundAt.push_back({hash, wx, wy, std::move(trail)});
    }

    void takeFoundAt(std::vector<FoundAt>& out) {
        std::lock_guard<std::mutex> lk(foundMtx);
        out.insert(out.end(), foundAt.begin(), foundAt.end());
        foundAt.clear();
    }

    void pushFound(uint32_t hash) {
        std::lock_guard<std::mutex> lk(foundMtx);
        foundHashes.push_back(hash);
    }

    void takeFound(std::vector<uint32_t>& out) {
        std::lock_guard<std::mutex> lk(foundMtx);
        out.insert(out.end(), foundHashes.begin(), foundHashes.end());
        foundHashes.clear();
    }

    void updateTelemetry(const PlayerTelemetry& t) {
        std::lock_guard<std::mutex> lk(telemetryMtx);
        telemetry = t;
    }

    PlayerTelemetry readTelemetry() {
        std::lock_guard<std::mutex> lk(telemetryMtx);
        return telemetry;
    }

    void requestTeleport(double wx, double wy, const std::string& label,
                         const std::string& notReadyText, const std::string& doneFormat) {
        std::lock_guard<std::mutex> lk(tpMtx);
        tpReq.pending = true;
        tpReq.wx = wx;
        tpReq.wy = wy;
        tpReq.label = label;
        tpReq.notReadyText = notReadyText;
        tpReq.doneFormat = doneFormat;
    }

    bool takeTeleport(TeleportRequest& out) {
        std::lock_guard<std::mutex> lk(tpMtx);
        if (!tpReq.pending) return false;
        out = tpReq;
        tpReq.pending = false;
        return true;
    }
};

}  // namespace lmap
