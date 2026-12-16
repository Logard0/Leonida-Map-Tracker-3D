#include "overlay_window.h"
#include "overlay_style.h"
#include "vicehook_dyn.h"
#include <windowsx.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <unordered_map>

namespace lmap {

namespace {
constexpr wchar_t kOverlayClassName[] = L"LeonidaNativeMapOverlayWndClass";

struct FindGameCtx {
    DWORD pid = 0;
    HWND exclude = nullptr;
    HWND sgaMatch = nullptr;
    HWND bestFallback = nullptr;
    LONG bestArea = 0;
};

BOOL CALLBACK enumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindGameCtx*>(lParam);
    if (hwnd == ctx->exclude || !IsWindowVisible(hwnd)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;

    wchar_t cls[128] = {};
    GetClassNameW(hwnd, cls, 128);
    if (_wcsicmp(cls, L"sgaWindowClass") == 0) {
        ctx->sgaMatch = hwnd;
        return FALSE;
    }
    if (wcsstr(cls, L"ViceHook") != nullptr || wcsstr(cls, L"Leonida") != nullptr) return TRUE;

    RECT rc{};
    if (GetClientRect(hwnd, &rc)) {
        LONG area = (rc.right - rc.left) * (rc.bottom - rc.top);
        if (area > ctx->bestArea && (rc.right - rc.left) >= 640 && (rc.bottom - rc.top) >= 360) {
            ctx->bestArea = area;
            ctx->bestFallback = hwnd;
        }
    }
    return TRUE;
}
}  // namespace

void OverlayWindow::start(HINSTANCE hInst, const std::filesystem::path& baseDir, SharedBridge* bridge) {
    if (m_running.exchange(true)) return;
    m_hInst = hInst;
    m_bridge = bridge;
    m_state.baseDir = baseDir;
    m_state.iniPath = baseDir / "LeonidaNativeMap.ini";
    m_state.cfg.load(m_state.iniPath);
    m_state.cfg.resolveLanguage(m_state.langDir());
    m_state.texts.load(m_state.langDir(), m_state.cfg.uiLanguage);

    m_cleanupDone.store(false, std::memory_order_release);
    m_thread = std::thread([this]() { threadMain(); });
}

void OverlayWindow::stop(bool insideDllMain) {
    if (!m_running.exchange(false)) return;
    if (m_hwnd) {
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
    }
    if (insideDllMain) {
        for (int i = 0; i < 100 && !m_cleanupDone.load(std::memory_order_acquire); ++i) {
            Sleep(5);
        }
        if (m_thread.joinable()) m_thread.detach();
    } else {
        if (m_thread.joinable()) m_thread.join();
    }
}

HWND OverlayWindow::findGameWindow() const {
    if (m_gameHwnd && IsWindow(m_gameHwnd) && IsWindowVisible(m_gameHwnd)) {
        return m_gameHwnd;
    }
    FindGameCtx ctx{};
    ctx.pid = GetCurrentProcessId();
    ctx.exclude = m_hwnd;
    EnumWindows(enumWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.sgaMatch ? ctx.sgaMatch : ctx.bestFallback;
}

bool OverlayWindow::createOverlayHwnd() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndProcStatic;
    wc.hInstance = m_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kOverlayClassName;

    m_wndClass = RegisterClassExW(&wc);
    if (!m_wndClass && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        vh::log("RegisterClassExW failed: %lu", GetLastError());
        return false;
    }

    m_hwnd = CreateWindowExW(overlayExStyle(false), kOverlayClassName, L"LeonidaNativeMapOverlay",
                             WS_POPUP, 0, 0, m_width, m_height,
                             nullptr, nullptr, m_hInst, this);
    if (m_hwnd) applyOverlayStyle(m_hwnd, false);
    return m_hwnd != nullptr;
}

bool OverlayWindow::initGraphics(int width, int height) {
    releaseGraphics();
    m_width = std::max(64, width);
    m_height = std::max(64, height);

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL outLevel{};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   levels, 2, D3D11_SDK_VERSION,
                                   &m_d3dDevice, &outLevel, &m_d3dCtx);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                               levels, 2, D3D11_SDK_VERSION,
                               &m_d3dDevice, &outLevel, &m_d3dCtx);
        if (FAILED(hr)) return false;
    }

    if (FAILED(m_d3dDevice.As(&m_dxgiDevice))) return false;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    if (FAILED(m_dxgiDevice->GetAdapter(&adapter))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = static_cast<UINT>(m_width);
    scDesc.Height = static_cast<UINT>(m_height);
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    m_swapChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (FAILED(factory->CreateSwapChainForComposition(m_dxgiDevice.Get(), &scDesc, nullptr, &m_swapChain))) {
        scDesc.Flags = 0;
        m_swapChainFlags = 0;
        if (FAILED(factory->CreateSwapChainForComposition(m_dxgiDevice.Get(), &scDesc, nullptr, &m_swapChain))) {
            return false;
        }
    }

    if (m_swapChainFlags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
        Microsoft::WRL::ComPtr<IDXGISwapChain2> sc2;
        if (SUCCEEDED(m_swapChain.As(&sc2))) {
            sc2->SetMaximumFrameLatency(1);
            m_frameLatencyWaitable = sc2->GetFrameLatencyWaitableObject();
        }
    }

    if (FAILED(DCompositionCreateDevice(m_dxgiDevice.Get(), IID_PPV_ARGS(&m_dcompDevice)))) return false;
    if (FAILED(m_dcompDevice->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcompTarget))) return false;
    if (FAILED(m_dcompDevice->CreateVisual(&m_dcompVisual))) return false;
    m_dcompVisual->SetContent(m_swapChain.Get());
    m_dcompTarget->SetRoot(m_dcompVisual.Get());
    m_dcompDevice->Commit();

    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                 &opts, reinterpret_cast<void**>(m_d2dFactory.GetAddressOf())))) return false;
    if (FAILED(m_d2dFactory->CreateDevice(m_dxgiDevice.Get(), &m_d2dDevice))) return false;
    if (FAILED(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_d2dCtx))) return false;

    if (!resizeSwapChain(m_width, m_height)) return false;

    m_icons.init(m_state.baseDir, m_d2dCtx.Get());
    m_ui.init(m_d2dFactory.Get(), m_d2dCtx.Get());
    return true;
}

