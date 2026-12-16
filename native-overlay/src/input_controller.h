#pragma once
#include <windows.h>
#include <functional>
#include "app_state.h"

namespace lmap {

class InputController {
public:
    using ToggleMenuFn = std::function<void(bool open)>;

    void setCallbacks(ToggleMenuFn onToggleMenu) {
        m_onToggleMenu = std::move(onToggleMenu);
    }

    // Per-frame update: tracks OS cursor hover over native map & keyboard hotkeys
    void updateFrame(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel,
                     HWND gameHwnd, float dpi, double dt);

    // Win32 handlers (active while Control Menu is open)
    void onMouseMove(OverlayAppState& st, float x, float y);
    void onLButtonDown(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel, float x, float y);
    void onLButtonUp(OverlayAppState& st);
    bool draggingTracker() const { return m_dragTracker || m_dragMinimap || m_resizeMinimap; }
    void onMouseWheel(OverlayAppState& st, float x, float y, int delta);
    void onKeyDown(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel, WPARAM vk);
    void onChar(OverlayAppState& st, wchar_t ch);

private:
    MarkerRef pickProjectedPinNear(const OverlayAppState& st, float sx, float sy, float radiusDip,
                                   MarkerRef currentHover = {}) const;
    void executeButton(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel, int btnId, int dir = 1);
    void activateMenuRow(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel, int rowIdx, bool toggleGroupBox, int dir = 1);
    void saveNamedPreset(OverlayAppState& st);
    void nudgeSyncDelay(OverlayAppState& st, int steps);
    void performQuickCollect(OverlayAppState& st);
    void performQuickTeleport(OverlayAppState& st, SharedBridge& bridge);

    ToggleMenuFn m_onToggleMenu;

    // Collection tracker & minimap calibration drag/resize (Control Menu open)
    bool m_dragTracker = false;
    bool m_dragMinimap = false;
    bool m_resizeMinimap = false;
    // Map selector: the mouse moves it, or the controller pans the map under it (it then sits on the
    // map's pan target). Controller mode starts when the map pans with the mouse still, and ends when
    // the mouse moves.
    bool m_padSelector = false;
    bool m_haveSelectorRef = false;
    POINT m_lastMouseScreen{};
    float m_lastTargetX = 0.0f;
    float m_lastTargetY = 0.0f;
    float m_dragOffsetX = 0.0f;
    float m_dragOffsetY = 0.0f;

    bool m_prevMenuKey = false;
    bool m_prevOverlayKey = false;
    bool m_prevCollectKey = false;
    bool m_prevTeleportKey = false;
    bool m_prevSourceKey = false;
    bool m_prevSyncMinusKey = false;
    bool m_prevSyncPlusKey = false;
    double m_vhDebounceMenu = 0.0;
    double m_vhDebounceOverlay = 0.0;
    double m_vhDebounceCollect = 0.0;
    double m_vhDebounceTeleport = 0.0;
    double m_vhDebounceSource = 0.0;
    double m_vhDebounceSync = 0.0;
};

}  // namespace lmap
