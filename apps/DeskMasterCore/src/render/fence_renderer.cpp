#include "fence_renderer.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace deskmaster::render {

namespace {

constexpr float kGridCellW = 88.0f;
constexpr float kGridCellH = 92.0f;
constexpr float kListRowH = 34.0f;
constexpr float kContentPad = 12.0f;
constexpr float kResizeMargin = 9.0f;

struct GridGeometry {
    int cols = 1;
    float cellW = kGridCellW;
    float cellH = kGridCellH;
    float startX = kContentPad;
    float startY = 42.0f + kContentPad;
};

GridGeometry ComputeGridGeometry(int widthPx, float dpiScale) {
    GridGeometry g{};
    const float pad = kContentPad * dpiScale;
    const float availW = std::max(64.0f * dpiScale, static_cast<float>(widthPx) - pad * 2.0f);
    g.cellW = kGridCellW * dpiScale;
    g.cellH = kGridCellH * dpiScale;
    g.cols = std::max(1, static_cast<int>(std::floor(availW / g.cellW)));
    g.cellW = availW / static_cast<float>(g.cols);
    g.startX = pad;
    g.startY = FenceRenderer::ComputeTitleBarHeightPx(dpiScale) + pad * 0.6f;
    return g;
}

D2D1_RECT_F GetRollUpBtnRect(int widthPx, float dpiScale) {
    const float s = 24.0f * dpiScale;
    const float titleH = FenceRenderer::ComputeTitleBarHeightPx(dpiScale);
    const float top = (titleH - s) * 0.5f;
    return D2D1::RectF(widthPx - 12.0f * dpiScale - s, top, widthPx - 12.0f * dpiScale, top + s);
}

D2D1_RECT_F GetViewModeBtnRect(int widthPx, float dpiScale) {
    const float s = 24.0f * dpiScale;
    const float titleH = FenceRenderer::ComputeTitleBarHeightPx(dpiScale);
    const float top = (titleH - s) * 0.5f;
    const float right = widthPx - 42.0f * dpiScale;
    return D2D1::RectF(right - s, top, right, top + s);
}

D2D1_RECT_F GetPortalUpBtnRect(int widthPx, float dpiScale) {
    const float s = 24.0f * dpiScale;
    const float titleH = FenceRenderer::ComputeTitleBarHeightPx(dpiScale);
    const float top = (titleH - s) * 0.5f;
    const float right = widthPx - 72.0f * dpiScale;
    return D2D1::RectF(right - s, top, right, top + s);
}

bool PtInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

D2D1_RECT_F ToolButtonRect(const FenceRenderInput& in, int i) {
    const float d = in.dpiScale;
    const float step = (in.widthPx - 30 * d) / 3;
    const float x = 12 * d + i * step;
    return D2D1::RectF(x, in.heightPx - 44 * d, x + step - 5 * d, in.heightPx - 16 * d);
}

void DrawTool(ID2D1RenderTarget* rt, IDWriteFactory* factory, const FenceRenderInput& in,
              ID2D1Brush* text, ID2D1Brush* accent, ID2D1Brush* tint, ID2D1Brush* surface) {
    const auto& view = *in.tool;
    const float d = in.dpiScale;
    const float w = static_cast<float>(in.widthPx);
    const float h = static_cast<float>(in.heightPx);
    const float top = FenceRenderer::ComputeTitleBarHeightPx(d) + 4 * d;
    const bool actions = !view.buttons[0].empty();
    const float end = h - (actions ? 48 : 12) * d;
    const float space = std::max(1.0f, end - top);
    const float pad = 16 * d;
    auto format = [&](float size, bool bold, bool multiline = false) {
        wil::com_ptr<IDWriteTextFormat> fmt;
        if (SUCCEEDED(factory->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
            bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &fmt))) {
            fmt->SetTextAlignment(multiline ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt->SetParagraphAlignment(multiline ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            fmt->SetWordWrapping(multiline ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        return fmt;
    };
    auto label = [&](std::wstring_view s, IDWriteTextFormat* fmt, D2D1_RECT_F rect, ID2D1Brush* brush) {
        if (fmt) rt->DrawTextW(s.data(), static_cast<UINT32>(s.size()), fmt, rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    auto smallFormat = format(11.5f * d, false);
    auto body = format(13 * d, true);
    if (actions) {
        for (int i = 0; i < 3; ++i) {
            const auto rect = ToolButtonRect(in, i);
            rt->FillRoundedRectangle(D2D1::RoundedRect(rect, 10 * d, 10 * d), i == 0 ? tint : surface);
            label(view.buttons[i], smallFormat.get(), rect, text);
        }
    }
    if (view.layout == tools::Layout::Note) {
        auto note = format(14 * d, false, true);
        label(in.group->toolText.empty() ? L"双击这里写下备忘…" : in.group->toolText,
              note.get(), D2D1::RectF(pad, top + 6 * d, w - pad, end - 20 * d), text);
        label(L"双击编辑  ·  点击别处保存", smallFormat.get(), D2D1::RectF(pad, end - 19*d, w - pad, end), text);
    } else if (view.layout == tools::Layout::Calendar) {
        const float cellH = space / 8;
        const float cellW = (w - pad * 2) / 7;
        auto day = format(std::clamp(cellH * 0.65f, 8 * d, 13 * d), false);
        label(view.value, body.get(), D2D1::RectF(0, top, w, top + cellH), text);
        for (int i = 0; i < 7 + view.firstColumn + view.days; ++i) {
            const int n = i - 6 - view.firstColumn;
            if (i >= 7 && n < 1) continue;
            const float x = pad + i % 7 * cellW, y = top + (1 + i / 7) * cellH;
            const auto rect = D2D1::RectF(x, y, x + cellW, y + cellH);
            if (n > 0 && n == view.today) {
                rt->FillRoundedRectangle(D2D1::RoundedRect(rect, 7*d, 7*d), tint);
                rt->DrawRoundedRectangle(D2D1::RoundedRect(rect, 7*d, 7*d), accent, d);
            }
            label(i < 7 ? std::wstring(1, L"一二三四五六日"[i]) : std::to_wstring(n), day.get(), rect, text);
        }
    } else {
        const float size = std::min({38 * d, space * 0.46f, (w - 2*pad) /
            (0.62f * static_cast<float>(std::max<size_t>(1, view.value.size())))});
        auto large = format(std::max(12 * d, size), true);
        const float mid = top + space * (view.fraction < 0 ? 0.62f : 0.55f);
        label(view.value, large.get(), D2D1::RectF(pad, top, w - pad, mid), text);
        label(view.caption, smallFormat.get(), D2D1::RectF(pad, mid, w - pad, end - (view.fraction < 0 ? 0 : 15*d)), text);
        if (view.fraction >= 0) {
            auto track = D2D1::RectF(pad, end - 11*d, w - pad, end - 5*d);
            rt->FillRoundedRectangle(D2D1::RoundedRect(track, 3*d, 3*d), surface);
            track.right = pad + (w - pad*2) * view.fraction;
            rt->FillRoundedRectangle(D2D1::RoundedRect(track, 3*d, 3*d), accent);
        }
    }
}

D2D1_COLOR_F ArgbToColorF(uint32_t argb) noexcept {
    return D2D1::ColorF(
        static_cast<float>((argb >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((argb >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(argb & 0xFFu) / 255.0f,
        static_cast<float>((argb >> 24) & 0xFFu) / 255.0f);
}

D2D1_COLOR_F SysColorToColorF(int sysColorIndex) noexcept {
    const COLORREF c = GetSysColor(sysColorIndex);
    return D2D1::ColorF(
        static_cast<float>(GetRValue(c)) / 255.0f,
        static_cast<float>(GetGValue(c)) / 255.0f,
        static_cast<float>(GetBValue(c)) / 255.0f,
        1.0f);
}

wil::com_ptr<ID2D1LinearGradientBrush> CreateLinearGradient(
    ID2D1RenderTarget* rt,
    D2D1_POINT_2F start,
    D2D1_POINT_2F end,
    const D2D1_GRADIENT_STOP* stops,
    UINT32 count) {
    wil::com_ptr<ID2D1GradientStopCollection> coll;
    if (FAILED(rt->CreateGradientStopCollection(stops, count, &coll)) || !coll) {
        return nullptr;
    }
    wil::com_ptr<ID2D1LinearGradientBrush> brush;
    if (FAILED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(start, end), coll.get(), &brush))) {
        return nullptr;
    }
    return brush;
}

void DrawEuropeanCornerOrnaments(ID2D1RenderTarget* rt, const D2D1_RECT_F& r, ID2D1Brush* goldBrush, float dpi) {
    const float inset = 5.5f * dpi;
    const float arm = 12.0f * dpi;
    const float stroke = 1.4f * dpi;

    // Top-left
    rt->DrawLine(D2D1::Point2F(r.left + inset, r.top + inset + arm), D2D1::Point2F(r.left + inset, r.top + inset), goldBrush, stroke);
    rt->DrawLine(D2D1::Point2F(r.left + inset, r.top + inset), D2D1::Point2F(r.left + inset + arm, r.top + inset), goldBrush, stroke);
    // Top-right
    rt->DrawLine(D2D1::Point2F(r.right - inset - arm, r.top + inset), D2D1::Point2F(r.right - inset, r.top + inset), goldBrush, stroke);
    rt->DrawLine(D2D1::Point2F(r.right - inset, r.top + inset), D2D1::Point2F(r.right - inset, r.top + inset + arm), goldBrush, stroke);
    // Bottom-left
    rt->DrawLine(D2D1::Point2F(r.left + inset, r.bottom - inset - arm), D2D1::Point2F(r.left + inset, r.bottom - inset), goldBrush, stroke);
    rt->DrawLine(D2D1::Point2F(r.left + inset, r.bottom - inset), D2D1::Point2F(r.left + inset + arm, r.bottom - inset), goldBrush, stroke);
    // Bottom-right
    rt->DrawLine(D2D1::Point2F(r.right - inset - arm, r.bottom - inset), D2D1::Point2F(r.right - inset, r.bottom - inset), goldBrush, stroke);
    rt->DrawLine(D2D1::Point2F(r.right - inset, r.bottom - inset), D2D1::Point2F(r.right - inset, r.bottom - inset - arm), goldBrush, stroke);
}

}  // namespace

struct FenceRenderer::Impl {
    wil::com_ptr<ID2D1Factory> d2dFactory;
    wil::com_ptr<IDWriteFactory> dwriteFactory;
    wil::com_ptr<IWICImagingFactory> wicFactory;
};

FenceRenderer::FenceRenderer() : m_impl(std::make_unique<Impl>()) {}
FenceRenderer::~FenceRenderer() = default;

bool FenceRenderer::Initialize() {
    if (m_impl->d2dFactory) {
        return true;
    }
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&m_impl->d2dFactory)))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&m_impl->dwriteFactory)))) {
        return false;
    }
    if (FAILED(CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_impl->wicFactory)))) {
        return false;
    }
    return true;
}