bool OverlayWindow::resizeSwapChain(int width, int height) {
    if (!m_swapChain || !m_d2dCtx) return false;
    m_width = std::max(64, width);
    m_height = std::max(64, height);

    m_d2dCtx->SetTarget(nullptr);
    m_d2dTarget.Reset();

    if (FAILED(m_swapChain->ResizeBuffers(2, static_cast<UINT>(m_width), static_cast<UINT>(m_height),
                                          DXGI_FORMAT_B8G8R8A8_UNORM, m_swapChainFlags))) return false;

    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;

    UINT dpi = GetDpiForWindow(m_hwnd);
    if (dpi < 72 || dpi > 384) dpi = 96;
    m_dpi = static_cast<float>(dpi);

    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        m_dpi, m_dpi);
    if (FAILED(m_d2dCtx->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &m_d2dTarget))) return false;

    m_d2dCtx->SetTarget(m_d2dTarget.Get());
    m_d2dCtx->SetDpi(m_dpi, m_dpi);
    return true;
}

void OverlayWindow::releaseGraphics() {
    m_ui.shutdown();
    m_icons.shutdown();
    if (m_frameLatencyWaitable) {
        CloseHandle(m_frameLatencyWaitable);
        m_frameLatencyWaitable = nullptr;
    }
    m_swapChainFlags = 0;
    m_latencyTokenConsumed = false;
    m_d2dTarget.Reset();
    m_d2dCtx.Reset();
    m_d2dDevice.Reset();
    m_d2dFactory.Reset();
    m_dcompVisual.Reset();
    m_dcompTarget.Reset();
    m_dcompDevice.Reset();
    m_swapChain.Reset();
    m_dxgiDevice.Reset();
    m_d3dCtx.Reset();
    m_d3dDevice.Reset();
}

