#include "input_controller.h"
#include "vicehook_dyn.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace lmap {

namespace {
bool ptInRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

const wchar_t* tr(const OverlayAppState& st, const char* key) {
    return st.texts.text(key);
}

constexpr float kRowH = 31.0f;

const wchar_t* kQuickSearchTagsZh[5] = {
    L"收藏卡", L"火烈鸟", L"改款武器", L"藏身处", L"出众载具"
};
const wchar_t* kQuickSearchTagsEn[5] = {
    L"Card", L"Mural", L"Stunt", L"Safehouse", L"ATM"
};
}  // namespace

MarkerRef InputController::pickProjectedPinNear(const OverlayAppState& st, float sx, float sy, float radiusDip,
                                               MarkerRef currentHover) const {
    MarkerRef best{};
    float bestD2 = radiusDip * radiusDip;
    const float releaseRadius = radiusDip + 4.0f;
    float hoverD2 = releaseRadius * releaseRadius;
    for (const auto& pin : st.visiblePins) {
        float dx = pin.sx - sx;
        float dy = pin.sy - sy;
        float d2 = dx * dx + dy * dy;
        if (pin.ref == currentHover && d2 < hoverD2) hoverD2 = d2;
        if (d2 < bestD2) {
            bestD2 = d2;
            best = pin.ref;
        }
    }
    if (hoverD2 < releaseRadius * releaseRadius &&
        (!best.valid() || std::sqrt(hoverD2) <= std::sqrt(bestD2) + 3.0f)) return currentHover;
    return best;
}

void InputController::nudgeSyncDelay(OverlayAppState& st, int steps) {
    if (steps == 0) return;
    st.cfg.autoSync = false;
    st.cfg.syncDelayMs = std::clamp(st.cfg.syncDelayMs + steps * 5, -50, 150);
    st.saveConfig();
    wchar_t buf[160];
    std::swprintf(buf, 160, tr(st, "input.motion_sync_delay_d_ms_pins"),
                  st.cfg.syncDelayMs);
    st.showToast(buf, 2.4);
}

void InputController::performQuickCollect(OverlayAppState& st) {
    MarkerRef target = st.activeDetailMarker();
    if (!target.valid()) return;
    bool nowC = st.data.toggleCollected(target);
    const Marker* m = st.data.getMarker(target);
    std::wstring prefix = nowC ? tr(st, "input.collected")
                               : tr(st, "input.unmarked");
    std::wstring msg = prefix + (m ? m->displayTitle() : L"");
    st.showToast(msg, 2.2);
    vh::notify(MapDataStore::wideToUtf8(msg));
}

void InputController::performQuickTeleport(OverlayAppState& st, SharedBridge& bridge) {
    MarkerRef target = st.activeDetailMarker();
    if (!target.valid()) return;
    if (const Marker* m = st.data.getMarker(target)) {
        double wx = 0.0, wy = 0.0;
        st.markerWorldPos(*m, wx, wy);
        const auto& title = m->displayTitle();
        bridge.requestTeleport(wx, wy, MapDataStore::wideToUtf8(title),
                               MapDataStore::wideToUtf8(tr(st, "teleport.not_ready")),
                               MapDataStore::wideToUtf8(tr(st, "teleport.done")));
        st.showToast(std::wstring(tr(st, "input.teleporting_to")) + title, 2.5);
        if (st.menuOpen && m_onToggleMenu) m_onToggleMenu(false);
    }
}

void InputController::saveNamedPreset(OverlayAppState& st) {
    using Stored = MapDataStore::PresetStored;
    const Stored stored = st.data.storePreset(st.presetName);
    if (stored == Stored::Invalid) return;  // nothing typed yet: the field stays open
    if (stored == Stored::Full) {
        wchar_t buf[160];
        std::swprintf(buf, 160, tr(st, "input.preset_limit_d"), static_cast<int>(MapDataStore::kMaxPresets));
        st.showToast(buf, 3.5);
        return;
    }
    const bool written = st.savePresets();
    st.showToast(written ? tr(st, stored == Stored::Added ? "input.preset_saved" : "input.preset_replaced") + st.presetName
                         : std::wstring(tr(st, "input.preset_not_written")), written ? 2.4 : 4.0);
    st.leavePresetEditing();
}

