#pragma once

#include "deskmaster/desktop_model.h"
#include "deskmaster/theme_profile.h"
#include "icon_cache.h"
#include "ui/tool_cards.h"

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace deskmaster::render {

enum class FenceHitRegion : uint8_t {
    None = 0,
    TitleBar,
    RollUpButton,
    ViewModeButton,
    PortalUpButton,
    Item,
    ContentEmpty,
    ToolButton,
    ResizeRight,
    ResizeBottom,
    ResizeBottomRight,
};

struct FenceHitTestResult {
    FenceHitRegion region = FenceHitRegion::None;
    int itemIndex = -1;
};

struct FenceRenderInput {
    const model::DesktopGroup* group = nullptr;
    const tools::View* tool = nullptr;
    const theme::ThemeConfig* theme = nullptr;
    const theme::StaticBackdropTile* staticBlurTile = nullptr;
    std::vector<const model::DesktopItem*> items;
    int widthPx = 320;
    int heightPx = 300;
    float dpiScale = 1.0f;
    float scrollOffsetPx = 0.0f;
    int hoveredItemIndex = -1;
    int selectedItemIndex = -1;
    bool isDropTargetActive = false;
    bool hasKeyboardFocus = false;
    bool highContrastMode = false;
};

struct FenceLayoutMetrics {
    float titleBarHeightPx = 34.0f;
    float contentMaxScrollPx = 0.0f;
    int gridColumns = 1;
};

// Pure CPU Direct2D + DirectWrite + WIC offscreen renderer (ZERO d3d11.dll loaded!).
// Renders on demand into a temporary per-fence DIB, pushes via UpdateLayeredWindow, and frees the DIB immediately.
class FenceRenderer {
public:
    FenceRenderer();
    ~FenceRenderer();

    FenceRenderer(const FenceRenderer&) = delete;
    FenceRenderer& operator=(const FenceRenderer&) = delete;

    [[nodiscard]] bool Initialize();

    // Renders the fence and submits directly to a WS_EX_LAYERED window via UpdateLayeredWindow.
    // Returns false if Direct2D/WIC or UpdateLayeredWindow fails.
    [[nodiscard]] bool RenderToLayeredWindow(
        HWND hwnd,
        POINT windowPos,
        const FenceRenderInput& input,
        AsyncIconCache& iconCache,
        FenceLayoutMetrics* outMetrics = nullptr);

    [[nodiscard]] static FenceHitTestResult HitTest(const FenceRenderInput& input, POINT clientPt);
    [[nodiscard]] static float ComputeTitleBarHeightPx(float dpiScale) noexcept { return 42.0f * dpiScale; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace deskmaster::render
