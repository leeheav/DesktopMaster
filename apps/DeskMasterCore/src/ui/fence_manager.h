#pragma once

#include "deskmaster/desktop_model.h"
#include "deskmaster/monitor_layout.h"
#include "deskmaster/theme_profile.h"
#include "deskmaster/wallpaper_composer.h"
#include "render/fence_renderer.h"
#include "render/icon_cache.h"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace deskmaster::ui {

struct FenceManagerCallbacks {
    std::function<void()> onModelMutated;
    std::function<void(const std::string& portalGroupId)> onPortalDirectoryChanged;
    std::function<void()> onRequestRescanDesktop;
};

// Manages per-fence WS_CHILD | WS_EX_LAYERED windows hosted inside the DesktopHost window.
// Supports edge/sibling snapping, roll-up collapse, OLE drag/drop, inline F2 rename,
// layered context menus, and blank-desktop double-click toggle.
class FenceManager {
public:
    FenceManager(
        HINSTANCE hInstance,
        model::DesktopWorkspaceModel& model,
        render::AsyncIconCache& iconCache,
        FenceManagerCallbacks callbacks);
    ~FenceManager();

    FenceManager(const FenceManager&) = delete;
    FenceManager& operator=(const FenceManager&) = delete;

    void AttachToHost(HWND desktopHostHwnd);
    void DetachAll() noexcept;

    // Synchronizes child HWNDs with DesktopWorkspaceModel groups and renders dirty fences.
    void SyncAndRenderAll();
    void RenderGroup(const std::string& groupId);
    void OnIconReady(const std::string& itemId);

    bool ResizeGroup(const std::string& id, float width, float height);
    void SetToolsPaused(bool paused);
    void SetAllFencesVisible(bool visible);
    void ToggleAllFencesVisible();
    void SetActiveTheme(const theme::ThemeConfig& theme);
    void SetCurrentWallpaperPath(const std::filesystem::path& wallpaperPath);
    void ApplyScene(const theme::SceneProfile& profile, const theme::ThemeConfig& theme,
                    const std::filesystem::path& wallpaperPath);
    void AlignGroupsToWallpaperAreas(const std::vector<wallpaper::WallpaperAreaSpec>& areas);
    void RelayoutForMonitors(const std::vector<wallpaper::MonitorDescriptor>& liveMonitors);
    void ReleaseTransientCachesForLowPower();
    void RefreshAccessibilityState();

    [[nodiscard]] bool AreFencesVisible() const noexcept { return m_allVisible; }
    [[nodiscard]] bool IsHighContrastActive() const noexcept { return m_highContrastActive; }
    [[nodiscard]] size_t GetTemporarilyMigratedGroupCount() const noexcept { return m_migratedGroupCount; }
    [[nodiscard]] uint64_t GetSuccessfulRenderCount() const noexcept { return m_renderSuccessCount; }
    [[nodiscard]] const theme::ThemeConfig& GetActiveTheme() const noexcept { return m_activeTheme; }

private:
    struct FenceWindowEntry;

    HINSTANCE m_hInstance = nullptr;
    HWND m_desktopHostHwnd = nullptr;
    model::DesktopWorkspaceModel& m_model;
    render::AsyncIconCache& m_iconCache;
    FenceManagerCallbacks m_callbacks;
    render::FenceRenderer m_renderer;

    theme::ThemeConfig m_activeTheme{};
    std::filesystem::path m_currentWallpaperPath;
    std::unordered_set<std::string> m_profileHiddenGroupIds;
    std::vector<RECT> m_wallpaperSnapAreasPx;

    std::unordered_map<std::string, std::unique_ptr<FenceWindowEntry>> m_windows;
    bool m_toolsPaused = false;
    bool m_allVisible = true;
    bool m_highContrastActive = false;
    size_t m_migratedGroupCount = 0;
    uint64_t m_renderSuccessCount = 0;

    void RefreshStaticBlurTileForEntry(FenceWindowEntry& entry);
    void InvalidateAllStaticBlurTiles();
    void FocusNextVisibleFence(const std::string& currentGroupId, bool reverse);

    static LRESULT CALLBACK FenceWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    bool EnsureFenceClassRegistered();
    void CreateWindowForGroup(const model::DesktopGroup& group);
    RECT ComputeWorkAreaRect() const;
    RECT ComputePixelRectForGroup(const model::DesktopGroup& group) const;
    void ApplyEdgeAndSiblingSnapping(const std::string& movingGroupId, RECT& rect) const;
    void ConstrainRect(const model::DesktopGroup& group, RECT& rect, float dpi) const;
    void CommitPixelRectToModel(const std::string& groupId, const RECT& rect);
    void ShowItemContextMenu(FenceWindowEntry& entry, const model::DesktopItem& item, POINT screenPt);
    void ShowFenceContextMenu(FenceWindowEntry& entry, POINT screenPt);
    void BeginInlineRename(FenceWindowEntry& entry, const model::DesktopItem& item);
    void BeginGroupRename(FenceWindowEntry& entry, bool editNote = false);
    void FinishInlineRename(FenceWindowEntry& entry, bool commit);
};

}  // namespace deskmaster::ui
