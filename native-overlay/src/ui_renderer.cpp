#include "ui_renderer.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace lmap {

namespace {
constexpr float kRowH = 31.0f;

bool ptIn(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::wstring formatDist(double meters) {
    wchar_t buf[64];
    if (meters >= 1000.0) {
        std::swprintf(buf, 64, L"%.2f km", meters / 1000.0);
    } else {
        std::swprintf(buf, 64, L"%.0f m", meters);
    }
    return buf;
}

const wchar_t* tr(const OverlayAppState& st, const char* key) {
    return st.texts.text(key);
}

const wchar_t* kQuickTagsZh[5] = {L"收藏卡", L"火烈鸟", L"改款武器", L"藏身处", L"出众载具"};
const wchar_t* kQuickTagsEn[5] = {L"Card", L"Mural", L"Stunt", L"Safehouse", L"ATM"};
// Labels of the quick tags, translated; the term searched stays the one of the data (above)
const char* kQuickTagLabelsEn[5] = {"search.tag.en.0", "search.tag.en.1", "search.tag.en.2", "search.tag.en.3", "search.tag.en.4"};
const char* kQuickTagLabelsZh[5] = {"search.tag.zh.0", "search.tag.zh.1", "search.tag.zh.2", "search.tag.zh.3", "search.tag.zh.4"};
}  // namespace

D2D1_COLOR_F UiRenderer::rgba(uint32_t rgb, float a) {
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        a
    );
}

bool UiRenderer::init(ID2D1Factory1* d2dFactory, ID2D1DeviceContext* dc) {
    shutdown();
    m_d2dFactory = d2dFactory;
    if (!d2dFactory || !dc) return false;

    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(m_dwrite.GetAddressOf()));
    if (FAILED(hr)) return false;

    auto mkFont = [&](float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                      DWRITE_PARAGRAPH_ALIGNMENT valign, bool wrap,
                      Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        m_dwrite->CreateTextFormat(L"Segoe UI", nullptr, weight,
                                   DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                   size, L"", &out);
        if (out) {
            out->SetTextAlignment(align);
            out->SetParagraphAlignment(valign);
            out->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            if (!wrap) out->SetTrimming(&trim, nullptr);
        }
    };

    mkFont(15.5f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_fontTitle);
    mkFont(13.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_fontBody);
    mkFont(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_fontBodyCenter);
    mkFont(11.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_fontSmall);
    mkFont(11.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_fontSmallCenter);
    mkFont(12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true, m_fontDesc);

    dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &m_brush);
    return (m_brush != nullptr);
}

void UiRenderer::shutdown() {
    m_minimapCacheValid = false;
    m_minimapCache.clear();
    m_minimapDrawPins.clear();
    m_minimapClipGeo.Reset();
    m_minimapClipRect = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
    m_brush.Reset();
    m_fontTitle.Reset();
    m_fontBody.Reset();
    m_fontBodyCenter.Reset();
    m_fontSmall.Reset();
    m_fontSmallCenter.Reset();
    m_fontDesc.Reset();
    m_dwrite.Reset();
    m_d2dFactory.Reset();
}

void UiRenderer::render(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                        const PlayerTelemetry& tel, float viewW, float viewH) {
    st.viewW = viewW;
    st.viewH = viewH;
    st.buttons.clear();
    st.visiblePins.clear();
    st.trackerRect = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);
    st.minimapRect = D2D1::RectF(0.0f, 0.0f, 0.0f, 0.0f);

    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));

    if (!tel.screenFadedOut) {
        // 1. Direct projection overlay onto the game's NATIVE world map!
        if (st.nativeMap.active) {
            if (st.cfg.overlayEnabled) {
                renderNativeMapPins(dc, st, icons, tel);
            }
            if (st.cfg.showMapBanner) {
                renderNativeMapBanner(dc, st);
            }
            if (st.cfg.showTracker && st.cfg.overlayEnabled) {
                renderCollectTracker(dc, st, icons);
            }
            if (st.cfg.cursorProbe > 0) {
                // Research: cyan = map centre, magenta = map manager +0x430 (pan target)
                auto mark = [&](double wx, double wy, uint32_t rgb, float r) {
                    float sx = 0.0f, sy = 0.0f;
                    if (!st.nativeMap.projectWorldToDip(wx, wy, st.viewW, st.viewH, sx, sy)) return;
                    m_brush->SetColor(rgba(rgb, 0.95f));
                    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy), r, r), m_brush.Get(), 2.0f);
                    dc->DrawLine(D2D1::Point2F(sx - r - 6.0f, sy), D2D1::Point2F(sx + r + 6.0f, sy), m_brush.Get(), 1.5f);
                    dc->DrawLine(D2D1::Point2F(sx, sy - r - 6.0f), D2D1::Point2F(sx, sy + r + 6.0f), m_brush.Get(), 1.5f);
                };
                mark(st.nativeMap.camCenterX, st.nativeMap.camCenterY, 0x38E8FF, 10.0f);
                mark(st.nativeMap.targetX, st.nativeMap.targetY, 0xFF2BD6, 6.0f);
            }
        } else if (!st.menuOpen && tel.valid) {
            if (st.cfg.overlayEnabled && st.cfg.minimapOverlay) {
                renderMinimapOverlay(dc, st, icons, tel, st.minimapSnap);
            }
            if (st.cfg.showNearbyHud) {
                renderNearbyHud(dc, st, icons, tel);
            }
        }

        // 2. Floating Walkthrough Detail Card (shown when hovering a pin on native map OR pinning from menu)
        if ((st.nativeMap.active && st.cfg.overlayEnabled && st.activeDetailMarker().valid()) ||
            (st.menuOpen && st.activeDetailMarker().valid())) {
            renderDetailCard(dc, st, icons, tel);
        }

        // 3. Compact Left-Side Control Menu (leaving the game's live native map visible beside it!)
        if (st.menuOpen) {
            m_minimapCacheValid = false;  // force fresh minimap query when menu closes after filter/setting edits
            renderControlMenu(dc, st, icons, tel);

            // Calibration frame for dragging & resizing the PNG minimap overlay to match the game HUD
            if (st.cfg.minimapOverlay) {
                const float mmL = st.cfg.minimapRectX * st.viewW;
                const float mmT = st.cfg.minimapRectY * st.viewH;
                const float mmW = st.cfg.minimapRectW * st.viewW;
                const float mmH = st.cfg.minimapRectH * st.viewH;
                st.minimapRect = D2D1::RectF(mmL, mmT, mmL + mmW, mmT + mmH);

                const D2D1_RECT_F handleR = D2D1::RectF(
                    st.minimapRect.right - 16.0f, st.minimapRect.bottom - 16.0f,
                    st.minimapRect.right, st.minimapRect.bottom
                );
                const bool outsideMenu = !ptIn(st.menuRect, st.mouseX, st.mouseY);
                const bool hoverHandle = outsideMenu && ptIn(handleR, st.mouseX, st.mouseY);
                const bool hoverBox = outsideMenu && ptIn(st.minimapRect, st.mouseX, st.mouseY);

                m_brush->SetColor(rgba(0x38E8FF, hoverBox ? 0.14f : 0.08f));
                dc->FillRectangle(st.minimapRect, m_brush.Get());
                m_brush->SetColor(rgba(hoverBox ? 0x7CF4FF : 0x38E8FF, hoverBox ? 0.95f : 0.80f));
                dc->DrawRectangle(st.minimapRect, m_brush.Get(), hoverBox ? 2.0f : 1.5f);

                // Subtle center crosshair to align with the player arrow on the in-game radar
                const float mcx = mmL + mmW * 0.5f;
                const float mcy = mmT + mmH * 0.5f;
                m_brush->SetColor(rgba(0x38E8FF, 0.55f));
                dc->DrawLine(D2D1::Point2F(mcx - 6.0f, mcy), D2D1::Point2F(mcx + 6.0f, mcy), m_brush.Get(), 1.0f);
                dc->DrawLine(D2D1::Point2F(mcx, mcy - 6.0f), D2D1::Point2F(mcx, mcy + 6.0f), m_brush.Get(), 1.0f);

                // Bottom-right 16x16 resize handle
                m_brush->SetColor(rgba(hoverHandle ? 0xFF4DA6 : 0x38E8FF, hoverHandle ? 0.90f : 0.45f));
                dc->FillRectangle(handleR, m_brush.Get());
                m_brush->SetColor(rgba(0xFFFFFF, 0.92f));
                dc->DrawLine(D2D1::Point2F(handleR.left + 4.0f, handleR.bottom - 3.0f),
                             D2D1::Point2F(handleR.right - 3.0f, handleR.top + 4.0f), m_brush.Get(), 1.2f);
                dc->DrawLine(D2D1::Point2F(handleR.left + 9.0f, handleR.bottom - 3.0f),
                             D2D1::Point2F(handleR.right - 3.0f, handleR.top + 9.0f), m_brush.Get(), 1.2f);

                // Short label strip along top edge of calibration frame
                const D2D1_RECT_F lblR = D2D1::RectF(mmL + 2.0f, mmT + 2.0f, std::max(mmL + 2.0f, mmL + mmW - 2.0f),
                                                     std::min(mmT + 20.0f, mmT + mmH - 2.0f));
                m_brush->SetColor(rgba(0x0B101C, 0.78f));
                dc->FillRectangle(lblR, m_brush.Get());
                std::wstring mmLbl = tr(st, "ui.minimap_png_overlay");
                m_brush->SetColor(rgba(0x38E8FF, 0.96f));
                dc->DrawText(mmLbl.c_str(), static_cast<UINT32>(mmLbl.size()), m_fontSmallCenter.Get(),
                             lblR, m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }

        // 4. Transient toast feedback
        if (st.toastTimer > 0.0 && !st.toastText.empty()) {
            renderToast(dc, st);
        }
    }

    dc->EndDraw();
}

void UiRenderer::renderMarkerIcon(ID2D1DeviceContext* dc, IconAtlasManager& icons, MapSource src,
                                  const Category* cat, float x, float y, float radius,
                                  bool collected, bool highlighted, float alpha) {
    float effAlpha = (collected ? 0.40f : 1.0f) * alpha;
    uint32_t col = cat ? cat->rgb : 0x38E8FF;

    if (highlighted) {
        m_brush->SetColor(rgba(0xFF4DA6, 0.34f * alpha));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius + 7.5f, radius + 7.5f), m_brush.Get());
        m_brush->SetColor(rgba(0x38E8FF, 0.96f * alpha));
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius + 4.2f, radius + 4.2f), m_brush.Get(), 2.2f);
    }

    ID2D1Bitmap* atlas = (src == MapSource::MapGenie) ? icons.mapgenieAtlas() : icons.gamerskyAtlas();
    if (atlas && cat && cat->iconRect.valid()) {
        m_brush->SetColor(rgba(0x0A0E17, 0.84f * effAlpha));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius + 1.6f, radius + 1.6f), m_brush.Get());
        m_brush->SetColor(rgba(col, 0.90f * effAlpha));
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius + 1.6f, radius + 1.6f), m_brush.Get(), 1.3f);

        D2D1_RECT_F srcR = D2D1::RectF(
            static_cast<float>(cat->iconRect.x),
            static_cast<float>(cat->iconRect.y),
            static_cast<float>(cat->iconRect.x + cat->iconRect.w),
            static_cast<float>(cat->iconRect.y + cat->iconRect.h)
        );
        float iconR = radius * 0.90f;
        D2D1_RECT_F dstR = D2D1::RectF(x - iconR, y - iconR, x + iconR, y + iconR);
        dc->DrawBitmap(atlas, dstR, effAlpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, srcR);
    } else {
        m_brush->SetColor(rgba(0x0A0E17, 0.88f * effAlpha));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius + 1.6f, radius + 1.6f), m_brush.Get());
        m_brush->SetColor(rgba(col, effAlpha));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius * 0.78f, radius * 0.78f), m_brush.Get());
    }

    if (collected) {
        float bx = x + radius * 0.72f;
        float by = y - radius * 0.72f;
        m_brush->SetColor(rgba(0x28D17C, 0.96f * alpha));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 4.4f, 4.4f), m_brush.Get());
        m_brush->SetColor(rgba(0xFFFFFF, 0.96f * alpha));
        dc->DrawLine(D2D1::Point2F(bx - 2.0f, by), D2D1::Point2F(bx - 0.3f, by + 1.7f), m_brush.Get(), 1.4f);
        dc->DrawLine(D2D1::Point2F(bx - 0.3f, by + 1.7f), D2D1::Point2F(bx + 2.3f, by - 1.7f), m_brush.Get(), 1.4f);
    }
}