FenceHitTestResult FenceRenderer::HitTest(const FenceRenderInput& input, POINT clientPt) {
    FenceHitTestResult res{};
    if (input.group == nullptr) {
        return res;
    }

    const float x = static_cast<float>(clientPt.x);
    const float y = static_cast<float>(clientPt.y);
    const float dpi = input.dpiScale;
    const float titleH = ComputeTitleBarHeightPx(dpi);
    const float margin = kResizeMargin * dpi;

    if (!input.group->locked && !input.group->rolledUp) {
        const bool onRight = x >= input.widthPx - margin;
        const bool onBottom = y >= input.heightPx - margin;
        if (x >= input.widthPx - 24 * dpi && y >= input.heightPx - 24 * dpi) {
            res.region = FenceHitRegion::ResizeBottomRight;
            return res;
        }
        if (onRight && y > titleH) {
            res.region = FenceHitRegion::ResizeRight;
            return res;
        }
        if (onBottom) {
            res.region = FenceHitRegion::ResizeBottom;
            return res;
        }
    }

    if (y <= titleH) {
        if (PtInRectF(GetRollUpBtnRect(input.widthPx, dpi), x, y)) {
            res.region = FenceHitRegion::RollUpButton;
            return res;
        }
        if (input.group->type != model::GroupType::Tool && PtInRectF(GetViewModeBtnRect(input.widthPx, dpi), x, y)) {
            res.region = FenceHitRegion::ViewModeButton;
            return res;
        }
        if (input.group->type == model::GroupType::FolderPortal &&
            input.group->portalCurrentDirectory != input.group->portalRootDirectory &&
            PtInRectF(GetPortalUpBtnRect(input.widthPx, dpi), x, y)) {
            res.region = FenceHitRegion::PortalUpButton;
            return res;
        }
        res.region = FenceHitRegion::TitleBar;
        return res;
    }

    if (input.group->rolledUp) {
        res.region = FenceHitRegion::TitleBar;
        return res;
    }

    if (input.group->type == model::GroupType::Tool) {
        res.region = FenceHitRegion::ContentEmpty;
        if (input.tool && !input.tool->buttons[0].empty()) {
            for (int i = 0; i < 3; ++i) {
                if (PtInRectF(ToolButtonRect(input, i), x, y)) {
                    res.region = FenceHitRegion::ToolButton;
                    res.itemIndex = i;
                    break;
                }
            }
        }
        return res;
    }
    const float pad = kContentPad * dpi;
    if (input.group->viewMode == model::ViewMode::List) {
        const float rowH = kListRowH * dpi;
        const float relY = (y - (titleH + pad * 0.6f)) + input.scrollOffsetPx;
        if (relY >= 0.0f) {
            const int idx = static_cast<int>(std::floor(relY / rowH));
            if (idx >= 0 && idx < static_cast<int>(input.items.size())) {
                res.region = FenceHitRegion::Item;
                res.itemIndex = idx;
                return res;
            }
        }
    } else {
        const auto grid = ComputeGridGeometry(input.widthPx, dpi);
        const float relX = x - grid.startX;
        const float relY = (y - grid.startY) + input.scrollOffsetPx;
        if (relX >= 0.0f && relY >= 0.0f) {
            const int col = static_cast<int>(std::floor(relX / grid.cellW));
            const int row = static_cast<int>(std::floor(relY / grid.cellH));
            if (col >= 0 && col < grid.cols && row >= 0) {
                const int idx = row * grid.cols + col;
                if (idx >= 0 && idx < static_cast<int>(input.items.size())) {
                    res.region = FenceHitRegion::Item;
                    res.itemIndex = idx;
                    return res;
                }
            }
        }
    }

    res.region = FenceHitRegion::ContentEmpty;
    return res;
}

