#pragma once

#include "desktop_click.h"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace deskmaster::host {

enum class HostStrategyKind {
    None,
    Win11RaisedDesktop,
    ClassicWorkerW,
    FallbackBottomMost,
};

[[nodiscard]] const char* ToString(HostStrategyKind kind) noexcept;

struct DesktopWindowTree {
    uint32_t osBuild = 0;
    HWND progman = nullptr;
    HWND defViewParent = nullptr;
    HWND shellDefView = nullptr;
    HWND nativeListView = nullptr;
    DWORD progmanExStyle = 0;
    RECT virtualScreenRect{};
    bool isRaisedDesktop = false;
};

struct HostValidationResult {
    bool valid = false;
    bool isVisible = false;
    bool excludedFromAltTab = false;
    bool attachedToDesktopParent = false;
    std::string detail;
};

[[nodiscard]] uint32_t QueryWindowsBuildNumber() noexcept;
[[nodiscard]] DesktopWindowTree ProbeDesktopWindowTree() noexcept;

// Emergency & graceful restoration of native SysListView32 desktop icons (zero registry modification).
bool RestoreNativeDesktopIconsNow() noexcept;

struct DesktopHostCallbacks {
    std::function<void()> onBlankDoubleClick;
    std::function<void(POINT screenPt)> onBlankContextMenu;
};

class IDesktopHostStrategy {
public:
    virtual ~IDesktopHostStrategy() = default;

    [[nodiscard]] virtual HostStrategyKind Kind() const noexcept = 0;
    [[nodiscard]] virtual bool CanApply(const DesktopWindowTree& tree) const noexcept = 0;
    [[nodiscard]] virtual bool Attach(HINSTANCE hInstance, const DesktopWindowTree& tree, DesktopHostCallbacks callbacks) = 0;
    virtual void Detach() noexcept = 0;
    virtual void UpdateBounds(const RECT& virtualScreenRect) noexcept = 0;
    virtual void SetHostVisible(bool visible) noexcept = 0;
    [[nodiscard]] virtual bool IsHostVisible() const noexcept = 0;
    [[nodiscard]] virtual HWND GetHostHwnd() const noexcept = 0;
    [[nodiscard]] virtual HWND GetDesktopOwnerHwnd() const noexcept = 0;
    [[nodiscard]] virtual HostValidationResult Validate(const DesktopWindowTree& tree) const noexcept = 0;
};

class DesktopHostManager {
public:
    DesktopHostManager() = default;
    ~DesktopHostManager();

    DesktopHostManager(const DesktopHostManager&) = delete;
    DesktopHostManager& operator=(const DesktopHostManager&) = delete;

    // preferredStrategy: "auto" | "raised_desktop" | "classic_workerw" | "fallback"
    [[nodiscard]] bool Mount(
        HINSTANCE hInstance,
        std::string_view preferredStrategy = "auto",
        DesktopHostCallbacks callbacks = {});
    void Unmount() noexcept;

    // Handles explorer.exe restart (TaskbarCreated): re-probes and re-mounts cleanly.
    [[nodiscard]] bool ReMountOnExplorerRestart(HINSTANCE hInstance, std::string_view preferredStrategy = "auto");

    // Hides SysListView32 at runtime and spawns DeskMasterGuard.exe for crash/kill recovery.
    [[nodiscard]] bool HideNativeIconsWithGuard(const std::filesystem::path& guardExePath);
    void RestoreNativeIconsAndDismissGuard() noexcept;

    void SetHostVisible(bool visible) noexcept;
    void UpdateDesktopBounds() noexcept;
    bool EnableBlankClicks(HWND controlWindow, bool enable) noexcept;
    void OnRawMouseInput(HRAWINPUT input);
    [[nodiscard]] bool BlankClicksEnabled() const noexcept { return m_mouseRegistered; }
    [[nodiscard]] bool IsHostVisible() const noexcept;
    [[nodiscard]] HostStrategyKind ActiveStrategyKind() const noexcept;
    [[nodiscard]] HWND GetHostHwnd() const noexcept;
    [[nodiscard]] HWND GetDesktopOwnerHwnd() const noexcept;
    [[nodiscard]] const DesktopWindowTree& GetDesktopTree() const noexcept { return m_tree; }
    [[nodiscard]] const HostValidationResult& GetLastValidation() const noexcept { return m_lastValidation; }
    [[nodiscard]] bool AreNativeIconsHidden() const noexcept { return m_nativeIconsHidden; }
    [[nodiscard]] uint32_t GetGuardPid() const noexcept { return m_guardPid; }

private:
    DesktopWindowTree m_tree{};
    HostValidationResult m_lastValidation{};
    DesktopHostCallbacks m_callbacks{};
    DesktopClickTracker m_clicks;
    bool m_mouseRegistered = false;
    std::unique_ptr<IDesktopHostStrategy> m_strategy;

    bool m_nativeIconsHidden = false;
    HANDLE m_cleanExitEvent = nullptr;
    uint32_t m_guardPid = 0;
    std::filesystem::path m_lastGuardPath;
};

}  // namespace deskmaster::host