void UiRenderer::renderNativeMapPins(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                                     const PlayerTelemetry& /*tel*/) {
    // Estimate live zoom density in pixels per 100 world meters to auto-scale icon sizes gracefully
    float p0x = 0, p0y = 0, p1x = 0, p1y = 0;
    float pxPer100m = 18.0f;
    if (st.nativeMap.projectWorldToDip(st.nativeMap.camCenterX, st.nativeMap.camCenterY, st.viewW, st.viewH, p0x, p0y) &&
        st.nativeMap.projectWorldToDip(st.nativeMap.camCenterX + 100.0, st.nativeMap.camCenterY, st.viewW, st.viewH, p1x, p1y)) {
        pxPer100m = std::hypot(p1x - p0x, p1y - p0y);
    }

    float baseR = std::clamp(7.5f + std::log2(std::max(1.0f, pxPer100m)) * 1.15f, 7.5f, 13.5f) * st.cfg.iconScale;
    float alpha = st.cfg.overlayOpacity * (st.nativeMap.inInterior ? 0.35f : 1.0f);

    // Safe margin so icons don't overlap the game's very top/bottom edge HUD bars unnecessarily
    const float margin = 24.0f;
    if (st.visiblePins.capacity() < 512) st.visiblePins.reserve(512);
    m_drawPins.clear();
    if (m_drawPins.capacity() < 512) m_drawPins.reserve(512);

    // Screen-space grid decimation prevents drawing dozens of stacked icons on the same pixel
    // when zoomed out. Each cell stores a 2-bit occupancy mask: bit 0 = uncollected pin present,
    // bit 1 = collected pin present (an uncollected pin takes priority over collected pins).
    const float cellSz = std::max(6.0f, baseR * 0.85f);
    const float invCell = 1.0f / cellSz;
    const int gridW = std::max(1, static_cast<int>((st.viewW + margin * 2.0f) * invCell) + 2);
    const int gridH = std::max(1, static_cast<int>((st.viewH + margin * 2.0f) * invCell) + 2);
    const size_t gridCount = static_cast<size_t>(gridW) * static_cast<size_t>(gridH);
    m_gridOcc.assign(gridCount, 0);

    auto projectDataset = [&](const Dataset& ds) {
        if (!ds.loaded) return;
        for (int i = 0; i < static_cast<int>(ds.markers.size()); ++i) {
            const auto& m = ds.markers[i];
            if (m.catIndex >= 0 && !ds.categories[m.catIndex].enabled) continue;
            bool coll = st.data.progress.isCollected(m.progressKey);
            if (st.cfg.hideCollected && coll) continue;

            double wx = 0, wy = 0;
            st.markerWorldPos(m, wx, wy);
            float sx = 0, sy = 0;
            if (!st.nativeMap.projectWorldToDip(wx, wy, st.viewW, st.viewH, sx, sy)) continue;
            if (sx < -margin || sx > st.viewW + margin || sy < -margin || sy > st.viewH + margin) continue;

            MarkerRef ref{ds.source, i};
            const bool isSpecial = (ref == st.hoveredMarker || ref == st.pinnedMarker);
            if (!isSpecial) {
                int gx = static_cast<int>((sx + margin) * invCell);
                int gy = static_cast<int>((sy + margin) * invCell);
                if (gx >= 0 && gx < gridW && gy >= 0 && gy < gridH) {
                    uint8_t& cell = m_gridOcc[static_cast<size_t>(gy) * static_cast<size_t>(gridW) + static_cast<size_t>(gx)];
                    const uint8_t bit = coll ? 2u : 1u;
                    // Skip if an uncollected pin already occupies this cell, or another collected pin does
                    if ((cell & 1u) != 0 || (coll && (cell & 2u) != 0)) continue;
                    cell |= bit;
                }
            }

            st.visiblePins.push_back({ref, sx, sy, coll});
            if (isSpecial) continue;  // draw highlighted on top later

            const Category* cat = (m.catIndex >= 0) ? &ds.categories[m.catIndex] : nullptr;
            m_drawPins.push_back({sx, sy, ds.source, cat, coll});
        }
    };

    if (st.cfg.source == MapSource::Gamersky || st.cfg.source == MapSource::Both) projectDataset(st.data.gamersky);
    if (st.cfg.source == MapSource::MapGenie || st.cfg.source == MapSource::Both) projectDataset(st.data.mapgenie);

    // 4-pass batched rendering: interleaving FillEllipse / DrawEllipse / DrawBitmap per marker
    // breaks Direct2D's GPU sprite batch on every pin. Grouping by primitive type and atlas
    // keeps hundreds of DrawBitmap calls in a single GPU batch.
    const float bgR = baseR + 1.6f;
    const float iconR = baseR * 0.90f;
    const float fallbackR = baseR * 0.78f;
    const bool drawRings = (m_drawPins.size() <= 350);
    const bool drawCheckmarks = (m_drawPins.size() <= 400);

    // Pass 1: Dark circular backdrops (single SetColor per alpha bucket)
    m_brush->SetColor(rgba(0x0A0E17, 0.84f * alpha));
    for (const auto& p : m_drawPins) {
        if (!p.collected) {
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(p.sx, p.sy), bgR, bgR), m_brush.Get());
        }
    }
    m_brush->SetColor(rgba(0x0A0E17, 0.84f * 0.40f * alpha));
    for (const auto& p : m_drawPins) {
        if (p.collected) {
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(p.sx, p.sy), bgR, bgR), m_brush.Get());
        }
    }

    // Pass 2: Colored outline rings (when zoomed in enough to see them clearly)
    if (drawRings) {
        for (const auto& p : m_drawPins) {
            ID2D1Bitmap* atlas = (p.src == MapSource::MapGenie) ? icons.mapgenieAtlas() : icons.gamerskyAtlas();
            if (atlas && p.cat && p.cat->iconRect.valid()) {
                float effAlpha = (p.collected ? 0.40f : 1.0f) * alpha;
                m_brush->SetColor(rgba(p.cat->rgb, 0.90f * effAlpha));
                dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(p.sx, p.sy), bgR, bgR), m_brush.Get(), 1.3f);
            }
        }
    }

    // Pass 3: Back-to-back DrawBitmap calls grouped by atlas so Direct2D batches them on GPU
    auto drawAtlasPass = [&](MapSource targetSrc, ID2D1Bitmap* atlas) {
        if (!atlas) return;
        for (const auto& p : m_drawPins) {
            if (p.src != targetSrc || !p.cat || !p.cat->iconRect.valid()) continue;
            float effAlpha = (p.collected ? 0.40f : 1.0f) * alpha;
            D2D1_RECT_F srcR = D2D1::RectF(
                static_cast<float>(p.cat->iconRect.x),
                static_cast<float>(p.cat->iconRect.y),
                static_cast<float>(p.cat->iconRect.x + p.cat->iconRect.w),
                static_cast<float>(p.cat->iconRect.y + p.cat->iconRect.h)
            );
            D2D1_RECT_F dstR = D2D1::RectF(p.sx - iconR, p.sy - iconR, p.sx + iconR, p.sy + iconR);
            dc->DrawBitmap(atlas, dstR, effAlpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, srcR);
        }
    };
    drawAtlasPass(MapSource::MapGenie, icons.mapgenieAtlas());
    drawAtlasPass(MapSource::Gamersky, icons.gamerskyAtlas());

    // Pass 4: Fallback dots for markers without an atlas icon + collected checkmarks
    for (const auto& p : m_drawPins) {
        ID2D1Bitmap* atlas = (p.src == MapSource::MapGenie) ? icons.mapgenieAtlas() : icons.gamerskyAtlas();
        if (!atlas || !p.cat || !p.cat->iconRect.valid()) {
            float effAlpha = (p.collected ? 0.40f : 1.0f) * alpha;
            uint32_t col = p.cat ? p.cat->rgb : 0x38E8FF;
            m_brush->SetColor(rgba(col, effAlpha));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(p.sx, p.sy), fallbackR, fallbackR), m_brush.Get());
        }
    }
    if (drawCheckmarks) {
        m_brush->SetColor(rgba(0x28D17C, 0.96f * alpha));
        for (const auto& p : m_drawPins) {
            if (!p.collected) continue;
            float bx = p.sx + baseR * 0.72f;
            float by = p.sy - baseR * 0.72f;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 4.4f, 4.4f), m_brush.Get());
        }
        m_brush->SetColor(rgba(0xFFFFFF, 0.96f * alpha));
        for (const auto& p : m_drawPins) {
            if (!p.collected) continue;
            float bx = p.sx + baseR * 0.72f;
            float by = p.sy - baseR * 0.72f;
            dc->DrawLine(D2D1::Point2F(bx - 2.0f, by), D2D1::Point2F(bx - 0.3f, by + 1.7f), m_brush.Get(), 1.4f);
            dc->DrawLine(D2D1::Point2F(bx - 0.3f, by + 1.7f), D2D1::Point2F(bx + 2.3f, by - 1.7f), m_brush.Get(), 1.4f);
        }
    }

    // Draw Hovered marker & tooltip on top
    if (st.hoveredMarker.valid() && st.hoveredMarker != st.pinnedMarker) {
        if (const Marker* m = st.data.getMarker(st.hoveredMarker)) {
            double wx = 0, wy = 0;
            st.markerWorldPos(*m, wx, wy);
            float sx = 0, sy = 0;
            if (st.nativeMap.projectWorldToDip(wx, wy, st.viewW, st.viewH, sx, sy)) {
                const Category* cat = st.data.getCategory(st.hoveredMarker);
                renderMarkerIcon(dc, icons, st.hoveredMarker.source, cat, sx, sy, baseR,
                                 st.data.progress.isCollected(m->progressKey), true, alpha);

                std::wstring tip = m->displayTitle();
                if (cat && !cat->displayName().empty()) {
                    tip = L"[" + cat->displayName() + L"] " + tip;
                }
                float w = std::clamp(static_cast<float>(tip.size()) * 11.5f + 22.0f, 110.0f, 360.0f);
                D2D1_RECT_F tr = D2D1::RectF(sx - w * 0.5f, sy - baseR - 34.0f, sx + w * 0.5f, sy - baseR - 10.0f);
                m_brush->SetColor(rgba(0x0B101C, 0.94f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(tr, 5.0f, 5.0f), m_brush.Get());
                m_brush->SetColor(rgba(0x38E8FF, 0.90f));
                dc->DrawRoundedRectangle(D2D1::RoundedRect(tr, 5.0f, 5.0f), m_brush.Get(), 1.1f);
                m_brush->SetColor(rgba(0xFFFFFF, 1.0f));
                dc->DrawText(tip.c_str(), static_cast<UINT32>(tip.size()), m_fontSmallCenter.Get(), tr, m_brush.Get());
            }
        }
    }

    // Draw Pinned / Searched marker with pulsing neon beacon (or edge pointer if currently off-screen!)
    if (st.pinnedMarker.valid()) {
        if (const Marker* m = st.data.getMarker(st.pinnedMarker)) {
            double wx = 0, wy = 0;
            st.markerWorldPos(*m, wx, wy);
            float sx = 0, sy = 0;
            if (st.nativeMap.projectWorldToDip(wx, wy, st.viewW, st.viewH, sx, sy)) {
                bool onScreen = (sx >= 16.0f && sx <= st.viewW - 16.0f && sy >= 16.0f && sy <= st.viewH - 16.0f);
                float pulse = 0.5f + 0.5f * static_cast<float>(std::sin(st.animTime * 5.0));
                if (onScreen) {
                    m_brush->SetColor(rgba(0xFF4DA6, 0.25f + 0.35f * pulse));
                    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy), baseR + 10.0f + pulse * 8.0f, baseR + 10.0f + pulse * 8.0f),
                                    m_brush.Get(), 2.2f);
                    const Category* cat = st.data.getCategory(st.pinnedMarker);
                    renderMarkerIcon(dc, icons, st.pinnedMarker.source, cat, sx, sy, baseR + 3.0f,
                                     st.data.progress.isCollected(m->progressKey), true, 1.0f);
                } else {
                    // Clamped directional edge indicator pointing toward off-screen pinned target
                    float ex = std::clamp(sx, 36.0f, st.viewW - 36.0f);
                    float ey = std::clamp(sy, 56.0f, st.viewH - 36.0f);
                    m_brush->SetColor(rgba(0xFF4DA6, 0.92f));
                    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ex, ey), 10.0f, 10.0f), m_brush.Get());
                    m_brush->SetColor(rgba(0xFFFFFF, 1.0f));
                    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(ex, ey), 10.0f + pulse * 4.0f, 10.0f + pulse * 4.0f), m_brush.Get(), 1.6f);
                }
            }
        }
    }
}