void InputController::executeButton(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel, int btnId, int dir) {
    constexpr int kPresets = static_cast<int>(MapDataStore::kMaxPresets);
    const int del = btnId - BTN_USER_PRESET_DEL_0;
    const bool confirmed = del >= 0 && del < kPresets && st.presetDeleteArmed == del;
    st.presetDeleteArmed = -1;  // any other button gives up the deletion
    if (del >= 0 && del < kPresets) {
        if (!confirmed) {
            st.presetDeleteArmed = del;
        } else if (del < static_cast<int>(st.data.presets.size())) {
            const std::wstring name = st.data.presets[del].name;
            st.data.removePreset(del);
            st.showToast(st.savePresets() ? tr(st, "input.preset_deleted") + name : std::wstring(tr(st, "input.preset_not_written")));
        }
        return;
    }
    if (const int idx = btnId - BTN_USER_PRESET_0; idx >= 0 && idx < kPresets) {
        if (st.data.applyPreset(idx)) {
            st.saveFilters();
            st.showToast(tr(st, "input.preset_applied") + st.data.presets[idx].name);
        }
        return;
    }
    switch (btnId) {
        case BTN_USER_PRESET_ADD:
            st.leavePresetEditing();
            st.presetNaming = true;
            break;
        case BTN_USER_PRESET_NAME:
            break;
        case BTN_USER_PRESET_OK:
            saveNamedPreset(st);
            break;
        case BTN_USER_PRESET_CANCEL:
            st.leavePresetEditing();
            break;
        case BTN_CLOSE_MENU:
            if (m_onToggleMenu) m_onToggleMenu(false);
            break;
        case BTN_LANG_TOGGLE:
        case SET_UI_LANGUAGE:
            st.setLanguage(st.nextLanguage());  // saves the setting
            st.showToast(tr(st, "language.toast"));
            break;
        case BTN_TAB_FILTERS:
            st.activeTab = MenuTab::Filters;
            st.searchFocused = false;
            st.listScroll = 0.0f;
            st.listCursor = 0;
            break;
        case BTN_TAB_SEARCH:
            st.activeTab = MenuTab::Search;
            st.leavePresetEditing();
            st.listScroll = 0.0f;
            st.listCursor = 0;
            break;
        case BTN_TAB_SETTINGS:
            st.activeTab = MenuTab::Settings;
            st.leavePresetEditing();
            st.searchFocused = false;
            st.listScroll = 0.0f;
            st.listCursor = 0;
            break;
        case BTN_SRC_GAMERSKY:
            st.cfg.source = MapSource::Gamersky;
            st.searchDirty = true;
            st.listScroll = 0.0f;
            st.saveConfig();
            st.showToast(tr(st, "input.data_source_gamersky_zh"));
            break;
        case BTN_SRC_MAPGENIE:
            st.cfg.source = MapSource::MapGenie;
            st.searchDirty = true;
            st.listScroll = 0.0f;
            st.saveConfig();
            st.showToast(tr(st, "input.data_source_mapgenie_en"));
            break;
        case BTN_SRC_BOTH:
            st.cfg.source = MapSource::Both;
            st.searchDirty = true;
            st.listScroll = 0.0f;
            st.saveConfig();
            st.showToast(tr(st, "input.data_source_gamersky_mapgenie_merged"));
            break;
        case BTN_PRESET_CORE:
            st.data.gamersky.applyPresetCoreCollectibles();
            st.data.mapgenie.applyPresetCoreCollectibles();
            st.saveFilters();
            st.showToast(tr(st, "input.preset_applied_core_collectibles"));
            break;
        case BTN_PRESET_ALL:
            st.data.gamersky.setAllCategories(true);
            st.data.mapgenie.setAllCategories(true);
            st.saveFilters();
            st.showToast(tr(st, "input.all_marker_categories_enabled"));
            break;
        case BTN_PRESET_NONE:
            st.data.gamersky.setAllCategories(false);
            st.data.mapgenie.setAllCategories(false);
            st.saveFilters();
            st.showToast(tr(st, "input.all_markers_hidden"));
            break;
        case BTN_HIDE_COLLECTED:
        case SET_HIDE_COLLECTED:
            st.cfg.hideCollected = !st.cfg.hideCollected;
            st.searchDirty = true;
            st.saveConfig();
            st.showToast(st.cfg.hideCollected
                ? tr(st, "input.hiding_collected_markers")
                : tr(st, "input.showing_collected_markers"));
            break;
        case BTN_SEARCH_BOX:
            st.activeTab = MenuTab::Search;
            st.searchFocused = true;
            break;
        case BTN_SEARCH_CLEAR:
            st.searchW.clear();
            st.searchResults.clear();
            st.searchDirty = false;
            st.listScroll = 0.0f;
            break;
        case BTN_QUICK_TAG_0:
        case BTN_QUICK_TAG_1:
        case BTN_QUICK_TAG_2:
        case BTN_QUICK_TAG_3:
        case BTN_QUICK_TAG_4: {
            int idx = btnId - BTN_QUICK_TAG_0;
            bool useEnTags = (st.cfg.source == MapSource::MapGenie) || (st.cfg.source == MapSource::Both && !st.cfg.isChinese());
            st.searchW = useEnTags ? kQuickSearchTagsEn[idx] : kQuickSearchTagsZh[idx];
            st.searchDirty = true;
            st.listScroll = 0.0f;
            st.listCursor = 0;
            break;
        }
        case BTN_DETAIL_COLLECT:
            performQuickCollect(st);
            break;
        case BTN_DETAIL_TELEPORT:
            performQuickTeleport(st, bridge);
            break;
        case BTN_DETAIL_UNPIN:
            st.pinnedMarker = {};
            break;
        case BTN_DETAIL_ALIGN_PLAYER: {
            MarkerRef target = st.activeDetailMarker();
            if (tel.valid && target.valid()) {
                if (const Marker* m = st.data.getMarker(target)) {
                    st.cfg.offsetWx = std::clamp(tel.wx - m->wx, -500.0, 500.0);
                    st.cfg.offsetWy = std::clamp(tel.wy - m->wy, -500.0, 500.0);
                    st.saveConfig();
                    st.showToast(tr(st, "input.offset_aligned_to_current_player_position"), 2.8);
                }
            } else {
                st.showToast(tr(st, "input.enter_gameplay_and_select_a_marker"));
            }
            break;
        }
        case SET_OVERLAY_ENABLED:
            st.cfg.overlayEnabled = !st.cfg.overlayEnabled;
            st.saveConfig();
            st.showToast(st.cfg.overlayEnabled
                ? tr(st, "input.native_map_overlay_on")
                : tr(st, "input.native_map_overlay_hidden"));
            break;
        case SET_DETAIL_ON_HOVER:
            st.cfg.showDetailOnHover = !st.cfg.showDetailOnHover;
            st.saveConfig();
            break;
        case SET_SHOW_BANNER:
            st.cfg.showMapBanner = !st.cfg.showMapBanner;
            st.saveConfig();
            break;
        case SET_SHOW_TRACKER:
            st.cfg.showTracker = !st.cfg.showTracker;
            st.saveConfig();
            break;
        case SET_GAME_SYNC:
            st.cfg.gameSync = !st.cfg.gameSync;
            bridge.gameSyncEnabled.store(st.cfg.gameSync, std::memory_order_relaxed);
            st.saveConfig();
            break;
        case SET_MINIMAP_BLIPS: {
            // Off, 5, 10 or 20 game blips on the nearest uncollected markers
            const int steps[] = {0, 5, 10, 20};
            int at = 0;
            for (int i = 0; i < 4; ++i) if (st.cfg.minimapBlips >= steps[i]) at = i;
            st.cfg.minimapBlips = steps[(at + (dir >= 0 ? 1 : 3)) % 4];
            st.saveConfig();
            break;
        }
        case SET_MINIMAP_OVERLAY:
            st.cfg.minimapOverlay = !st.cfg.minimapOverlay;
            if (st.cfg.minimapOverlay) st.cfg.minimapBlips = 0;
            st.saveConfig();
            break;
        case SET_MINIMAP_MAX_ICONS_MINUS:
            st.cfg.minimapMaxIcons = std::clamp(st.cfg.minimapMaxIcons - 5, 5, 40);
            st.saveConfig();
            break;
        case SET_MINIMAP_MAX_ICONS_PLUS:
            st.cfg.minimapMaxIcons = std::clamp(st.cfg.minimapMaxIcons + (dir >= 0 ? 5 : -5), 5, 40);
            st.saveConfig();
            break;
        case SET_TRACKER_CORNER:
            // Picking a corner also drops a position set by dragging the panel.
            if (st.cfg.trackerX < 0.0f || st.cfg.trackerY < 0.0f) {
                st.cfg.trackerCorner = (std::clamp(st.cfg.trackerCorner, 0, 3) + (dir >= 0 ? 1 : 3)) % 4;
            }
            st.cfg.trackerX = st.cfg.trackerY = -1.0f;
            st.saveConfig();
            break;
        case SET_SHOW_NEARBY_HUD:
            st.cfg.showNearbyHud = !st.cfg.showNearbyHud;
            st.saveConfig();
            st.showToast(st.cfg.showNearbyHud
                ? tr(st, "input.nearby_collectibles_hud_on")
                : tr(st, "input.nearby_collectibles_hud_off"));
            break;
        case SET_SYNC_DELAY_MINUS:
            nudgeSyncDelay(st, -1);
            break;
        case SET_SYNC_DELAY_PLUS:
            nudgeSyncDelay(st, dir >= 0 ? 1 : -1);
            break;
        case SET_ICON_SCALE: {
            const float vals[] = {0.75f, 1.0f, 1.25f, 1.5f};
            int cur = 1;
            for (int i = 0; i < 4; ++i) if (std::fabs(st.cfg.iconScale - vals[i]) < 0.1f) cur = i;
            cur = (cur + (dir >= 0 ? 1 : 3)) % 4;
            st.cfg.iconScale = vals[cur];
            st.saveConfig();
            break;
        }
        case SET_OVERLAY_OPACITY: {
            const float vals[] = {0.60f, 0.78f, 0.92f, 1.0f};
            int cur = 2;
            for (int i = 0; i < 4; ++i) if (std::fabs(st.cfg.overlayOpacity - vals[i]) < 0.08f) cur = i;
            cur = (cur + (dir >= 0 ? 1 : 3)) % 4;
            st.cfg.overlayOpacity = vals[cur];
            st.saveConfig();
            break;
        }
        case SET_OFFSET_X_PLUS:
            st.cfg.offsetWx = std::clamp(st.cfg.offsetWx + (dir >= 0 ? 10.0 : -10.0), -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_X_MINUS:
            st.cfg.offsetWx = std::clamp(st.cfg.offsetWx - 10.0, -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_Y_PLUS:
            st.cfg.offsetWy = std::clamp(st.cfg.offsetWy + (dir >= 0 ? 10.0 : -10.0), -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_Y_MINUS:
            st.cfg.offsetWy = std::clamp(st.cfg.offsetWy - 10.0, -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_RESET:
            st.cfg.offsetWx = 0.0;
            st.cfg.offsetWy = 0.0;
            st.cfg.autoSync = true;
            st.cfg.syncDelayMs = 40;
            st.saveConfig();
            st.showToast(tr(st, "input.reset_world_offset_0_0_sync"));
            break;
        default:
            break;
    }
}

void InputController::activateMenuRow(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel,
                                      int rowIdx, bool toggleGroupBox, int dir) {
    if (rowIdx < 0 || rowIdx >= static_cast<int>(st.menuRows.size())) return;
    const auto row = st.menuRows[rowIdx];

    if (row.kind == MenuListRow::Kind::Group) {
        auto& ds = st.data.datasetFor(row.source);
        if (toggleGroupBox) {
            ds.toggleGroup(row.groupIdx);
            st.saveFilters();
        }
        else ds.groups[row.groupIdx].expanded = !ds.groups[row.groupIdx].expanded;
    } else if (row.kind == MenuListRow::Kind::Category) {
        auto& ds = st.data.datasetFor(row.source);
        if (row.catIdx >= 0 && row.catIdx < static_cast<int>(ds.categories.size())) {
            ds.categories[row.catIdx].enabled = !ds.categories[row.catIdx].enabled;
            st.saveFilters();
        }
    } else if (row.kind == MenuListRow::Kind::SearchResult) {
        if (const Marker* m = st.data.getMarker(row.markerRef)) {
            auto& ds = st.data.datasetFor(row.source);
            if (m->catIndex >= 0 && m->catIndex < static_cast<int>(ds.categories.size())) {
                if (!ds.categories[m->catIndex].enabled) {
                    ds.categories[m->catIndex].enabled = true;
                    st.saveFilters();
                }
            }
            st.pinnedMarker = row.markerRef;
            st.detailScroll = 0.0f;
            st.showToast(tr(st, "input.pinned") + m->displayTitle() +
                         tr(st, "input.view_details_on_right_or_press"), 2.5);
        }
    } else if (row.kind == MenuListRow::Kind::SettingItem) {
        executeButton(st, bridge, tel, row.settingId, dir);
    }
}

void InputController::updateFrame(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel,
                                  HWND gameHwnd, float dpi, double dt) {
    st.animTime += dt;
    if (st.toastTimer > 0.0) st.toastTimer = std::max(0.0, st.toastTimer - dt);
    if (m_vhDebounceMenu > 0.0) m_vhDebounceMenu = std::max(0.0, m_vhDebounceMenu - dt);
    if (m_vhDebounceOverlay > 0.0) m_vhDebounceOverlay = std::max(0.0, m_vhDebounceOverlay - dt);
    if (m_vhDebounceCollect > 0.0) m_vhDebounceCollect = std::max(0.0, m_vhDebounceCollect - dt);
    if (m_vhDebounceTeleport > 0.0) m_vhDebounceTeleport = std::max(0.0, m_vhDebounceTeleport - dt);
    if (m_vhDebounceSource > 0.0) m_vhDebounceSource = std::max(0.0, m_vhDebounceSource - dt);
    if (m_vhDebounceSync > 0.0) m_vhDebounceSync = std::max(0.0, m_vhDebounceSync - dt);

    // 1. Handle keyboard requests queued from ViceHook keyboard handler
    if (bridge.toggleMenuRequested.exchange(false)) {
        m_vhDebounceMenu = 0.15;
        if (m_onToggleMenu) m_onToggleMenu(!st.menuOpen);
    }
    if (bridge.toggleOverlayRequested.exchange(false)) {
        m_vhDebounceOverlay = 0.15;
        executeButton(st, bridge, tel, SET_OVERLAY_ENABLED);
    }
    if (bridge.quickCollectRequested.exchange(false) && st.nativeMap.active && !st.menuOpen) {
        m_vhDebounceCollect = 0.15;
        performQuickCollect(st);
    }
    if (bridge.quickTeleportRequested.exchange(false) && st.nativeMap.active && !st.menuOpen) {
        m_vhDebounceTeleport = 0.15;
        performQuickTeleport(st, bridge);
    }
    if (bridge.quickSourceRequested.exchange(false) && st.cfg.quickSourceKey != 0 &&
        st.nativeMap.active && !st.menuOpen) {
        m_vhDebounceSource = 0.15;
        int next = (static_cast<int>(st.cfg.source) + 1) % 3;
        executeButton(st, bridge, tel, BTN_SRC_GAMERSKY + next);
    }
    int syncSteps = bridge.syncDelayNudge.exchange(0);
    if (syncSteps != 0 && st.nativeMap.active && !st.menuOpen) {
        m_vhDebounceSync = 0.15;
        nudgeSyncDelay(st, syncSteps);
    }

    DWORD fgPid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &fgPid);
    bool ourProcFg = (fgPid == GetCurrentProcessId());

    // The menu closed mid-drag (key press, focus loss): keep where the panel was dropped.
    if ((m_dragTracker || m_dragMinimap || m_resizeMinimap) && !st.menuOpen) onLButtonUp(st);

    // 2. Track live OS mouse hover over the game's native world map EVEN WHILE CLICK-THROUGH!
    if (ourProcFg && st.nativeMap.active && st.cfg.overlayEnabled && !st.menuOpen && gameHwnd) {
        POINT screen{};
        const bool haveMouse = GetCursorPos(&screen) != FALSE;
        const bool mouseMoved = haveMouse && m_haveSelectorRef &&
                                (screen.x != m_lastMouseScreen.x || screen.y != m_lastMouseScreen.y);
        const bool mapPanned = m_haveSelectorRef &&
                               std::fabs(st.nativeMap.targetX - m_lastTargetX) + std::fabs(st.nativeMap.targetY - m_lastTargetY) > 0.5f;
        if (mouseMoved) m_padSelector = false;
        else if (mapPanned) m_padSelector = true;
        if (haveMouse) m_lastMouseScreen = screen;
        m_lastTargetX = st.nativeMap.targetX;
        m_lastTargetY = st.nativeMap.targetY;
        m_haveSelectorRef = haveMouse;

        float pickRadius = 20.0f;
        float sx = 0.0f, sy = 0.0f;
        if (m_padSelector &&
            st.nativeMap.projectWorldToDip(st.nativeMap.targetX, st.nativeMap.targetY, st.viewW, st.viewH, sx, sy)) {
            st.mouseX = sx;
            st.mouseY = sy;
            pickRadius = 26.0f;  // the game's selector ring is wider than the mouse tip
        } else {
            POINT pt = screen;
            if (haveMouse && ScreenToClient(gameHwnd, &pt)) {
                st.mouseX = static_cast<float>(pt.x) * (96.0f / dpi);
                st.mouseY = static_cast<float>(pt.y) * (96.0f / dpi);
            }
        }
        MarkerRef picked = pickProjectedPinNear(st, st.mouseX, st.mouseY, pickRadius, st.hoveredMarker);
        if (picked != st.hoveredMarker) {
            st.hoveredMarker = picked;
            st.detailScroll = 0.0f;
        }
    } else if (!st.nativeMap.active) {
        st.hoveredMarker = {};
        m_padSelector = false;
        m_haveSelectorRef = false;
    }

    // 3. Fallback keyboard edge-detection when game window is foreground and menu is closed
    if (ourProcFg && !st.menuOpen) {
        auto keyEdge = [](UINT vk, bool& prev) -> bool {
            bool now = (vk != 0) && ((GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0);
            bool fired = now && !prev;
            prev = now;
            return fired;
        };
        if (keyEdge(st.cfg.menuKey, m_prevMenuKey) && m_vhDebounceMenu <= 0.0) {
            if (m_onToggleMenu) m_onToggleMenu(true);
        }
        if (keyEdge(st.cfg.overlayToggleKey, m_prevOverlayKey) && m_vhDebounceOverlay <= 0.0) {
            executeButton(st, bridge, tel, SET_OVERLAY_ENABLED);
        }
        if (st.nativeMap.active && keyEdge(st.cfg.quickCollectKey, m_prevCollectKey) && m_vhDebounceCollect <= 0.0) {
            performQuickCollect(st);
        }
        if (st.nativeMap.active && keyEdge(st.cfg.quickTeleportKey, m_prevTeleportKey) && m_vhDebounceTeleport <= 0.0) {
            performQuickTeleport(st, bridge);
        }
        if (st.nativeMap.active && keyEdge(st.cfg.quickSourceKey, m_prevSourceKey) && m_vhDebounceSource <= 0.0) {
            int next = (static_cast<int>(st.cfg.source) + 1) % 3;
            executeButton(st, bridge, tel, BTN_SRC_GAMERSKY + next);
        }
        if (st.nativeMap.active && keyEdge(st.cfg.syncMinusKey, m_prevSyncMinusKey) && m_vhDebounceSync <= 0.0) {
            nudgeSyncDelay(st, -1);
        }
        if (st.nativeMap.active && keyEdge(st.cfg.syncPlusKey, m_prevSyncPlusKey) && m_vhDebounceSync <= 0.0) {
            nudgeSyncDelay(st, +1);
        }
    } else {
        m_prevMenuKey = m_prevOverlayKey = m_prevCollectKey = m_prevTeleportKey = m_prevSourceKey = false;
        m_prevSyncMinusKey = m_prevSyncPlusKey = false;
    }
}

void InputController::onMouseMove(OverlayAppState& st, float x, float y) {
    st.mouseX = x;
    st.mouseY = y;

    if (m_dragTracker) {
        st.cfg.trackerX = std::max(0.0f, x - m_dragOffsetX);
        st.cfg.trackerY = std::max(0.0f, y - m_dragOffsetY);
        return;
    }

    if (m_resizeMinimap) {
        if (st.viewW > 1.0f && st.viewH > 1.0f) {
            float newRight = x + m_dragOffsetX;
            float newBottom = y + m_dragOffsetY;
            float maxW = std::min(0.40f, std::max(0.05f, 1.0f - st.cfg.minimapRectX));
            float maxH = std::min(0.40f, std::max(0.05f, 1.0f - st.cfg.minimapRectY));
            st.cfg.minimapRectW = std::clamp((newRight - st.minimapRect.left) / st.viewW, 0.05f, maxW);
            st.cfg.minimapRectH = std::clamp((newBottom - st.minimapRect.top) / st.viewH, 0.05f, maxH);
        }
        return;
    }

    if (m_dragMinimap) {
        if (st.viewW > 1.0f && st.viewH > 1.0f) {
            float newLeft = x - m_dragOffsetX;
            float newTop = y - m_dragOffsetY;
            float maxX = std::max(0.0f, 1.0f - st.cfg.minimapRectW);
            float maxY = std::max(0.0f, 1.0f - st.cfg.minimapRectH);
            st.cfg.minimapRectX = std::clamp(newLeft / st.viewW, 0.0f, maxX);
            st.cfg.minimapRectY = std::clamp(newTop / st.viewH, 0.0f, maxY);
        }
        return;
    }

    if (st.nativeMap.active && !ptInRect(st.menuRect, x, y) &&
        !(st.activeDetailMarker().valid() && ptInRect(st.detailRect, x, y))) {
        MarkerRef picked = pickProjectedPinNear(st, x, y, 20.0f, st.hoveredMarker);
        if (picked != st.hoveredMarker) {
            st.hoveredMarker = picked;
            st.detailScroll = 0.0f;
        }
    }
}

void InputController::onLButtonDown(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel, float x, float y) {
    st.mouseX = x;
    st.mouseY = y;
    st.searchFocused = false;

    for (const auto& btn : st.buttons) {
        if (ptInRect(btn.rect, x, y)) {
            executeButton(st, bridge, tel, btn.id, +1);
            return;
        }
    }

    st.presetDeleteArmed = -1;

    if (st.trackerRect.right > st.trackerRect.left && ptInRect(st.trackerRect, x, y) &&
        !ptInRect(st.menuRect, x, y)) {
        m_dragTracker = true;
        m_dragOffsetX = x - st.trackerRect.left;
        m_dragOffsetY = y - st.trackerRect.top;
        return;
    }

    if (st.menuOpen && st.cfg.minimapOverlay &&
        st.minimapRect.right > st.minimapRect.left && st.minimapRect.bottom > st.minimapRect.top &&
        !ptInRect(st.menuRect, x, y)) {
        D2D1_RECT_F handle{
            st.minimapRect.right - 16.0f, st.minimapRect.bottom - 16.0f,
            st.minimapRect.right, st.minimapRect.bottom
        };
        if (ptInRect(handle, x, y)) {
            m_resizeMinimap = true;
            m_dragOffsetX = st.minimapRect.right - x;
            m_dragOffsetY = st.minimapRect.bottom - y;
            return;
        }
        if (ptInRect(st.minimapRect, x, y)) {
            m_dragMinimap = true;
            m_dragOffsetX = x - st.minimapRect.left;
            m_dragOffsetY = y - st.minimapRect.top;
            return;
        }
    }

    if (st.activeDetailMarker().valid() && ptInRect(st.detailRect, x, y)) {
        return;
    }

    if (ptInRect(st.listRect, x, y)) {
        float relY = (y - st.listRect.top) + st.listScroll;
        int rowIdx = static_cast<int>(relY / kRowH);
        if (rowIdx >= 0 && rowIdx < static_cast<int>(st.menuRows.size())) {
            st.listCursor = rowIdx;
            const auto& row = st.menuRows[rowIdx];
            bool clickedGroupBadge = (row.kind == MenuListRow::Kind::Group && x >= st.listRect.right - 66.0f);
            activateMenuRow(st, bridge, tel, rowIdx, clickedGroupBadge, +1);
        }
        return;
    }

    if (ptInRect(st.menuRect, x, y)) {
        return;
    }

    if (st.nativeMap.active) {
        MarkerRef picked = pickProjectedPinNear(st, x, y, 22.0f);
        if (picked.valid()) {
            st.pinnedMarker = picked;
            st.detailScroll = 0.0f;
            return;
        }
    }

    if (m_onToggleMenu) m_onToggleMenu(false);
}

void InputController::onLButtonUp(OverlayAppState& st) {
    if (m_dragTracker) {
        m_dragTracker = false;
        // Store the position as drawn (the renderer keeps the panel inside the view).
        st.cfg.trackerX = st.trackerRect.left;
        st.cfg.trackerY = st.trackerRect.top;
        st.saveConfig();
        return;
    }
    if (m_dragMinimap || m_resizeMinimap) {
        m_dragMinimap = false;
        m_resizeMinimap = false;
        st.saveConfig();
    }
}

void InputController::onMouseWheel(OverlayAppState& st, float x, float y, int delta) {
    float notches = static_cast<float>(delta) / 120.0f;

    if (st.menuOpen && st.cfg.minimapOverlay &&
        st.minimapRect.right > st.minimapRect.left && st.minimapRect.bottom > st.minimapRect.top &&
        !ptInRect(st.menuRect, x, y)) {
        D2D1_RECT_F handle{
            st.minimapRect.right - 16.0f, st.minimapRect.bottom - 16.0f,
            st.minimapRect.right, st.minimapRect.bottom
        };
        if (ptInRect(handle, x, y)) {
            m_resizeMinimap = true;
            m_dragOffsetX = st.minimapRect.right - x;
            m_dragOffsetY = st.minimapRect.bottom - y;
            return;
        }
        if (ptInRect(st.minimapRect, x, y)) {
            m_dragMinimap = true;
            m_dragOffsetX = x - st.minimapRect.left;
            m_dragOffsetY = y - st.minimapRect.top;
            return;
        }
    }

    if (st.activeDetailMarker().valid() && ptInRect(st.detailRect, x, y)) {
        st.detailScroll = std::max(0.0f, st.detailScroll - notches * 44.0f);
        return;
    }
    if (ptInRect(st.menuRect, x, y)) {
        st.listScroll = std::clamp(st.listScroll - notches * 68.0f, 0.0f, std::max(0.0f, st.listMaxScroll));
    }
}

void InputController::onKeyDown(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel, WPARAM vk) {
    if (st.presetNaming) {  // every key belongs to the name, the menu key included
        if (vk == VK_ESCAPE) st.leavePresetEditing();
        else if (vk == VK_RETURN) saveNamedPreset(st);
        else if (vk == VK_BACK && !st.presetName.empty()) {
            const bool pair = IS_LOW_SURROGATE(st.presetName.back());
            st.presetName.pop_back();
            if (pair && !st.presetName.empty()) st.presetName.pop_back();
        }
        return;
    }
    if (st.searchFocused) {
        if (vk == VK_ESCAPE) {
            st.searchFocused = false;
            return;
        }
        if (vk == VK_RETURN) {
            st.searchFocused = false;
            if (!st.searchResults.empty()) {
                activateMenuRow(st, bridge, tel, 0, false, +1);
            }
            return;
        }
        if (vk == VK_BACK && !st.searchW.empty()) {
            st.searchW.pop_back();
            st.searchDirty = true;
            st.listScroll = 0.0f;
            return;
        }
        if (vk == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (OpenClipboard(nullptr)) {
                if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                    if (const wchar_t* txt = static_cast<const wchar_t*>(GlobalLock(h))) {
                        for (const wchar_t* p = txt; *p && st.searchW.size() < 48; ++p) {
                            if (*p >= 32 && *p != 127) st.searchW.push_back(*p);
                        }
                        GlobalUnlock(h);
                        st.searchDirty = true;
                        st.listScroll = 0.0f;
                    }
                }
                CloseClipboard();
            }
            return;
        }
        return;
    }

    if (vk == VK_ESCAPE || (st.cfg.menuKey != 0 && vk == st.cfg.menuKey)) {
        if (m_onToggleMenu) m_onToggleMenu(false);
        return;
    }
    if (st.cfg.overlayToggleKey != 0 && vk == st.cfg.overlayToggleKey) {
        executeButton(st, bridge, tel, SET_OVERLAY_ENABLED);
        return;
    }
    if (st.cfg.quickSourceKey != 0 && vk == st.cfg.quickSourceKey) {
        int next = (static_cast<int>(st.cfg.source) + 1) % 3;
        executeButton(st, bridge, tel, BTN_SRC_GAMERSKY + next);
    } else if (vk == VK_OEM_2 || (vk == 'F' && (GetKeyState(VK_CONTROL) & 0x8000))) {
        st.activeTab = MenuTab::Search;
        st.searchFocused = true;
    } else if (st.cfg.syncMinusKey != 0 && vk == st.cfg.syncMinusKey) {
        nudgeSyncDelay(st, -1);
    } else if (st.cfg.syncPlusKey != 0 && vk == st.cfg.syncPlusKey) {
        nudgeSyncDelay(st, +1);
    } else if (st.cfg.quickCollectKey != 0 && vk == st.cfg.quickCollectKey && st.activeDetailMarker().valid()) {
        performQuickCollect(st);
    } else if (st.cfg.quickTeleportKey != 0 && vk == st.cfg.quickTeleportKey && st.activeDetailMarker().valid()) {
        performQuickTeleport(st, bridge);
    } else if (vk == 'H') {
        executeButton(st, bridge, tel, BTN_HIDE_COLLECTED);
    }
}

void InputController::onChar(OverlayAppState& st, wchar_t ch) {
    if (ch < 32 || ch == 127) return;
    if (st.presetNaming) {
        if (st.presetName.size() < MapDataStore::kMaxPresetName) st.presetName.push_back(ch);
        return;
    }
    if (!st.searchFocused) return;
    if (st.searchW.size() < 48) {
        st.searchW.push_back(ch);
        st.searchDirty = true;
        st.listScroll = 0.0f;
    }
}

}  // namespace lmap
