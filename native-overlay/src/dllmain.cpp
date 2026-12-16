#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include "game_sync.h"
#include "overlay_window.h"
#include "shared_state.h"
#include "vicehook_dyn.h"

namespace {

HMODULE g_module = nullptr;
lmap::SharedBridge g_bridge;
lmap::OverlayWindow g_overlay;
std::atomic<bool> g_registered{false};

std::filesystem::path resolvePluginDataDir(HMODULE mod) {
    wchar_t pathBuf[MAX_PATH * 2] = {};
    DWORD len = GetModuleFileNameW(mod, pathBuf, static_cast<DWORD>(std::size(pathBuf)));
    std::filesystem::path modPath = (len > 0) ? std::filesystem::path(pathBuf) : std::filesystem::current_path();
    // Share the LeonidaMap data/icons/progress folder beside the .asi!
    return modPath.parent_path() / "LeonidaMap";
}

void onViceHookKey(DWORD key, WORD /*repeats*/, BYTE /*scanCode*/, BOOL /*isExtended*/,
                   BOOL /*isWithAlt*/, BOOL wasDownBefore, BOOL isUpNow) {
    if (isUpNow || wasDownBefore) return;
    // When the overlay menu is open or accepting text input, OverlayWindow's WndProc owns
    // keyboard input; skip ViceHook hotkeys here to avoid double-triggering on the same press.
    if (g_bridge.menuOpen.load(std::memory_order_relaxed) ||
        g_bridge.typingText.load(std::memory_order_acquire)) {
        return;
    }
    const auto& cfg = g_overlay.config();
    if (cfg.menuKey != 0 && key == cfg.menuKey) {
        g_bridge.toggleMenuRequested.store(true, std::memory_order_release);
    } else if (cfg.overlayToggleKey != 0 && key == cfg.overlayToggleKey) {
        g_bridge.toggleOverlayRequested.store(true, std::memory_order_release);
    } else if (g_bridge.nativeMapOpen.load(std::memory_order_relaxed)) {
        if (cfg.quickCollectKey != 0 && key == cfg.quickCollectKey) {
            g_bridge.quickCollectRequested.store(true, std::memory_order_release);
        } else if (cfg.quickTeleportKey != 0 && key == cfg.quickTeleportKey) {
            g_bridge.quickTeleportRequested.store(true, std::memory_order_release);
        } else if (cfg.quickSourceKey != 0 && key == cfg.quickSourceKey) {
            g_bridge.quickSourceRequested.store(true, std::memory_order_release);
        } else if (cfg.syncMinusKey != 0 && key == cfg.syncMinusKey) {
            g_bridge.syncDelayNudge.fetch_sub(1, std::memory_order_relaxed);
        } else if (cfg.syncPlusKey != 0 && key == cfg.syncPlusKey) {
            g_bridge.syncDelayNudge.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

// Verified GTA VI build 1794606036 native IDs (from ViceHook SDK)
constexpr uint64_t kIdSetEntityInvincible = 0x3BD903475A3C78C9ull;  // (Entity, BOOL)
constexpr uint64_t kIdSetEntityVelocity   = 0x91692E90E3664484ull;  // (Entity, Vector3)

struct ActiveTeleport {
    bool active = false;
    lmap::TeleportRequest req{};
    vh::Entity target{};
    vh::Ped ped{};
    float x = 0.0f;
    float y = 0.0f;
    float holdZ = 150.0f;
    float fallbackZ = 12.0f;
    int ticksElapsed = 0;
    int collisionLoadedTicks = 0;
    ULONGLONG startMs = 0;
    ULONGLONG collisionReadyMs = 0;
    bool frozen = false;
    bool invinciblePed = false;
    bool invincibleTarget = false;
};

void restoreTeleportProtection(ActiveTeleport& tp, bool hasSetInvincible) {
    using namespace vh::natives;
    if (tp.target.valid() && doesEntityExist(tp.target)) {
        if (tp.frozen) {
            freezeEntityPosition(tp.target, FALSE);
        }
        if (tp.invincibleTarget && hasSetInvincible) {
            vh::invoke<void>(kIdSetEntityInvincible, tp.target, static_cast<BOOL>(FALSE));
        }
    }
    if (tp.invinciblePed && hasSetInvincible && tp.ped.valid() && doesEntityExist(tp.ped)) {
        vh::invoke<void>(kIdSetEntityInvincible, tp.ped, static_cast<BOOL>(FALSE));
    }
    tp.frozen = false;
    tp.invinciblePed = false;
    tp.invincibleTarget = false;
    tp.active = false;
}

void startSafeTeleport(ActiveTeleport& tp, const lmap::TeleportRequest& req,
                       bool hasSetInvincible, bool hasSetVelocity) {
    using namespace vh::natives;

    // If a previous teleport was still in flight, cleanly restore its protection first.
    if (tp.active) {
        restoreTeleportProtection(tp, hasSetInvincible);
    }

    vh::Ped ped = playerPedId();
    if (!ped.valid() || !doesEntityExist(ped)) {
        vh::notify(req.notReadyText.c_str());
        return;
    }

    vh::Entity target = ped;
    if (isPedSittingInAnyVehicle(ped)) {
        vh::Vehicle veh = getVehiclePedIsUsing(ped, FALSE);
        if (veh.valid() && doesEntityExist(veh)) {
            target = veh;
        }
    }

    // Clamp fallback Z near the player's pre-teleport height (2..18m, default 12m) so a
    // ground-probe timeout never drops the entity from high altitude or deep underground.
    float fallbackZ = 12.0f;
    vh::Vector3 origPos = getEntityCoords(target, FALSE);
    if (std::isfinite(origPos.z) && origPos.z > -5.0f && origPos.z < 25.0f) {
        fallbackZ = std::clamp(origPos.z, 2.0f, 18.0f);
    }

    const float x = static_cast<float>(req.wx);
    const float y = static_cast<float>(req.wy);
    // Hold at 150m while streaming destination collision: 800m is too high to trigger ground
    // collision streaming in GTA VI, whereas 150m clears terrain/rooftops and streams reliably.
    constexpr float kHoldZ = 150.0f;
    const vh::Vector3 holdPos{x, y, kHoldZ, 0.0f};
    const vh::Vector3 zeroVel{0.0f, 0.0f, 0.0f, 0.0f};

    tp = ActiveTeleport{};
    tp.active = true;
    tp.req = req;
    tp.target = target;
    tp.ped = ped;
    tp.x = x;
    tp.y = y;
    tp.holdZ = kHoldZ;
    tp.fallbackZ = fallbackZ;
    tp.startMs = GetTickCount64();

    freezeEntityPosition(target, TRUE);
    tp.frozen = true;
    if (hasSetInvincible) {
        vh::invoke<void>(kIdSetEntityInvincible, ped, static_cast<BOOL>(TRUE));
        tp.invinciblePed = true;
        if (target != ped) {
            vh::invoke<void>(kIdSetEntityInvincible, target, static_cast<BOOL>(TRUE));
            tp.invincibleTarget = true;
        }
    }
    if (hasSetVelocity) {
        vh::invoke<void>(kIdSetEntityVelocity, target, zeroVel);
    }
    requestCollisionAtCoord(holdPos);
    setEntityCoordsNoOffset(target, holdPos, FALSE, FALSE, FALSE, 0.0f);
}

void tickSafeTeleport(ActiveTeleport& tp, bool hasSetInvincible, bool hasSetVelocity, bool hasGroundZ) {
    using namespace vh::natives;
    if (!tp.active) return;

    if (!tp.target.valid() || !doesEntityExist(tp.target)) {
        restoreTeleportProtection(tp, hasSetInvincible);
        return;
    }

    ++tp.ticksElapsed;
    const ULONGLONG nowMs = GetTickCount64();
    const vh::Vector3 holdPos{tp.x, tp.y, tp.holdZ, 0.0f};
    const vh::Vector3 zeroVel{0.0f, 0.0f, 0.0f, 0.0f};

    requestCollisionAtCoord(holdPos);
    setEntityCoordsNoOffset(tp.target, holdPos, FALSE, FALSE, FALSE, 0.0f);
    if (hasSetVelocity) {
        vh::invoke<void>(kIdSetEntityVelocity, tp.target, zeroVel);
    }

    float groundZ = 0.0f;
    bool foundGround = false;

    // Gate GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD (0x9CE61954D5D63565) behind >= 3 ticks after
    // moving plus 2 consecutive HAS_COLLISION_LOADED_AROUND_ENTITY ticks: calling it while
    // collision is unloaded (or reading a stale true flag right after teleport) faults with
    // 0xC0000005 under larp, which causes ViceHook to disable the native after 3 faults.
    if (hasGroundZ && tp.ticksElapsed >= 3 && hasCollisionLoadedAroundEntity(tp.target) != FALSE) {
        if (tp.collisionLoadedTicks == 0) {
            tp.collisionReadyMs = nowMs;
        }
        ++tp.collisionLoadedTicks;

        if (tp.collisionLoadedTicks >= 2) {
            static constexpr float kProbeHeights[] = {1000.0f, 250.0f, 150.0f, 80.0f, 40.0f, 15.0f};
            for (float hz : kProbeHeights) {
                float gz = 0.0f;
                vh::Vector3 normal{};
                const vh::Vector3 probe{tp.x, tp.y, hz, 0.0f};
                if (getGroundZAndNormal(probe, &gz, &normal) != FALSE &&
                    std::isfinite(gz) && gz > -50.0f && gz < 500.0f) {
                    groundZ = gz;
                    foundGround = true;
                    break;
                }
            }
        }
    }

    const bool mapOpen = g_bridge.nativeMapOpen.load(std::memory_order_relaxed);
    const ULONGLONG streamTimeoutMs = mapOpen ? 15000ull : 8000ull;
    const bool probeTimedOut = (tp.collisionLoadedTicks > 0) && (nowMs - tp.collisionReadyMs >= 2000ull);
    const bool streamTimedOut = (nowMs - tp.startMs >= streamTimeoutMs);

    if (!foundGround && !probeTimedOut && !streamTimedOut) {
        return;
    }

    const float finalZ = foundGround ? (groundZ + 1.0f) : tp.fallbackZ;
    const vh::Vector3 finalPos{tp.x, tp.y, finalZ, 0.0f};
    setEntityCoordsNoOffset(tp.target, finalPos, FALSE, FALSE, FALSE, 0.0f);
    if (hasSetVelocity) {
        vh::invoke<void>(kIdSetEntityVelocity, tp.target, zeroVel);
    }

    const lmap::TeleportRequest doneReq = tp.req;
    const float doneX = tp.x;
    const float doneY = tp.y;
    restoreTeleportProtection(tp, hasSetInvincible);

    if (!foundGround) {
        vh::log("Teleport ground Z fallback (Z=%.1f, ticks=%d, colTicks=%d)",
                finalZ, tp.ticksElapsed, tp.collisionLoadedTicks);
    }
    vh::notify(lmap::formatTeleportDone(doneReq.doneFormat, doneReq.label, doneX, doneY, finalZ).c_str());
}

uint32_t joaat(const std::string& text) {
    uint32_t h = 0;
    for (unsigned char c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

void scriptMain() {
    using namespace vh::natives;
    uint64_t ticks = 0;

    g_bridge.gameBase = vh::api().getGameBase ? vh::api().getGameBase() : nullptr;
    g_bridge.gameVersion = vh::api().getGameVersion ? vh::api().getGameVersion() : 0u;

    auto dataDir = resolvePluginDataDir(g_module);
    vh::log("Initializing LeonidaNativeMap v1.13 (base=0x%llX build=%u data=%s)",
            reinterpret_cast<unsigned long long>(g_bridge.gameBase),
            g_bridge.gameVersion,
            dataDir.string().c_str());
    g_overlay.start(g_module, dataDir, &g_bridge);

    bool hasCamRot  = vh::nativeAvailable(ID_GET_GAMEPLAY_CAM_ROT);
    bool hasHeading = vh::nativeAvailable(ID_GET_ENTITY_HEADING);
    bool hasFade    = vh::nativeAvailable(ID_IS_SCREEN_FADED_OUT);
    bool hasSpeed   = vh::nativeAvailable(ID_GET_ENTITY_SPEED);
    bool hasInVeh   = vh::nativeAvailable(ID_IS_PED_SITTING_IN_ANY_VEHICLE);
    bool hasGetVeh  = vh::nativeAvailable(ID_GET_VEHICLE_PED_IS_USING);
    const bool hasSetInvincible = vh::nativeAvailable(kIdSetEntityInvincible);
    const bool hasSetVelocity   = vh::nativeAvailable(kIdSetEntityVelocity);
    const bool hasGroundZ       = vh::nativeAvailable(ID_GET_GROUND_Z_AND_NORMAL);
    ActiveTeleport activeTp{};

    // Persistent telemetry state for speed smoothing and position-delta fallback
    bool hasPrevPos = false;
    double prevWx = 0.0;
    double prevWy = 0.0;
    ULONGLONG prevSpeedTickMs = 0;
    float smoothedSpeedMs = 0.0f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    auto normalizeDeg360 = [](float deg) -> float {
        float d = std::fmod(deg, 360.0f);
        if (d < 0.0f) d += 360.0f;
        if (d >= 360.0f) d -= 360.0f;
        return d;
    };

    // Collectibles the game can be asked about directly (cards, flamingos, book swaps).
    // Only on the build whose native table was checked, a few items per tick, repeated
    // so that pickups made during play get ticked too.
    constexpr uint32_t kSyncBuild = 1794606036u;
    std::vector<uint32_t> scanHashes;
    std::vector<bool> scanByPosition;  // 'p' items: reported with the player position, never from the first pass
    std::vector<bool> scanReported;
    // Category counters (kind 'n'): the game counts finds per category, so a find whose id is
    // not in the table still shows there. When a counter rises by more than the known ids of
    // its category explain, the overlay ticks the nearest uncollected marker of the pool.
    struct CategoryCounter {
        uint32_t category = 0;
        std::string pool;
        int unexplained = 0;      // found in the category minus known ids found, as last settled
        bool pending = false;     // a rise seen at the end of the previous pass, to be confirmed
        double pendingWx = 0.0;
        double pendingWy = 0.0;
        int poolSize = 0;         // markers of the pool
        bool completeSent = false;  // whole category found: every marker of the pool reported once
    };
    const bool hasCategoryTotal = vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES);
    std::vector<CategoryCounter> counters;
    std::vector<uint32_t> scanCategory;
    {
        lmap::GameItemMap gameItems;
        if (g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_COLLECTABLE_GET_NUM_FOUND) &&
            gameItems.load(dataDir / "data" / "game_items.txt")) {
            for (const auto& item : gameItems.items()) {
                if (item.kind == 'c' || item.kind == 's' || item.kind == 'p') {
                    scanHashes.push_back(item.hash);
                    scanByPosition.push_back(item.kind == 'p');
                }
            }
            scanReported.assign(scanHashes.size(), false);
            scanCategory.assign(scanHashes.size(), 0u);
            if (vh::nativeAvailable(ID_COLLECTABLE_GET_CATEGORY) && vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND)) {
                for (const auto& item : gameItems.items()) {
                    if (item.kind == 'n') {
                        CategoryCounter counter;
                        counter.category = item.hash;
                        counter.pool = item.progressKey;
                        const auto* pool = gameItems.pool(item.progressKey);
                        counter.poolSize = pool ? static_cast<int>(pool->size()) : 0;
                        counters.push_back(counter);
                    }
                }
            }
        }
        vh::log("Game sync: scanning %zu collectibles through the game", scanHashes.size());
    }

    // Gang locations (stat "ganglocationcleared" of the location) and weapon kits (held in a
    // story character's inventory): asked on the same build only, a few per tick, once the
    // collectibles pass has run. Same natives and arguments as public tracker plugins use.
    constexpr uint32_t kStatGangLocationCleared = 0x7B9F9321u;  // joaat("ganglocationcleared")
    std::vector<uint32_t> opHashes, kitHashes;
    std::vector<bool> opReported, kitReported;
    {
        lmap::GameItemMap gameItems;
        if (g_bridge.gameVersion == kSyncBuild && gameItems.load(dataDir / "data" / "game_items.txt")) {
            const bool statsOk = vh::nativeAvailable(ID_STAT_ID_GET_BOOL) && vh::nativeAvailable(ID_STAT_ID_IS_VALID);
            const bool inventoryOk = vh::nativeAvailable(ID_INVENTORY_GET_ITEM_COUNT) &&
                                     vh::nativeAvailable(ID_INVENTORY_GET_ID_FROM_PED);
            for (const auto& item : gameItems.items()) {
                if (item.kind == 'g' && statsOk) opHashes.push_back(item.hash);
                if (item.kind == 'k' && inventoryOk) kitHashes.push_back(item.hash);
            }
        }
        opReported.assign(opHashes.size(), false);
        kitReported.assign(kitHashes.size(), false);
        vh::log("Game sync: scanning %zu gang locations and %zu weapon kits through the game",
                opHashes.size(), kitHashes.size());
    }
    // Stunts (kinds t, j: stat completionstate, non-zero when done) and meditation spots (kind m: bool
    // stat 0xA74BEE3D), qualifiers of the owner story000. Found at load: reported without a position
    // (t: its marker; j, m: learnt marker or complete pool); found later: with the player's position
    // and recent path (a base jump is reported at the landing, its marker is the take-off).
    // Activities (kinds d, h, a, v) have exact markers and are reported without a position too.
    struct StatItem {
        uint32_t hash = 0;
        char kind = 't';
        lmap::GameStat stat;
        bool reported = false;
        lmap::CounterRise counter;  // kinds x and y only
    };
    std::vector<StatItem> statItems;
    {
        lmap::GameItemMap gameItems;
        const bool statsOk = vh::nativeAvailable(ID_STAT_ID_GET_BOOL) && vh::nativeAvailable(ID_STAT_ID_GET_INT);
        if (g_bridge.gameVersion == kSyncBuild && statsOk && gameItems.load(dataDir / "data" / "game_items.txt")) {
            for (const auto& item : gameItems.items()) {
                lmap::GameStat stat;
                if (lmap::gameStatOf(item, stat)) statItems.push_back({item.hash, item.kind, stat});
            }
        }
        vh::log("Game sync: scanning %zu stunts, meditation spots, robbery locations and activities through the game's stats",
                statItems.size());
    }
    size_t statCursor = 0;
    bool statBaselineDone = false;
    uint64_t statResumeTick = 0;
    size_t statLastLogged = static_cast<size_t>(-1);
    std::vector<std::pair<double, double>> recentPath;  // one point a second, about two minutes
    uint64_t pathNextTick = 0;
    const bool hasCharacterInventory = vh::nativeAvailable(ID_INVENTORY_GET_CHARACTER_ID);
    size_t opCursor = 0, kitCursor = 0;
    bool inventoriesRefreshed = false;
    uint64_t extraResumeTick = 0;
    bool extraSummaryLogged = false;
    size_t extraLastTotal = 0;
    uint32_t inventoryIds[4] = {0, 0, 0, 0};
    int inventoryCount = 0;
    bool inventoryLogged = false;
    uint64_t lastPedInventoryRaw = 0;
    // Research aid: if data/../probe_names.txt exists, ask the game about each candidate
    // collectible name once per session and write what it answers to probe_results.txt.
    std::vector<std::string> probeNames;
    std::vector<std::string> probeValues;
    if (!scanHashes.empty()) {
        std::ifstream probeFile(dataDir / "probe_names.txt");
        std::string line;
        while (probeFile.is_open() && std::getline(probeFile, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty() && line[0] != '#') probeNames.push_back(line);
        }
        if (!probeNames.empty()) vh::log("Game probe: %zu candidate names to try", probeNames.size());
    }
    size_t probeCursor = 0;
    // Research (stat_probe=1): read once the statistics of data/stat_probe.txt, with the owners 0 and
    // story000, and write what the game answers to stat_probe_results.txt. Nothing is ticked.
    std::vector<lmap::StatProbeEntry> statProbes;
    if (g_overlay.config().statProbe && g_bridge.gameVersion == kSyncBuild) {
        std::ifstream statFile(dataDir / "data" / "stat_probe.txt");
        std::string line;
        lmap::StatProbeEntry entry;
        while (statFile.is_open() && std::getline(statFile, line)) {
            if (lmap::parseStatProbeLine(line, entry)) statProbes.push_back(entry);
        }
        vh::log("Stat probe: %zu statistics to read", statProbes.size());
    }
    const bool statNativesOk = vh::nativeAvailable(ID_STAT_ID_IS_VALID) && vh::nativeAvailable(ID_STAT_ID_GET_BOOL) &&
                               vh::nativeAvailable(ID_STAT_ID_GET_INT);
    std::vector<std::string> statProbeResults;
    size_t statProbeCursor = 0;
    // Then, every five seconds, the activities again: each change goes to stat_watch.txt with where
    // the player is and went (a race starts far from its end).
    lmap::StatWatch statWatch;
    size_t watchCursor = 0;
    uint64_t watchResumeTick = 0;
    bool watchStarted = false;
    std::vector<std::string> watchChanges;
    std::vector<std::pair<double, double>> watchPath;
    auto readProbeStat = [](const lmap::StatProbeEntry& e, uint32_t owner, int& valid, int& ok) {
        uint64_t statId[4];
        lmap::makeStatId(e.base, e.qualifier, owner, statId);
        valid = vh::invoke<int>(ID_STAT_ID_IS_VALID, reinterpret_cast<uint64_t>(statId)) != 0 ? 1 : 0;
        uint64_t value = 0;
        ok = vh::invoke<int>(e.isBool ? ID_STAT_ID_GET_BOOL : ID_STAT_ID_GET_INT,
                             reinterpret_cast<uint64_t>(statId), reinterpret_cast<uint64_t>(&value)) != 0 ? 1 : 0;
        return static_cast<int>(static_cast<int32_t>(value & 0xFFFFFFFFull));
    };
    const bool probeExtra = vh::nativeAvailable(ID_COLLECTABLE_GET_NUM_TURNED_IN) && vh::nativeAvailable(ID_COLLECTABLE_GET_CATEGORY) &&
                            vh::nativeAvailable(ID_COLLECTABLE_GET_SUBCATEGORY) && vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND) &&
                            vh::nativeAvailable(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES);
    // Minimap blips: one game blip on each of the nearest uncollected markers, created when a
    // marker enters the list and removed when it leaves it.
    struct LiveBlip {
        int handle = 0;
        uint64_t targetId = 0;
        bool keep = false;
    };
    std::vector<LiveBlip> blips;
    std::vector<lmap::SharedBridge::MinimapTarget> blipTargets;
    uint64_t blipSeenVersion = 0;
    bool blipFailed = false;
    std::unordered_map<int, int> blipLogged;  // icon rule -> blips written to the log
    // Research catalog (minimap_blip_catalog=1): the names of data/minimap_catalog.txt shown once
    // around the player, 12 per ring clockwise from north, for three minutes.
    std::vector<std::string> catalogNames;
    if (g_overlay.config().minimapBlipCatalog) {
        std::ifstream catalogFile(dataDir / "data" / "minimap_catalog.txt");
        std::string line;
        while (catalogFile.is_open() && std::getline(catalogFile, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty() && line[0] != '#') catalogNames.push_back(line);
        }
        vh::log("Minimap catalog: %zu names to show", catalogNames.size());
    }
    std::vector<int> catalogHandles;
    bool catalogShown = false;
    bool catalogActive = false;
    ULONGLONG catalogEndMs = 0;
    const bool hasBlipSprite = vh::nativeAvailable(ID_SET_BLIP_SPRITE);
    const bool hasBlipLabel = vh::nativeAvailable(ID_SET_BLIP_LABEL_KEY);
    const bool hasBlips = g_bridge.gameVersion == kSyncBuild && vh::nativeAvailable(ID_BLIP_ADD_FOR_COORDS) &&
                          vh::nativeAvailable(ID_REMOVE_BLIP) && vh::nativeAvailable(ID_DOES_BLIP_EXIST);
    vh::log("Minimap blips: game natives %s", hasBlips ? "available" : "not available on this build");
    size_t scanCursor = 0;
    bool scanBaselineDone = false;  // first full pass: what was already found before this session
    uint64_t scanResumeTick = 0;
    uint64_t pedValidTicks = 0;

    while (!g_bridge.shutdownRequested.load(std::memory_order_relaxed)) {
        ++ticks;

        // 1. While Control Menu is open, block keyboard input to the game (controller untouched)
        if (g_bridge.menuOpen.load(std::memory_order_acquire)) {
            if (vh::api().blockGameInput) {
                vh::api().blockGameInput(vh::BLOCK_KEYBOARD);
            }
        }

        // 2. Process pending or active multi-tick safe teleport
        lmap::TeleportRequest tp{};
        if (g_bridge.takeTeleport(tp)) {
            startSafeTeleport(activeTp, tp, hasSetInvincible, hasSetVelocity);
        } else if (activeTp.active) {
            tickSafeTeleport(activeTp, hasSetInvincible, hasSetVelocity, hasGroundZ);
        }

        // 3. Read player telemetry
        lmap::PlayerTelemetry tel{};
        tel.tickCount = ticks;
        tel.screenFadedOut = hasFade ? (isScreenFadedOut() != FALSE) : false;

        vh::Ped ped = playerPedId();
        if (ped.valid() && doesEntityExist(ped)) {
            vh::Vector3 pos = getEntityCoords(ped, FALSE);
            if (std::isfinite(pos.x) && std::isfinite(pos.y)) {
                tel.valid = true;
                tel.wx = pos.x;
                tel.wy = pos.y;
                tel.wz = pos.z;

                float pedHeadingDeg = 0.0f;
                bool pedHeadingOk = false;
                if (hasHeading) {
                    float h = getEntityHeading(ped);
                    if (std::isfinite(h)) {
                        // GTA VI returns radians (0 = North, +CCW); convert if degrees are ever returned
                        if (std::fabs(h) <= 6.5f) h /= kDegToRad;
                        pedHeadingDeg = normalizeDeg360(h);
                        pedHeadingOk = true;
                        tel.pedHeadingRad = pedHeadingDeg * kDegToRad;
                    }
                }

                if (hasCamRot) {
                    float cz = getGameplayCamRot(2).z;
                    if (std::isfinite(cz)) {
                        if (std::fabs(cz) <= 6.5f) cz /= kDegToRad;  // radians -> degrees
                        tel.camHeadingDeg = normalizeDeg360(cz);
                        tel.camHeadingRad = tel.camHeadingDeg * kDegToRad;
                        tel.headingValid = true;
                    }
                }
                if (!tel.headingValid && pedHeadingOk) {
                    tel.camHeadingDeg = pedHeadingDeg;
                    tel.camHeadingRad = tel.pedHeadingRad;
                    tel.headingValid = true;
                }

                tel.inVehicle = hasInVeh ? (isPedSittingInAnyVehicle(ped) != FALSE) : false;

                const ULONGLONG nowMs = GetTickCount64();
                float rawSpeedMs = 0.0f;
                bool speedSampled = false;
                if (hasSpeed) {
                    vh::Entity speedEnt = ped;
                    if (tel.inVehicle && hasGetVeh) {
                        vh::Vehicle veh = getVehiclePedIsUsing(ped, FALSE);
                        if (veh.valid() && doesEntityExist(veh)) {
                            speedEnt = veh;
                        }
                    }
                    float s = getEntitySpeed(speedEnt);
                    if (std::isfinite(s) && s >= 0.0f && s < 500.0f) {
                        rawSpeedMs = s;
                        speedSampled = true;
                    }
                }
                if (!speedSampled && hasPrevPos) {
                    const ULONGLONG dtMs = nowMs - prevSpeedTickMs;
                    if (dtMs >= 16 && dtMs <= 1000) {
                        const double dist = std::hypot(tel.wx - prevWx, tel.wy - prevWy);
                        if (dist < 150.0) {
                            rawSpeedMs = static_cast<float>(dist / (static_cast<double>(dtMs) * 0.001));
                            speedSampled = true;
                        }
                    }
                }

                if (!hasPrevPos) {
                    smoothedSpeedMs = speedSampled ? rawSpeedMs : 0.0f;
                } else if (speedSampled) {
                    const float dtSec = std::clamp(static_cast<float>(nowMs - prevSpeedTickMs) * 0.001f, 0.0f, 0.5f);
                    const float alpha = (dtSec > 0.0f) ? (1.0f - std::exp(-dtSec / 0.25f)) : 0.25f;
                    smoothedSpeedMs += alpha * (rawSpeedMs - smoothedSpeedMs);
                    if (smoothedSpeedMs < 0.05f) smoothedSpeedMs = 0.0f;
                }
                prevWx = tel.wx;
                prevWy = tel.wy;
                prevSpeedTickMs = nowMs;
                hasPrevPos = true;
                tel.speedMs = smoothedSpeedMs;
            }
        }
        if (!tel.valid) {
            hasPrevPos = false;
            smoothedSpeedMs = 0.0f;
        }

        g_bridge.updateTelemetry(tel);

        // 4. Ask the game which collectibles are found (once a save is running).
        // Share a single per-tick native call budget across sections 4, 4b, and 4c so periodic
        // sync passes never align on the same script tick and burst 60+ native calls in one frame.
        pedValidTicks = tel.valid ? pedValidTicks + 1 : 0;
        int syncNativeBudget = scanBaselineDone ? 12 : 16;
        if (!scanHashes.empty() && pedValidTicks > 120 && ticks >= scanResumeTick &&
            g_bridge.gameSyncEnabled.load(std::memory_order_relaxed)) {
            int colBudget = std::min(syncNativeBudget, scanBaselineDone ? 8 : 16);
            while (colBudget > 0 && scanCursor < scanHashes.size()) {
                const size_t idx = scanCursor++;
                if (!counters.empty() && !scanBaselineDone) {
                    scanCategory[idx] = vh::invoke<uint32_t>(ID_COLLECTABLE_GET_CATEGORY, scanHashes[idx]);
                    --colBudget;
                    --syncNativeBudget;
                }
                if (scanReported[idx]) continue;
                --colBudget;
                --syncNativeBudget;
                if (vh::invoke<int>(ID_COLLECTABLE_GET_NUM_FOUND, scanHashes[idx]) > 0) {
                    scanReported[idx] = true;
                    if (!scanByPosition[idx] || !scanBaselineDone) {
                        // 'p' items found before this session: no position, only a learnt marker
                        // or a complete pool can tick them (overlay thread)
                        g_bridge.pushFound(scanHashes[idx]);
                    } else if (tel.valid) {
                        g_bridge.pushFoundAt(scanHashes[idx], tel.wx, tel.wy);
                    }
                }
            }
            if (scanCursor >= scanHashes.size()) {
                for (auto& counter : counters) {
                    int known = 0;
                    for (size_t i = 0; i < scanHashes.size(); ++i) {
                        if (scanReported[i] && scanCategory[i] == counter.category) ++known;
                    }
                    const int found = vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND,
                                                      static_cast<uint64_t>(counter.category), static_cast<uint64_t>(0));
                    --syncNativeBudget;
                    const int unexplained = found - known;
                    // The whole category found and as many markers as the game has items: all of them
                    if (!counter.completeSent && hasCategoryTotal && counter.poolSize > 0 && found == counter.poolSize &&
                        vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES,
                                        static_cast<uint64_t>(counter.category), static_cast<uint64_t>(0)) == counter.poolSize) {
                        --syncNativeBudget;
                        counter.completeSent = true;
                        g_bridge.pushFound(counter.category);
                        vh::log("Game sync: category %08X (%s) complete, its %d markers ticked",
                                counter.category, counter.pool.c_str(), counter.poolSize);
                    }
                    if (!scanBaselineDone) {
                        counter.unexplained = unexplained;
                        vh::log("Game sync: category %08X (%s): %d found, %d by known ids",
                                counter.category, counter.pool.c_str(), found, known);
                    } else if (unexplained > counter.unexplained && tel.valid) {
                        // Confirmed over two passes: a known id that flips a little after the
                        // counter must not be taken for an unknown find
                        if (!counter.pending) {
                            counter.pending = true;
                            counter.pendingWx = tel.wx;
                            counter.pendingWy = tel.wy;
                        } else {
                            for (int n = counter.unexplained; n < unexplained; ++n) {
                                g_bridge.pushFoundAt(counter.category, counter.pendingWx, counter.pendingWy);
                            }
                            vh::log("Game sync: category %08X (%s): %d find(s) without a known id",
                                    counter.category, counter.pool.c_str(), unexplained - counter.unexplained);
                            counter.unexplained = unexplained;
                            counter.pending = false;
                        }
                    } else {
                        counter.pending = false;
                        if (unexplained < counter.unexplained) counter.unexplained = unexplained;
                    }
                }
                scanCursor = 0;
                scanBaselineDone = true;
                scanResumeTick = ticks + 90;  // short pause: a pickup must be seen while the player is still there
            }
        }

        // 4b. Gang locations cleared and weapon kits owned
        if ((!opHashes.empty() || !kitHashes.empty()) && scanBaselineDone && pedValidTicks > 120 &&
            ticks >= extraResumeTick && syncNativeBudget > 0 &&
            g_bridge.gameSyncEnabled.load(std::memory_order_relaxed)) {
            if (!inventoriesRefreshed) {
                inventoriesRefreshed = true;
                // Inventories to look into, refreshed at the start of every pass
                inventoryCount = 0;
                uint64_t rawIds[4] = {0, 0, 0, 0};
                auto addInventory = [&](uint64_t raw) {
                    const uint32_t id = static_cast<uint32_t>(raw & 0xFFFFFFFFull);
                    if (id == 0 || id == 0xFFFFFFFFu || inventoryCount >= 4) return;
                    for (int i = 0; i < inventoryCount; ++i) if (inventoryIds[i] == id) return;
                    inventoryIds[inventoryCount++] = id;
                };
                if (!kitHashes.empty() && ped.valid()) {
                    rawIds[0] = vh::invoke<uint64_t>(ID_INVENTORY_GET_ID_FROM_PED, ped);
                    --syncNativeBudget;
                    addInventory(rawIds[0]);
                    for (uint64_t character = 0; hasCharacterInventory && character <= 2; ++character) {
                        rawIds[character + 1] = vh::invoke<uint64_t>(ID_INVENTORY_GET_CHARACTER_ID, character);
                        --syncNativeBudget;
                        addInventory(rawIds[character + 1]);
                    }
                    if (!inventoryLogged || rawIds[0] != lastPedInventoryRaw) {
                        inventoryLogged = true;
                        lastPedInventoryRaw = rawIds[0];
                        vh::log("Game sync: inventory ids raw: ped=0x%llX character0=0x%llX character1=0x%llX character2=0x%llX (%d usable)",
                                static_cast<unsigned long long>(rawIds[0]), static_cast<unsigned long long>(rawIds[1]),
                                static_cast<unsigned long long>(rawIds[2]), static_cast<unsigned long long>(rawIds[3]),
                                inventoryCount);
                    }
                }
            }
            int extraBudget = std::min(syncNativeBudget, 4);
            while (extraBudget > 0 && opCursor < opHashes.size()) {
                const size_t idx = opCursor++;
                if (opReported[idx]) continue;
                uint64_t statId[4] = {kStatGangLocationCleared, opHashes[idx], 0, 0};
                uint64_t value = 0;
                --extraBudget;
                --syncNativeBudget;
                if (vh::invoke<int>(ID_STAT_ID_IS_VALID, reinterpret_cast<uint64_t>(statId)) != 0) {
                    --extraBudget;
                    --syncNativeBudget;
                    if (vh::invoke<int>(ID_STAT_ID_GET_BOOL, reinterpret_cast<uint64_t>(statId),
                                        reinterpret_cast<uint64_t>(&value)) != 0 &&
                        (value & 0xFFFFFFFFull) != 0) {
                        opReported[idx] = true;
                        g_bridge.pushFound(opHashes[idx]);
                    }
                }
            }
            while (extraBudget > 0 && opCursor >= opHashes.size() && kitCursor < kitHashes.size()) {
                const size_t idx = kitCursor++;
                if (kitReported[idx]) continue;
                for (int i = 0; i < inventoryCount; ++i) {
                    --extraBudget;
                    --syncNativeBudget;
                    if (vh::invoke<int>(ID_INVENTORY_GET_ITEM_COUNT, static_cast<uint64_t>(inventoryIds[i]),
                                        static_cast<uint64_t>(kitHashes[idx]), static_cast<uint64_t>(0)) > 0) {
                        kitReported[idx] = true;
                        g_bridge.pushFound(kitHashes[idx]);
                        break;
                    }
                }
            }
            if (opCursor >= opHashes.size() && kitCursor >= kitHashes.size()) {
                size_t ops = 0, kits = 0;
                for (bool b : opReported) ops += b ? 1 : 0;
                for (bool b : kitReported) kits += b ? 1 : 0;
                // First pass, then whenever something new shows up (another character's
                // inventory after a switch, a purchase, a location cleared)
                if (!extraSummaryLogged || ops + kits != extraLastTotal) {
                    extraSummaryLogged = true;
                    extraLastTotal = ops + kits;
                    vh::log("Game sync: %zu of %zu gang locations cleared, %zu of %zu weapon kits owned (%d inventories)",
                            ops, opHashes.size(), kits, kitHashes.size(), inventoryCount);
                    // What the game answered, for support: one id per line
                    std::ofstream state(dataDir / "sync_state.txt");
                    for (size_t i = 0; i < opHashes.size(); ++i) {
                        if (opReported[i]) state << "g " << std::hex << std::uppercase << opHashes[i] << '\n';
                    }
                    for (size_t i = 0; i < kitHashes.size(); ++i) {
                        if (kitReported[i]) state << "k " << std::hex << std::uppercase << kitHashes[i] << '\n';
                    }
                }
                opCursor = kitCursor = 0;
                inventoriesRefreshed = false;
                extraResumeTick = ticks + 300;
            }
        }

        // 4c. Stunts and meditation spots (game stats)
        if (tel.valid && ticks >= pathNextTick) {
            pathNextTick = ticks + 30;
            recentPath.emplace_back(tel.wx, tel.wy);
            if (recentPath.size() > 120) recentPath.erase(recentPath.begin());
        }
        if (!statItems.empty() && scanBaselineDone && pedValidTicks > 120 && ticks >= statResumeTick &&
            syncNativeBudget > 0 && g_bridge.gameSyncEnabled.load(std::memory_order_relaxed)) {
            int statBudget = std::min(syncNativeBudget, 6);
            while (statBudget > 0 && statCursor < statItems.size()) {
                StatItem& item = statItems[statCursor++];
                if (item.reported) continue;
                uint64_t statId[4];
                uint64_t value = 0;
                --statBudget;
                --syncNativeBudget;
                lmap::makeStatId(item.stat.base, item.stat.qualifier, item.stat.owner, statId);
                const bool answered = vh::invoke<int>(item.stat.isBool ? ID_STAT_ID_GET_BOOL : ID_STAT_ID_GET_INT,
                                                      reinterpret_cast<uint64_t>(statId),
                                                      reinterpret_cast<uint64_t>(&value)) != 0;
                if (lmap::isCounterKind(item.kind)) {  // never settled: every rise is a find, where the player was just before
                    if (answered && item.counter.next(static_cast<uint32_t>(value & 0xFFFFFFFFull)) && tel.valid) {
                        const size_t keep = std::min<size_t>(recentPath.size(), lmap::counterReach(item.kind).seconds);
                        std::vector<std::pair<double, double>> lastPoints(recentPath.end() - keep, recentPath.end());
                        lastPoints.emplace_back(tel.wx, tel.wy);
                        g_bridge.pushFoundAt(item.hash, tel.wx, tel.wy, std::move(lastPoints));
                    }
                    continue;
                }
                if (!answered || !item.stat.done(static_cast<uint32_t>(value & 0xFFFFFFFFull))) continue;
                item.reported = true;
                if (!lmap::isPoolKind(item.kind) || !statBaselineDone || !tel.valid) {
                    g_bridge.pushFound(item.hash);
                } else {
                    g_bridge.pushFoundAt(item.hash, tel.wx, tel.wy, recentPath);
                }
            }
            if (statCursor >= statItems.size()) {
                size_t stunts = 0, baseJumps = 0, spots = 0, robbed = 0, drones = 0, challenges = 0, courses = 0, circuits = 0;
                for (const auto& item : statItems) {
                    if (!item.reported) continue;
                    stunts += item.kind == 't' ? 1 : 0;
                    baseJumps += item.kind == 'j' ? 1 : 0;
                    spots += item.kind == 'm' ? 1 : 0;
                    robbed += (item.kind == 'r' || item.kind == 'q') ? 1 : 0;
                    drones += item.kind == 'd' ? 1 : 0;
                    challenges += item.kind == 'h' ? 1 : 0;
                    courses += item.kind == 'a' ? 1 : 0;
                    circuits += item.kind == 'v' ? 1 : 0;
                }
                const size_t total = stunts + baseJumps + spots + robbed + drones + challenges + courses + circuits;
                if (total != statLastLogged) {
                    statLastLogged = total;
                    vh::log("Game sync: %zu stunts, %zu base jumps, %zu meditation spots, %zu robbery locations done (game stats)",
                            stunts, baseJumps, spots, robbed);
                    vh::log("Game sync: %zu drone routes flown, %zu race challenges and %zu shooting range courses with a medal, %zu race circuits won",
                            drones, challenges, courses, circuits);
                }
                statCursor = 0;
                statBaselineDone = true;
                statResumeTick = ticks + 90;  // a stunt must be seen while the player is still near
            }
        }

        // 5. Optional research probe (see probe_names.txt above)
        if (probeCursor < probeNames.size() && pedValidTicks > 240) {
            for (int n = 0; n < 40 && probeCursor < probeNames.size(); ++n, ++probeCursor) {
                // A line is a name, or a raw id written 0x1234ABCD
                const std::string& name = probeNames[probeCursor];
                const uint64_t id = name.rfind("0x", 0) == 0 ? std::strtoul(name.c_str(), nullptr, 16) : joaat(name);
                const int found = vh::invoke<int>(ID_COLLECTABLE_GET_NUM_FOUND, id);
                int turnedIn = -1;
                uint32_t category = 0, subcategory = 0;
                int catFound = -1, catTotal = -1;
                if (probeExtra) {
                    turnedIn = vh::invoke<int>(ID_COLLECTABLE_GET_NUM_TURNED_IN, id);
                    category = vh::invoke<uint32_t>(ID_COLLECTABLE_GET_CATEGORY, id);
                    subcategory = vh::invoke<uint32_t>(ID_COLLECTABLE_GET_SUBCATEGORY, id);
                    catFound = vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_FOUND, static_cast<uint64_t>(category), static_cast<uint64_t>(subcategory));
                    catTotal = vh::invoke<int>(ID_COLLECTABLE_CATEGORY_GET_NUM_COLLECTABLES, static_cast<uint64_t>(category), static_cast<uint64_t>(subcategory));
                }
                char line[160];
                std::snprintf(line, sizeof(line), "%d turned_in=%d category=%08X sub=%08X category_found=%d/%d",
                              found, turnedIn, category, subcategory, catFound, catTotal);
                probeValues.push_back(line);
            }
            if (probeCursor >= probeNames.size()) {
                size_t found = 0;
                std::ofstream out(dataDir / "probe_results.txt");
                for (size_t i = 0; i < probeNames.size(); ++i) {
                    if (probeValues[i].rfind("0 ", 0) != 0) ++found;
                    out << probeValues[i] << ' ' << probeNames[i] << '\n';
                }
                vh::log("Game probe: done, %zu of %zu names answered non-zero (probe_results.txt)",
                        found, probeNames.size());
            }
        }