bool FenceRenderer::RenderToLayeredWindow(
    HWND hwnd,
    POINT windowPos,
    const FenceRenderInput& input,
    AsyncIconCache& iconCache,
    FenceLayoutMetrics* outMetrics) {
    if (!Initialize() || input.group == nullptr || input.widthPx <= 0 || input.heightPx <= 0) {
        return false;
    }

    const UINT w = static_cast<UINT>(input.widthPx);
    const UINT h = static_cast<UINT>(input.heightPx);
    const float dpi = input.dpiScale;
    const float titleH = ComputeTitleBarHeightPx(dpi);

    wil::com_ptr<IWICBitmap> wicBitmap;
    if (FAILED(m_impl->wicFactory->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &wicBitmap))) {
        return false;
    }

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);
    wil::com_ptr<ID2D1RenderTarget> rt;
    if (FAILED(m_impl->d2dFactory->CreateWicBitmapRenderTarget(wicBitmap.get(), rtProps, &rt))) {
        return false;
    }
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    const theme::ThemeConfig defaultTheme = theme::ResolveEffectiveTheme(theme::ThemeConfig{});
    const theme::ThemeConfig activeTheme = input.theme ? theme::ResolveEffectiveTheme(*input.theme) : defaultTheme;
    const bool isLightTheme = (activeTheme.colorMode == theme::ColorMode::Light);
    const auto style = activeTheme.visualStyle;

    wil::com_ptr<ID2D1SolidColorBrush> bgBrush;
    wil::com_ptr<ID2D1SolidColorBrush> titleBrush;
    wil::com_ptr<ID2D1SolidColorBrush> borderBrush;
    wil::com_ptr<ID2D1SolidColorBrush> textBrush;
    wil::com_ptr<ID2D1SolidColorBrush> titleTextBrush;
    wil::com_ptr<ID2D1SolidColorBrush> subTextBrush;
    wil::com_ptr<ID2D1SolidColorBrush> hoverBrush;
    wil::com_ptr<ID2D1SolidColorBrush> selectBrush;
    wil::com_ptr<ID2D1SolidColorBrush> accentBrush;
    wil::com_ptr<ID2D1SolidColorBrush> pillBgBrush;
    wil::com_ptr<ID2D1SolidColorBrush> warnBrush;
    wil::com_ptr<ID2D1SolidColorBrush> shadowBrush;

    if (input.highContrastMode) {
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_WINDOW), &bgBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_WINDOW), &titleBrush);
        rt->CreateSolidColorBrush(
            input.hasKeyboardFocus ? SysColorToColorF(COLOR_HIGHLIGHT) : SysColorToColorF(COLOR_WINDOWFRAME),
            &borderBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_WINDOWTEXT), &textBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_WINDOWTEXT), &titleTextBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_WINDOWTEXT), &subTextBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_HIGHLIGHT), &hoverBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_HIGHLIGHT), &selectBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_HIGHLIGHT), &accentBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_WINDOW), &pillBgBrush);
        rt->CreateSolidColorBrush(SysColorToColorF(COLOR_HOTLIGHT), &warnBrush);
    } else {
        rt->CreateSolidColorBrush(ArgbToColorF(activeTheme.groupBackgroundArgb), &bgBrush);
        rt->CreateSolidColorBrush(ArgbToColorF(activeTheme.titleBarBackgroundArgb), &titleBrush);
        rt->CreateSolidColorBrush(
            (input.isDropTargetActive || input.hasKeyboardFocus)
                ? ArgbToColorF(activeTheme.accentArgb)
                : ArgbToColorF(activeTheme.groupBorderArgb),
            &borderBrush);
        rt->CreateSolidColorBrush(ArgbToColorF(activeTheme.textArgb), &textBrush);
        const bool whiteHeaderText =
            (style == theme::ThemeVisualStyle::CartoonPop || style == theme::ThemeVisualStyle::NordicSage);
        rt->CreateSolidColorBrush(
            whiteHeaderText ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f) : ArgbToColorF(activeTheme.textArgb),
            &titleTextBrush);
        rt->CreateSolidColorBrush(
            whiteHeaderText ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.88f) : ArgbToColorF(activeTheme.subTextArgb),
            &subTextBrush);
        rt->CreateSolidColorBrush(
            isLightTheme ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.07f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f), &hoverBrush);
        rt->CreateSolidColorBrush(
            D2D1::ColorF(ArgbToColorF(activeTheme.accentArgb).r, ArgbToColorF(activeTheme.accentArgb).g, ArgbToColorF(activeTheme.accentArgb).b, 0.28f),
            &selectBrush);
        rt->CreateSolidColorBrush(ArgbToColorF(activeTheme.accentArgb), &accentBrush);
        rt->CreateSolidColorBrush(
            isLightTheme ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f),
            &pillBgBrush);
        rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.72f, 0.22f, 0.95f), &warnBrush);
    }
    rt->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.28f), &shadowBrush);

    wil::com_ptr<IDWriteTextFormat> titleFormat;
    wil::com_ptr<IDWriteTextFormat> countFormat;
    wil::com_ptr<IDWriteTextFormat> labelFormat;
    wil::com_ptr<IDWriteTextFormat> listLabelFormat;
    wil::com_ptr<IDWriteTextFormat> glyphFormat;

    m_impl->dwriteFactory->CreateTextFormat(
        activeTheme.fontFamily.c_str(), nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, activeTheme.titleFontSizeDip * dpi, L"zh-CN", &titleFormat);
    titleFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    titleFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    m_impl->dwriteFactory->CreateTextFormat(
        L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 11.0f * dpi, L"zh-CN", &countFormat);
    countFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    countFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    m_impl->dwriteFactory->CreateTextFormat(
        activeTheme.fontFamily.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, activeTheme.itemFontSizeDip * dpi, L"zh-CN", &labelFormat);
    labelFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    labelFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    labelFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    m_impl->dwriteFactory->CreateTextFormat(
        activeTheme.fontFamily.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, (activeTheme.itemFontSizeDip + 0.5f) * dpi, L"zh-CN", &listLabelFormat);
    listLabelFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    listLabelFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    listLabelFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    m_impl->dwriteFactory->CreateTextFormat(
        L"Segoe UI Symbol", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 12.0f * dpi, L"en-US", &glyphFormat);
    glyphFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    glyphFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    wil::com_ptr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(m_impl->dwriteFactory->CreateEllipsisTrimmingSign(labelFormat.get(), &ellipsis))) {
        titleFormat->SetTrimming(&trimming, ellipsis.get());
        labelFormat->SetTrimming(&trimming, ellipsis.get());
        listLabelFormat->SetTrimming(&trimming, ellipsis.get());
    }

    float maxScrollPx = 0.0f;
    const float inset = (style == theme::ThemeVisualStyle::CartoonPop) ? (3.0f * dpi) : (1.5f * dpi);
    const float radius = activeTheme.groupCornerRadiusDip * dpi;
    const D2D1_RECT_F cardBounds = D2D1::RectF(inset, inset, static_cast<float>(w) - inset, static_cast<float>(h) - inset);
    const D2D1_ROUNDED_RECT outerCard = D2D1::RoundedRect(cardBounds, radius, radius);

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));

    // ---- 1. Card Base Surface (Precomputed Static Frosted Glass or Solid Theme Surface) ----
    bool drewBlur = false;
    if (!input.highContrastMode && activeTheme.staticBlurEnabled && input.staticBlurTile != nullptr &&
        !input.staticBlurTile->bgraPremultiplied.empty() && input.staticBlurTile->width > 0 && input.staticBlurTile->height > 0) {
        wil::com_ptr<ID2D1Bitmap> blurBmp;
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(rt->CreateBitmap(
                D2D1::SizeU(input.staticBlurTile->width, input.staticBlurTile->height),
                input.staticBlurTile->bgraPremultiplied.data(),
                input.staticBlurTile->width * 4u,
                &bp,
                &blurBmp))) {
            wil::com_ptr<ID2D1RoundedRectangleGeometry> cardGeom;
            wil::com_ptr<ID2D1Layer> cardLayer;
            if (SUCCEEDED(m_impl->d2dFactory->CreateRoundedRectangleGeometry(outerCard, &cardGeom)) &&
                SUCCEEDED(rt->CreateLayer(nullptr, &cardLayer))) {
                rt->PushLayer(D2D1::LayerParameters(cardBounds, cardGeom.get()), cardLayer.get());
                rt->DrawBitmap(blurBmp.get(), cardBounds, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);

                // Style-specific interior glass sheen layers!
                if (style == theme::ThemeVisualStyle::IosLiquidGlass) {
                    // Luminous pearlescent top-to-bottom liquid glass refraction veil
                    const D2D1_GRADIENT_STOP veilStops[3] = {
                        {0.00f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f)},
                        {0.28f, D2D1::ColorF(0.85f, 0.94f, 1.0f, 0.08f)},
                        {1.00f, D2D1::ColorF(0.05f, 0.12f, 0.24f, 0.22f)},
                    };
                    if (auto veil = CreateLinearGradient(rt.get(), D2D1::Point2F(0, cardBounds.top), D2D1::Point2F(0, cardBounds.bottom), veilStops, 3)) {
                        rt->FillRectangle(cardBounds, veil.get());
                    }
                    // Top specular reflection highlight band (signature iOS Liquid Glass gleam)
                    const D2D1_GRADIENT_STOP glossStops[2] = {
                        {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.30f)},
                        {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.00f)},
                    };
                    if (auto gloss = CreateLinearGradient(rt.get(), D2D1::Point2F(0, cardBounds.top), D2D1::Point2F(0, cardBounds.top + titleH * 1.1f), glossStops, 2)) {
                        rt->FillRectangle(D2D1::RectF(cardBounds.left, cardBounds.top, cardBounds.right, cardBounds.top + titleH * 1.1f), gloss.get());
                    }
                } else {
                    rt->FillRectangle(cardBounds, bgBrush.get());
                }

                rt->PopLayer();
                drewBlur = true;
            }
        }
    }
    if (!drewBlur) {
        rt->FillRoundedRectangle(outerCard, bgBrush.get());
    }

    // ---- 2. Style-Specific Header Treatment ----
    if (!input.highContrastMode) {
        if (style == theme::ThemeVisualStyle::CartoonPop) {
            // Playful rounded coral header pill inset cleanly at top of card
            const D2D1_RECT_F pillHeader = D2D1::RectF(
                cardBounds.left + 8.0f * dpi,
                cardBounds.top + 6.0f * dpi,
                cardBounds.right - 8.0f * dpi,
                titleH - 2.0f * dpi);
            rt->FillRoundedRectangle(D2D1::RoundedRect(pillHeader, 14.0f * dpi, 14.0f * dpi), titleBrush.get());
        } else if (style == theme::ThemeVisualStyle::IosLiquidGlass) {
            // Ultra-subtle luminous hairline separator under floating glass title
            const D2D1_GRADIENT_STOP sepStops[3] = {
                {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.04f)},
                {0.5f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.28f)},
                {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.04f)},
            };
            if (auto sep = CreateLinearGradient(rt.get(), D2D1::Point2F(cardBounds.left, titleH), D2D1::Point2F(cardBounds.right, titleH), sepStops, 3)) {
                rt->DrawLine(D2D1::Point2F(cardBounds.left + 16.0f * dpi, titleH), D2D1::Point2F(cardBounds.right - 16.0f * dpi, titleH), sep.get(), 1.0f);
            }
        } else {
            // Clean header band for Minimal / European / Cyber / Sage
            rt->PushAxisAlignedClip(D2D1::RectF(cardBounds.left, cardBounds.top, cardBounds.right, titleH), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            rt->FillRoundedRectangle(outerCard, titleBrush.get());
            rt->PopAxisAlignedClip();

            if (style == theme::ThemeVisualStyle::EuropeanClassic) {
                rt->DrawLine(D2D1::Point2F(cardBounds.left + 14.0f * dpi, titleH), D2D1::Point2F(cardBounds.right - 14.0f * dpi, titleH), borderBrush.get(), 1.0f);
            } else if (style == theme::ThemeVisualStyle::CyberNeon) {
                const D2D1_GRADIENT_STOP neoStops[2] = {
                    {0.0f, D2D1::ColorF(0.0f, 0.94f, 1.0f, 0.90f)},
                    {1.0f, D2D1::ColorF(0.72f, 0.30f, 1.0f, 0.70f)},
                };
                if (auto neo = CreateLinearGradient(rt.get(), D2D1::Point2F(cardBounds.left, titleH), D2D1::Point2F(cardBounds.right, titleH), neoStops, 2)) {
                    rt->DrawLine(D2D1::Point2F(cardBounds.left + 10.0f * dpi, titleH), D2D1::Point2F(cardBounds.right - 10.0f * dpi, titleH), neo.get(), 1.5f);
                }
            }
        }
    }

    // ---- 3. Card Title + Count Pill + Floating Glass Buttons ----
    std::wstring headerText;
    if (input.group->type == model::GroupType::FolderPortal) {
        headerText += L"📁 ";
    }
    headerText += input.group->title;
    if (input.group->locked) {
        headerText += L" 🔒";
    }

    const float titleLeft = (style == theme::ThemeVisualStyle::CartoonPop) ? (20.0f * dpi) : (16.0f * dpi);
    const float btnReserve = (input.group->type == model::GroupType::FolderPortal) ? (108.0f * dpi) : (78.0f * dpi);
    const float countPillW = input.tool ? 0 : 34.0f * dpi;
    const float titleRight = std::max(titleLeft + 40.0f * dpi, static_cast<float>(w) - btnReserve - countPillW - 10.0f * dpi);

    rt->DrawTextW(
        headerText.c_str(),
        static_cast<UINT32>(headerText.size()),
        titleFormat.get(),
        D2D1::RectF(titleLeft, 2.0f * dpi, titleRight, titleH),
        titleTextBrush.get());

    if (!input.tool) {
        // Item count capsule pill
        const std::wstring countStr = std::to_wstring(input.items.size());
        const float pillH = 20.0f * dpi;
        const float pillTop = (titleH - pillH) * 0.5f + 1.0f * dpi;
        const D2D1_RECT_F countRect = D2D1::RectF(titleRight + 4.0f * dpi, pillTop, titleRight + 4.0f * dpi + countPillW, pillTop + pillH);
        rt->FillRoundedRectangle(D2D1::RoundedRect(countRect, pillH * 0.5f, pillH * 0.5f), pillBgBrush.get());
        rt->DrawTextW(countStr.c_str(), static_cast<UINT32>(countStr.size()), countFormat.get(), countRect, titleTextBrush.get());
    }

    // Header action pills: RollUp, ViewMode, and Portal-Up
    const auto drawHeaderButton = [&](const D2D1_RECT_F& r, const wchar_t* glyph, ID2D1Brush* fg) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(r, 12.0f * dpi, 12.0f * dpi), pillBgBrush.get());
        rt->DrawTextW(glyph, 1, glyphFormat.get(), r, fg);
    };
    drawHeaderButton(GetRollUpBtnRect(input.widthPx, dpi), input.group->rolledUp ? L"▸" : L"▾", subTextBrush.get());
    if (!input.tool) {
        drawHeaderButton(GetViewModeBtnRect(input.widthPx, dpi), (input.group->viewMode == model::ViewMode::List) ? L"⊞" : L"☰", subTextBrush.get());
    }
    if (input.group->type == model::GroupType::FolderPortal &&
        input.group->portalCurrentDirectory != input.group->portalRootDirectory) {
        drawHeaderButton(GetPortalUpBtnRect(input.widthPx, dpi), L"↑", accentBrush.get());
    }

    // ---- 4. Content Area (Grid / List Items) ----
    if (!input.group->rolledUp && static_cast<float>(h) > titleH + 8.0f) {
        const float pad = kContentPad * dpi;
        const D2D1_RECT_F clipRect = D2D1::RectF(cardBounds.left + 3.0f, titleH + 2.0f, cardBounds.right - 3.0f, cardBounds.bottom - 4.0f);
        rt->PushAxisAlignedClip(clipRect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const uint32_t iconPx = static_cast<uint32_t>(std::round(((input.group->viewMode == model::ViewMode::List) ? 20.0f : activeTheme.iconSizeDip) * dpi));

        if (input.tool) {
            DrawTool(rt.get(), m_impl->dwriteFactory.get(), input, textBrush.get(), accentBrush.get(),
                     selectBrush.get(), pillBgBrush.get());
        } else if (input.group->viewMode == model::ViewMode::List) {
            const float rowH = kListRowH * dpi;
            const float totalH = static_cast<float>(input.items.size()) * rowH + pad * 1.4f;
            maxScrollPx = std::max(0.0f, totalH - (static_cast<float>(h) - titleH));
            const float scroll = std::clamp(input.scrollOffsetPx, 0.0f, maxScrollPx);

            for (size_t i = 0; i < input.items.size(); ++i) {
                const float y = titleH + pad * 0.6f + static_cast<float>(i) * rowH - scroll;
                if (y + rowH < titleH || y > static_cast<float>(h)) {
                    continue;
                }
                const auto* item = input.items[i];
                const D2D1_RECT_F rowRect = D2D1::RectF(pad, y, static_cast<float>(w) - pad, y + rowH - 2.0f);
                if (static_cast<int>(i) == input.selectedItemIndex) {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(rowRect, 10.0f * dpi, 10.0f * dpi), selectBrush.get());
                } else if (static_cast<int>(i) == input.hoveredItemIndex) {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(rowRect, 10.0f * dpi, 10.0f * dpi), hoverBrush.get());
                }

                const float iconTop = y + (rowH - static_cast<float>(iconPx)) * 0.5f;
                const D2D1_RECT_F iconDst = D2D1::RectF(pad + 8.0f * dpi, iconTop, pad + 8.0f * dpi + iconPx, iconTop + iconPx);
                auto bmp = iconCache.GetOrRequest(item->itemId, item->canonicalPath, iconPx, item->isCloudPlaceholder);
                if (bmp && !bmp->bgraPremultiplied.empty()) {
                    wil::com_ptr<ID2D1Bitmap> d2dBmp;
                    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(bmp->width, bmp->height), bmp->bgraPremultiplied.data(), bmp->width * 4u, &bp, &d2dBmp))) {
                        rt->DrawBitmap(d2dBmp.get(), iconDst);
                    }
                } else {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(iconDst, 5.0f, 5.0f), hoverBrush.get());
                }

                const D2D1_RECT_F txtRect = D2D1::RectF(iconDst.right + 10.0f * dpi, y, rowRect.right - 10.0f * dpi, y + rowH);
                rt->DrawTextW(
                    item->displayName.c_str(),
                    static_cast<UINT32>(item->displayName.size()),
                    listLabelFormat.get(),
                    txtRect,
                    item->isBrokenShortcut ? warnBrush.get() : textBrush.get());
            }
        } else {
            const auto grid = ComputeGridGeometry(input.widthPx, dpi);
            const int totalRows = (static_cast<int>(input.items.size()) + grid.cols - 1) / grid.cols;
            const float totalH = static_cast<float>(totalRows) * grid.cellH + pad * 1.4f;
            maxScrollPx = std::max(0.0f, totalH - (static_cast<float>(h) - titleH));
            const float scroll = std::clamp(input.scrollOffsetPx, 0.0f, maxScrollPx);

            for (size_t i = 0; i < input.items.size(); ++i) {
                const int row = static_cast<int>(i) / grid.cols;
                const int col = static_cast<int>(i) % grid.cols;
                const float x = grid.startX + static_cast<float>(col) * grid.cellW;
                const float y = grid.startY + static_cast<float>(row) * grid.cellH - scroll;
                if (y + grid.cellH < titleH || y > static_cast<float>(h)) {
                    continue;
                }

                const auto* item = input.items[i];
                const D2D1_RECT_F cellRect = D2D1::RectF(x + 3.0f, y + 3.0f, x + grid.cellW - 3.0f, y + grid.cellH - 3.0f);
                if (static_cast<int>(i) == input.selectedItemIndex) {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(cellRect, 12.0f * dpi, 12.0f * dpi), selectBrush.get());
                } else if (static_cast<int>(i) == input.hoveredItemIndex) {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(cellRect, 12.0f * dpi, 12.0f * dpi), hoverBrush.get());
                }

                const float iconLeft = x + (grid.cellW - static_cast<float>(iconPx)) * 0.5f;
                const float iconTop = y + 8.0f * dpi;
                const D2D1_RECT_F iconDst = D2D1::RectF(iconLeft, iconTop, iconLeft + iconPx, iconTop + iconPx);
                auto bmp = iconCache.GetOrRequest(item->itemId, item->canonicalPath, iconPx, item->isCloudPlaceholder);
                if (bmp && !bmp->bgraPremultiplied.empty()) {
                    wil::com_ptr<ID2D1Bitmap> d2dBmp;
                    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(bmp->width, bmp->height), bmp->bgraPremultiplied.data(), bmp->width * 4u, &bp, &d2dBmp))) {
                        rt->DrawBitmap(d2dBmp.get(), iconDst);
                    }
                } else {
                    rt->FillRoundedRectangle(D2D1::RoundedRect(iconDst, 8.0f * dpi, 8.0f * dpi), hoverBrush.get());
                }

                if (item->isBrokenShortcut || item->isMissing) {
                    const float r = 4.0f * dpi;
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(iconDst.right - r, iconDst.bottom - r), r, r), warnBrush.get());
                }

                const D2D1_RECT_F txtRect = D2D1::RectF(x + 5.0f * dpi, iconDst.bottom + 5.0f * dpi, x + grid.cellW - 5.0f * dpi, y + grid.cellH - 3.0f * dpi);
                // Crisp subtle drop-shadow for dark/liquid-glass legibility over bright wallpapers
                if (!isLightTheme && !input.highContrastMode) {
                    const D2D1_RECT_F shadowRect = D2D1::RectF(txtRect.left, txtRect.top + 1.0f, txtRect.right, txtRect.bottom + 1.0f);
                    rt->DrawTextW(item->displayName.c_str(), static_cast<UINT32>(item->displayName.size()), labelFormat.get(), shadowRect, shadowBrush.get());
                }
                rt->DrawTextW(
                    item->displayName.c_str(),
                    static_cast<UINT32>(item->displayName.size()),
                    labelFormat.get(),
                    txtRect,
                    textBrush.get());
            }
        }

        // Sleek capsule scrollbar
        if (maxScrollPx > 1.0f) {
            const float trackTop = titleH + 8.0f * dpi;
            const float trackH = static_cast<float>(h) - trackTop - 10.0f * dpi;
            const float thumbH = std::max(28.0f * dpi, trackH * (trackH / (trackH + maxScrollPx)));
            const float ratio = std::clamp(input.scrollOffsetPx / maxScrollPx, 0.0f, 1.0f);
            const float thumbTop = trackTop + ratio * (trackH - thumbH);
            const D2D1_RECT_F thumbRect = D2D1::RectF(cardBounds.right - 6.0f * dpi, thumbTop, cardBounds.right - 3.0f * dpi, thumbTop + thumbH);
            rt->FillRoundedRectangle(D2D1::RoundedRect(thumbRect, 2.0f, 2.0f), pillBgBrush.get());
        }

        rt->PopAxisAlignedClip();
    }

    if (!input.group->locked && !input.group->rolledUp) {
        // Inset the grip from the transparent corner so it is also clickable.
        for (float offset : {19.0f, 14.0f}) {
            rt->DrawLine(D2D1::Point2F(w - offset*dpi, h - 10*dpi),
                         D2D1::Point2F(w - 10*dpi, h - offset*dpi), textBrush.get(), 1.4f*dpi);
        }
    }

    // ---- 5. Signature Outer Border & Theme Ornaments ----
    const float borderStroke = (input.isDropTargetActive || input.hasKeyboardFocus || input.highContrastMode)
        ? (2.2f * dpi)
        : (activeTheme.borderThicknessDip * dpi);

    if (!input.highContrastMode && !input.isDropTargetActive && !input.hasKeyboardFocus &&
        style == theme::ThemeVisualStyle::IosLiquidGlass) {
        // Specular Liquid Glass diagonal gradient rim: pearlescent bright top-left -> luminous icy edge -> subtle bottom-right
        const D2D1_GRADIENT_STOP rimStops[3] = {
            {0.00f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f)},
            {0.48f, D2D1::ColorF(0.75f, 0.90f, 1.0f, 0.22f)},
            {1.00f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.45f)},
        };
        if (auto rimBrush = CreateLinearGradient(rt.get(), D2D1::Point2F(cardBounds.left, cardBounds.top), D2D1::Point2F(cardBounds.right, cardBounds.bottom), rimStops, 3)) {
            rt->DrawRoundedRectangle(outerCard, rimBrush.get(), borderStroke);
        }
    } else if (!input.highContrastMode && style == theme::ThemeVisualStyle::CyberNeon) {
        const D2D1_GRADIENT_STOP cyberRim[2] = {
            {0.0f, D2D1::ColorF(0.0f, 0.94f, 1.0f, 0.92f)},
            {1.0f, D2D1::ColorF(0.72f, 0.30f, 1.0f, 0.92f)},
        };
        if (auto rim = CreateLinearGradient(rt.get(), D2D1::Point2F(cardBounds.left, cardBounds.top), D2D1::Point2F(cardBounds.right, cardBounds.bottom), cyberRim, 2)) {
            rt->DrawRoundedRectangle(outerCard, rim.get(), borderStroke);
        }
    } else if (!input.highContrastMode && style == theme::ThemeVisualStyle::EuropeanClassic) {
        // Double champagne-gold classic frame + corner ornaments
        rt->DrawRoundedRectangle(outerCard, borderBrush.get(), borderStroke);
        const D2D1_RECT_F innerRc = D2D1::RectF(cardBounds.left + 4.0f * dpi, cardBounds.top + 4.0f * dpi, cardBounds.right - 4.0f * dpi, cardBounds.bottom - 4.0f * dpi);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(innerRc, std::max(2.0f, radius - 3.0f * dpi), std::max(2.0f, radius - 3.0f * dpi)), accentBrush.get(), 0.8f * dpi);
        DrawEuropeanCornerOrnaments(rt.get(), cardBounds, accentBrush.get(), dpi);
    } else {
        rt->DrawRoundedRectangle(outerCard, borderBrush.get(), borderStroke);
    }

    if (FAILED(rt->EndDraw())) {
        return false;
    }

    if (outMetrics != nullptr) {
        outMetrics->titleBarHeightPx = titleH;
        outMetrics->contentMaxScrollPx = maxScrollPx;
        outMetrics->gridColumns = (input.group->viewMode == model::ViewMode::List)
            ? 1
            : ComputeGridGeometry(input.widthPx, dpi).cols;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(w);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(h);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    wil::unique_hdc_window screenDc(GetDC(nullptr));
    wil::unique_hdc memDc(CreateCompatibleDC(screenDc.get()));
    wil::unique_hbitmap dib(CreateDIBSection(memDc.get(), &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0));
    if (!dib || dibBits == nullptr) {
        return false;
    }

    const UINT stride = w * 4u;
    const UINT bufSize = stride * h;
    if (FAILED(wicBitmap->CopyPixels(nullptr, stride, bufSize, static_cast<BYTE*>(dibBits)))) {
        return false;
    }

    auto oldObj = SelectObject(memDc.get(), dib.get());
    auto restoreObj = wil::scope_exit([&] { SelectObject(memDc.get(), oldObj); });

    SIZE sizeWnd{static_cast<LONG>(w), static_cast<LONG>(h)};
    POINT ptSrc{0, 0};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;

    return UpdateLayeredWindow(hwnd, screenDc.get(), &windowPos, &sizeWnd, memDc.get(), &ptSrc, 0, &blend, ULW_ALPHA) != FALSE;
}

}  // namespace deskmaster::render
