#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace lmap {

struct Mat4Col {
    // 4 columns of 4 floats (column-major, matching RAGE grcViewport SIMD layout)
    float c[4][4] = {};

    static Mat4Col mul(const Mat4Col& a, const Mat4Col& b) {
        Mat4Col r{};
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                r.c[col][row] = a.c[0][row] * b.c[col][0] +
                                a.c[1][row] * b.c[col][1] +
                                a.c[2][row] * b.c[col][2] +
                                a.c[3][row] * b.c[col][3];
            }
        }
        return r;
    }

    static Mat4Col lerp(const Mat4Col& a, const Mat4Col& b, float t) {
        Mat4Col r{};
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                r.c[col][row] = a.c[col][row] + (b.c[col][row] - a.c[col][row]) * t;
            }
        }
        return r;
    }

    bool equals(const Mat4Col& o) const {
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                if (c[col][row] != o.c[col][row]) return false;
            }
        }
        return true;
    }
};

struct NativeMapSnapshot {
    bool supportedBuild = false;
    bool mapMgrOpen = false;
    bool active = false;
    bool inInterior = false;
    bool openingAnim = false;

    float vpW = 1920.0f;
    float vpH = 1080.0f;
    float zPlane = 0.0f;
    float camCenterX = 0.0f;
    float camCenterY = 0.0f;
    float camZoom = 1.0f;
    float camHeadingDeg = 0.0f;
    float targetX = 0.0f;  // map manager +0x430: the point the map pans toward, under the controller's selector
    float targetY = 0.0f;

    Mat4Col fullComposite{};

    bool projectWorldToNorm(double wx, double wy, double wz, float& outNx, float& outNy) const {
        if (!active || vpW <= 1.0f || vpH <= 1.0f) return false;
        const float x = static_cast<float>(wx);
        const float y = static_cast<float>(wy);
        const float z = static_cast<float>(wz);

        const float cx = fullComposite.c[0][0] * x + fullComposite.c[1][0] * y +
                         fullComposite.c[2][0] * z + fullComposite.c[3][0];
        const float cy = fullComposite.c[0][1] * x + fullComposite.c[1][1] * y +
                         fullComposite.c[2][1] * z + fullComposite.c[3][1];
        const float cw = fullComposite.c[0][3] * x + fullComposite.c[1][3] * y +
                         fullComposite.c[2][3] * z + fullComposite.c[3][3];

        if (!std::isfinite(cw) || cw <= 1e-4f) return false;
        const float invW = 1.0f / cw;
        outNx = (cx * invW) / vpW;
        outNy = (cy * invW) / vpH;
        return std::isfinite(outNx) && std::isfinite(outNy);
    }

    void normToDip(float nx, float ny, float viewW, float viewH, float& sx, float& sy) const {
        sx = nx * viewW;
        sy = ny * viewH;
    }

    bool resolveProjectionExtent(float clientW, float clientH);

    bool projectWorldToDip(double wx, double wy, float viewW, float viewH, float& sx, float& sy) const {
        float nx = 0.0f, ny = 0.0f;
        if (!projectWorldToNorm(wx, wy, static_cast<double>(zPlane), nx, ny)) return false;
        normToDip(nx, ny, viewW, viewH, sx, sy);
        return true;
    }
};

struct MinimapSnapshot {
    bool active = false;
    bool screenSpace = false;  // true if vpCtx projects to full-screen normalized coords, false if minimap-RT-local [0..1]
    uint64_t vpCtxPtr = 0;
    uint32_t vpId = 0;
    float vpW = 0.0f;
    float vpH = 0.0f;
    float cropX = 0.0f;
    float cropY = 0.0f;
    float cropW = 0.0f;
    float cropH = 0.0f;
    bool hasCrop = false;
    float playerNx = 0.0f;
    float playerNy = 0.0f;
    float zPlane = 0.0f;   // camera centre Z (already scaled)
    float zScale = 1.0f;   // factor the game applies to every blip Z before projecting (vpCtx+0x19A90)
    float anchor = 0.5f;
    bool isOrtho = false;
    Mat4Col fullComposite{};

    // Z the game itself would use for a blip at world height wz (flattened onto the radar plane)
    double projZ(double wz) const {
        if (std::isfinite(zScale) && zScale >= 0.0f && zScale <= 4.0f) return wz * static_cast<double>(zScale);
        return static_cast<double>(zPlane);
    }

    bool projectWorldToNorm(double wx, double wy, double wz, float& outNx, float& outNy) const {
        if (!active || vpW <= 1.0f || vpH <= 1.0f) return false;
        const float x = static_cast<float>(wx);
        const float y = static_cast<float>(wy);
        const float z = static_cast<float>(wz);

        const float cx = fullComposite.c[0][0] * x + fullComposite.c[1][0] * y +
                         fullComposite.c[2][0] * z + fullComposite.c[3][0];
        const float cy = fullComposite.c[0][1] * x + fullComposite.c[1][1] * y +
                         fullComposite.c[2][1] * z + fullComposite.c[3][1];
        const float cw = fullComposite.c[0][3] * x + fullComposite.c[1][3] * y +
                         fullComposite.c[2][3] * z + fullComposite.c[3][3];

        if (!std::isfinite(cw) || cw <= 1e-4f) return false;
        const float invW = 1.0f / cw;
        const float px = cx * invW;
        const float py = cy * invW;
        const float cx0 = hasCrop ? cropX : 0.0f;
        const float cy0 = hasCrop ? cropY : 0.0f;
        const float cw0 = (hasCrop && cropW > 1.0f) ? cropW : vpW;
        const float ch0 = (hasCrop && cropH > 1.0f) ? cropH : vpH;
        outNx = (px - cx0) / cw0;
        outNy = (py - cy0) / ch0;
        return std::isfinite(outNx) && std::isfinite(outNy);
    }
};