        // 5b. Research: statistics of data/stat_probe.txt
        if (statProbeCursor < statProbes.size() && scanBaselineDone && pedValidTicks > 240) {
            if (!statNativesOk) {
                vh::log("Stat probe: statistics natives not available, nothing read");
                statProbeCursor = statProbes.size();
            }
            const uint32_t story000 = joaat("story000");
            for (int n = 0; n < 24 && statProbeCursor < statProbes.size(); ++n, ++statProbeCursor) {
                const auto& e = statProbes[statProbeCursor];
                std::string line = e.label;
                for (int o = e.hasOwner ? 1 : 0; o < 2; ++o) {
                    const uint32_t owner = e.hasOwner ? e.owner : (o == 0 ? 0u : story000);
                    // The game reads 32-bit fields {base, qualifier, owner}: probe 2 showed the owner in the second
                    // 64-bit slot (story000 counters answer) and a qualifier in the third ignored. For the gang
                    // locations the location is the owner (Save Garage gangs.py), which is why {base, location} works.
                    int valid = 0, ok = 0;
                    const int value = readProbeStat(e, owner, valid, ok);
                    char part[96];
                    std::snprintf(part, sizeof(part), " | owner %s: valid=%d ok=%d value=%d",
                                  e.hasOwner ? "given" : (o == 0 ? "0" : "story000"), valid, ok, value);
                    line += part;
                }
                statProbeResults.push_back(line);
            }
            if (statProbeCursor >= statProbes.size() && !statProbeResults.empty()) {
                std::ofstream out(dataDir / "stat_probe_results.txt");
                // Per family and owner: how many answered (ok) and how many are non-zero
                struct Sum { int lines = 0; int ok[2] = {0, 0}; int set[2] = {0, 0}; };
                std::vector<std::pair<std::string, Sum>> sums;
                for (size_t i = 0; i < statProbeResults.size(); ++i) {
                    out << statProbeResults[i] << '\n';
                    if (statProbes[i].label.rfind("count.", 0) == 0) vh::log("Stat probe: %s", statProbeResults[i].c_str());
                    const std::string group = lmap::statProbeGroup(statProbes[i].label);
                    auto it = std::find_if(sums.begin(), sums.end(), [&](const auto& s) { return s.first == group; });
                    if (it == sums.end()) { sums.push_back({group, Sum{}}); it = sums.end() - 1; }
                    it->second.lines++;
                    for (int o = 0; o < 2; ++o) {
                        const std::string tag = o == 0 ? "owner 0: " : statProbes[i].hasOwner ? "owner given: " : "owner story000: ";
                        const size_t at = statProbeResults[i].find(tag);
                        if (at == std::string::npos) continue;
                        int valid = 0, ok = 0, value = 0;
                        std::sscanf(statProbeResults[i].c_str() + at + tag.size(), "valid=%d ok=%d value=%d", &valid, &ok, &value);
                        it->second.ok[o] += ok;
                        it->second.set[o] += (ok && value != 0) ? 1 : 0;
                    }
                }
                for (const auto& [group, sum] : sums) {
                    vh::log("Stat probe: %s: %d line(s); owner 0: %d answered, %d non-zero; owner story000 or given: %d answered, %d non-zero",
                            group.c_str(), sum.lines, sum.ok[0], sum.set[0], sum.ok[1], sum.set[1]);
                }
                vh::log("Stat probe: done (stat_probe_results.txt)");
            }
        }
        if (!statProbeResults.empty() && statProbeCursor >= statProbes.size() && tel.valid && ticks >= watchResumeTick) {
            const uint32_t story000 = joaat("story000");
            for (int n = 0; n < 24 && watchCursor < statProbes.size(); ++watchCursor) {
                const auto& e = statProbes[watchCursor];
                if (!lmap::StatWatch::watched(e.label)) continue;
                ++n;
                int valid = 0, ok = 0, before = 0;
                const int value = readProbeStat(e, e.hasOwner ? e.owner : story000, valid, ok);
                if (ok && statWatch.changed(watchCursor, value, before)) {
                    watchChanges.push_back(e.label + " " + std::to_string(before) + " -> " + std::to_string(value));
                }
            }
            if (watchCursor >= statProbes.size()) {
                watchCursor = 0;
                watchResumeTick = ticks + 200;
                watchPath.emplace_back(tel.wx, tel.wy);
                if (watchPath.size() > 240) watchPath.erase(watchPath.begin());
                if (!watchStarted || !watchChanges.empty()) {
                    std::ofstream out(dataDir / "stat_watch.txt", std::ios::app);
                    SYSTEMTIME now{};
                    GetLocalTime(&now);
                    char head[96];
                    std::snprintf(head, sizeof(head), "[%02u/%02u %02u:%02u:%02u] (%.0f, %.0f) ", now.wDay, now.wMonth,
                                  now.wHour, now.wMinute, now.wSecond, tel.wx, tel.wy);
                    if (!watchStarted) {
                        out << head << "watching the activities\n";
                        vh::log("Stat watch: watching the activities (stat_watch.txt)");
                    }
                    for (const auto& change : watchChanges) {
                        out << head << change << '\n';
                        vh::log("Stat watch: %s", change.c_str());
                    }
                    if (!watchChanges.empty()) {
                        out << "  path";
                        for (const auto& [x, y] : watchPath) out << ' ' << std::llround(x) << ',' << std::llround(y);
                        out << '\n';
                    }
                    watchStarted = true;
                    watchChanges.clear();
                }
            }
        }

