#pragma once
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <chrono>
#include "app_state.h"
#include "tile_manager.h"

namespace lmap {

class UiRenderer {
public:
    bool init(ID2D1Factory1* d2dFactory, ID2D1DeviceContext* dc);
    void shutdown();

    void render(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                const PlayerTelemetry& tel, float viewW, float viewH);

private:
    void renderNativeMapPins(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                             const PlayerTelemetry& tel);
    void renderNativeMapBanner(ID2D1DeviceContext* dc, OverlayAppState& st);
    float renderUserPresets(ID2D1DeviceContext* dc, OverlayAppState& st, float x0, float x1, float y);
    void renderControlMenu(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                           const PlayerTelemetry& tel);
    void renderDetailCard(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                          const PlayerTelemetry& tel);
    void renderNearbyHud(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                         const PlayerTelemetry& tel);
    void renderMinimapOverlay(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                              const PlayerTelemetry& tel, const MinimapSnapshot& minimapSnap);
    void renderCollectTracker(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons);
    void renderToast(ID2D1DeviceContext* dc, const OverlayAppState& st);

    void renderMarkerIcon(ID2D1DeviceContext* dc, IconAtlasManager& icons, MapSource src,
                          const Category* cat, float x, float y, float radius,
                          bool collected, bool highlighted, float alpha = 1.0f);
    void drawPillButton(ID2D1DeviceContext* dc, OverlayAppState& st, int btnId,
                        const D2D1_RECT_F& r, const std::wstring& label,
                        bool active, bool hovered, uint32_t accentRgb = 0x38E8FF);

    static D2D1_COLOR_F rgba(uint32_t rgb, float a = 1.0f);

    struct DrawPin {
        float sx = 0.0f;
        float sy = 0.0f;
        MapSource src = MapSource::MapGenie;
        const Category* cat = nullptr;
        bool collected = false;
    };

    struct MinimapDrawPin {
        float sx = 0.0f;
        float sy = 0.0f;
        float cw = 1.0f;
        float scale = 1.0f;
        float alpha = 1.0f;
        MapSource src = MapSource::MapGenie;
        const Category* cat = nullptr;
    };

    std::vector<DrawPin> m_drawPins;
    // Screen-space occupancy grid for zoomed-out pin decimation (2-bit mask per cell:
    // bit 0 = an uncollected pin already occupies this cell, bit 1 = a collected pin does).
    std::vector<uint8_t> m_gridOcc;

    // Minimap PNG overlay cache (~10 Hz refresh or >5m player movement)
    std::vector<MapDataStore::NearbyMarker> m_minimapCache;
    std::vector<MinimapDrawPin> m_minimapDrawPins;
    Microsoft::WRL::ComPtr<ID2D1RoundedRectangleGeometry> m_minimapClipGeo;
    D2D1_RECT_F m_minimapClipRect{0.0f, 0.0f, 0.0f, 0.0f};
    std::chrono::steady_clock::time_point m_minimapCacheTime{};
    bool m_minimapCacheValid = false;
    double m_minimapCacheWx = 0.0;
    double m_minimapCacheWy = 0.0;
    MapSource m_minimapCacheSource = MapSource::MapGenie;
    int m_minimapCacheRange = 0;
    int m_minimapCacheMaxIcons = 0;
    size_t m_minimapCacheCollected = 0;

    Microsoft::WRL::ComPtr<ID2D1Factory1> m_d2dFactory;
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwrite;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontTitle;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontBody;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontBodyCenter;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSmall;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSmallCenter;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontDesc;

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_brush;
};

}  // namespace lmap
