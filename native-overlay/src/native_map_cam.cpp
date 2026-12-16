#include "native_map_cam.h"
#include "vicehook_dyn.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace lmap {

namespace {

// Verified GTA VI build 1794606036 RVAs & struct offsets for pause map and live 3D minimap
constexpr uint32_t  kExpectedBuildTs         = 1794606036u;
constexpr uintptr_t kRvaMapMgr               = 0x074FC260ull;
constexpr uintptr_t kRvaMapViewportMgr       = 0x07BC7E60ull;  // singleton owning active/render map viewport contexts
constexpr uintptr_t kRvaVpCtxVtable          = 0x0630EBF8ull;  // vtable used to validate candidate vpCtx pointers
constexpr uintptr_t kRvaEventHub             = 0x07F00518ull;
constexpr uintptr_t kRvaNormToWorldFn        = 0x022DA8C0ull;
constexpr uint32_t  kMapCamChannelId         = 0x23u;
constexpr uintptr_t kMapCamListenerOffset    = 0x2B0ull;
constexpr uintptr_t kMapCamVpCtxOffset       = 0x1C0ull;
constexpr uintptr_t kMapCamHeadingOffset     = 0x238ull;
constexpr uintptr_t kMapCamCenterOffset      = 0x300ull;
constexpr uintptr_t kMapCamZoomOffset        = 0x314ull;
constexpr uintptr_t kMapCamInteriorOffset    = 0x3CCull;
constexpr uintptr_t kMapCamOpeningOffset     = 0x450ull;
constexpr uintptr_t kMapMgrOpenFlagOffset    = 0x40Dull;
constexpr uintptr_t kMapMgrTargetOffset      = 0x430ull;  // pan target, under the controller's selector (checked in game)
constexpr uintptr_t kVpMgrActivePtrsOffset   = 0x148ull;  // vpMgr active vpCtx* array (up to 2)
constexpr uintptr_t kVpMgrActiveCountOffset  = 0x158ull;
constexpr uintptr_t kVpMgrRenderPtrsOffset   = 0x228ull;  // vpMgr render vpCtx* array (up to 2)
constexpr uintptr_t kVpCtxIdOffset           = 0x19A30ull;  // joaat viewport id (e.g. pausemap vs radar)
constexpr uintptr_t kVpCtxSizeOffset         = 0x19A44ull;
constexpr uintptr_t kVpCtxGrcViewportOffset  = 0x1A4E0ull;
constexpr uintptr_t kGrcVpSizeOffset         = 0x404ull;  // fallback RT width/height inside grcViewport
constexpr uintptr_t kVpCtxValidFlagOffset    = 0x1ABF4ull;
constexpr uintptr_t kVpCtxZScaleOffset       = 0x19A90ull;  // Z scale factor the game applies to every blip Z before projecting
constexpr uintptr_t kVpCtxScissorActiveOffset = 0x19AADull; // uint8_t: non-zero when grcViewport+0x940 GPU scissor sub-rect is active
constexpr uintptr_t kGrcVpCamZOffset         = 0x738ull;  // grcViewport+0x738: camera centre Z (already scaled)
constexpr uintptr_t kGrcVpAnchorOffset       = 0x748ull;  // grcViewport+0x748: vertical player anchor on radar
constexpr uintptr_t kGrcVpOrthoOffset        = 0x750ull;  // grcViewport+0x750: orthographic mode flag
constexpr uintptr_t kGrcVpCropRectOffset     = 0x940ull;  // grcViewport+0x940: visible sub-rect {left, bottom, right, top} in RT pixels

inline bool ptrOk(uint64_t p) {
    return p >= 0x10000ull && (p >> 47) == 0 && (p & 3ull) == 0;
}

struct RawMapCapture {
    bool mapMgrOpen;
    bool foundCam;
    bool inInterior;
    bool openingAnim;
    float vpW;
    float vpH;
    float zPlane;
    float camCenterX;
    float camCenterY;
    float camZoom;
    float camHeadingDeg;
    float targetX;
    float targetY;
    uint64_t mapMgrPtr;
    uint64_t mapCamPtr;
    uint64_t vpCtxPtr;
    float m00[16];
    float m40[16];
    float m80[16];
    float m200[16];
};

bool probeBuildPrologueSeh(uintptr_t base, size_t* outImageSize) {
    __try {
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        size_t imgSz = nt->OptionalHeader.SizeOfImage;
        if (outImageSize) *outImageSize = imgSz;
        if (kRvaEventHub + 8 > imgSz || kRvaMapMgr + 8 > imgSz ||
            kRvaMapViewportMgr + 8 > imgSz || kRvaNormToWorldFn + 8 > imgSz) {
            return false;
        }
        const uint8_t expected[8] = {0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0xCE};
        const auto* p = reinterpret_cast<const uint8_t*>(base + kRvaNormToWorldFn);
        return std::memcmp(p, expected, 8) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool copyBlockSeh(uint64_t src, void* dst, size_t bytes) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct RawMinimapVp {
    uint64_t vpCtxPtr;
    uint32_t vpId;
    float vpW;
    float vpH;
    float zPlane;    // grcViewport+0x738: camera centre Z already scaled by the map's zScale
    float zScale;    // vpCtx+0x19A90: factor the game applies to every blip Z before projecting
    float anchor;    // grcViewport+0x748: vertical anchor of the player on the radar
    uint8_t isOrtho; // grcViewport+0x750
    uint8_t scissorActive; // vpCtx+0x19AAD
    float cropRect[4];  // grcViewport+0x940: {left, bottom, right, top}
    float m00[16];
    float m40[16];
    float m80[16];
    float m200[16];
};

inline bool validVpSize(float w, float h) {
    return std::isfinite(w) && std::isfinite(h) &&
           w > 1.0f && w <= 16384.0f &&
           h > 1.0f && h <= 16384.0f;
}

inline void pushUniquePtr(uint64_t outPtrs[4], int* outCount, uint64_t p) {
    if (!ptrOk(p) || *outCount >= 4) return;
    for (int i = 0; i < *outCount; ++i) {
        if (outPtrs[i] == p) return;
    }
    outPtrs[(*outCount)++] = p;
}

bool collectMinimapVpCtxsSeh(uintptr_t base, uint64_t outPtrs[4], int* outCount, bool* outPauseMapOpen) {
    *outCount = 0;
    if (outPauseMapOpen) *outPauseMapOpen = false;
    __try {
        uint64_t mapMgr = *reinterpret_cast<const uint64_t*>(base + kRvaMapMgr);
        if (ptrOk(mapMgr)) {
            uint8_t openByte = *reinterpret_cast<const uint8_t*>(mapMgr + kMapMgrOpenFlagOffset);
            if (openByte == 1) {
                if (outPauseMapOpen) *outPauseMapOpen = true;
                return false;
            }
        }

        uint64_t vpMgr = *reinterpret_cast<const uint64_t*>(base + kRvaMapViewportMgr);
        if (!ptrOk(vpMgr)) return false;

        int32_t activeCount = *reinterpret_cast<const int32_t*>(vpMgr + kVpMgrActiveCountOffset);
        if (activeCount < 0) activeCount = 0;
        if (activeCount > 2) activeCount = 2;
        for (int i = 0; i < activeCount; ++i) {
            uint64_t p = *reinterpret_cast<const uint64_t*>(vpMgr + kVpMgrActivePtrsOffset + static_cast<uintptr_t>(i) * 8ull);
            pushUniquePtr(outPtrs, outCount, p);
        }
        for (int i = 0; i < 2; ++i) {
            uint64_t p = *reinterpret_cast<const uint64_t*>(vpMgr + kVpMgrRenderPtrsOffset + static_cast<uintptr_t>(i) * 8ull);
            pushUniquePtr(outPtrs, outCount, p);
        }
        return *outCount > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outCount = 0;
        return false;
    }
}

bool readMinimapVpCtxSeh(uintptr_t base, uint64_t vpCtx, RawMinimapVp* out) {
    if (!ptrOk(vpCtx)) return false;
    std::memset(out, 0, sizeof(*out));
    __try {
        const uint64_t expectedVtbl = static_cast<uint64_t>(base + kRvaVpCtxVtable);
        if (*reinterpret_cast<const uint64_t*>(vpCtx) != expectedVtbl) return false;

        const uint8_t vpValid = *reinterpret_cast<const uint8_t*>(vpCtx + kVpCtxValidFlagOffset);
        if (vpValid == 0) return false;

        const uintptr_t vp = static_cast<uintptr_t>(vpCtx + kVpCtxGrcViewportOffset);
        float vpW = *reinterpret_cast<const float*>(vpCtx + kVpCtxSizeOffset);
        float vpH = *reinterpret_cast<const float*>(vpCtx + kVpCtxSizeOffset + 4);
        if (!validVpSize(vpW, vpH)) {
            vpW = *reinterpret_cast<const float*>(vp + kGrcVpSizeOffset);
            vpH = *reinterpret_cast<const float*>(vp + kGrcVpSizeOffset + 4);
            if (!validVpSize(vpW, vpH)) return false;
        }

        // Tear-free lock-free double-read barrier: read all 4 projection matrices twice
        // separated by a MemoryBarrier() and retry if the game thread updated them mid-read.
        float a00[16], a40[16], a80[16], a200[16];
        float b00[16], b40[16], b80[16], b200[16];
        bool consistent = false;
        for (int attempt = 0; attempt < 8; ++attempt) {
            std::memcpy(a00,  reinterpret_cast<const void*>(vp + 0x000), 64);
            std::memcpy(a40,  reinterpret_cast<const void*>(vp + 0x040), 64);
            std::memcpy(a80,  reinterpret_cast<const void*>(vp + 0x080), 64);
            std::memcpy(a200, reinterpret_cast<const void*>(vp + 0x200), 64);
            MemoryBarrier();
            std::memcpy(b00,  reinterpret_cast<const void*>(vp + 0x000), 64);
            std::memcpy(b40,  reinterpret_cast<const void*>(vp + 0x040), 64);
            std::memcpy(b80,  reinterpret_cast<const void*>(vp + 0x080), 64);
            std::memcpy(b200, reinterpret_cast<const void*>(vp + 0x200), 64);
            if (std::memcmp(a00, b00, 64) == 0 && std::memcmp(a40, b40, 64) == 0 &&
                std::memcmp(a80, b80, 64) == 0 && std::memcmp(a200, b200, 64) == 0) {
                consistent = true;
                break;
            }
            YieldProcessor();
        }
        if (!consistent) return false;

        out->vpCtxPtr = vpCtx;
        out->vpId = *reinterpret_cast<const uint32_t*>(vpCtx + kVpCtxIdOffset);
        out->vpW = vpW;
        out->vpH = vpH;
        out->zPlane  = *reinterpret_cast<const float*>(vp + kGrcVpCamZOffset);
        out->zScale  = *reinterpret_cast<const float*>(vpCtx + kVpCtxZScaleOffset);
        out->anchor  = *reinterpret_cast<const float*>(vp + kGrcVpAnchorOffset);
        out->isOrtho = *reinterpret_cast<const uint8_t*>(vp + kGrcVpOrthoOffset);
        out->scissorActive = *reinterpret_cast<const uint8_t*>(vpCtx + kVpCtxScissorActiveOffset);
        std::memcpy(out->cropRect, reinterpret_cast<const void*>(vp + kGrcVpCropRectOffset), 16);
        std::memcpy(out->m00,  b00,  64);
        std::memcpy(out->m40,  b40,  64);
        std::memcpy(out->m80,  b80,  64);
        std::memcpy(out->m200, b200, 64);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool readLiveMapCamSeh(uintptr_t base, RawMapCapture* out) {
    std::memset(out, 0, sizeof(*out));
    __try {
        uint64_t mapMgr = *reinterpret_cast<const uint64_t*>(base + kRvaMapMgr);
        out->mapMgrPtr = mapMgr;
        if (!ptrOk(mapMgr)) return false;

        uint8_t openByte = *reinterpret_cast<const uint8_t*>(mapMgr + kMapMgrOpenFlagOffset);
        out->mapMgrOpen = (openByte == 1);
        if (!out->mapMgrOpen) return true;
        out->targetX = *reinterpret_cast<const float*>(mapMgr + kMapMgrTargetOffset);
        out->targetY = *reinterpret_cast<const float*>(mapMgr + kMapMgrTargetOffset + 4);

        uint64_t hub = *reinterpret_cast<const uint64_t*>(base + kRvaEventHub);
        if (!ptrOk(hub)) return true;

        uint32_t bucketCount = *reinterpret_cast<const uint32_t*>(hub + 0x28);
        uint64_t buckets = *reinterpret_cast<const uint64_t*>(hub + 0x20);
        if (bucketCount == 0 || bucketCount > 65536 || !ptrOk(buckets)) return true;

        uint32_t bIdx = kMapCamChannelId % bucketCount;
        uint64_t entry = *reinterpret_cast<const uint64_t*>(buckets + static_cast<uintptr_t>(bIdx) * 8ull);
        uint64_t listHead = 0;
        for (int hops = 0; hops < 32 && ptrOk(entry); ++hops) {
            if (*reinterpret_cast<const uint32_t*>(entry) == kMapCamChannelId) {
                listHead = *reinterpret_cast<const uint64_t*>(entry + 0x08);
                break;
            }
            entry = *reinterpret_cast<const uint64_t*>(entry + 0x28);
        }
        if (!ptrOk(listHead)) return true;

        uint64_t cur = listHead;
        for (int nodes = 0; nodes < 16 && ptrOk(cur); ++nodes) {
            uint64_t candCam = cur - kMapCamListenerOffset;
            if (ptrOk(candCam) && (candCam & 0x0Full) == 0) {
                uint64_t vtbl = *reinterpret_cast<const uint64_t*>(candCam);
                uint32_t wflags = *reinterpret_cast<const uint32_t*>(candCam + 0x148);
                uint8_t vis1 = *reinterpret_cast<const uint8_t*>(candCam + 0x153);
                uint8_t vis2 = *reinterpret_cast<const uint8_t*>(candCam + 0x155);
                uint64_t vpCtx = *reinterpret_cast<const uint64_t*>(candCam + kMapCamVpCtxOffset);

                if (ptrOk(vtbl) && (wflags & 0x400u) == 0 && vis1 == 1 && vis2 == 1 && ptrOk(vpCtx)) {
                    uint8_t vpValid = *reinterpret_cast<const uint8_t*>(vpCtx + kVpCtxValidFlagOffset);
                    float vpW = *reinterpret_cast<const float*>(vpCtx + kVpCtxSizeOffset);
                    float vpH = *reinterpret_cast<const float*>(vpCtx + kVpCtxSizeOffset + 4);
                    if (vpValid == 1 && vpW >= 100.0f && vpW <= 16384.0f && vpH >= 100.0f && vpH <= 16384.0f) {
                        const uintptr_t vp = static_cast<uintptr_t>(vpCtx + kVpCtxGrcViewportOffset);

                        // Lock-free double-read consistency check (prevents half-updated matrices/zPlane mid-pan)
                        float a00[16], a40[16], a80[16], a200[16], aCenter[3];
                        float b00[16], b40[16], b80[16], b200[16], bCenter[3];
                        bool consistent = false;
                        for (int attempt = 0; attempt < 8; ++attempt) {
                            std::memcpy(a00,  reinterpret_cast<const void*>(vp + 0x000), 64);
                            std::memcpy(a40,  reinterpret_cast<const void*>(vp + 0x040), 64);
                            std::memcpy(a80,  reinterpret_cast<const void*>(vp + 0x080), 64);
                            std::memcpy(a200, reinterpret_cast<const void*>(vp + 0x200), 64);
                            std::memcpy(aCenter, reinterpret_cast<const void*>(candCam + kMapCamCenterOffset), 12);
                            MemoryBarrier();
                            std::memcpy(b00,  reinterpret_cast<const void*>(vp + 0x000), 64);
                            std::memcpy(b40,  reinterpret_cast<const void*>(vp + 0x040), 64);
                            std::memcpy(b80,  reinterpret_cast<const void*>(vp + 0x080), 64);
                            std::memcpy(b200, reinterpret_cast<const void*>(vp + 0x200), 64);
                            std::memcpy(bCenter, reinterpret_cast<const void*>(candCam + kMapCamCenterOffset), 12);
                            if (std::memcmp(a00, b00, 64) == 0 && std::memcmp(a40, b40, 64) == 0 &&
                                std::memcmp(a80, b80, 64) == 0 && std::memcmp(a200, b200, 64) == 0 &&
                                std::memcmp(aCenter, bCenter, 12) == 0) {
                                consistent = true;
                                break;
                            }
                            YieldProcessor();
                        }
                        if (!consistent) return true;

                        out->foundCam = true;
                        out->mapCamPtr = candCam;
                        out->vpCtxPtr = vpCtx;
                        out->vpW = vpW;
                        out->vpH = vpH;
                        out->camCenterX = bCenter[0];
                        out->camCenterY = bCenter[1];
                        out->zPlane = bCenter[2];
                        out->camZoom = *reinterpret_cast<const float*>(candCam + kMapCamZoomOffset);
                        out->camHeadingDeg = *reinterpret_cast<const float*>(candCam + kMapCamHeadingOffset);
                        out->inInterior = (*reinterpret_cast<const uint8_t*>(candCam + kMapCamInteriorOffset) != 0);
                        out->openingAnim = (*reinterpret_cast<const uint32_t*>(candCam + kMapCamOpeningOffset) != 0);

                        std::memcpy(out->m00, b00, 64);
                        std::memcpy(out->m40, b40, 64);
                        std::memcpy(out->m80, b80, 64);
                        std::memcpy(out->m200, b200, 64);
                        return true;
                    }
                }
            }
            cur = *reinterpret_cast<const uint64_t*>(cur + 0x10);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

NativeMapSnapshot lerpSnapshot(const NativeMapSnapshot& a, const NativeMapSnapshot& b, float t) {
    NativeMapSnapshot r = b;
    r.zPlane = a.zPlane + (b.zPlane - a.zPlane) * t;
    r.camCenterX = a.camCenterX + (b.camCenterX - a.camCenterX) * t;
    r.camCenterY = a.camCenterY + (b.camCenterY - a.camCenterY) * t;
    r.camZoom = a.camZoom + (b.camZoom - a.camZoom) * t;
    r.fullComposite = Mat4Col::lerp(a.fullComposite, b.fullComposite, t);
    return r;
}

MinimapSnapshot lerpMinimapSnapshot(const MinimapSnapshot& a, const MinimapSnapshot& b, float t) {
    MinimapSnapshot r = b;
    r.zPlane = a.zPlane + (b.zPlane - a.zPlane) * t;
    r.zScale = a.zScale + (b.zScale - a.zScale) * t;
    r.anchor = a.anchor + (b.anchor - a.anchor) * t;
    r.playerNx = a.playerNx + (b.playerNx - a.playerNx) * t;
    r.playerNy = a.playerNy + (b.playerNy - a.playerNy) * t;
    if (a.hasCrop && b.hasCrop) {
        r.cropX = a.cropX + (b.cropX - a.cropX) * t;
        r.cropY = a.cropY + (b.cropY - a.cropY) * t;
        r.cropW = a.cropW + (b.cropW - a.cropW) * t;
        r.cropH = a.cropH + (b.cropH - a.cropH) * t;
    }
    r.fullComposite = Mat4Col::lerp(a.fullComposite, b.fullComposite, t);
    return r;
}

// Estimate the D3D12/DXGI presentation lag between when the game updates the map camera
// matrices in memory and when that frame actually scans out on screen:
//   - Standard pipeline (no Frame Generation): ~1.15 game frames minus ~6ms overlay lead.
//   - Frame Generation (DLSS-G / XeSS-FG / FSR-FG): adds ~0.7 frames of interpolation buffering
//     (~1.85 game frames minus ~6ms overlay lead).
int computeAutoSyncDelayMs(double estGameFrameSec) {
    const bool fgLoaded =
        (GetModuleHandleW(L"sl.dlss_g.dll") != nullptr) ||
        (GetModuleHandleW(L"nvngx_dlssg.dll") != nullptr) ||
        (GetModuleHandleW(L"libxess_fg.dll") != nullptr) ||
        (GetModuleHandleW(L"amd_fidelityfx_framegeneration_dx12.dll") != nullptr);
    const double frameMs = std::clamp(estGameFrameSec * 1000.0, 5.0, 66.7);
    const double rawMs = fgLoaded ? (frameMs * 1.85 - 6.0) : (frameMs * 1.15 - 6.0);
    return std::clamp(static_cast<int>(std::lround(rawMs)), 0, 150);
}

}  // namespace

bool NativeMapSnapshot::resolveProjectionExtent(float clientW, float clientH) {
    float nx = 0.0f, ny = 0.0f;
    if (!projectWorldToNorm(camCenterX, camCenterY, zPlane, nx, ny)) return false;
    const float projectedW = 2.0f * nx * vpW;
    const float projectedH = 2.0f * ny * vpH;

    // MapCam's center maps to half the dimensions used by its screen transform.
    // VODKA's ultrawide UI can report a different extent, while this transform
    // uses either the output dimensions or the title's original display mode.
    auto matchesCenter = [&](float w, float h) {
        return std::abs(projectedW - w) <= 8.0f && std::abs(projectedH - h) <= 8.0f;
    };
    if (matchesCenter(vpW, vpH)) return false;

    const float candidates[][2] = {
        {clientW, clientH},
        {3840.0f, 2160.0f}, {2560.0f, 1440.0f}, {1920.0f, 1080.0f},
        {1664.0f, 936.0f}, {1280.0f, 720.0f},
    };
    for (const auto& extent : candidates) {
        if (extent[0] > 1.0f && extent[1] > 1.0f && matchesCenter(extent[0], extent[1])) {
            vpW = extent[0];
            vpH = extent[1];
            return true;
        }
    }
    return false;
}

void MapProjectionExtent::apply(NativeMapSnapshot& snap, int clientW, int clientH) {
    if (!snap.active || m_clientW != clientW || m_clientH != clientH ||
        m_viewportW != snap.vpW || m_viewportH != snap.vpH) {
        m_clientW = clientW;
        m_clientH = clientH;
        m_viewportW = snap.vpW;
        m_viewportH = snap.vpH;
        m_projectionW = m_projectionH = 0.0f;
    }
    if (!snap.active) return;

    if (m_projectionW > 0.0f) {
        snap.vpW = m_projectionW;
        snap.vpH = m_projectionH;
    } else if (snap.resolveProjectionExtent(static_cast<float>(clientW), static_cast<float>(clientH))) {
        m_projectionW = snap.vpW;
        m_projectionH = snap.vpH;
    }
}

bool CameraSyncBuffer::holdLast(double nowSec, int delayMs, NativeMapSnapshot& out) const {
    // A missed capture can occur while the native camera is being updated.
    // Keep following the delayed timeline: returning the newest sample here would
    // make every pin jump ahead by the sync delay for one frame during a pan.
    if (m_samples.empty() || nowSec - m_lastSeenSameSec > 0.10) return false;
    return sample(nowSec, delayMs, out);
}

void CameraSyncBuffer::push(double timeSec, const NativeMapSnapshot& snap) {
    if (!snap.active) {
        clear();
        return;
    }
    if (!m_samples.empty() && (m_samples.back().snap.vpW != snap.vpW ||
                              m_samples.back().snap.vpH != snap.vpH)) {
        clear();
    }
    if (m_samples.empty()) {
        m_samples.push_back({timeSec, snap});
        m_lastSeenSameSec = timeSec;
        return;
    }

    const auto& last = m_samples.back();
    if (last.snap.fullComposite.equals(snap.fullComposite) &&
        last.snap.zPlane == snap.zPlane) {
        // Matrix unchanged (same game frame): never push duplicates during panning,
        // which would cause flat-then-jump staircase velocity artifacts.
        m_lastSeenSameSec = timeSec;
        return;
    }

    // Matrix changed to a new game frame!
    double gap = timeSec - last.timeSec;
    if (gap > 0.065) {
        // Camera was stationary before this motion started: insert an anchor right before motion
        // began so interpolation moves smoothly without crawling across the idle gap.
        double anchorT = std::max(last.timeSec, m_lastSeenSameSec);
        if (timeSec - anchorT > 0.045) {
            anchorT = timeSec - std::clamp(m_estGameFrameSec, 0.010, 0.035);
        }
        if (anchorT > last.timeSec + 1e-4 && anchorT < timeSec - 1e-4) {
            m_samples.push_back({anchorT, last.snap});
        }
    } else if (gap >= 0.004 && gap <= 0.065) {
        m_estGameFrameSec = m_estGameFrameSec * 0.8 + gap * 0.2;
    }

    m_samples.push_back({timeSec, snap});
    m_lastSeenSameSec = timeSec;
    while (m_samples.size() > kMaxSamples) {
        m_samples.pop_front();
    }
}

bool CameraSyncBuffer::sample(double nowSec, int delayMs, NativeMapSnapshot& out) const {
    if (m_samples.empty()) return false;
    if (delayMs == 0 || m_samples.size() == 1) {
        out = m_samples.back().snap;
        return true;
    }

    double targetT = nowSec - (static_cast<double>(delayMs) * 0.001);

    // Delay compensation (positive delayMs -> sample past matrix matching game D3D12 swapchain latency)
    if (delayMs > 0) {
        if (targetT <= m_samples.front().timeSec) {
            out = m_samples.front().snap;
            return true;
        }
        if (targetT >= m_samples.back().timeSec) {
            out = m_samples.back().snap;
            return true;
        }
        for (size_t i = m_samples.size() - 1; i > 0; --i) {
            const auto& prev = m_samples[i - 1];
            const auto& next = m_samples[i];
            if (targetT >= prev.timeSec && targetT <= next.timeSec) {
                double span = next.timeSec - prev.timeSec;
                float alpha = (span > 1e-6) ? static_cast<float>((targetT - prev.timeSec) / span) : 1.0f;
                out = lerpSnapshot(prev.snap, next.snap, std::clamp(alpha, 0.0f, 1.0f));
                return true;
            }
        }
        out = m_samples.back().snap;
        return true;
    }

    // Negative delayMs -> forward extrapolation (with smooth stop-decay to prevent overshoot)
    const auto& last = m_samples.back();
    const auto& prev = m_samples[m_samples.size() - 2];
    if (prev.snap.fullComposite.equals(last.snap.fullComposite)) {
        out = last.snap;
        return true;
    }
    double dt = last.timeSec - prev.timeSec;
    double age = std::max(0.0, nowSec - last.timeSec);
    if (dt < 0.003 || dt > 0.12 || age > dt * 2.6) {
        out = last.snap;
        return true;
    }
    // Smoothly decay extrapolation toward 0 once age exceeds 1.2 game frames (camera stopping)
    double decay = 1.0;
    if (age > dt * 1.2) {
        decay = std::clamp(1.0 - (age - dt * 1.2) / (dt * 1.4), 0.0, 1.0);
    }
    double leadSec = std::clamp(targetT - last.timeSec, 0.0, 0.060) * decay;
    float t = 1.0f + static_cast<float>(leadSec / dt);
    out = lerpSnapshot(prev.snap, last.snap, std::clamp(t, 1.0f, 3.0f));
    return true;
}

bool MinimapSyncBuffer::holdLast(double nowSec, int delayMs, MinimapSnapshot& out) const {
    if (m_samples.empty() || nowSec - m_lastSeenSameSec > 0.15) return false;
    return sample(nowSec, delayMs, out);
}

void MinimapSyncBuffer::push(double timeSec, const MinimapSnapshot& snap) {
    if (!snap.active) {
        clear();
        return;
    }
    if (!m_samples.empty() && (m_samples.back().snap.vpW != snap.vpW ||
                              m_samples.back().snap.vpH != snap.vpH ||
                              m_samples.back().snap.screenSpace != snap.screenSpace ||
                              m_samples.back().snap.vpId != snap.vpId)) {
        clear();
    }
    if (m_samples.empty()) {
        m_samples.push_back({timeSec, snap});
        m_lastSeenSameSec = timeSec;
        return;
    }

    const auto& last = m_samples.back();
    if (last.snap.fullComposite.equals(snap.fullComposite) &&
        last.snap.zPlane == snap.zPlane &&
        last.snap.zScale == snap.zScale &&
        last.snap.hasCrop == snap.hasCrop &&
        last.snap.cropX == snap.cropX &&
        last.snap.cropY == snap.cropY &&
        last.snap.cropW == snap.cropW &&
        last.snap.cropH == snap.cropH) {
        m_lastSeenSameSec = timeSec;
        return;
    }

    // Gap-anchoring: if the radar stood still for >65ms before moving again, insert a resting
    // duplicate of the previous snapshot right before the new motion sample so interpolation
    // begins at the actual start of motion rather than smearing across the idle gap.
    double gap = timeSec - last.timeSec;
    if (gap > 0.065) {
        double anchorT = std::max(last.timeSec, m_lastSeenSameSec);
        if (timeSec - anchorT > 0.045) {
            anchorT = timeSec - std::clamp(m_estGameFrameSec, 0.010, 0.035);
        }
        if (anchorT > last.timeSec + 1e-4 && anchorT < timeSec - 1e-4) {
            m_samples.push_back({anchorT, last.snap});
        }
    } else if (gap >= 0.004 && gap <= 0.065) {
        m_estGameFrameSec = m_estGameFrameSec * 0.8 + gap * 0.2;
    }

    m_samples.push_back({timeSec, snap});
    m_lastSeenSameSec = timeSec;
    while (m_samples.size() > kMaxSamples) {
        m_samples.pop_front();
    }
}

bool MinimapSyncBuffer::sample(double nowSec, int delayMs, MinimapSnapshot& out) const {
    if (m_samples.empty()) return false;
    if (delayMs == 0 || m_samples.size() == 1) {
        out = m_samples.back().snap;
        return true;
    }

    double targetT = nowSec - (static_cast<double>(delayMs) * 0.001);

    if (delayMs > 0) {
        if (targetT <= m_samples.front().timeSec) {
            out = m_samples.front().snap;
            return true;
        }
        if (targetT >= m_samples.back().timeSec) {
            out = m_samples.back().snap;
            return true;
        }
        for (size_t i = m_samples.size() - 1; i > 0; --i) {
            const auto& prev = m_samples[i - 1];
            const auto& next = m_samples[i];
            if (targetT >= prev.timeSec && targetT <= next.timeSec) {
                double span = next.timeSec - prev.timeSec;
                float alpha = (span > 1e-6) ? static_cast<float>((targetT - prev.timeSec) / span) : 1.0f;
                out = lerpMinimapSnapshot(prev.snap, next.snap, std::clamp(alpha, 0.0f, 1.0f));
                return true;
            }
        }
        out = m_samples.back().snap;
        return true;
    }

    const auto& last = m_samples.back();
    const auto& prev = m_samples[m_samples.size() - 2];
    if (prev.snap.fullComposite.equals(last.snap.fullComposite)) {
        out = last.snap;
        return true;
    }
    double dt = last.timeSec - prev.timeSec;
    double age = std::max(0.0, nowSec - last.timeSec);
    if (dt < 0.003 || dt > 0.12 || age > dt * 2.6) {
        out = last.snap;
        return true;
    }
    double decay = 1.0;
    if (age > dt * 1.2) {
        decay = std::clamp(1.0 - (age - dt * 1.2) / (dt * 1.4), 0.0, 1.0);
    }
    double leadSec = std::clamp(targetT - last.timeSec, 0.0, 0.060) * decay;
    float t = 1.0f + static_cast<float>(leadSec / dt);
    out = lerpMinimapSnapshot(prev.snap, last.snap, std::clamp(t, 1.0f, 3.0f));
    return true;
}

Mat4Col NativeMapCamReader::computeFullComposite(const Mat4Col& m00, const Mat4Col& m40,
                                                 const Mat4Col& m80, const Mat4Col& m200) {
    Mat4Col a = Mat4Col::mul(m80, m40);
    Mat4Col b = Mat4Col::mul(a, m00);
    return Mat4Col::mul(m200, b);
}

void NativeMapCamReader::init(void* gameBase, uint32_t gameVersion) {
    m_base = reinterpret_cast<uintptr_t>(gameBase);
    m_verified = false;
    m_loggedFirstOpen = false;
    m_loggedFirstMinimap = false;
    m_lastMinimap = MinimapSnapshot{};
    m_lastMinimapMs = 0;
    m_syncBuf.clear();
    m_minimapSyncBuf.clear();
    if (!m_base) {
        vh::log("NativeMapCam: getGameBase() returned null");
        return;
    }
    if (gameVersion != 0 && gameVersion != kExpectedBuildTs) {
        vh::log("NativeMapCam: unexpected build %u (expected %u); probing prologue anyway",
                gameVersion, kExpectedBuildTs);
    }
    m_verified = probeBuildPrologueSeh(m_base, &m_imageSize);
    vh::log("NativeMapCam: base=0x%llX size=0x%zX verified=%d (read-only, tear-free, latency-synced)",
            static_cast<unsigned long long>(m_base), m_imageSize, m_verified ? 1 : 0);
}

bool NativeMapCamReader::poll(NativeMapSnapshot& out) {
    out = NativeMapSnapshot{};
    out.supportedBuild = m_verified;
    if (!m_verified || !m_base) return false;

    RawMapCapture raw{};
    const bool captured = readLiveMapCamSeh(m_base, &raw);
    out.mapMgrOpen = raw.mapMgrOpen;
    if (raw.mapMgrOpen) {
        clearMinimapSync();
    }
    m_lastMgr = raw.mapMgrOpen ? raw.mapMgrPtr : 0;
    m_lastCam = raw.foundCam ? raw.mapCamPtr : 0;
    if (!captured) return false;
    if (!raw.foundCam) return true;

    Mat4Col m00{}, m40{}, m80{}, m200{};
    std::memcpy(m00.c, raw.m00, 64);
    std::memcpy(m40.c, raw.m40, 64);
    std::memcpy(m80.c, raw.m80, 64);
    std::memcpy(m200.c, raw.m200, 64);

    out.vpW = raw.vpW;
    out.vpH = raw.vpH;
    out.zPlane = std::isfinite(raw.zPlane) ? raw.zPlane : 0.0f;
    out.camCenterX = std::isfinite(raw.camCenterX) ? raw.camCenterX : 0.0f;
    out.camCenterY = std::isfinite(raw.camCenterY) ? raw.camCenterY : 0.0f;
    out.targetX = std::isfinite(raw.targetX) ? raw.targetX : out.camCenterX;
    out.targetY = std::isfinite(raw.targetY) ? raw.targetY : out.camCenterY;
    out.camZoom = (std::isfinite(raw.camZoom) && raw.camZoom > 0.0f) ? raw.camZoom : 1.0f;
    out.camHeadingDeg = std::isfinite(raw.camHeadingDeg) ? raw.camHeadingDeg : 0.0f;
    out.inInterior = raw.inInterior;
    out.openingAnim = raw.openingAnim;
    out.fullComposite = computeFullComposite(m00, m40, m80, m200);
    out.active = true;

    if (!m_loggedFirstOpen) {
        m_loggedFirstOpen = true;
        float cnx = 0.0f, cny = 0.0f;
        bool projOk = out.projectWorldToNorm(out.camCenterX, out.camCenterY, out.zPlane, cnx, cny);
        vh::log("NativeMapCam OPEN: mapMgr=0x%llX mapCam=0x%llX vpCtx=0x%llX vp=%.0fx%.0f center=(%.1f,%.1f,z=%.1f) zoom=%.3f projCenter=(%.3f,%.3f) ok=%d",
                static_cast<unsigned long long>(raw.mapMgrPtr),
                static_cast<unsigned long long>(raw.mapCamPtr),
                static_cast<unsigned long long>(raw.vpCtxPtr),
                out.vpW, out.vpH, out.camCenterX, out.camCenterY, out.zPlane, out.camZoom,
                cnx, cny, projOk ? 1 : 0);
    }
    return true;
}

void NativeMapCamReader::clearMinimapSync() {
    m_minimapSyncBuf.clear();
    m_lastMinimap = MinimapSnapshot{};
    m_lastMinimapMs = 0;
}

bool NativeMapCamReader::pollMinimapRaw(double playerWx, double playerWy, double playerWz,
                                        float clientW, float clientH, MinimapSnapshot& out,
                                        bool* outPauseMapOpen) {
    out = MinimapSnapshot{};
    if (outPauseMapOpen) *outPauseMapOpen = false;
    if (!m_verified || !m_base) return false;

    uint64_t candidates[4] = {};
    int candCount = 0;
    bool pauseMapOpen = false;
    if (!collectMinimapVpCtxsSeh(m_base, candidates, &candCount, &pauseMapOpen)) {
        if (pauseMapOpen) {
            if (outPauseMapOpen) *outPauseMapOpen = true;
            clearMinimapSync();
        }
        return false;
    }

    constexpr uint32_t kPauseMapId = 0x0D90A8D1u;  // joaat("pausemap")
    MinimapSnapshot best{};
    bool bestRawCropValid = false;
    float bestRawCrop[4] = {};
    uint8_t bestScissorActive = 0;
    float bestProjAspect = 0.0f;
    int bestScore = -1;

    for (int i = 0; i < candCount; ++i) {
        RawMinimapVp raw{};
        if (!readMinimapVpCtxSeh(m_base, candidates[i], &raw)) continue;
        if (raw.vpId == kPauseMapId) continue;

        Mat4Col m00{}, m40{}, m80{}, m200{};
        std::memcpy(m00.c,  raw.m00,  64);
        std::memcpy(m40.c,  raw.m40,  64);
        std::memcpy(m80.c,  raw.m80,  64);
        std::memcpy(m200.c, raw.m200, 64);

        MinimapSnapshot cand{};
        cand.active = true;
        cand.vpCtxPtr = raw.vpCtxPtr;
        cand.vpId = raw.vpId;
        cand.vpW = raw.vpW;
        cand.vpH = raw.vpH;
        cand.zPlane = std::isfinite(raw.zPlane) ? raw.zPlane : 0.0f;
        cand.zScale = std::isfinite(raw.zScale) ? raw.zScale : -1.0f;
        cand.anchor = std::isfinite(raw.anchor) ? raw.anchor : 0.5f;
        cand.isOrtho = raw.isOrtho != 0;
        cand.fullComposite = computeFullComposite(m00, m40, m80, m200);

        // The radar render target is a fixed 994x624 texture drawn into the HUD minimap frame.
        // Only apply grcViewport+0x940 sub-rect crop when the GPU scissor flag (vpCtx+0x19AAD) is active;
        // otherwise divide directly by full (vpW, vpH) matching the game's WorldToNorm / blip projection.
        const bool isMinimapRt = std::fabs(cand.vpW - 994.0f) < 2.0f && std::fabs(cand.vpH - 624.0f) < 2.0f;
        const float cropL = raw.cropRect[0];
        const float cropB = raw.cropRect[1];
        const float cropR = raw.cropRect[2];
        const float cropT = raw.cropRect[3];
        const bool rawCropValid =
            (raw.scissorActive != 0) &&
            std::isfinite(cropL) && std::isfinite(cropB) &&
            std::isfinite(cropR) && std::isfinite(cropT) &&
            cropR > cropL + 1.0f && cropB > cropT + 1.0f &&
            cropL >= -1.0f && cropT >= -1.0f &&
            cropR <= cand.vpW + 1.0f && cropB <= cand.vpH + 1.0f;
        if (rawCropValid) {
            cand.hasCrop = true;
            cand.cropX = cropL;
            cand.cropY = cropT;
            cand.cropW = cropR - cropL;
            cand.cropH = cropB - cropT;
        }

        float nx = 0.0f, ny = 0.0f;
        if (!cand.projectWorldToNorm(playerWx, playerWy, cand.projZ(playerWz), nx, ny)) continue;
        if (nx < -0.15f || nx > 1.15f || ny < -0.15f || ny > 1.15f) continue;

        cand.playerNx = nx;
        cand.playerNy = ny;
        cand.screenSpace = !isMinimapRt &&
                           !(clientW > 1.0f && clientH > 1.0f &&
                             cand.vpW < clientW * 0.75f && cand.vpH < clientH * 0.75f);

        int score = 0;
        if (nx >= 0.0f && nx <= 1.0f && ny >= 0.0f && ny <= 1.0f) score += 2;
        if (isMinimapRt) score += 4;
        if (score > bestScore) {
            best = cand;
            bestRawCropValid = rawCropValid;
            std::memcpy(bestRawCrop, raw.cropRect, sizeof(bestRawCrop));
            bestScissorActive = raw.scissorActive;
            bestProjAspect = (std::fabs(m80.c[0][0]) > 1e-6f) ? std::fabs(m80.c[1][1] / m80.c[0][0]) : 0.0f;
            bestScore = score;
        }
    }

    if (!best.active) return false;
    out = best;

    if (!m_loggedFirstMinimap) {
        m_loggedFirstMinimap = true;
        vh::log("MinimapCam: vpCtx=0x%llX id=0x%08X vp=%.0fx%.0f crop=(%.1f,%.1f %.1fx%.1f raw=%d) "
                "rawCrop=(%.1f,%.1f,%.1f,%.1f) scissor=%d projAspect=%.4f "
                "player=(%.1f,%.1f,%.1f) zScale=%.4f zPlane=%.2f anchor=%.3f ortho=%d "
                "playerProj=(%.3f,%.3f) mode=%s",
                static_cast<unsigned long long>(out.vpCtxPtr), out.vpId, out.vpW, out.vpH,
                out.cropX, out.cropY, out.cropW, out.cropH, bestRawCropValid ? 1 : 0,
                bestRawCrop[0], bestRawCrop[1], bestRawCrop[2], bestRawCrop[3],
                static_cast<int>(bestScissorActive), bestProjAspect,
                playerWx, playerWy, playerWz, out.zScale, out.zPlane, out.anchor, out.isOrtho ? 1 : 0,
                out.playerNx, out.playerNy, out.screenSpace ? "screenSpace" : "minimapRT");
    }
    return true;
}

bool NativeMapCamReader::pollMinimap(double playerWx, double playerWy, double playerWz,
                                     float clientW, float clientH, MinimapSnapshot& out) {
    const unsigned long long nowMs = GetTickCount64();
    bool pauseMapOpen = false;
    if (pollMinimapRaw(playerWx, playerWy, playerWz, clientW, clientH, out, &pauseMapOpen)) {
        m_lastMinimap = out;
        m_lastMinimapMs = nowMs;
        return true;
    }
    if (!pauseMapOpen && m_lastMinimap.active && nowMs - m_lastMinimapMs <= 250ull) {
        out = m_lastMinimap;
        return true;
    }
    return false;
}

bool NativeMapCamReader::pollMinimapSynced(double nowSec, int syncDelayMs,
                                           double playerWx, double playerWy, double playerWz,
                                           float clientW, float clientH, MinimapSnapshot& out) {
    MinimapSnapshot fresh{};
    bool pauseMapOpen = false;
    if (!pollMinimapRaw(playerWx, playerWy, playerWz, clientW, clientH, fresh, &pauseMapOpen)) {
        if (!pauseMapOpen && m_minimapSyncBuf.holdLast(nowSec, syncDelayMs, out)) {
            return true;
        }
        m_minimapSyncBuf.clear();
        out = MinimapSnapshot{};
        return false;
    }
    m_minimapSyncBuf.push(nowSec, fresh);
    if (!m_minimapSyncBuf.sample(nowSec, syncDelayMs, out)) {
        out = fresh;
    }
    return true;
}

bool NativeMapCamReader::readObjects(void* camOut, void* mgrOut, size_t bytes) const {
    if (!ptrOk(m_lastCam) || !ptrOk(m_lastMgr)) return false;
    return copyBlockSeh(m_lastCam, camOut, bytes) && copyBlockSeh(m_lastMgr, mgrOut, bytes);
}

int NativeMapCamReader::autoSyncDelayMs() const {
    const double estSec = (m_syncBuf.size() == 0 && m_minimapSyncBuf.size() > 0)
                              ? m_minimapSyncBuf.estGameFrameSec()
                              : m_syncBuf.estGameFrameSec();
    return computeAutoSyncDelayMs(estSec);
}

int NativeMapCamReader::autoMinimapSyncDelayMs() const {
    return computeAutoSyncDelayMs(m_minimapSyncBuf.estGameFrameSec());
}

bool NativeMapCamReader::pollSynced(double nowSec, int syncDelayMs, NativeMapSnapshot& out) {
    NativeMapSnapshot fresh{};
    const bool captured = poll(fresh);
    if (!fresh.active) {
        if (fresh.mapMgrOpen && m_syncBuf.holdLast(nowSec, syncDelayMs, out)) return true;
        m_syncBuf.clear();
        out = fresh;
        return captured;
    }
    m_syncBuf.push(nowSec, fresh);
    if (!m_syncBuf.sample(nowSec, syncDelayMs, out)) {
        out = fresh;
    }
    return true;
}

}  // namespace lmap