void UiRenderer::renderNativeMapBanner(ID2D1DeviceContext* dc, OverlayAppState& st) {
    int coll = 0, total = 0;
    st.data.totalsFor(st.cfg.source, coll, total);

    const wchar_t* srcLbl = (st.cfg.source == MapSource::MapGenie)
        ? L"MapGenie EN"
        : (st.cfg.source == MapSource::Both
            ? tr(st, "ui.gamersky_mapgenie")
            : tr(st, "ui.gamersky_zh"));

    wchar_t buf[256];
    const wchar_t* visibility = st.cfg.overlayEnabled
        ? tr(st, "ui.on")
        : tr(st, "ui.hidden");
    std::swprintf(buf, 256, tr(st, "ui.leonida_overlay_ls_ls_zu_d"),
                  srcLbl, visibility, st.visiblePins.size(), coll, total,
                  MapDataStore::utf8ToWide(st.cfg.menuKeyName).c_str(),
                  MapDataStore::utf8ToWide(st.cfg.overlayToggleKeyName).c_str(), st.cfg.syncDelayMs);

    float w = std::min(st.viewW - 60.0f, 820.0f);
    float x = (st.viewW - w) * 0.5f;
    float y = 14.0f;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + 30.0f);
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 15.0f, 15.0f);

    m_brush->SetColor(rgba(0x0A0F1A, 0.84f));
    dc->FillRoundedRectangle(rr, m_brush.Get());
    m_brush->SetColor(rgba(st.cfg.overlayEnabled ? 0x38E8FF : 0xFF6B6B, 0.72f));
    dc->DrawRoundedRectangle(rr, m_brush.Get(), 1.2f);
    m_brush->SetColor(rgba(0xE8F3FF, 0.96f));
    dc->DrawText(buf, static_cast<UINT32>(std::wcslen(buf)), m_fontSmallCenter.Get(), r, m_brush.Get());
}

void UiRenderer::drawPillButton(ID2D1DeviceContext* dc, OverlayAppState& st, int btnId,
                                const D2D1_RECT_F& r, const std::wstring& label,
                                bool active, bool hovered, uint32_t accentRgb) {
    if (st.menuOpen) st.buttons.push_back({btnId, r});
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 6.0f, 6.0f);
    if (active) {
        m_brush->SetColor(rgba(accentRgb, hovered ? 0.36f : 0.24f));
    } else {
        m_brush->SetColor(rgba(hovered ? 0x25324A : 0x161D2D, 0.92f));
    }
    dc->FillRoundedRectangle(rr, m_brush.Get());

    m_brush->SetColor(active ? rgba(accentRgb, 0.95f) : rgba(hovered ? 0x6E86B0 : 0x2B3850, 0.90f));
    dc->DrawRoundedRectangle(rr, m_brush.Get(), active ? 1.4f : 1.0f);

    m_brush->SetColor(active ? rgba(0xFFFFFF, 1.0f) : rgba(0xC8D6EA, 0.95f));
    dc->DrawText(label.c_str(), static_cast<UINT32>(label.size()), m_fontSmallCenter.Get(), r, m_brush.Get());
}

// The user's own filter presets, three to a row, then the button that keeps the current filters.
// Returns the top of what comes next.
float UiRenderer::renderUserPresets(ID2D1DeviceContext* dc, OverlayAppState& st, float x0, float x1, float y) {
    constexpr float kH = 25.0f, kGap = 4.0f;
    if (st.presetNaming) {
        const D2D1_RECT_F field = D2D1::RectF(x0, y, x1 - 2.0f * (28.0f + kGap), y + kH);
        st.buttons.push_back({BTN_USER_PRESET_NAME, field});
        m_brush->SetColor(rgba(0x161E2F, 0.96f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(field, 6.0f, 6.0f), m_brush.Get());
        m_brush->SetColor(rgba(0x38E8FF, 1.0f));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(field, 6.0f, 6.0f), m_brush.Get(), 1.5f);
        const std::wstring text = st.presetName.empty() ? L"|  " + std::wstring(tr(st, "ui.preset_name_hint")) : st.presetName + L"|";
        m_brush->SetColor(st.presetName.empty() ? rgba(0x7084A6, 0.95f) : rgba(0xFFFFFF, 1.0f));
        dc->DrawText(text.c_str(), static_cast<UINT32>(text.size()), m_fontSmall.Get(),
                     D2D1::RectF(field.left + 9.0f, field.top, field.right - 6.0f, field.bottom), m_brush.Get());
        const D2D1_RECT_F ok = D2D1::RectF(field.right + kGap, y, field.right + kGap + 28.0f, y + kH);
        drawPillButton(dc, st, BTN_USER_PRESET_OK, ok, L"✓", !st.presetName.empty(), ptIn(ok, st.mouseX, st.mouseY), 0x38D9A9);
        const D2D1_RECT_F cancel = D2D1::RectF(x1 - 28.0f, y, x1, y + kH);
        drawPillButton(dc, st, BTN_USER_PRESET_CANCEL, cancel, L"✕", false, ptIn(cancel, st.mouseX, st.mouseY), 0xFF5E7E);
        return y + kH + kGap;
    }

    const int count = static_cast<int>(std::min(st.data.presets.size(), MapDataStore::kMaxPresets));
    const float w = (x1 - x0 - 2.0f * kGap) / 3.0f;
    for (int i = 0; i <= count; ++i) {
        const float left = x0 + (i % 3) * (w + kGap);
        const float top = y + (i / 3) * (kH + kGap);
        if (i == count) {  // alone on its row, the button has room for its full text
            const bool wide = i % 3 == 0;
            const D2D1_RECT_F r = D2D1::RectF(left, top, wide ? x1 : left + w, top + kH);
            drawPillButton(dc, st, BTN_USER_PRESET_ADD, r, tr(st, wide ? "ui.preset_add_long" : "ui.preset_add"),
                           false, ptIn(r, st.mouseX, st.mouseY), 0x38E8FF);
            break;
        }
        const D2D1_RECT_F r = D2D1::RectF(left, top, left + w, top + kH);
        const bool hovered = ptIn(r, st.mouseX, st.mouseY);
        if (st.presetDeleteArmed == i) {
            drawPillButton(dc, st, BTN_USER_PRESET_DEL_0 + i, r, tr(st, "ui.preset_delete"), true, hovered, 0xFF5E7E);
            continue;
        }
        if (hovered) {  // pushed first: it takes the click over the preset below it
            const D2D1_RECT_F x = D2D1::RectF(r.right - 22.0f, top, r.right, top + kH);
            st.buttons.push_back({BTN_USER_PRESET_DEL_0 + i, x});
        }
        drawPillButton(dc, st, BTN_USER_PRESET_0 + i, r, L"", st.data.presetShown(i), hovered, 0xC070FF);
        const std::wstring& name = st.data.presets[i].name;
        m_brush->SetColor(rgba(0xE8F1FF, 1.0f));
        dc->DrawText(name.c_str(), static_cast<UINT32>(name.size()), m_fontSmallCenter.Get(),
                     D2D1::RectF(r.left + 5.0f, r.top, r.right - (hovered ? 22.0f : 5.0f), r.bottom), m_brush.Get());
        if (hovered) {
            const bool onX = st.mouseX >= r.right - 22.0f;
            m_brush->SetColor(rgba(onX ? 0xFF5E7E : 0x8FA5C8, 1.0f));
            dc->DrawText(L"✕", 1, m_fontSmallCenter.Get(), D2D1::RectF(r.right - 22.0f, r.top, r.right, r.bottom), m_brush.Get());
        }
    }
    return y + (count / 3 + 1) * (kH + kGap);
}