void OverlayWindow::setMenuMode(bool open) {
    if (m_state.menuOpen == open) return;
    m_state.menuOpen = open;
    m_state.searchFocused = false;
    m_state.leavePresetEditing();
    if (m_bridge) {
        m_bridge->menuOpen.store(open, std::memory_order_release);
    }

    if (!m_hwnd) return;
    applyOverlayStyle(m_hwnd, open);
    if (open) {
        ShowWindow(m_hwnd, SW_SHOW);
        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
        SetForegroundWindow(m_hwnd);
        SetFocus(m_hwnd);
        m_visible = true;
    } else {
        SetWindowPos(m_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        if (m_gameHwnd && IsWindow(m_gameHwnd)) {
            SetForegroundWindow(m_gameHwnd);
        }
    }
}

void OverlayWindow::syncToGameWindow(const PlayerTelemetry& tel) {
    m_gameHwnd = findGameWindow();
    if (!m_gameHwnd || !m_hwnd) return;

    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    bool ourProcActive = (fgPid == GetCurrentProcessId()) && !IsIconic(m_gameHwnd);

    if (!ourProcActive && m_state.menuOpen) {
        setMenuMode(false);
    }

    const bool needMinimapOverlay = !m_state.nativeMap.active && !m_state.menuOpen &&
                                    m_state.cfg.overlayEnabled && m_state.cfg.minimapOverlay &&
                                    tel.valid && !tel.screenFadedOut;
    bool needDraw = (m_state.nativeMap.active && m_state.cfg.overlayEnabled) || m_state.menuOpen ||
                    m_state.cfg.showNearbyHud || m_state.toastTimer > 0.0 || needMinimapOverlay;
    bool shouldShow = ourProcActive && needDraw;
    if (shouldShow != m_visible) {
        ShowWindow(m_hwnd, shouldShow ? (m_state.menuOpen ? SW_SHOW : SW_SHOWNOACTIVATE) : SW_HIDE);
        m_visible = shouldShow;
    }
    if (!shouldShow) return;

    RECT cr{};
    if (!GetClientRect(m_gameHwnd, &cr)) return;
    POINT tl{cr.left, cr.top};
    POINT br{cr.right, cr.bottom};
    ClientToScreen(m_gameHwnd, &tl);
    ClientToScreen(m_gameHwnd, &br);

    int w = std::max(64, static_cast<int>(br.x - tl.x));
    int h = std::max(64, static_cast<int>(br.y - tl.y));

    RECT cur{};
    GetWindowRect(m_hwnd, &cur);
    if (cur.left != tl.x || cur.top != tl.y || (cur.right - cur.left) != w || (cur.bottom - cur.top) != h) {
        SetWindowPos(m_hwnd, HWND_TOPMOST, tl.x, tl.y, w, h,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    const UINT dpi = GetDpiForWindow(m_hwnd);
    if (w != m_width || h != m_height || (dpi >= 72 && dpi <= 384 && dpi != m_dpi)) {
        resizeSwapChain(w, h);
    }
}

void OverlayWindow::threadMain() {
    struct DoneGuard {
        std::atomic<bool>& flag;
        ~DoneGuard() { flag.store(true, std::memory_order_release); }
    } doneGuard{m_cleanupDone};

    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    m_state.data.loadAll(m_state.baseDir);
    m_state.data.applyMarkerLanguage(m_state.baseDir / "data", m_state.cfg.uiLanguage);
    GameItemMap gameItems;
    const bool hasGameItems = gameItems.load(m_state.baseDir / "data" / "game_items.txt");
    if (m_bridge) m_bridge->gameSyncEnabled.store(m_state.cfg.gameSync, std::memory_order_relaxed);
    LearnedItems learnedItems;
    constexpr double kLearnMaxDist = 25.0;  // a farther match ticks the marker but is not remembered
    learnedItems.load(m_state.baseDir / "learned_items.txt");
    vh::log("Game sync: %zu known items, %zu learnt by position, %s", gameItems.items().size(),
            learnedItems.size(), m_state.cfg.gameSync ? "enabled" : "disabled in settings");
    std::vector<uint32_t> foundHashes;
    std::vector<std::string> foundKeys;
    GameSyncResolver gameSyncResolver;
    std::vector<SharedBridge::FoundAt> foundAt;
    int positionMarked = 0;
    double minimapNextSec = 0.0;
    bool minimapPublished = false;
    std::vector<MapDataStore::NearbyMarker> minimapNear;
    // Marker -> its game item, for the text of the game's card on the blip
    std::unordered_map<std::string, std::pair<char, uint32_t>> itemOfKey;
    for (const auto& item : gameItems.items()) {
        if (item.kind == 'c' || item.kind == 'k' || item.kind == 'g') itemOfKey.emplace(item.progressKey, std::make_pair(item.kind, item.hash));
    }
    // Research (cursor_probe=1): while the map is open, five times a second, the floats of the map
    // camera and map manager objects that changed, with the mouse position, to cursor_probe.txt
    constexpr size_t kProbeBytes = 0x1000;
    std::vector<float> probeCam(kProbeBytes / 4), probeMgr(kProbeBytes / 4), probePrevCam, probePrevMgr;
    std::ofstream probeOut;
    double probeNextSec = 0.0;
    int probeLines = 0;
    if (m_state.cfg.cursorProbe >= 2) {
        probeOut.open(m_state.baseDir / "cursor_probe.txt", std::ios::trunc);
        vh::log("Cursor probe: writing cursor_probe.txt while the map is open");
    }
    MinimapIconRules iconRules;
    if (!iconRules.load(m_state.baseDir / "data" / "minimap_icons.txt")) iconRules.loadDefaults();
    vh::log("Minimap blips: %zu icon rule(s)", iconRules.rules().size());
    if (m_state.cfg.minimapBlips > 0) {
        vh::log("Minimap blips: up to %d within %d m, style %s",
                m_state.cfg.minimapBlips, m_state.cfg.minimapBlipRange, m_state.cfg.minimapBlipStyle.c_str());
    }
    if (m_bridge) {
        m_mapCam.init(m_bridge->gameBase, m_bridge->gameVersion);
    }
    m_input.setCallbacks([this](bool open) { setMenuMode(open); });

    for (int i = 0; i < 150 && m_running.load(); ++i) {
        m_gameHwnd = findGameWindow();
        if (m_gameHwnd) break;
        Sleep(100);
    }
    if (!m_running.load()) {
        CoUninitialize();
        return;
    }

    if (!createOverlayHwnd()) {
        CoUninitialize();
        return;
    }

    RECT cr{};
    int initW = 1920, initH = 1080;
    if (m_gameHwnd && GetClientRect(m_gameHwnd, &cr)) {
        initW = std::max(640, static_cast<int>(cr.right - cr.left));
        initH = std::max(360, static_cast<int>(cr.bottom - cr.top));
    }

    if (!initGraphics(initW, initH)) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
        CoUninitialize();
        return;
    }

    vh::log("LeonidaNativeMap overlay ready (%dx%d, DPI=%.0f, waitable=%d, syncDelay=%dms). Menu=%s, Toggle=%s",
            m_width, m_height, m_dpi, m_frameLatencyWaitable ? 1 : 0, m_state.cfg.syncDelayMs,
            m_state.cfg.menuKeyName.c_str(), m_state.cfg.overlayToggleKeyName.c_str());

    auto lastTime = std::chrono::steady_clock::now();
    MapProjectionExtent projectionExtent;
    float loggedProjectionW = 0.0f, loggedProjectionH = 0.0f;
    // Dirty-frame tracking: skip redundant Direct2D draws & DXGI Present() calls while the
    // map camera, overlay settings, and selection state are completely static.
    bool hasPrevRender = false;
    Mat4Col prevComposite{};
    float prevZPlane = 0.0f;
    float prevVpW = 0.0f, prevVpH = 0.0f;
    int prevWidth = 0, prevHeight = 0;
    float prevDpi = 0.0f;
    bool prevNativeActive = false, prevInInterior = false, prevOverlayEnabled = false, prevFaded = false;
    bool prevShowBanner = false, prevShowTracker = false, prevHideCollected = false;
    bool prevMenuOpen = false, prevShowNearbyHud = false, prevHadToast = false;
    bool prevMinimapOverlay = false, prevTelHeadingValid = false;
    bool prevMinimapActive = false, prevMinimapScreenSpace = false;
    Mat4Col prevMinimapComposite{};
    float prevMinimapVpW = 0.0f, prevMinimapVpH = 0.0f;
    float prevMinimapZPlane = 0.0f, prevMinimapZScale = 1.0f;
    int prevSyncDelay = 0;
    int prevMinimapRange = 0, prevMinimapMaxIcons = 0;
    float prevIconScale = 0.0f, prevOpacity = 0.0f;
    float prevMinimapIconScale = 0.0f;
    float prevMinimapRectX = 0.0f, prevMinimapRectY = 0.0f, prevMinimapRectW = 0.0f, prevMinimapRectH = 0.0f;
    float prevTelHeadingDeg = 0.0f, prevTelSpeedMs = 0.0f;
    double prevTelWx = 0.0, prevTelWy = 0.0, prevTelWz = 0.0;
    double prevMinimapPresentSec = 0.0;
    MapSource prevSource = MapSource::MapGenie;
    MarkerRef prevHovered{}, prevPinned{};
    size_t prevCollectedCount = 0;

    MSG msg{};
    while (m_running.load() && (!m_bridge || !m_bridge->shutdownRequested.load())) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                m_running.store(false);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!m_running.load()) break;

        auto now = std::chrono::steady_clock::now();
        double nowSec = std::chrono::duration<double>(now.time_since_epoch()).count();
        double dt = std::chrono::duration<double>(now - lastTime).count();
        dt = std::clamp(dt, 0.001, 0.05);
        lastTime = now;

        // Read the live native world map camera with tear-free check + latency compensation
        if (m_state.cfg.autoSync) {
            m_state.cfg.syncDelayMs = m_mapCam.autoSyncDelayMs();
        }
        m_mapCam.pollSynced(nowSec, m_state.cfg.syncDelayMs, m_state.nativeMap);
        if (m_bridge) {
            m_bridge->nativeMapOpen.store(m_state.nativeMap.active, std::memory_order_relaxed);
        }

        // Game progress sync: hashes found by the script thread's scan. 'p' items come without a
        // position when they were already found at load: only their learnt marker, or a whole pool
        // the game reports complete, can be ticked then.
        if (m_bridge) {
            foundHashes.clear();
            m_bridge->takeFound(foundHashes);
            foundAt.clear();
            m_bridge->takeFoundAt(foundAt);
            if ((!foundHashes.empty() || !foundAt.empty()) && hasGameItems && m_state.cfg.gameSync) {
                foundKeys.clear();
                gameSyncResolver.resolve(gameItems, foundHashes, foundKeys, &learnedItems);
                // Items with no name on the map: their learnt marker, else the nearest uncollected
                // marker of their pool, learnt when it is close enough to be trusted
                for (const auto& at : foundAt) {
                    const GameItem* item = gameItems.find(at.hash);
                    const auto* pool = item ? gameItems.pool(item->progressKey) : nullptr;
                    if (!pool) continue;
                    if (isCounterKind(item->kind)) {
                        const CounterReach reach = counterReach(item->kind);
                        double away = 0.0;
                        const std::string towed = m_state.data.nearestKeyAlong(*pool, at.trail, at.wx, at.wy, reach.fromPlayer, reach.fromPath, &away);
                        vh::log("Game sync: %s counted by the game at (%.0f, %.0f): %s, %.0f m from the path",
                                item->progressKey.c_str(), at.wx, at.wy, towed.empty() ? "no marker near" : towed.c_str(), away);
                        if (!towed.empty()) positionMarked += m_state.data.markCollectedKeys({towed});
                        continue;
                    }
                    if (isPoolKind(item->kind)) {
                        std::vector<std::string> known;
                        gameSyncResolver.resolve(gameItems, {at.hash}, known, &learnedItems);
                        if (!known.empty()) {
                            vh::log("Game sync: %08X (%s) found, %zu marker(s) from its learnt id or a complete pool (%s)",
                                    at.hash, item->progressKey.c_str(), known.size(), known.front().c_str());
                            positionMarked += m_state.data.markCollectedKeys(known);
                            continue;
                        }
                    }
                    double dist = 0.0;
                    std::string key = m_state.data.nearestUncollectedKey(*pool, at.wx, at.wy, 60.0, &dist);
                    if (key.empty() && !at.trail.empty()) {
                        key = m_state.data.nearestUncollectedKeyAlong(*pool, at.trail, 60.0, &dist);
                        if (!key.empty()) vh::log("Game sync: %08X (%s) matched along the last positions", at.hash, item->progressKey.c_str());
                    }
                    if (key.empty()) {
                        vh::log("Game sync: %08X (%s) found at (%.0f, %.0f) but no uncollected marker within 60 m",
                                at.hash, item->progressKey.c_str(), at.wx, at.wy);
                        continue;
                    }
                    vh::log("Game sync: %08X (%s) matched by position to %s, %.0f m away",
                            at.hash, item->progressKey.c_str(), key.c_str(), dist);
                    if (isPoolKind(item->kind) && dist <= kLearnMaxDist && learnedItems.add(at.hash, key)) {
                        vh::log("Game sync: %08X -> %s learnt (learned_items.txt)", at.hash, key.c_str());
                    }
                    // Marked one at a time so that two pickups in a row cannot take the same marker.
                    foundKeys.push_back(key);
                    positionMarked += m_state.data.markCollectedKeys({key});
                }
                const int added = m_state.data.markCollectedKeys(foundKeys) + positionMarked;
                positionMarked = 0;
                if (added > 0) {
                    vh::log("Game sync: %d marker(s) marked as collected from the game", added);
                    wchar_t toast[128];
                    const wchar_t* fmt = m_state.texts.text("sync.toast");
                    std::swprintf(toast, 128, fmt, added);
                    m_state.showToast(toast, 4.0);
                    m_state.searchDirty = true;
                }
            }
        }

        PlayerTelemetry tel = m_bridge ? m_bridge->readTelemetry() : PlayerTelemetry{};
        syncToGameWindow(tel);

        if (!m_state.nativeMap.active && m_state.cfg.overlayEnabled && m_state.cfg.minimapOverlay &&
            tel.valid && !tel.screenFadedOut) {
            const int effMinimapSyncMs = m_state.cfg.autoSync ? m_mapCam.autoMinimapSyncDelayMs()
                                                              : m_state.cfg.syncDelayMs;
            m_mapCam.pollMinimapSynced(nowSec, effMinimapSyncMs, tel.wx, tel.wy, tel.wz,
                                       static_cast<float>(m_width), static_cast<float>(m_height),
                                       m_state.minimapSnap);
        } else {
            m_mapCam.clearMinimapSync();
            m_state.minimapSnap = MinimapSnapshot{};
        }

        const float cameraViewportW = m_state.nativeMap.vpW;
        const float cameraViewportH = m_state.nativeMap.vpH;
        projectionExtent.apply(m_state.nativeMap, m_width, m_height);
        if ((m_state.nativeMap.vpW != cameraViewportW || m_state.nativeMap.vpH != cameraViewportH) &&
            (loggedProjectionW != m_state.nativeMap.vpW || loggedProjectionH != m_state.nativeMap.vpH)) {
            loggedProjectionW = m_state.nativeMap.vpW;
            loggedProjectionH = m_state.nativeMap.vpH;
            vh::log("NativeMapCam: projection %.0fx%.0f, camera viewport %.0fx%.0f, output client %dx%d, DPI %.0f",
                    loggedProjectionW, loggedProjectionH, cameraViewportW, cameraViewportH, m_width, m_height, m_dpi);
        }

        if (probeOut.is_open() && probeLines < 3000 && nowSec >= probeNextSec) {
            probeNextSec = nowSec + 0.2;
            if (m_state.nativeMap.active && m_mapCam.readObjects(probeCam.data(), probeMgr.data(), kProbeBytes)) {
                POINT mouse{};
                GetCursorPos(&mouse);
                if (m_gameHwnd) ScreenToClient(m_gameHwnd, &mouse);
                char head[200];
                std::snprintf(head, sizeof(head), "%.2f mouse=%ld,%ld center=%.2f,%.2f zoom=%.4f",
                              nowSec, mouse.x, mouse.y, m_state.nativeMap.camCenterX, m_state.nativeMap.camCenterY,
                              m_state.nativeMap.camZoom);
                probeOut << head;
                auto diff = [&](const char* tag, const std::vector<float>& cur, const std::vector<float>& prev) {
                    for (size_t i = 0; i < cur.size(); ++i) {
                        const float v = cur[i];
                        if (!std::isfinite(v) || std::fabs(v) > 1.0e6f) continue;
                        if (!prev.empty() && (prev[i] == v || (!std::isfinite(prev[i])))) continue;
                        if (prev.empty() && (v == 0.0f || std::fabs(v) < 1.0e-6f)) continue;
                        char item[48];
                        std::snprintf(item, sizeof(item), " %s%03zX=%.4f", tag, i * 4, v);
                        probeOut << item;
                    }
                };
                diff("c", probeCam, probePrevCam);
                diff("m", probeMgr, probePrevMgr);
                probeOut << '\n';
                probeOut.flush();
                ++probeLines;
                probePrevCam = probeCam;
                probePrevMgr = probeMgr;
            } else {
                probePrevCam.clear();
                probePrevMgr.clear();
            }
        }
        // Minimap blips: nearest uncollected markers, refreshed about once a second
        if (m_bridge && nowSec >= minimapNextSec) {
            minimapNextSec = nowSec + 1.0;
            const bool wanted = m_state.cfg.minimapBlips > 0 && m_state.cfg.overlayEnabled && tel.valid;
            if (wanted) {
                m_state.data.nearestUncollected(m_state.cfg.source, tel.wx, tel.wy,
                                                static_cast<double>(m_state.cfg.minimapBlipRange),
                                                static_cast<size_t>(m_state.cfg.minimapBlips), minimapNear);
                std::vector<SharedBridge::MinimapTarget> targets;
                targets.reserve(minimapNear.size());
                for (const auto& n : minimapNear) {
                    const MinimapIconRule* rule = iconRules.match(n.category ? n.category->name : std::string(),
                                                                  n.group ? n.group->name : std::string());
                    SharedBridge::MinimapTarget t;
                    t.id = std::hash<std::string>{}(n.progressKey);
                    t.wx = n.wx;
                    t.wy = n.wy;
                    const auto item = itemOfKey.find(n.progressKey);
                    t.label = item != itemOfKey.end() ? iconRules.labelFor(item->second.first, item->second.second)
                                                      : iconRules.labelFor(0, 0);
                    if (rule) {
                        t.style = rule->styleHash;
                        t.sprite = rule->spriteHash;
                        t.rule = static_cast<int>(rule - iconRules.rules().data());
                    }
                    targets.push_back(t);
                }
                m_bridge->setMinimapTargets(std::move(targets));
                minimapPublished = true;
            } else if (minimapPublished && tel.valid) {
                m_bridge->setMinimapTargets({});
                minimapPublished = false;
            }
        }
        if (m_bridge) {
            m_bridge->typingText.store(m_state.menuOpen && m_state.typingText(), std::memory_order_release);
            m_input.updateFrame(m_state, *m_bridge, tel, m_gameHwnd, m_dpi, dt);
        }

        if (m_visible && m_d2dCtx && m_swapChain) {
            const size_t curCollectedCount = m_state.data.progress.collected.size();
            const bool hasToast = m_state.toastTimer > 0.0;
            const bool minimapOnly = !m_state.nativeMap.active && !m_state.menuOpen &&
                                     !m_state.cfg.showNearbyHud && !hasToast &&
                                     m_state.cfg.overlayEnabled && m_state.cfg.minimapOverlay &&
                                     tel.valid && !tel.screenFadedOut;

            bool shouldRender = false;
            if (minimapOnly) {
                const bool intervalReady = !hasPrevRender || (nowSec - prevMinimapPresentSec >= 0.033);
                float dHeading = std::fabs(tel.camHeadingDeg - prevTelHeadingDeg);
                if (dHeading > 180.0f) dHeading = 360.0f - dHeading;
                const double dPos = std::hypot(tel.wx - prevTelWx, tel.wy - prevTelWy);

                const bool minimapMetaChanged = !hasPrevRender ||
                    prevWidth != m_width || prevHeight != m_height || prevDpi != m_dpi ||
                    prevNativeActive != m_state.nativeMap.active ||
                    prevMenuOpen != m_state.menuOpen ||
                    prevShowNearbyHud != m_state.cfg.showNearbyHud ||
                    prevHadToast != hasToast ||
                    prevOverlayEnabled != m_state.cfg.overlayEnabled ||
                    prevFaded != tel.screenFadedOut ||
                    prevOpacity != m_state.cfg.overlayOpacity ||
                    prevSource != m_state.cfg.source ||
                    prevCollectedCount != curCollectedCount ||
                    prevMinimapOverlay != m_state.cfg.minimapOverlay ||
                    prevMinimapRange != m_state.cfg.minimapOverlayRange ||
                    prevMinimapMaxIcons != m_state.cfg.minimapMaxIcons ||
                    prevMinimapIconScale != m_state.cfg.minimapIconScale ||
                    prevMinimapRectX != m_state.cfg.minimapRectX ||
                    prevMinimapRectY != m_state.cfg.minimapRectY ||
                    prevMinimapRectW != m_state.cfg.minimapRectW ||
                    prevMinimapRectH != m_state.cfg.minimapRectH ||
                    prevMinimapActive != m_state.minimapSnap.active ||
                    prevMinimapScreenSpace != m_state.minimapSnap.screenSpace ||
                    prevMinimapVpW != m_state.minimapSnap.vpW ||
                    prevMinimapVpH != m_state.minimapSnap.vpH ||
                    prevMinimapZPlane != m_state.minimapSnap.zPlane ||
                    prevMinimapZScale != m_state.minimapSnap.zScale ||
                    (std::fabs(tel.wz - prevTelWz) > 0.05) ||
                    prevTelHeadingValid != tel.headingValid;
                const bool minimapCamChanged = m_state.minimapSnap.active &&
                                               !prevMinimapComposite.equals(m_state.minimapSnap.fullComposite);
                const bool minimapMoved = (dPos >= 0.25) ||
                                          (tel.headingValid && dHeading >= 0.5f) ||
                                          (std::fabs(tel.speedMs - prevTelSpeedMs) >= 1.5f);
                shouldRender = minimapMetaChanged || minimapCamChanged || (intervalReady && minimapMoved);
            } else {
                const bool animatedOrInteractive = m_state.menuOpen || m_state.pinnedMarker.valid() ||
                                                   hasToast || m_state.cfg.showNearbyHud ||
                                                   m_state.cfg.cursorProbe > 0;
                const bool stateChanged = !hasPrevRender ||
                    !prevComposite.equals(m_state.nativeMap.fullComposite) ||
                    prevZPlane != m_state.nativeMap.zPlane ||
                    prevVpW != m_state.nativeMap.vpW || prevVpH != m_state.nativeMap.vpH ||
                    prevWidth != m_width || prevHeight != m_height || prevDpi != m_dpi ||
                    prevNativeActive != m_state.nativeMap.active ||
                    prevInInterior != m_state.nativeMap.inInterior ||
                    prevMenuOpen != m_state.menuOpen ||
                    prevShowNearbyHud != m_state.cfg.showNearbyHud ||
                    prevHadToast != hasToast ||
                    prevOverlayEnabled != m_state.cfg.overlayEnabled ||
                    prevMinimapOverlay != m_state.cfg.minimapOverlay ||
                    prevMinimapActive != m_state.minimapSnap.active ||
                    prevMinimapScreenSpace != m_state.minimapSnap.screenSpace ||
                    prevMinimapVpW != m_state.minimapSnap.vpW ||
                    prevMinimapVpH != m_state.minimapSnap.vpH ||
                    prevMinimapZPlane != m_state.minimapSnap.zPlane ||
                    prevMinimapZScale != m_state.minimapSnap.zScale ||
                    (m_state.minimapSnap.active && !prevMinimapComposite.equals(m_state.minimapSnap.fullComposite)) ||
                    prevFaded != tel.screenFadedOut ||
                    prevShowBanner != m_state.cfg.showMapBanner ||
                    prevShowTracker != m_state.cfg.showTracker ||
                    prevHideCollected != m_state.cfg.hideCollected ||
                    prevSyncDelay != m_state.cfg.syncDelayMs ||
                    prevIconScale != m_state.cfg.iconScale ||
                    prevOpacity != m_state.cfg.overlayOpacity ||
                    prevSource != m_state.cfg.source ||
                    prevHovered != m_state.hoveredMarker ||
                    prevPinned != m_state.pinnedMarker ||
                    prevCollectedCount != curCollectedCount;
                shouldRender = animatedOrInteractive || stateChanged;
            }

            if (shouldRender) {
                // Only wait on the DXGI frame-latency waitable right before an actual render/Present
                // so clean/idle frames never block on swapchain scanout.
                if (m_frameLatencyWaitable && !m_latencyTokenConsumed) {
                    if (WaitForSingleObjectEx(m_frameLatencyWaitable, 50, TRUE) == WAIT_OBJECT_0) {
                        m_latencyTokenConsumed = true;
                    }
                }
                float viewW = static_cast<float>(m_width) * (96.0f / m_dpi);
                float viewH = static_cast<float>(m_height) * (96.0f / m_dpi);
                m_ui.render(m_d2dCtx.Get(), m_state, m_icons, tel, viewW, viewH);
                HRESULT hr = m_swapChain->Present(1, 0);
                if (SUCCEEDED(hr)) {
                    m_latencyTokenConsumed = false;
                    hasPrevRender = true;
                    prevComposite = m_state.nativeMap.fullComposite;
                    prevZPlane = m_state.nativeMap.zPlane;
                    prevVpW = m_state.nativeMap.vpW;
                    prevVpH = m_state.nativeMap.vpH;
                    prevWidth = m_width;
                    prevHeight = m_height;
                    prevDpi = m_dpi;
                    prevNativeActive = m_state.nativeMap.active;
                    prevInInterior = m_state.nativeMap.inInterior;
                    prevMenuOpen = m_state.menuOpen;
                    prevShowNearbyHud = m_state.cfg.showNearbyHud;
                    prevHadToast = hasToast;
                    prevOverlayEnabled = m_state.cfg.overlayEnabled;
                    prevMinimapOverlay = m_state.cfg.minimapOverlay;
                    prevMinimapActive = m_state.minimapSnap.active;
                    prevMinimapScreenSpace = m_state.minimapSnap.screenSpace;
                    prevMinimapVpW = m_state.minimapSnap.vpW;
                    prevMinimapVpH = m_state.minimapSnap.vpH;
                    prevMinimapZPlane = m_state.minimapSnap.zPlane;
                    prevMinimapZScale = m_state.minimapSnap.zScale;
                    prevMinimapComposite = m_state.minimapSnap.fullComposite;
                    prevFaded = tel.screenFadedOut;
                    prevShowBanner = m_state.cfg.showMapBanner;
                    prevShowTracker = m_state.cfg.showTracker;
                    prevHideCollected = m_state.cfg.hideCollected;
                    prevSyncDelay = m_state.cfg.syncDelayMs;
                    prevIconScale = m_state.cfg.iconScale;
                    prevOpacity = m_state.cfg.overlayOpacity;
                    prevSource = m_state.cfg.source;
                    prevHovered = m_state.hoveredMarker;
                    prevPinned = m_state.pinnedMarker;
                    prevCollectedCount = curCollectedCount;
                    prevMinimapRange = m_state.cfg.minimapOverlayRange;
                    prevMinimapMaxIcons = m_state.cfg.minimapMaxIcons;
                    prevMinimapIconScale = m_state.cfg.minimapIconScale;
                    prevMinimapRectX = m_state.cfg.minimapRectX;
                    prevMinimapRectY = m_state.cfg.minimapRectY;
                    prevMinimapRectW = m_state.cfg.minimapRectW;
                    prevMinimapRectH = m_state.cfg.minimapRectH;
                    prevTelWx = tel.wx;
                    prevTelWy = tel.wy;
                    prevTelWz = tel.wz;
                    prevTelHeadingDeg = tel.camHeadingDeg;
                    prevTelHeadingValid = tel.headingValid;
                    prevTelSpeedMs = tel.speedMs;
                    if (minimapOnly) {
                        prevMinimapPresentSec = nowSec;
                    }
                } else if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                    hasPrevRender = false;
                    initGraphics(m_width, m_height);
                }
            } else {
                Sleep((minimapOnly && !m_state.minimapSnap.active) ? 16 : 8);
            }
        } else {
            hasPrevRender = false;
            Sleep(33);
        }
    }

    if (m_state.menuOpen) setMenuMode(false);
    releaseGraphics();
    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    if (m_wndClass) {
        UnregisterClassW(kOverlayClassName, m_hInst);
        m_wndClass = 0;
    }
    CoUninitialize();
}