class MapProjectionExtent {
public:
    // Retain the detected projection while the map pans or zooms.
    void apply(NativeMapSnapshot& snap, int clientW, int clientH);

private:
    int m_clientW = 0, m_clientH = 0;
    float m_viewportW = 0.0f, m_viewportH = 0.0f;
    float m_projectionW = 0.0f, m_projectionH = 0.0f;
};

// Timestamped keyframe ring buffer that aligns overlay matrix presentation with the game's D3D12/DXGI render latency
class CameraSyncBuffer {
public:
    void clear() {
        m_samples.clear();
        m_lastSeenSameSec = 0.0;
        m_estGameFrameSec = 0.020;
    }

    void push(double timeSec, const NativeMapSnapshot& snap);

    // Sample interpolated (or smoothly extrapolated if delayMs < 0) snapshot at (nowSec - delayMs/1000.0)
    bool sample(double nowSec, int delayMs, NativeMapSnapshot& out) const;
    bool holdLast(double nowSec, int delayMs, NativeMapSnapshot& out) const;

    size_t size() const { return m_samples.size(); }
    double estGameFrameSec() const { return m_estGameFrameSec; }

private:
    struct Entry {
        double timeSec = 0.0;
        NativeMapSnapshot snap;
    };
    static constexpr size_t kMaxSamples = 96;
    std::deque<Entry> m_samples;
    double m_lastSeenSameSec = 0.0;
    double m_estGameFrameSec = 0.020;
};

// Timestamped keyframe ring buffer that aligns 3D minimap matrix presentation with the game's
// D3D12/DXGI render latency. Deduplicates identical matrices and inserts a resting anchor before
// motion resumes so interpolation does not smear across idle pauses.
class MinimapSyncBuffer {
public:
    void clear() {
        m_samples.clear();
        m_lastSeenSameSec = 0.0;
        m_estGameFrameSec = 0.020;
    }

    void push(double timeSec, const MinimapSnapshot& snap);

    // Sample interpolated (or smoothly extrapolated if delayMs < 0) snapshot at (nowSec - delayMs/1000.0)
    bool sample(double nowSec, int delayMs, MinimapSnapshot& out) const;
    bool holdLast(double nowSec, int delayMs, MinimapSnapshot& out) const;

    size_t size() const { return m_samples.size(); }
    double estGameFrameSec() const { return m_estGameFrameSec; }

private:
    struct Entry {
        double timeSec = 0.0;
        MinimapSnapshot snap;
    };
    static constexpr size_t kMaxSamples = 96;
    std::deque<Entry> m_samples;
    double m_lastSeenSameSec = 0.0;
    double m_estGameFrameSec = 0.020;
};

class NativeMapCamReader {
public:
    void init(void* gameBase, uint32_t gameVersion);
    bool poll(NativeMapSnapshot& out);

    // Poll with tear-free read + latency-compensated interpolation
    bool pollSynced(double nowSec, int syncDelayMs, NativeMapSnapshot& out);

    // Estimate optimal pipeline latency compensation from live map frame time + active Frame Generation
    int autoSyncDelayMs() const;
    int autoMinimapSyncDelayMs() const;

    // Poll live 3D minimap grcViewport when pause map is closed
    bool pollMinimap(double playerWx, double playerWy, double playerWz,
                     float clientW, float clientH, MinimapSnapshot& out);

    // Poll live 3D minimap grcViewport with latency-compensated interpolation
    bool pollMinimapSynced(double nowSec, int syncDelayMs, double playerWx, double playerWy, double playerWz,
                           float clientW, float clientH, MinimapSnapshot& out);

    void clearMinimapSync();

    // Research: copies the first `bytes` bytes of the map camera and map manager objects seen by the
    // last poll (read-only, fault-safe). False when the map is not open.
    bool readObjects(void* camOut, void* mgrOut, size_t bytes) const;

    static Mat4Col computeFullComposite(const Mat4Col& m00, const Mat4Col& m40,
                                        const Mat4Col& m80, const Mat4Col& m200);

private:
    bool pollMinimapRaw(double playerWx, double playerWy, double playerWz,
                        float clientW, float clientH, MinimapSnapshot& out,
                        bool* outPauseMapOpen = nullptr);

    uintptr_t m_base = 0;
    size_t m_imageSize = 0;
    bool m_verified = false;
    bool m_loggedFirstOpen = false;
    bool m_loggedFirstMinimap = false;
    MinimapSnapshot m_lastMinimap{};
    unsigned long long m_lastMinimapMs = 0;
    uint64_t m_lastCam = 0;
    uint64_t m_lastMgr = 0;
    CameraSyncBuffer m_syncBuf;
    MinimapSyncBuffer m_minimapSyncBuf;
};

}  // namespace lmap
