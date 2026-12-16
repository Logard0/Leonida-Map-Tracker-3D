#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <atomic>
#include <filesystem>
#include <thread>
#include "app_state.h"
#include "input_controller.h"
#include "native_map_cam.h"
#include "shared_state.h"
#include "tile_manager.h"
#include "ui_renderer.h"

namespace lmap {

class OverlayWindow {
public:
    OverlayWindow() = default;
    ~OverlayWindow() { stop(); }

    void start(HINSTANCE hInst, const std::filesystem::path& baseDir, SharedBridge* bridge);
    void stop(bool insideDllMain = false);

    const Config& config() const { return m_state.cfg; }

private:
    void threadMain();
    bool createOverlayHwnd();
    bool initGraphics(int width, int height);
    bool resizeSwapChain(int width, int height);
    void releaseGraphics();

    HWND findGameWindow() const;
    void syncToGameWindow(const PlayerTelemetry& tel);
    void setMenuMode(bool open);

    static LRESULT CALLBACK wndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HINSTANCE m_hInst = nullptr;
    SharedBridge* m_bridge = nullptr;
    HWND m_hwnd = nullptr;
    HWND m_gameHwnd = nullptr;
    ATOM m_wndClass = 0;

    int m_width = 1280;
    int m_height = 720;
    float m_dpi = 96.0f;
    bool m_visible = false;
    UINT m_swapChainFlags = 0;
    HANDLE m_frameLatencyWaitable = nullptr;
    bool m_latencyTokenConsumed = false;

    Microsoft::WRL::ComPtr<ID3D11Device> m_d3dDevice;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_d3dCtx;
    Microsoft::WRL::ComPtr<IDXGIDevice> m_dxgiDevice;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    Microsoft::WRL::ComPtr<ID2D1Factory1> m_d2dFactory;
    Microsoft::WRL::ComPtr<ID2D1Device> m_d2dDevice;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> m_d2dCtx;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> m_d2dTarget;
    Microsoft::WRL::ComPtr<IDCompositionDevice> m_dcompDevice;
    Microsoft::WRL::ComPtr<IDCompositionTarget> m_dcompTarget;
    Microsoft::WRL::ComPtr<IDCompositionVisual> m_dcompVisual;

    OverlayAppState m_state;
    NativeMapCamReader m_mapCam;
    IconAtlasManager m_icons;
    UiRenderer m_ui;
    InputController m_input;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_cleanupDone{true};
    std::thread m_thread;
};

}  // namespace lmap