LRESULT CALLBACK OverlayWindow::wndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    OverlayWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<OverlayWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<OverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->wndProc(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT OverlayWindow::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto pxToDip = [this](int px) -> float { return static_cast<float>(px) * (96.0f / m_dpi); };

    switch (msg) {
        case WM_CLOSE:
            m_running.store(false);
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        case WM_NCHITTEST:
            // Guarantee click-through when the Control Menu is closed even if hit-test reaches us.
            if (!m_state.menuOpen) {
                return HTTRANSPARENT;
            }
            break;
        case WM_SETCURSOR:
            if (m_state.menuOpen) {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_MOUSEMOVE:
            if (m_state.menuOpen) {
                m_input.onMouseMove(m_state, pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            if (m_state.menuOpen && m_bridge) {
                m_input.onLButtonDown(m_state, *m_bridge, m_bridge->readTelemetry(),
                                      pxToDip(GET_X_LPARAM(lParam)), pxToDip(GET_Y_LPARAM(lParam)));
                if (m_input.draggingTracker()) SetCapture(hwnd);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (m_input.draggingTracker()) {
                m_input.onLButtonUp(m_state);
                ReleaseCapture();
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (m_input.draggingTracker()) m_input.onLButtonUp(m_state);
            break;
        case WM_MOUSEWHEEL:
            if (m_state.menuOpen) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                m_input.onMouseWheel(m_state, pxToDip(pt.x), pxToDip(pt.y), GET_WHEEL_DELTA_WPARAM(wParam));
                return 0;
            }
            // Fallback forward to the game window if a wheel event reaches the overlay while click-through.
            if (m_gameHwnd && IsWindow(m_gameHwnd)) {
                PostMessageW(m_gameHwnd, WM_MOUSEWHEEL, wParam, lParam);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (m_state.menuOpen && m_bridge) {
                // Ignore OS key auto-repeats for hotkeys, but preserve them while typing text (e.g. Backspace).
                const bool isRepeat = (lParam & (1 << 30)) != 0;
                if (isRepeat && !m_state.typingText()) return 0;
                m_input.onKeyDown(m_state, *m_bridge, m_bridge->readTelemetry(), wParam);
                return 0;
            }
            break;
        case WM_CHAR:
            if (m_state.menuOpen) {
                m_input.onChar(m_state, static_cast<wchar_t>(wParam));
                return 0;
            }
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace lmap