void UiRenderer::renderControlMenu(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                                   const PlayerTelemetry& tel) {
    float op = st.cfg.menuOpacity;
    float panelW = std::clamp(st.viewW * 0.21f, 330.0f, 395.0f);
    float marginX = 20.0f;
    float marginY = 54.0f;
    float menuBottom = st.viewH - 26.0f;
    if (st.cfg.minimapOverlay && !st.nativeMap.active) {
        const float mmLeft = st.cfg.minimapRectX * st.viewW;
        const float mmTop = st.cfg.minimapRectY * st.viewH;
        if (mmLeft < marginX + panelW + 8.0f && mmTop > marginY + 340.0f) {
            menuBottom = std::min(menuBottom, mmTop - 12.0f);
        }
    }
    st.menuRect = D2D1::RectF(marginX, marginY, marginX + panelW, menuBottom);

    D2D1_ROUNDED_RECT panelRR = D2D1::RoundedRect(st.menuRect, 12.0f, 12.0f);
    m_brush->SetColor(rgba(0x0B101C, 0.95f * op));
    dc->FillRoundedRectangle(panelRR, m_brush.Get());
    m_brush->SetColor(rgba(0x38E8FF, 0.78f));
    dc->DrawRoundedRectangle(panelRR, m_brush.Get(), 1.5f);

    float x0 = st.menuRect.left + 12.0f;
    float x1 = st.menuRect.right - 12.0f;
    float y = st.menuRect.top + 12.0f;

    // Header: Title, language selector and close button
    std::wstring titleStr = tr(st, "ui.leonida_overlay");
    m_brush->SetColor(rgba(0x38E8FF, 1.0f));
    dc->DrawText(titleStr.c_str(), static_cast<UINT32>(titleStr.size()), m_fontTitle.Get(),
                 D2D1::RectF(x0, y, x1 - 76.0f, y + 24.0f), m_brush.Get());

    D2D1_RECT_F langR = D2D1::RectF(x1 - 74.0f, y, x1 - 30.0f, y + 24.0f);
    drawPillButton(dc, st, BTN_LANG_TOGGLE, langR, languageShortLabel(st.texts).c_str(), true,
                   ptIn(langR, st.mouseX, st.mouseY), 0x38E8FF);

    D2D1_RECT_F closeR = D2D1::RectF(x1 - 26.0f, y, x1, y + 24.0f);
    drawPillButton(dc, st, BTN_CLOSE_MENU, closeR, L"✕", false, ptIn(closeR, st.mouseX, st.mouseY), 0xFF5E7E);
    y += 26.0f;

    // Live sync status subline
    std::wstring syncText = st.nativeMap.active
        ? tr(st, "ui.synced_to_native_map")
            + std::to_wstring(st.visiblePins.size())
            + tr(st, "ui.pins_visible")
        : tr(st, "ui.open_world_map_hint");
    m_brush->SetColor(st.nativeMap.active ? rgba(0x38D9A9, 0.96f) : rgba(0x9BB0CE, 0.90f));
    dc->DrawText(syncText.c_str(), static_cast<UINT32>(syncText.size()), m_fontSmall.Get(),
                 D2D1::RectF(x0, y, x1, y + 18.0f), m_brush.Get());
    y += 24.0f;

    // 3 Menu Tabs: Filters | Search | Settings
    float tabW = (x1 - x0 - 10.0f) / 3.0f;
    auto tabBtn = [&](int idx, int id, const std::wstring& lbl, MenuTab tab) {
        D2D1_RECT_F r = D2D1::RectF(x0 + idx * (tabW + 5.0f), y, x0 + idx * (tabW + 5.0f) + tabW, y + 28.0f);
        drawPillButton(dc, st, id, r, lbl, st.activeTab == tab, ptIn(r, st.mouseX, st.mouseY), 0xFF4DA6);
    };
    tabBtn(0, BTN_TAB_FILTERS,  tr(st, "ui.filters"), MenuTab::Filters);
    tabBtn(1, BTN_TAB_SEARCH,   tr(st, "ui.search"), MenuTab::Search);
    tabBtn(2, BTN_TAB_SETTINGS, tr(st, "ui.settings"), MenuTab::Settings);
    y += 36.0f;

    // Tab-specific top controls
    if (st.activeTab == MenuTab::Filters) {
        // Source selector row
        float sw = (x1 - x0 - 10.0f) / 3.0f;
        auto sbtn = [&](int idx, int id, const std::wstring& lbl, MapSource s, uint32_t acc) {
            D2D1_RECT_F r = D2D1::RectF(x0 + idx * (sw + 5.0f), y, x0 + idx * (sw + 5.0f) + sw, y + 26.0f);
            drawPillButton(dc, st, id, r, lbl, st.cfg.source == s, ptIn(r, st.mouseX, st.mouseY), acc);
        };
        sbtn(0, BTN_SRC_GAMERSKY, tr(st, "ui.gamersky"), MapSource::Gamersky, 0xFF4DA6);
        sbtn(1, BTN_SRC_MAPGENIE, L"MapGenie",                        MapSource::MapGenie, 0x38E8FF);
        sbtn(2, BTN_SRC_BOTH,     tr(st, "ui.merged"),  MapSource::Both,     0xC070FF);
        y += 32.0f;

        // Preset buttons row
        float pw = (x1 - x0 - 12.0f) / 4.0f;
        auto pbtn = [&](int idx, int id, const std::wstring& lbl, bool act, uint32_t acc) {
            D2D1_RECT_F r = D2D1::RectF(x0 + idx * (pw + 4.0f), y, x0 + idx * (pw + 4.0f) + pw, y + 25.0f);
            drawPillButton(dc, st, id, r, lbl, act, ptIn(r, st.mouseX, st.mouseY), acc);
        };
        pbtn(0, BTN_PRESET_CORE,    tr(st, "ui.core"), false, 0xFF4DA6);
        pbtn(1, BTN_PRESET_ALL,     tr(st, "ui.all"),     false, 0x38D9A9);
        pbtn(2, BTN_PRESET_NONE,    tr(st, "ui.none"),     false, 0xFF6B6B);
        pbtn(3, BTN_HIDE_COLLECTED, tr(st, "ui.unseen"), st.cfg.hideCollected, 0xFFAA3B);
        y += 29.0f;
        y = renderUserPresets(dc, st, x0, x1, y) + 3.0f;
    } else if (st.activeTab == MenuTab::Search) {
        // Search box
        D2D1_RECT_F sr = D2D1::RectF(x0, y, x1 - (st.searchW.empty() ? 0.0f : 28.0f), y + 30.0f);
        st.buttons.push_back({BTN_SEARCH_BOX, sr});
        m_brush->SetColor(rgba(0x161E2F, 0.96f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(sr, 6.0f, 6.0f), m_brush.Get());
        m_brush->SetColor(st.searchFocused ? rgba(0x38E8FF, 1.0f) : rgba(0x2F3F5E, 1.0f));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(sr, 6.0f, 6.0f), m_brush.Get(), st.searchFocused ? 1.5f : 1.0f);

        std::wstring disp = st.searchW.empty()
            ? (st.searchFocused ? L"|" : tr(st, "ui.search_markers_categories_or_click"))
            : (st.searchFocused ? (st.searchW + L"|") : st.searchW);
        m_brush->SetColor(st.searchW.empty() ? rgba(0x7084A6, 0.95f) : rgba(0xFFFFFF, 1.0f));
        dc->DrawText(disp.c_str(), static_cast<UINT32>(disp.size()), m_fontBody.Get(),
                     D2D1::RectF(sr.left + 9.0f, sr.top, sr.right - 8.0f, sr.bottom), m_brush.Get());
        if (!st.searchW.empty()) {
            D2D1_RECT_F clr = D2D1::RectF(x1 - 24.0f, y + 2.0f, x1, y + 28.0f);
            drawPillButton(dc, st, BTN_SEARCH_CLEAR, clr, L"✕", false, ptIn(clr, st.mouseX, st.mouseY), 0xFF5E7E);
        }
        y += 36.0f;

        // Quick tags row
        float tw = (x1 - x0 - 16.0f) / 5.0f;
        bool useEnTags = (st.cfg.source == MapSource::MapGenie) || (st.cfg.source == MapSource::Both && !st.cfg.isChinese());
        const wchar_t* const* tags = useEnTags ? kQuickTagsEn : kQuickTagsZh;
        const char* const* labelKeys = useEnTags ? kQuickTagLabelsEn : kQuickTagLabelsZh;
        for (int i = 0; i < 5; ++i) {
            D2D1_RECT_F r = D2D1::RectF(x0 + i * (tw + 4.0f), y, x0 + i * (tw + 4.0f) + tw, y + 24.0f);
            drawPillButton(dc, st, BTN_QUICK_TAG_0 + i, r, tr(st, labelKeys[i]), st.searchW == tags[i],
                           ptIn(r, st.mouseX, st.mouseY), 0x38E8FF);
        }
        y += 30.0f;
    }

    // Bottom footer hints inside menu panel
    float footerH = 44.0f;
    D2D1_RECT_F footR = D2D1::RectF(st.menuRect.left + 10.0f, st.menuRect.bottom - footerH,
                                    st.menuRect.right - 10.0f, st.menuRect.bottom - 6.0f);

    // Scrollable main list region
    st.rebuildMenuRows(tel);
    st.listRect = D2D1::RectF(st.menuRect.left + 6.0f, y, st.menuRect.right - 6.0f, footR.top - 6.0f);
    float listH = std::max(1.0f, st.listRect.bottom - st.listRect.top);
    float totalH = static_cast<float>(st.menuRows.size()) * kRowH;
    st.listMaxScroll = std::max(0.0f, totalH - listH);
    st.listScroll = std::clamp(st.listScroll, 0.0f, st.listMaxScroll);

    dc->PushAxisAlignedClip(st.listRect, D2D1_ANTIALIAS_MODE_ALIASED);

    int firstRow = std::max(0, static_cast<int>(st.listScroll / kRowH));
    int lastRow  = std::min(static_cast<int>(st.menuRows.size()) - 1,
                            static_cast<int>((st.listScroll + listH) / kRowH) + 1);

    for (int i = firstRow; i <= lastRow; ++i) {
        const auto& row = st.menuRows[i];
        float ry0 = st.listRect.top + i * kRowH - st.listScroll;
        D2D1_RECT_F rr = D2D1::RectF(st.listRect.left + 4.0f, ry0 + 1.0f,
                                     st.listRect.right - 8.0f, ry0 + kRowH - 2.0f);

        bool hovered = ptIn(rr, st.mouseX, st.mouseY) && ptIn(st.listRect, st.mouseX, st.mouseY);

        if (hovered) {
            m_brush->SetColor(rgba(0x1C2840, 0.94f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(rr, 5.0f, 5.0f), m_brush.Get());
        } else if (row.kind == MenuListRow::Kind::Group || row.kind == MenuListRow::Kind::SettingItem) {
            m_brush->SetColor(rgba(0x131B2C, 0.85f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(rr, 5.0f, 5.0f), m_brush.Get());
        }

        if (row.kind == MenuListRow::Kind::Group) {
            const auto& ds = st.data.datasetFor(row.source);
            const auto& g = ds.groups[row.groupIdx];
            int enabledCats = 0;
            for (int ci : g.categoryIndices) if (ds.categories[ci].enabled) ++enabledCats;

            m_brush->SetColor(rgba(g.rgb, 0.95f));
            dc->FillRectangle(D2D1::RectF(rr.left + 3.0f, rr.top + 5.0f, rr.left + 6.0f, rr.bottom - 5.0f), m_brush.Get());

            std::wstring label = (g.expanded ? L"▾ " : L"▸ ") + g.displayName();
            if (st.cfg.source == MapSource::Both) {
                label += (row.source == MapSource::Gamersky) ? tr(st, "ui.gs") : L" [MG]";
            }
            m_brush->SetColor(rgba(0xEDF5FF, 1.0f));
            dc->DrawText(label.c_str(), static_cast<UINT32>(label.size()), m_fontBody.Get(),
                         D2D1::RectF(rr.left + 12.0f, rr.top, rr.right - 68.0f, rr.bottom), m_brush.Get());

            wchar_t cnt[32];
            std::swprintf(cnt, 32, L"%d/%zu", enabledCats, g.categoryIndices.size());
            D2D1_RECT_F br = D2D1::RectF(rr.right - 58.0f, rr.top + 4.0f, rr.right - 6.0f, rr.bottom - 4.0f);
            m_brush->SetColor(enabledCats > 0 ? rgba(0x38E8FF, 0.26f) : rgba(0x192132, 0.90f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(br, 4.0f, 4.0f), m_brush.Get());
            m_brush->SetColor(enabledCats > 0 ? rgba(0x38E8FF, 1.0f) : rgba(0x6E80A0, 1.0f));
            dc->DrawText(cnt, static_cast<UINT32>(std::wcslen(cnt)), m_fontSmallCenter.Get(), br, m_brush.Get());
        } else if (row.kind == MenuListRow::Kind::Category) {
            const auto& ds = st.data.datasetFor(row.source);
            const auto& c = ds.categories[row.catIdx];
            D2D1_RECT_F cb = D2D1::RectF(rr.left + 16.0f, rr.top + 7.5f, rr.left + 29.0f, rr.top + 20.5f);
            if (c.enabled) {
                m_brush->SetColor(rgba(c.rgb, 0.95f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(cb, 3.0f, 3.0f), m_brush.Get());
                m_brush->SetColor(rgba(0x090D16, 1.0f));
                dc->DrawLine(D2D1::Point2F(cb.left + 2.5f, cb.top + 6.5f), D2D1::Point2F(cb.left + 5.2f, cb.top + 9.5f), m_brush.Get(), 1.8f);
                dc->DrawLine(D2D1::Point2F(cb.left + 5.2f, cb.top + 9.5f), D2D1::Point2F(cb.left + 10.2f, cb.top + 3.2f), m_brush.Get(), 1.8f);
            } else {
                m_brush->SetColor(rgba(0x475A7B, 0.90f));
                dc->DrawRoundedRectangle(D2D1::RoundedRect(cb, 3.0f, 3.0f), m_brush.Get(), 1.2f);
            }

            renderMarkerIcon(dc, icons, row.source, &c, rr.left + 44.0f, (rr.top + rr.bottom) * 0.5f,
                             8.0f, false, false, c.enabled ? 1.0f : 0.45f);
            m_brush->SetColor(c.enabled ? rgba(0xE8F1FF, 1.0f) : rgba(0x7C8CA8, 0.92f));
            const auto& categoryName = c.displayName();
            dc->DrawText(categoryName.c_str(), static_cast<UINT32>(categoryName.size()), m_fontSmall.Get(),
                         D2D1::RectF(rr.left + 58.0f, rr.top, rr.right - 58.0f, rr.bottom), m_brush.Get());

            wchar_t cnt[32];
            std::swprintf(cnt, 32, L"%d/%d", c.collectedCount, c.totalCount);
            m_brush->SetColor(c.collectedCount == c.totalCount && c.totalCount > 0 ? rgba(0x38D9A9, 1.0f) : rgba(0x8CA0C2, 0.92f));
            dc->DrawText(cnt, static_cast<UINT32>(std::wcslen(cnt)), m_fontSmallCenter.Get(),
                         D2D1::RectF(rr.right - 56.0f, rr.top, rr.right - 4.0f, rr.bottom), m_brush.Get());
        } else if (row.kind == MenuListRow::Kind::SearchResult) {
            if (const Marker* m = st.data.getMarker(row.markerRef)) {
                const Category* cat = st.data.getCategory(row.markerRef);
                bool coll = st.data.progress.isCollected(m->progressKey);
                renderMarkerIcon(dc, icons, row.source, cat, rr.left + 18.0f, (rr.top + rr.bottom) * 0.5f,
                                 8.0f, coll, row.markerRef == st.pinnedMarker);
                m_brush->SetColor(coll ? rgba(0x7D92A8, 0.85f) : rgba(0xFFFFFF, 1.0f));
                const auto& title = m->displayTitle();
                dc->DrawText(title.c_str(), static_cast<UINT32>(title.size()), m_fontSmall.Get(),
                             D2D1::RectF(rr.left + 32.0f, rr.top, rr.right - 58.0f, rr.bottom), m_brush.Get());
                if (tel.valid) {
                    double wx = 0, wy = 0;
                    st.markerWorldPos(*m, wx, wy);
                    std::wstring dstr = formatDist(distanceMeters(tel.wx, tel.wy, wx, wy));
                    m_brush->SetColor(rgba(0x38E8FF, 0.92f));
                    dc->DrawText(dstr.c_str(), static_cast<UINT32>(dstr.size()), m_fontSmallCenter.Get(),
                                 D2D1::RectF(rr.right - 58.0f, rr.top, rr.right - 4.0f, rr.bottom), m_brush.Get());
                }
            }
        } else if (row.kind == MenuListRow::Kind::SettingItem) {
            std::wstring name, val;
            bool on = false;
            int minusBtnId = BTN_NONE;
            int plusBtnId = BTN_NONE;
            wchar_t vbuf[64];
            switch (row.settingId) {
                case SET_UI_LANGUAGE:
                    name = tr(st, "ui.language"); on = true;
                    val = st.texts.displayName().c_str(); break;
                case SET_OVERLAY_ENABLED:
                    name = tr(st, "ui.native_map_marker_overlay");
                    on = st.cfg.overlayEnabled; val = on ? tr(st, "ui.on_2") : tr(st, "ui.off"); break;
                case SET_DETAIL_ON_HOVER:
                    name = tr(st, "ui.show_detail_card_on_hover");
                    on = st.cfg.showDetailOnHover; val = on ? tr(st, "ui.on_2") : tr(st, "ui.off"); break;
                case SET_HIDE_COLLECTED:
                    name = tr(st, "ui.hide_collected_markers");
                    on = st.cfg.hideCollected; val = on ? tr(st, "ui.on_2") : tr(st, "ui.off"); break;
                case SET_SHOW_BANNER:
                    name = tr(st, "ui.top_status_banner_on_map");
                    on = st.cfg.showMapBanner; val = on ? tr(st, "ui.on_2") : tr(st, "ui.off"); break;
                case SET_SHOW_TRACKER:
                    name = tr(st, "ui.collection_tracker_on_map");
                    on = st.cfg.showTracker; val = on ? tr(st, "ui.on_2") : tr(st, "ui.off"); break;
                case SET_GAME_SYNC:
                    name = tr(st, "ui.sync_collected_items_from_game");
                    on = st.cfg.gameSync; val = on ? tr(st, "ui.on_2") : tr(st, "ui.off"); break;
                case SET_MINIMAP_BLIPS:
                    name = tr(st, "ui.minimap_blips_nearest_uncollected");
                    on = st.cfg.minimapBlips > 0;
                    if (on) { std::swprintf(vbuf, 64, L"%d", st.cfg.minimapBlips); val = vbuf; }
                    else val = tr(st, "ui.off");
                    break;
                case SET_MINIMAP_OVERLAY:
                    name = tr(st, "ui.minimap_png_overlay");
                    on = st.cfg.minimapOverlay;
                    val = on ? tr(st, "ui.on_2") : tr(st, "ui.off");
                    break;
                case SET_MINIMAP_MAX_ICONS_PLUS:
                    name = tr(st, "ui.minimap_overlay_max_icons");
                    on = st.cfg.minimapOverlay;
                    minusBtnId = SET_MINIMAP_MAX_ICONS_MINUS;
                    plusBtnId = SET_MINIMAP_MAX_ICONS_PLUS;
                    std::swprintf(vbuf, 64, L"%d", st.cfg.minimapMaxIcons);
                    val = vbuf;
                    break;
                case SET_TRACKER_CORNER: {
                    name = tr(st, "ui.collection_tracker_position"); on = true;
                    const char* cornerKeys[] = {"tracker.corner.0", "tracker.corner.1", "tracker.corner.2", "tracker.corner.3"};
                    const int corner = std::clamp(st.cfg.trackerCorner, 0, 3);
                    val = (st.cfg.trackerX >= 0.0f && st.cfg.trackerY >= 0.0f)
                        ? tr(st, "ui.custom")
                        : tr(st, cornerKeys[corner]);
                    break;
                }
                case SET_SHOW_NEARBY_HUD:
                    name = tr(st, "ui.nearby_collectibles_hud");
                    on = st.cfg.showNearbyHud; val = on ? tr(st, "ui.on_2") : tr(st, "ui.off"); break;
                case SET_SYNC_DELAY_PLUS:
                    name = tr(st, "ui.motion_sync_delay");
                    on = (st.cfg.syncDelayMs != 0);
                    minusBtnId = SET_SYNC_DELAY_MINUS; plusBtnId = SET_SYNC_DELAY_PLUS;
                    std::swprintf(vbuf, 64, L"%dms", st.cfg.syncDelayMs); val = vbuf; break;
                case SET_ICON_SCALE:
                    name = tr(st, "ui.marker_icon_scale"); on = true;
                    std::swprintf(vbuf, 64, L"%.2fx", st.cfg.iconScale); val = vbuf; break;
                case SET_OVERLAY_OPACITY:
                    name = tr(st, "ui.marker_opacity"); on = true;
                    std::swprintf(vbuf, 64, L"%.0f%%", st.cfg.overlayOpacity * 100.0f); val = vbuf; break;
                case SET_OFFSET_X_PLUS:
                    name = tr(st, "ui.world_x_offset_10m"); on = (st.cfg.offsetWx != 0.0);
                    minusBtnId = SET_OFFSET_X_MINUS; plusBtnId = SET_OFFSET_X_PLUS;
                    std::swprintf(vbuf, 64, L"%+.0fm", st.cfg.offsetWx); val = vbuf; break;
                case SET_OFFSET_Y_PLUS:
                    name = tr(st, "ui.world_y_offset_10m"); on = (st.cfg.offsetWy != 0.0);
                    minusBtnId = SET_OFFSET_Y_MINUS; plusBtnId = SET_OFFSET_Y_PLUS;
                    std::swprintf(vbuf, 64, L"%+.0fm", st.cfg.offsetWy); val = vbuf; break;
                case SET_OFFSET_RESET:
                    name = tr(st, "ui.reset_offset_sync_delay");
                    on = false; val = tr(st, "ui.reset"); break;
                default: break;
            }

            if (minusBtnId != BTN_NONE && plusBtnId != BTN_NONE) {
                m_brush->SetColor(rgba(0xE8F2FF, 1.0f));
                dc->DrawText(name.c_str(), static_cast<UINT32>(name.size()), m_fontSmall.Get(),
                             D2D1::RectF(rr.left + 12.0f, rr.top, rr.right - 118.0f, rr.bottom), m_brush.Get());

                D2D1_RECT_F mr = D2D1::RectF(rr.right - 114.0f, rr.top + 3.0f, rr.right - 90.0f, rr.bottom - 3.0f);
                D2D1_RECT_F vr = D2D1::RectF(rr.right - 88.0f,  rr.top + 3.0f, rr.right - 32.0f, rr.bottom - 3.0f);
                D2D1_RECT_F pr = D2D1::RectF(rr.right - 30.0f,  rr.top + 3.0f, rr.right - 6.0f,  rr.bottom - 3.0f);
                bool rowVisible = (rr.top >= st.listRect.top - 1.0f && rr.bottom <= st.listRect.bottom + 1.0f);
                if (rowVisible) {
                    drawPillButton(dc, st, minusBtnId, mr, L"−", false, ptIn(mr, st.mouseX, st.mouseY), 0x38E8FF);
                    drawPillButton(dc, st, plusBtnId,  pr, L"+", false, ptIn(pr, st.mouseX, st.mouseY), 0x38E8FF);
                }
                m_brush->SetColor(on ? rgba(0x38D9A9, 0.24f) : rgba(0x1B2336, 0.92f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(vr, 4.0f, 4.0f), m_brush.Get());
                m_brush->SetColor(on ? rgba(0x38D9A9, 1.0f) : rgba(0x95A9C8, 1.0f));
                dc->DrawText(val.c_str(), static_cast<UINT32>(val.size()), m_fontSmallCenter.Get(), vr, m_brush.Get());
            } else {
                m_brush->SetColor(rgba(0xE8F2FF, 1.0f));
                dc->DrawText(name.c_str(), static_cast<UINT32>(name.size()), m_fontSmall.Get(),
                             D2D1::RectF(rr.left + 12.0f, rr.top, rr.right - 78.0f, rr.bottom), m_brush.Get());

                D2D1_RECT_F vr = D2D1::RectF(rr.right - 72.0f, rr.top + 4.0f, rr.right - 6.0f, rr.bottom - 4.0f);
                m_brush->SetColor(on ? rgba(0x38D9A9, 0.25f) : rgba(0x1B2336, 0.92f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(vr, 4.0f, 4.0f), m_brush.Get());
                m_brush->SetColor(on ? rgba(0x38D9A9, 1.0f) : rgba(0x95A9C8, 1.0f));
                dc->DrawText(val.c_str(), static_cast<UINT32>(val.size()), m_fontSmallCenter.Get(), vr, m_brush.Get());
            }
        }
    }

    // Scrollbar thumb
    if (st.listMaxScroll > 1.0f) {
        float thumbH = std::max(26.0f, listH * (listH / totalH));
        float thumbY = st.listRect.top + (st.listScroll / st.listMaxScroll) * (listH - thumbH);
        m_brush->SetColor(rgba(0x38E8FF, 0.45f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(
            D2D1::RectF(st.listRect.right - 5.0f, thumbY, st.listRect.right - 1.0f, thumbY + thumbH),
            2.0f, 2.0f), m_brush.Get());
    }
    dc->PopAxisAlignedClip();

    // Menu Footer: Keyboard & Mouse prompt summary
    m_brush->SetColor(rgba(0x24314A, 1.0f));
    dc->DrawLine(D2D1::Point2F(st.menuRect.left + 10.0f, footR.top),
                 D2D1::Point2F(st.menuRect.right - 10.0f, footR.top), m_brush.Get(), 1.0f);
    std::wstring footTxt = tr(st, "ui.click_map_to_return_tab_source");
    m_brush->SetColor(rgba(0x8FA5C8, 0.95f));
    dc->DrawText(footTxt.c_str(), static_cast<UINT32>(footTxt.size()), m_fontSmallCenter.Get(), footR, m_brush.Get());
}

void UiRenderer::renderDetailCard(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                                  const PlayerTelemetry& tel) {
    MarkerRef ref = st.activeDetailMarker();
    const Marker* m = st.data.getMarker(ref);
    if (!m) return;
    const Category* cat = st.data.getCategory(ref);
    bool coll = st.data.progress.isCollected(m->progressKey);
    bool isPinned = (ref == st.pinnedMarker);

    float cardW = std::clamp(st.viewW * 0.21f, 320.0f, 390.0f);
    float cardH = st.menuOpen ? 410.0f : 310.0f;
    st.detailRect = D2D1::RectF(st.viewW - cardW - 22.0f, 58.0f, st.viewW - 22.0f, 58.0f + cardH);
    // Keep the card beside the collection tracker instead of on top of it.
    const auto& tk = st.trackerRect;
    if (tk.right > tk.left && tk.left < st.detailRect.right && tk.right > st.detailRect.left &&
        tk.top < st.detailRect.bottom && tk.bottom > st.detailRect.top) {
        const float right = tk.left - 10.0f;
        st.detailRect.left = right - cardW;
        st.detailRect.right = right;
    }

    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(st.detailRect, 10.0f, 10.0f);
    m_brush->SetColor(rgba(0x0C1220, 0.94f));
    dc->FillRoundedRectangle(rr, m_brush.Get());
    m_brush->SetColor(rgba(cat ? cat->rgb : 0x38E8FF, 0.85f));
    dc->DrawRoundedRectangle(rr, m_brush.Get(), 1.4f);

    float x0 = st.detailRect.left + 14.0f;
    float x1 = st.detailRect.right - 14.0f;
    float y = st.detailRect.top + 14.0f;

    renderMarkerIcon(dc, icons, ref.source, cat, x0 + 13.0f, y + 16.0f, 12.5f, coll, false);

    std::wstring srcTag = (ref.source == MapSource::Gamersky) ? tr(st, "ui.gamersky_2") : L"MapGenie";
    if (isPinned) srcTag += tr(st, "ui.pinned");
    std::wstring catLine = srcTag + (cat ? (L"  ·  " + cat->displayName()) : L"");
    if (cat && cat->totalCount > 0) {
        catLine += L"  ·  " + std::to_wstring(cat->collectedCount) + L"/" + std::to_wstring(cat->totalCount);
    }
    m_brush->SetColor(rgba(cat ? cat->rgb : 0x38E8FF, 1.0f));
    dc->DrawText(catLine.c_str(), static_cast<UINT32>(catLine.size()), m_fontSmall.Get(),
                 D2D1::RectF(x0 + 34.0f, y, x1 - 28.0f, y + 16.0f), m_brush.Get());

    if (st.menuOpen && isPinned) {
        D2D1_RECT_F cr = D2D1::RectF(x1 - 24.0f, y - 2.0f, x1, y + 20.0f);
        drawPillButton(dc, st, BTN_DETAIL_UNPIN, cr, L"✕", false, ptIn(cr, st.mouseX, st.mouseY), 0xFF5E7E);
    }

    m_brush->SetColor(rgba(0xFFFFFF, 1.0f));
    const auto& title = m->displayTitle();
    dc->DrawText(title.c_str(), static_cast<UINT32>(title.size()), m_fontTitle.Get(),
                 D2D1::RectF(x0 + 34.0f, y + 16.0f, x1 - 24.0f, y + 38.0f), m_brush.Get());
    y += 44.0f;

    double wx = 0, wy = 0;
    st.markerWorldPos(*m, wx, wy);
    wchar_t meta[128];
    const wchar_t* status = coll ? tr(st, "ui.collected")
                                 : tr(st, "ui.uncollected");
    if (tel.valid) {
        std::swprintf(meta, 128, tr(st, "ui.coords_0f_0f_dist_ls_ls"),
                      wx, wy, formatDist(distanceMeters(tel.wx, tel.wy, wx, wy)).c_str(), status);
    } else {
        std::swprintf(meta, 128, tr(st, "ui.coords_0f_0f_ls"), wx, wy, status);
    }
    m_brush->SetColor(coll ? rgba(0x38D9A9, 0.96f) : rgba(0x95B2D6, 0.95f));
    dc->DrawText(meta, static_cast<UINT32>(std::wcslen(meta)), m_fontSmall.Get(),
                 D2D1::RectF(x0, y, x1, y + 18.0f), m_brush.Get());
    y += 22.0f;

    m_brush->SetColor(rgba(0x24314A, 1.0f));
    dc->DrawLine(D2D1::Point2F(x0, y), D2D1::Point2F(x1, y), m_brush.Get(), 1.0f);
    y += 8.0f;

    float bottomReserved = st.menuOpen ? 76.0f : 34.0f;
    D2D1_RECT_F descClip = D2D1::RectF(x0, y, x1, st.detailRect.bottom - bottomReserved - 8.0f);
    dc->PushAxisAlignedClip(descClip, D2D1_ANTIALIAS_MODE_ALIASED);
    const auto& description = m->displayDescription();
    std::wstring body = description.empty()
        ? tr(st, "ui.no_extra_guide_text_for_this")
        : description;
    m_brush->SetColor(description.empty() ? rgba(0x7083A3, 0.90f) : rgba(0xDCE8F8, 0.96f));
    dc->DrawText(body.c_str(), static_cast<UINT32>(body.size()), m_fontDesc.Get(),
                 D2D1::RectF(descClip.left, descClip.top - st.detailScroll, descClip.right, descClip.top - st.detailScroll + 1200.0f),
                 m_brush.Get());
    dc->PopAxisAlignedClip();

    if (st.menuOpen) {
        float by1 = st.detailRect.bottom - bottomReserved;
        float halfW = (x1 - x0 - 8.0f) * 0.5f;
        D2D1_RECT_F collR = D2D1::RectF(x0, by1, x0 + halfW, by1 + 32.0f);
        D2D1_RECT_F tpR   = D2D1::RectF(x0 + halfW + 8.0f, by1, x1, by1 + 32.0f);
        drawPillButton(dc, st, BTN_DETAIL_COLLECT, collR,
                       coll ? tr(st, "ui.collected_c")
                            : tr(st, "ui.mark_collected_c"),
                       coll, ptIn(collR, st.mouseX, st.mouseY), 0x38D9A9);
        drawPillButton(dc, st, BTN_DETAIL_TELEPORT, tpR,
                       tr(st, "ui.teleport_here_g"),
                       true, ptIn(tpR, st.mouseX, st.mouseY), 0xFF4DA6);

        float by2 = by1 + 38.0f;
        D2D1_RECT_F calR = D2D1::RectF(x0, by2, x1, by2 + 26.0f);
        drawPillButton(dc, st, BTN_DETAIL_ALIGN_PLAYER, calR,
                       tr(st, "ui.calibrate_align_this_pin_to_player"),
                       false, ptIn(calR, st.mouseX, st.mouseY), 0xFFAA3B);
    } else {
        // Non-intrusive quick shortcut hint bar while hovering over native game map
        D2D1_RECT_F hr = D2D1::RectF(x0, st.detailRect.bottom - 30.0f, x1, st.detailRect.bottom - 6.0f);
        m_brush->SetColor(rgba(0x162033, 0.90f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(hr, 5.0f, 5.0f), m_brush.Get());
        wchar_t qh[128];
        std::swprintf(qh, 128, tr(st, "ui.ls_toggle_collected_ls_teleport"),
                      MapDataStore::utf8ToWide(st.cfg.quickCollectKeyName).c_str(),
                      MapDataStore::utf8ToWide(st.cfg.quickTeleportKeyName).c_str());
        m_brush->SetColor(rgba(0x38E8FF, 0.96f));
        dc->DrawText(qh, static_cast<UINT32>(std::wcslen(qh)), m_fontSmallCenter.Get(), hr, m_brush.Get());
    }
}

void UiRenderer::renderCollectTracker(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons) {
    std::vector<MapDataStore::TrackerEntry> entries;
    int coll = 0, total = 0;
    st.data.trackerEntries(st.cfg.source, entries, coll, total);
    if (entries.empty()) return;

    const float rowH = 24.0f;
    const float headerH = 46.0f;
    const float w = 292.0f;
    const int corner = std::clamp(st.cfg.trackerCorner, 0, 3);
    // Top right sits below the game's two money lines (cash and bank).
    const float topY = (corner == 1) ? 200.0f : 58.0f;
    const float bottomMargin = 64.0f;
    const float maxH = std::max(headerH + rowH, st.viewH - 58.0f - 120.0f);
    int maxRows = std::clamp(static_cast<int>((maxH - headerH - 8.0f) / rowH), 1, 12);
    const int count = static_cast<int>(entries.size());
    const bool overflow = count > maxRows;
    const int shown = overflow ? maxRows - 1 : count;
    const float h = headerH + static_cast<float>(shown + (overflow ? 1 : 0)) * rowH + 8.0f;

    float x = (corner == 1 || corner == 3) ? st.viewW - w - 22.0f : 22.0f;
    float y = (corner >= 2) ? std::max(topY, st.viewH - h - bottomMargin) : topY;
    if (st.cfg.trackerX >= 0.0f && st.cfg.trackerY >= 0.0f) {
        // Dragged with the mouse: keep the whole panel inside the view.
        x = std::clamp(st.cfg.trackerX, 0.0f, std::max(0.0f, st.viewW - w));
        y = std::clamp(st.cfg.trackerY, 0.0f, std::max(0.0f, st.viewH - h));
    }
    D2D1_RECT_F panel = D2D1::RectF(x, y, x + w, y + h);
    st.trackerRect = panel;
    const bool grabbable = st.menuOpen && ptIn(panel, st.mouseX, st.mouseY) && !ptIn(st.menuRect, st.mouseX, st.mouseY);
    D2D1_ROUNDED_RECT prr = D2D1::RoundedRect(panel, 10.0f, 10.0f);
    m_brush->SetColor(rgba(0x0C1220, 0.90f));
    dc->FillRoundedRectangle(prr, m_brush.Get());
    m_brush->SetColor(grabbable ? rgba(0xFF4DA6, 0.95f) : rgba(0x38E8FF, 0.70f));
    dc->DrawRoundedRectangle(prr, m_brush.Get(), grabbable ? 2.0f : 1.2f);

    const float x0 = panel.left + 12.0f;
    const float x1 = panel.right - 12.0f;
    const float valueW = 104.0f;

    std::wstring title = st.menuOpen
        ? tr(st, "ui.tracker_drag_to_move")
        : tr(st, "ui.collection_tracker");
    m_brush->SetColor(rgba(0x38E8FF, 1.0f));
    dc->DrawText(title.c_str(), static_cast<UINT32>(title.size()), m_fontSmallCenter.Get(),
                 D2D1::RectF(x0, panel.top + 6.0f, x1, panel.top + 22.0f), m_brush.Get());

    wchar_t buf[96];
    std::swprintf(buf, 96, tr(st, "ui.d_left_d_d_collected"), total - coll, coll, total);
    m_brush->SetColor(rgba(0xFFFFFF, 1.0f));
    dc->DrawText(buf, static_cast<UINT32>(std::wcslen(buf)), m_fontBodyCenter.Get(),
                 D2D1::RectF(x0, panel.top + 22.0f, x1, panel.top + 40.0f), m_brush.Get());
    m_brush->SetColor(rgba(0x24314A, 1.0f));
    dc->DrawLine(D2D1::Point2F(x0, panel.top + headerH - 2.0f), D2D1::Point2F(x1, panel.top + headerH - 2.0f),
                 m_brush.Get(), 1.0f);

    float ry = panel.top + headerH;
    for (int i = 0; i < shown; ++i, ry += rowH) {
        const auto& ds = st.data.datasetFor(entries[i].source);
        const auto& c = ds.categories[entries[i].catIdx];
        const auto& g = ds.groups[entries[i].groupIdx];
        const int collected = entries[i].collected;
        const int totalCount = entries[i].total;
        const int left = std::max(0, totalCount - collected);
        const bool done = (left == 0);

        renderMarkerIcon(dc, icons, entries[i].source, &c, x0 + 8.0f, ry + rowH * 0.5f - 1.0f, 7.0f,
                         false, false, done ? 0.45f : 1.0f);

        const auto& name = g.displayName();
        m_brush->SetColor(done ? rgba(0x7C8CA8, 0.92f) : rgba(0xE8F1FF, 1.0f));
        dc->DrawText(name.c_str(), static_cast<UINT32>(name.size()), m_fontSmall.Get(),
                     D2D1::RectF(x0 + 22.0f, ry, x1 - valueW - 4.0f, ry + rowH - 4.0f), m_brush.Get(),
                     D2D1_DRAW_TEXT_OPTIONS_CLIP);

        if (done) {
            std::swprintf(buf, 96, L"✓ %d/%d", collected, totalCount);
        } else {
            std::swprintf(buf, 96, tr(st, "ui.d_left_d_d"),
                          left, collected, totalCount);
        }
        m_brush->SetColor(done ? rgba(0x38D9A9, 1.0f) : rgba(0xFFD166, 1.0f));
        dc->DrawText(buf, static_cast<UINT32>(std::wcslen(buf)), m_fontSmallCenter.Get(),
                     D2D1::RectF(x1 - valueW, ry, x1, ry + rowH - 4.0f), m_brush.Get(),
                     D2D1_DRAW_TEXT_OPTIONS_CLIP);

        // Thin per-category progress bar
        const float barY = ry + rowH - 4.0f;
        m_brush->SetColor(rgba(0x1B2336, 0.95f));
        dc->FillRectangle(D2D1::RectF(x0 + 22.0f, barY, x1, barY + 2.0f), m_brush.Get());
        const float frac = static_cast<float>(collected) / static_cast<float>(totalCount);
        if (frac > 0.0f) {
            m_brush->SetColor(rgba(done ? 0x38D9A9 : g.rgb, 0.95f));
            dc->FillRectangle(D2D1::RectF(x0 + 22.0f, barY, x0 + 22.0f + (x1 - x0 - 22.0f) * std::min(1.0f, frac),
                                          barY + 2.0f), m_brush.Get());
        }
    }

    if (overflow) {
        std::swprintf(buf, 96, tr(st, "ui.d_more_groups_see_filters"), count - shown);
        m_brush->SetColor(rgba(0x8FA5C8, 0.95f));
        dc->DrawText(buf, static_cast<UINT32>(std::wcslen(buf)), m_fontSmallCenter.Get(),
                     D2D1::RectF(x0, ry, x1, ry + rowH - 2.0f), m_brush.Get());
    }
}

void UiRenderer::renderMinimapOverlay(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                                      const PlayerTelemetry& tel, const MinimapSnapshot& minimapSnap) {
    const float mmW = st.cfg.minimapRectW * st.viewW;
    const float mmH = st.cfg.minimapRectH * st.viewH;
    if (mmW < 16.0f || mmH < 16.0f) return;

    const float mmX = st.cfg.minimapRectX * st.viewW;
    const float mmY = st.cfg.minimapRectY * st.viewH;
    const float mmR = mmX + mmW;
    const float mmB = mmY + mmH;

    const double speedFactor = std::clamp(1.0 + static_cast<double>(tel.speedMs) / 35.0, 1.0, 1.75);
    const double effectiveRange = std::max(40.0, static_cast<double>(st.cfg.minimapOverlayRange) * speedFactor);
    const size_t maxDrawIcons = static_cast<size_t>(std::clamp(st.cfg.minimapMaxIcons, 5, 40));

    // Refresh nearest uncollected markers at ~10 Hz, when player moves > 5m, or when filter/progress/config changes
    const auto now = std::chrono::steady_clock::now();
    const double elapsedSec = m_minimapCacheValid
        ? std::chrono::duration<double>(now - m_minimapCacheTime).count()
        : 1.0;
    const double movedMeters = m_minimapCacheValid
        ? std::hypot(tel.wx - m_minimapCacheWx, tel.wy - m_minimapCacheWy)
        : 1e9;
    const size_t collectedCount = st.data.progress.collected.size();
    const bool needRefresh = !m_minimapCacheValid ||
                             elapsedSec >= 0.10 ||
                             movedMeters > 5.0 ||
                             m_minimapCacheSource != st.cfg.source ||
                             m_minimapCacheRange != st.cfg.minimapOverlayRange ||
                             m_minimapCacheMaxIcons != st.cfg.minimapMaxIcons ||
                             m_minimapCacheCollected != collectedCount;
    if (needRefresh) {
        const double queryRange = std::max({350.0, effectiveRange * 1.25,
                                            static_cast<double>(st.cfg.minimapOverlayRange) * 1.75});
        const size_t queryLimit = std::min<size_t>(40, std::max<size_t>(maxDrawIcons * 2, 24));
        st.data.nearestUncollected(st.cfg.source, tel.wx - st.cfg.offsetWx, tel.wy - st.cfg.offsetWy,
                                   queryRange, queryLimit, m_minimapCache);
        m_minimapCacheTime = now;
        m_minimapCacheValid = true;
        m_minimapCacheWx = tel.wx;
        m_minimapCacheWy = tel.wy;
        m_minimapCacheSource = st.cfg.source;
        m_minimapCacheRange = st.cfg.minimapOverlayRange;
        m_minimapCacheMaxIcons = st.cfg.minimapMaxIcons;
        m_minimapCacheCollected = collectedCount;
    }

    if (m_minimapCache.empty()) return;

    const float baseR = std::clamp(11.0f * st.cfg.minimapIconScale, 6.0f, 18.0f);
    const float bgR = baseR + 1.5f;
    const float iconR = baseR * 0.90f;
    const float fallbackR = baseR * 0.78f;
    const float alpha = std::clamp(st.cfg.overlayOpacity, 0.25f, 1.0f);
    const float pad = 2.0f;

    m_minimapDrawPins.clear();
    m_minimapDrawPins.reserve(std::min(m_minimapCache.size(), maxDrawIcons));

    if (minimapSnap.active) {
        // Primary path: live 3D minimap grcViewport projection
        const double wz = std::isfinite(tel.wz)
            ? minimapSnap.projZ(tel.wz)
            : static_cast<double>(minimapSnap.zPlane);
        const auto& c = minimapSnap.fullComposite.c;
        const float zf = static_cast<float>(wz);
        const float playerCw = c[0][3] * static_cast<float>(tel.wx) +
                               c[1][3] * static_cast<float>(tel.wy) +
                               c[2][3] * zf + c[3][3];
        const bool validPlayerCw = std::isfinite(playerCw) && playerCw > 1e-4f;

        for (const auto& n : m_minimapCache) {
            if (m_minimapDrawPins.size() >= maxDrawIcons) break;

            const double wx = n.wx + st.cfg.offsetWx;
            const double wy = n.wy + st.cfg.offsetWy;
            float nx = 0.0f, ny = 0.0f;
            if (!minimapSnap.projectWorldToNorm(wx, wy, wz, nx, ny)) continue;

            const float sx = minimapSnap.screenSpace ? (nx * st.viewW) : (mmX + nx * mmW);
            const float sy = minimapSnap.screenSpace ? (ny * st.viewH) : (mmY + ny * mmH);
            if (sx < mmX + pad || sx > mmR - pad || sy < mmY + pad || sy > mmB - pad) {
                continue;
            }

            const float cw = c[0][3] * static_cast<float>(wx) +
                             c[1][3] * static_cast<float>(wy) +
                             c[2][3] * zf + c[3][3];
            float depthScale = 1.0f;
            if (validPlayerCw && std::isfinite(cw) && cw > 1e-4f) {
                depthScale = std::clamp(std::sqrt(playerCw / cw), 0.68f, 1.08f);
            }
            const float depthAlpha = alpha * std::clamp(0.62f + 0.38f * depthScale, 0.58f, 1.0f);

            const MapSource src = n.category
                ? n.category->source
                : (st.cfg.source == MapSource::MapGenie ? MapSource::MapGenie : MapSource::Gamersky);
            m_minimapDrawPins.push_back({sx, sy, cw, depthScale, depthAlpha, src, n.category});
        }
    } else {
        // Fallback path when grcViewport is unavailable: analytical 3D perspective camera
        // (~48 deg pitch downward, 45 deg vertical FOV, player arrow anchored at normalized
        // Y = 0.78 => ndcY = -0.56). Uses smoothed gameplay camera heading + speed zoom.
        constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
        double cosH = 1.0;
        double sinH = 0.0;
        if (tel.headingValid) {
            const double h = static_cast<double>(tel.camHeadingDeg) * kDegToRad;
            cosH = std::cos(h);
            sinH = std::sin(h);
        }

        const double pitchRad = 48.0 * kDegToRad;
        const double sinP = std::sin(pitchRad);
        const double cosP = std::cos(pitchRad);
        const double tanHalfFovY = std::tan(22.5 * kDegToRad);  // 45 deg vertical FOV
        const double aspect = std::max(0.25, static_cast<double>(mmW) / static_cast<double>(mmH));
        const double halfWidthMeters = std::max(40.0, effectiveRange * 0.65);

        // Anchor player (r=0, f=0, z=0) at normalized Y = 0.78 => ndcY = 1 - 2*0.78 = -0.56
        constexpr double kPlayerNdcY = -0.56;
        const double zcPlayer = halfWidthMeters / (tanHalfFovY * aspect);
        const double ycPlayer = kPlayerNdcY * zcPlayer * tanHalfFovY;
        const double camY = -ycPlayer * sinP - zcPlayer * cosP;
        const double camZ = -ycPlayer * cosP + zcPlayer * sinP;

        for (const auto& n : m_minimapCache) {
            if (m_minimapDrawPins.size() >= maxDrawIcons) break;

            const double dx = (n.wx + st.cfg.offsetWx) - tel.wx;
            const double dy = (n.wy + st.cfg.offsetWy) - tel.wy;
            const double localRight = dx * cosH + dy * sinH;
            const double localForward = -dx * sinH + dy * cosH;

            const double relF = localForward - camY;
            const double zc = relF * cosP + camZ * sinP;
            if (zc <= 1.0) continue;
            const double yc = relF * sinP - camZ * cosP;

            const double ndcX = localRight / (zc * tanHalfFovY * aspect);
            const double ndcY = yc / (zc * tanHalfFovY);
            const float sx = mmX + static_cast<float>(0.5 + 0.5 * ndcX) * mmW;
            const float sy = mmY + static_cast<float>(0.5 - 0.5 * ndcY) * mmH;
            if (sx < mmX + pad || sx > mmR - pad || sy < mmY + pad || sy > mmB - pad) {
                continue;
            }

            const MapSource src = n.category
                ? n.category->source
                : (st.cfg.source == MapSource::MapGenie ? MapSource::MapGenie : MapSource::Gamersky);
            m_minimapDrawPins.push_back({sx, sy, static_cast<float>(zc), 1.0f, alpha, src, n.category});
        }
    }

    if (m_minimapDrawPins.empty()) return;

    // Painter's order: draw farthest icons first so closer icons cleanly overlap them
    std::sort(m_minimapDrawPins.begin(), m_minimapDrawPins.end(),
              [](const MinimapDrawPin& a, const MinimapDrawPin& b) { return a.cw > b.cw; });

    const D2D1_RECT_F mmRect = D2D1::RectF(mmX, mmY, mmR, mmB);
    const float cornerR = std::clamp(mmH * 0.055f, 6.0f, 14.0f);
    const bool clipRectChanged = !m_minimapClipGeo ||
                                 m_minimapClipRect.left != mmRect.left ||
                                 m_minimapClipRect.top != mmRect.top ||
                                 m_minimapClipRect.right != mmRect.right ||
                                 m_minimapClipRect.bottom != mmRect.bottom;
    if (clipRectChanged) {
        m_minimapClipGeo.Reset();
        Microsoft::WRL::ComPtr<ID2D1Factory> factory;
        dc->GetFactory(&factory);
        if (factory) {
            const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(mmRect, cornerR, cornerR);
            if (SUCCEEDED(factory->CreateRoundedRectangleGeometry(rr, &m_minimapClipGeo))) {
                m_minimapClipRect = mmRect;
            }
        }
    }

    const bool useRoundedClip = (m_minimapClipGeo != nullptr);
    if (useRoundedClip) {
        dc->PushLayer(D2D1::LayerParameters(mmRect, m_minimapClipGeo.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE), nullptr);
    } else {
        dc->PushAxisAlignedClip(mmRect, D2D1_ANTIALIAS_MODE_ALIASED);
    }

    // Pass 1: Subtle dark circular halo for readability over roads/buildings
    for (const auto& p : m_minimapDrawPins) {
        const float r = bgR * p.scale;
        m_brush->SetColor(rgba(0x0A0E17, 0.80f * p.alpha));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(p.sx, p.sy), r, r), m_brush.Get());
    }

    // Pass 2: Colored outline rings matching world map pins
    for (const auto& p : m_minimapDrawPins) {
        ID2D1Bitmap* atlas = (p.src == MapSource::MapGenie) ? icons.mapgenieAtlas() : icons.gamerskyAtlas();
        if (atlas && p.cat && p.cat->iconRect.valid()) {
            const float r = bgR * p.scale;
            m_brush->SetColor(rgba(p.cat->rgb, 0.90f * p.alpha));
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(p.sx, p.sy), r, r), m_brush.Get(), 1.1f);
        }
    }

    // Pass 3: Back-to-back DrawBitmap calls grouped by atlas so Direct2D batches them on GPU
    auto drawAtlasPass = [&](MapSource targetSrc, ID2D1Bitmap* atlas) {
        if (!atlas) return;
        for (const auto& p : m_minimapDrawPins) {
            if (p.src != targetSrc || !p.cat || !p.cat->iconRect.valid()) continue;
            const float r = iconR * p.scale;
            const D2D1_RECT_F srcR = D2D1::RectF(
                static_cast<float>(p.cat->iconRect.x),
                static_cast<float>(p.cat->iconRect.y),
                static_cast<float>(p.cat->iconRect.x + p.cat->iconRect.w),
                static_cast<float>(p.cat->iconRect.y + p.cat->iconRect.h)
            );
            const D2D1_RECT_F dstR = D2D1::RectF(p.sx - r, p.sy - r, p.sx + r, p.sy + r);
            dc->DrawBitmap(atlas, dstR, p.alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, srcR);
        }
    };
    drawAtlasPass(MapSource::MapGenie, icons.mapgenieAtlas());
    drawAtlasPass(MapSource::Gamersky, icons.gamerskyAtlas());

    // Pass 4: Fallback dots for markers without a valid atlas icon
    for (const auto& p : m_minimapDrawPins) {
        ID2D1Bitmap* atlas = (p.src == MapSource::MapGenie) ? icons.mapgenieAtlas() : icons.gamerskyAtlas();
        if (!atlas || !p.cat || !p.cat->iconRect.valid()) {
            const float r = fallbackR * p.scale;
            const uint32_t col = p.cat ? p.cat->rgb : 0x38E8FF;
            m_brush->SetColor(rgba(col, p.alpha));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(p.sx, p.sy), r, r), m_brush.Get());
        }
    }

    if (useRoundedClip) {
        dc->PopLayer();
    } else {
        dc->PopAxisAlignedClip();
    }
}

void UiRenderer::renderNearbyHud(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                                 const PlayerTelemetry& tel) {
    struct NearItem {
        MarkerRef ref;
        double dist;
        double dx, dy;
    };
    std::vector<NearItem> nearItems;
    nearItems.reserve(64);

    auto scanDs = [&](const Dataset& ds) {
        if (!ds.loaded) return;
        for (int i = 0; i < static_cast<int>(ds.markers.size()); ++i) {
            const auto& m = ds.markers[i];
            if (m.catIndex >= 0 && !ds.categories[m.catIndex].enabled) continue;
            if (st.data.progress.isCollected(m.progressKey)) continue;
            double wx = 0, wy = 0;
            st.markerWorldPos(m, wx, wy);
            double dx = wx - tel.wx;
            double dy = wy - tel.wy;
            double d = std::hypot(dx, dy);
            if (d <= 450.0) {
                nearItems.push_back({{ds.source, i}, d, dx, dy});
            }
        }
    };
    if (st.cfg.source == MapSource::Gamersky || st.cfg.source == MapSource::Both) scanDs(st.data.gamersky);
    if (st.cfg.source == MapSource::MapGenie || st.cfg.source == MapSource::Both) scanDs(st.data.mapgenie);
    if (nearItems.empty()) return;

    std::sort(nearItems.begin(), nearItems.end(), [](const NearItem& a, const NearItem& b) { return a.dist < b.dist; });
    int showN = std::min(3, static_cast<int>(nearItems.size()));

    float w = 270.0f;
    float h = 28.0f + showN * 28.0f + 8.0f;
    D2D1_RECT_F r = D2D1::RectF(st.viewW - w - 20.0f, 20.0f, st.viewW - 20.0f, 20.0f + h);
    m_brush->SetColor(rgba(0x0B101C, 0.80f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), m_brush.Get());
    m_brush->SetColor(rgba(0x38E8FF, 0.60f));
    dc->DrawRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), m_brush.Get(), 1.1f);

    std::wstring nearTitle = tr(st, "ui.nearby_collectibles");
    m_brush->SetColor(rgba(0x38E8FF, 0.95f));
    dc->DrawText(nearTitle.c_str(), static_cast<UINT32>(nearTitle.size()), m_fontSmall.Get(),
                 D2D1::RectF(r.left + 12.0f, r.top + 4.0f, r.right - 12.0f, r.top + 24.0f), m_brush.Get());

    for (int i = 0; i < showN; ++i) {
        const auto& it = nearItems[i];
        const Marker* m = st.data.getMarker(it.ref);
        const Category* cat = st.data.getCategory(it.ref);
        if (!m) continue;
        float ry = r.top + 28.0f + i * 28.0f;
        renderMarkerIcon(dc, icons, it.ref.source, cat, r.left + 20.0f, ry + 13.0f, 8.0f, false, false, 0.95f);
        m_brush->SetColor(rgba(0xEDF5FF, 0.95f));
        const auto& title = m->displayTitle();
        dc->DrawText(title.c_str(), static_cast<UINT32>(title.size()), m_fontSmall.Get(),
                     D2D1::RectF(r.left + 34.0f, ry, r.right - 60.0f, ry + 26.0f), m_brush.Get());
        std::wstring ds = formatDist(it.dist);
        m_brush->SetColor(rgba(0x38D9A9, 0.95f));
        dc->DrawText(ds.c_str(), static_cast<UINT32>(ds.size()), m_fontSmallCenter.Get(),
                     D2D1::RectF(r.right - 58.0f, ry, r.right - 6.0f, ry + 26.0f), m_brush.Get());
    }
}

void UiRenderer::renderToast(ID2D1DeviceContext* dc, const OverlayAppState& st) {
    float tw = std::clamp(static_cast<float>(st.toastText.size()) * 14.0f + 44.0f, 200.0f, 540.0f);
    float tx = (st.viewW - tw) * 0.5f;
    float ty = 54.0f;
    D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + 34.0f);
    D2D1_ROUNDED_RECT trr = D2D1::RoundedRect(tr, 17.0f, 17.0f);
    float a = static_cast<float>(std::min(1.0, st.toastTimer * 2.0));
    m_brush->SetColor(rgba(0x0E1626, 0.94f * a));
    dc->FillRoundedRectangle(trr, m_brush.Get());
    m_brush->SetColor(rgba(0x38E8FF, 0.90f * a));
    dc->DrawRoundedRectangle(trr, m_brush.Get(), 1.3f);
    m_brush->SetColor(rgba(0xFFFFFF, a));
    dc->DrawText(st.toastText.c_str(), static_cast<UINT32>(st.toastText.size()), m_fontBodyCenter.Get(), tr, m_brush.Get());
}

}  // namespace lmap