        // 6. Minimap blips (skip entirely when disabled and no live blips/catalog remain)
        const bool blipsEnabled = g_overlay.config().minimapBlips > 0;
        const bool pauseMapOpen = g_bridge.nativeMapOpen.load(std::memory_order_relaxed);
        const bool needBlipWork = hasBlips && (blipsEnabled || !blips.empty() || catalogActive || !catalogNames.empty());
        if (needBlipWork) {
            auto removeBlip = [](int handle) {
                // REMOVE_BLIP takes the address of the handle and zeroes it
                uint64_t handleSlot = static_cast<uint32_t>(handle);
                vh::invoke<void>(ID_REMOVE_BLIP, reinterpret_cast<uint64_t>(&handleSlot));
            };
            auto blipExists = [](int handle) {
                return handle != 0 && vh::invoke<int>(ID_DOES_BLIP_EXIST, static_cast<uint64_t>(static_cast<uint32_t>(handle))) != 0;
            };

            // If native minimap blips were just turned off, clear any remaining game blips immediately
            if (!blipsEnabled && !blips.empty() && !catalogActive) {
                for (auto& b : blips) {
                    if (blipExists(b.handle)) removeBlip(b.handle);
                }
                blips.clear();
                blipSeenVersion = ~0ull;
            }

            // While the pause world map is open, remove all live native blips and skip creating them
            // so the pause map never shows duplicate native blips or the "Pick-up" card.
            if (pauseMapOpen) {
                if (!blips.empty()) {
                    for (auto& b : blips) {
                        if (blipExists(b.handle)) removeBlip(b.handle);
                    }
                    blips.clear();
                }
                blipSeenVersion = 0;
            }

            // 6a. Research catalog
            if (!catalogNames.empty() && !catalogShown && pedValidTicks > 240 && tel.valid && !tel.screenFadedOut) {
                const uint32_t defaultStyle = joaat(g_overlay.config().minimapBlipStyle);
                catalogShown = true;
                catalogActive = true;
                catalogEndMs = GetTickCount64() + 300000;
                for (auto& b : blips) {
                    if (blipExists(b.handle)) removeBlip(b.handle);
                }
                blips.clear();
                const float z = static_cast<float>(tel.wz);
                for (size_t i = 0; i < catalogNames.size() && i < 48; ++i) {
                    const int ring = static_cast<int>(i / 12);
                    const int clock = static_cast<int>(i % 12);
                    const double radius = 40.0 * (ring + 1);
                    const double angle = clock * 3.14159265358979 / 6.0;  // clockwise from north (+y)
                    const vh::Vector3 pos{static_cast<float>(tel.wx + radius * std::sin(angle)),
                                          static_cast<float>(tel.wy + radius * std::cos(angle)), z, 0.0f};
                    // A line: <name> [sprite flag 0|1, default 1] [label key 0x...]
                    std::istringstream fields(catalogNames[i]);
                    std::string name, flagText, labelText;
                    fields >> name >> flagText >> labelText;
                    const uint64_t spriteFlag = flagText == "0" ? 0u : 1u;
                    const uint32_t label = labelText.rfind("0x", 0) == 0
                        ? static_cast<uint32_t>(std::strtoul(labelText.c_str(), nullptr, 16)) : 0u;
                    const bool isStyle = name.rfind("blip_style_", 0) == 0;
                    const int handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS,
                                                       static_cast<uint64_t>(isStyle ? joaat(name) : defaultStyle), pos);
                    const bool exists = blipExists(handle);
                    if (exists && !isStyle && hasBlipSprite) {
                        vh::invoke<void>(ID_SET_BLIP_SPRITE, static_cast<uint64_t>(static_cast<uint32_t>(handle)),
                                         static_cast<uint64_t>(joaat(name)), spriteFlag);
                    }
                    if (exists && label != 0 && hasBlipLabel) {
                        vh::invoke<void>(ID_SET_BLIP_LABEL_KEY, static_cast<uint64_t>(static_cast<uint32_t>(handle)),
                                         static_cast<uint64_t>(label));
                    }
                    if (exists) catalogHandles.push_back(handle);
                    vh::log("Minimap catalog: ring %d (%.0f m), %d o'clock: %s flag=%llu label=%08X -> handle=%d exists=%d",
                            ring + 1, radius, clock == 0 ? 12 : clock, name.c_str(),
                            static_cast<unsigned long long>(spriteFlag), label, handle, exists ? 1 : 0);
                }
            }
            if (catalogActive && GetTickCount64() >= catalogEndMs) {
                for (int handle : catalogHandles) {
                    if (blipExists(handle)) removeBlip(handle);
                }
                catalogHandles.clear();
                catalogActive = false;
                blipSeenVersion = ~0ull;  // redraw the usual blips at once
                vh::log("Minimap catalog: removed");
            }

            // 6b. Usual blips on the nearest uncollected markers
            if (blipsEnabled && !pauseMapOpen && !blipFailed && !catalogActive && pedValidTicks > 120 && !tel.screenFadedOut &&
                g_bridge.takeMinimapTargets(blipSeenVersion, blipTargets)) {
                const uint32_t defaultStyle = joaat(g_overlay.config().minimapBlipStyle);
                const float z = static_cast<float>(tel.wz);
                std::vector<bool> targetDone(blipTargets.size(), false);
                for (auto& b : blips) {
                    b.keep = false;
                    // A blip the game dropped by itself (another save loaded) is simply forgotten
                    if (!blipExists(b.handle)) {
                        b.handle = 0;
                        continue;
                    }
                    for (size_t i = 0; i < blipTargets.size(); ++i) {
                        if (!targetDone[i] && blipTargets[i].id == b.targetId) {
                            targetDone[i] = true;
                            b.keep = true;
                            break;
                        }
                    }
                    if (!b.keep) {
                        removeBlip(b.handle);
                        b.handle = 0;
                    }
                }
                blips.erase(std::remove_if(blips.begin(), blips.end(), [](const LiveBlip& b) { return b.handle == 0; }),
                            blips.end());
                for (size_t i = 0; i < blipTargets.size(); ++i) {
                    if (targetDone[i]) continue;
                    const auto& target = blipTargets[i];
                    const vh::Vector3 pos{static_cast<float>(target.wx), static_cast<float>(target.wy), z, 0.0f};
                    const uint32_t style = target.style != 0 ? target.style : defaultStyle;
                    int handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS, static_cast<uint64_t>(style), pos);
                    bool exists = blipExists(handle);
                    if (!exists && style != defaultStyle) {
                        // A style this build does not know: fall back to the default one
                        handle = vh::invoke<int>(ID_BLIP_ADD_FOR_COORDS, static_cast<uint64_t>(defaultStyle), pos);
                        exists = blipExists(handle);
                    }
                    const bool setSprite = exists && target.sprite != 0 && hasBlipSprite;
                    if (setSprite) {
                        vh::invoke<void>(ID_SET_BLIP_SPRITE, static_cast<uint64_t>(static_cast<uint32_t>(handle)),
                                         static_cast<uint64_t>(target.sprite), static_cast<uint64_t>(1));
                    }
                    if (exists && target.label != 0 && hasBlipLabel) {
                        vh::invoke<void>(ID_SET_BLIP_LABEL_KEY, static_cast<uint64_t>(static_cast<uint32_t>(handle)),
                                         static_cast<uint64_t>(target.label));
                    }
                    if (blipLogged[target.rule]++ < 2) {
                        vh::log("Minimap blips: rule %d blip at (%.0f, %.0f, %.0f) -> handle=%d exists=%d style=%08X sprite=%08X label=%08X",
                                target.rule, pos.x, pos.y, pos.z, handle, exists ? 1 : 0, style, setSprite ? target.sprite : 0u,
                                target.label);
                    }
                    if (!exists) {
                        blipFailed = true;
                        vh::log("Minimap blips: the game refused the blip, feature stopped for this session");
                        break;
                    }
                    blips.push_back({handle, target.id, true});
                }
            }
        }

        vh::wait(0);
    }

    if (activeTp.active) {
        restoreTeleportProtection(activeTp, hasSetInvincible);
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_module = hModule;

        if (!vh::resolveViceHook()) {
            OutputDebugStringA("[LeonidaNativeMap] ViceHook.dll not found; plugin inactive.\n");
            return TRUE;
        }

        if (vh::api().keyboardHandlerRegister) {
            vh::api().keyboardHandlerRegister(onViceHookKey);
        }
        vh::api().scriptRegister(hModule, scriptMain);
        g_registered.store(true, std::memory_order_release);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_bridge.shutdownRequested.store(true, std::memory_order_release);
        if (g_registered.exchange(false)) {
            if (vh::api().keyboardHandlerUnregister) {
                vh::api().keyboardHandlerUnregister(onViceHookKey);
            }
            if (vh::api().scriptUnregister) {
                vh::api().scriptUnregister(g_module);
            }
        }
        if (lpReserved == nullptr) {
            g_overlay.stop(true);
        }
    }
    return TRUE;
}
