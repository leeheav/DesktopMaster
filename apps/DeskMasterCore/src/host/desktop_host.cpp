#include "desktop_host.h"

#include <oleacc.h>
#include <windowsx.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <sstream>
#include <vector>

namespace deskmaster::host {

namespace {

constexpr DWORD kExNoRedirectionBitmap = 0x00200000u;

using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOEXW*);

struct FindWorkerContext {
    HWND defViewParent = nullptr;
    HWND shellDefView = nullptr;
};

BOOL CALLBACK EnumTopWindowsForDefView(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindWorkerContext*>(lParam);
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) > 0 && wcscmp(cls, L"WorkerW") == 0) {
        HWND defView = FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr);
        if (defView != nullptr) {
            ctx->defViewParent = hwnd;
            ctx->shellDefView = defView;
            return FALSE;
        }
    }
    return TRUE;
}

// Non-invasive Owner-Anchored Desktop Strategy (Win11 24H2+/26H2 Raised Desktop & Classic WorkerW):
// CRITICAL: Never creates a full-screen WS_CHILD window over Progman (which on Win11 24H2+/26H2
// with WS_EX_NOREDIRECTIONBITMAP obscures the wallpaper with a black backdrop and breaks child WS_EX_LAYERED!).
// Instead, anchors each Fence as a top-level WS_POPUP | WS_EX_LAYERED | WS_EX_TOOLWINDOW owned by
// Progman / WorkerW (GWLP_HWNDPARENT), preserving 100% untouched native wallpaper, crisp per-pixel alpha,
// Win+D retention, and invisibility in Alt+Tab / Win+Tab / Taskbar.
class OwnerAnchoredDesktopStrategy : public IDesktopHostStrategy {
public:
    void Detach() noexcept override {
        m_ownerHwnd = nullptr;
        m_visible = false;
    }

    void UpdateBounds(const RECT&) noexcept override {}

    void SetHostVisible(bool visible) noexcept override { m_visible = visible; }
    [[nodiscard]] bool IsHostVisible() const noexcept override { return m_visible; }
    [[nodiscard]] HWND GetHostHwnd() const noexcept override { return m_ownerHwnd; }
    [[nodiscard]] HWND GetDesktopOwnerHwnd() const noexcept override { return m_ownerHwnd; }

    [[nodiscard]] HostValidationResult Validate(const DesktopWindowTree& tree) const noexcept override {
        HostValidationResult res{};
        res.attachedToDesktopParent = (m_ownerHwnd != nullptr && IsWindow(m_ownerHwnd) && m_ownerHwnd == tree.defViewParent);
        res.isVisible = m_visible;
        res.excludedFromAltTab = true;  // Individual top-level fences enforce WS_EX_TOOLWINDOW
        res.valid = res.attachedToDesktopParent;
        res.detail = res.valid
            ? "Owner-anchored desktop layer active (native wallpaper untouched)."
            : "Desktop shell owner HWND invalid.";
        return res;
    }

protected:
    bool BindOwner(HWND ownerHwnd) noexcept {
        if (ownerHwnd == nullptr || !IsWindow(ownerHwnd)) {
            return false;
        }
        m_ownerHwnd = ownerHwnd;
        m_visible = true;
        return true;
    }

    HWND m_ownerHwnd = nullptr;
    bool m_visible = false;
};

class Win11RaisedDesktopStrategy final : public OwnerAnchoredDesktopStrategy {
public:
    [[nodiscard]] HostStrategyKind Kind() const noexcept override {
        return HostStrategyKind::Win11RaisedDesktop;
    }

    [[nodiscard]] bool CanApply(const DesktopWindowTree& tree) const noexcept override {
        return tree.isRaisedDesktop && tree.progman != nullptr && tree.defViewParent == tree.progman;
    }

    [[nodiscard]] bool Attach(HINSTANCE, const DesktopWindowTree& tree, DesktopHostCallbacks) override {
        return BindOwner(tree.progman);
    }
};

class ClassicWorkerWStrategy final : public OwnerAnchoredDesktopStrategy {
public:
    [[nodiscard]] HostStrategyKind Kind() const noexcept override {
        return HostStrategyKind::ClassicWorkerW;
    }

    [[nodiscard]] bool CanApply(const DesktopWindowTree& tree) const noexcept override {
        return tree.defViewParent != nullptr && tree.shellDefView != nullptr;
    }

    [[nodiscard]] bool Attach(HINSTANCE, const DesktopWindowTree& tree, DesktopHostCallbacks) override {
        return BindOwner(tree.defViewParent);
    }
};

class FallbackBottomMostStrategy final : public IDesktopHostStrategy {
public:
    [[nodiscard]] HostStrategyKind Kind() const noexcept override {
        return HostStrategyKind::FallbackBottomMost;
    }

    [[nodiscard]] bool CanApply(const DesktopWindowTree&) const noexcept override { return true; }

    [[nodiscard]] bool Attach(HINSTANCE, const DesktopWindowTree&, DesktopHostCallbacks) override {
        m_visible = true;
        return true;
    }

    void Detach() noexcept override { m_visible = false; }
    void UpdateBounds(const RECT&) noexcept override {}
    void SetHostVisible(bool visible) noexcept override { m_visible = visible; }
    [[nodiscard]] bool IsHostVisible() const noexcept override { return m_visible; }
    [[nodiscard]] HWND GetHostHwnd() const noexcept override { return nullptr; }
    [[nodiscard]] HWND GetDesktopOwnerHwnd() const noexcept override { return nullptr; }

    [[nodiscard]] HostValidationResult Validate(const DesktopWindowTree&) const noexcept override {
        return HostValidationResult{
            .valid = true,
            .isVisible = m_visible,
            .excludedFromAltTab = true,
            .attachedToDesktopParent = false,
            .detail = "Fallback bottom-most unowned mode active.",
        };
    }

private:
    bool m_visible = false;
};

}  // namespace

const char* ToString(HostStrategyKind kind) noexcept {
    switch (kind) {
        case HostStrategyKind::Win11RaisedDesktop:
            return "raised_desktop";
        case HostStrategyKind::ClassicWorkerW:
            return "classic_workerw";
        case HostStrategyKind::FallbackBottomMost:
            return "fallback";
        default:
            return "none";
    }
}

uint32_t QueryWindowsBuildNumber() noexcept {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        return 0;
    }
    auto* rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (rtlGetVersion == nullptr) {
        return 0;
    }
    OSVERSIONINFOEXW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (rtlGetVersion(&info) != 0) {
        return 0;
    }
    return info.dwBuildNumber;
}

DesktopWindowTree ProbeDesktopWindowTree() noexcept {
    DesktopWindowTree tree{};
    tree.osBuild = QueryWindowsBuildNumber();

    tree.virtualScreenRect.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    tree.virtualScreenRect.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    tree.virtualScreenRect.right = tree.virtualScreenRect.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    tree.virtualScreenRect.bottom = tree.virtualScreenRect.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);

    tree.progman = FindWindowW(L"Progman", nullptr);
    if (tree.progman != nullptr) {
        tree.progmanExStyle = static_cast<DWORD>(GetWindowLongPtrW(tree.progman, GWL_EXSTYLE));
        HWND directDefView = FindWindowExW(tree.progman, nullptr, L"SHELLDLL_DefView", nullptr);
        if (directDefView != nullptr) {
            tree.defViewParent = tree.progman;
            tree.shellDefView = directDefView;
        }
    }

    if (tree.shellDefView == nullptr) {
        FindWorkerContext ctx{};
        EnumWindows(EnumTopWindowsForDefView, reinterpret_cast<LPARAM>(&ctx));
        tree.defViewParent = ctx.defViewParent;
        tree.shellDefView = ctx.shellDefView;
    }

    if (tree.shellDefView != nullptr) {
        tree.nativeListView = FindWindowExW(tree.shellDefView, nullptr, L"SysListView32", nullptr);
    }

    tree.isRaisedDesktop = (tree.osBuild >= 26100u) && (tree.progman != nullptr) &&
        (tree.defViewParent == tree.progman) && ((tree.progmanExStyle & kExNoRedirectionBitmap) != 0);

    return tree;
}

bool RestoreNativeDesktopIconsNow() noexcept {
    const auto tree = ProbeDesktopWindowTree();
    if (tree.nativeListView == nullptr || !IsWindow(tree.nativeListView)) {
        return false;
    }
    ShowWindow(tree.nativeListView, SW_SHOW);
    RedrawWindow(
        tree.nativeListView,
        nullptr,
        nullptr,
        RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    return IsWindowVisible(tree.nativeListView) != FALSE;
}

DesktopHostManager::~DesktopHostManager() {
    EnableBlankClicks(nullptr, false);
    RestoreNativeIconsAndDismissGuard();
    Unmount();
}

bool DesktopHostManager::Mount(
    HINSTANCE hInstance,
    std::string_view preferredStrategy,
    DesktopHostCallbacks callbacks) {
    Unmount();
    m_callbacks = std::move(callbacks);
    m_tree = ProbeDesktopWindowTree();

    std::vector<std::unique_ptr<IDesktopHostStrategy>> candidates;
    if (preferredStrategy == "fallback") {
        candidates.push_back(std::make_unique<FallbackBottomMostStrategy>());
    } else if (preferredStrategy == "classic_workerw") {
        candidates.push_back(std::make_unique<ClassicWorkerWStrategy>());
        candidates.push_back(std::make_unique<FallbackBottomMostStrategy>());
    } else {
        candidates.push_back(std::make_unique<Win11RaisedDesktopStrategy>());
        candidates.push_back(std::make_unique<ClassicWorkerWStrategy>());
        candidates.push_back(std::make_unique<FallbackBottomMostStrategy>());
    }

    for (auto& candidate : candidates) {
        if (!candidate->CanApply(m_tree)) {
            continue;
        }
        if (candidate->Attach(hInstance, m_tree, m_callbacks)) {
            const auto val = candidate->Validate(m_tree);
            if (val.valid) {
                m_lastValidation = val;
                m_strategy = std::move(candidate);
                return true;
            }
            candidate->Detach();
        }
    }
    return false;
}

void DesktopHostManager::Unmount() noexcept {
    if (m_strategy) {
        m_strategy->Detach();
        m_strategy.reset();
    }
}

bool DesktopHostManager::ReMountOnExplorerRestart(HINSTANCE hInstance, std::string_view preferredStrategy) {
    const bool wasHidden = m_nativeIconsHidden;
    if (wasHidden) {
        RestoreNativeIconsAndDismissGuard();
    }
    const bool ok = Mount(hInstance, preferredStrategy, m_callbacks);
    if (ok && wasHidden && ActiveStrategyKind() != HostStrategyKind::FallbackBottomMost && !m_lastGuardPath.empty()) {
        (void)HideNativeIconsWithGuard(m_lastGuardPath);
    }
    return ok;
}

bool DesktopHostManager::HideNativeIconsWithGuard(const std::filesystem::path& guardExePath) {
    if (m_nativeIconsHidden) {
        return true;
    }
    if (ActiveStrategyKind() == HostStrategyKind::FallbackBottomMost) {
        return false;
    }
    if (m_tree.nativeListView == nullptr || !IsWindow(m_tree.nativeListView)) {
        m_tree = ProbeDesktopWindowTree();
    }
    if (m_tree.nativeListView == nullptr || !IsWindow(m_tree.nativeListView)) {
        return false;
    }

    m_lastGuardPath = guardExePath;
    const DWORD corePid = GetCurrentProcessId();
    const std::wstring cleanEventName = L"Local\\DeskMaster_CleanExit_" + std::to_wstring(corePid);

    if (m_cleanExitEvent != nullptr) {
        CloseHandle(m_cleanExitEvent);
        m_cleanExitEvent = nullptr;
    }
    m_cleanExitEvent = CreateEventW(nullptr, TRUE, FALSE, cleanEventName.c_str());
    if (m_cleanExitEvent == nullptr) {
        return false;
    }
    ResetEvent(m_cleanExitEvent);

    m_guardPid = 0;
    if (std::filesystem::exists(guardExePath)) {
        std::wostringstream cmd;
        cmd << L"\"" << guardExePath.wstring() << L"\" --pid=" << corePid << L" --clean-event=" << cleanEventName;
        std::wstring cmdMutable = cmd.str();

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(
                guardExePath.c_str(),
                cmdMutable.data(),
                nullptr,
                nullptr,
                FALSE,
                CREATE_NO_WINDOW,
                nullptr,
                nullptr,
                &si,
                &pi)) {
            m_guardPid = pi.dwProcessId;
            WaitForInputIdle(pi.hProcess, 100);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    ShowWindow(m_tree.nativeListView, SW_HIDE);
    m_nativeIconsHidden = true;
    return true;
}

void DesktopHostManager::RestoreNativeIconsAndDismissGuard() noexcept {
    if (m_cleanExitEvent != nullptr) {
        SetEvent(m_cleanExitEvent);
        CloseHandle(m_cleanExitEvent);
        m_cleanExitEvent = nullptr;
    }
    if (m_nativeIconsHidden) {
        (void)RestoreNativeDesktopIconsNow();
        m_nativeIconsHidden = false;
    }
    m_guardPid = 0;
}

void DesktopHostManager::SetHostVisible(bool visible) noexcept {
    if (m_strategy) {
        m_strategy->SetHostVisible(visible);
    }
}

bool DesktopHostManager::EnableBlankClicks(HWND controlWindow, bool enable) noexcept {
    m_clicks.Reset();
    if (m_mouseRegistered == enable) {
        return true;
    }
    // Observe button transitions without swallowing Explorer's native input.
    RAWINPUTDEVICE mouse{0x01, 0x02, static_cast<DWORD>(enable ? RIDEV_INPUTSINK : RIDEV_REMOVE), enable ? controlWindow : nullptr};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse))) {
        return false;
    }
    m_mouseRegistered = enable;
    return true;
}

void DesktopHostManager::OnRawMouseInput(HRAWINPUT input) {
    RAWINPUT raw{};
    UINT size = sizeof(raw);
    if (!m_mouseRegistered || !IsHostVisible() ||
        GetRawInputData(input, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1) ||
        raw.header.dwType != RIM_TYPEMOUSE) {
        return;
    }
    const auto buttons = raw.data.mouse.usButtonFlags;
    if (!buttons) {
        return;
    }
    const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    const auto down = swapped ? RI_MOUSE_RIGHT_BUTTON_DOWN : RI_MOUSE_LEFT_BUTTON_DOWN;
    const auto up = swapped ? RI_MOUSE_RIGHT_BUTTON_UP : RI_MOUSE_LEFT_BUTTON_UP;
    if (buttons != down && buttons != up) {
        m_clicks.Reset();
        return;
    }
    const DWORD pos = GetMessagePos();
    const POINT pt{GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
    const DWORD time = static_cast<DWORD>(GetMessageTime());
    const HWND hit = WindowFromPoint(pt);
    bool blank = hit && (hit == m_tree.shellDefView || hit == m_tree.defViewParent || hit == m_tree.progman);
    if (hit && hit == m_tree.nativeListView) {
        // In coexistence mode a ListView item must remain a normal file double-click.
        wil::com_ptr<IAccessible> object;
        VARIANT child{};
        VARIANT role{};
        blank = SUCCEEDED(AccessibleObjectFromPoint(pt, &object, &child)) && object &&
            child.vt == VT_I4 && child.lVal == CHILDID_SELF &&
            SUCCEEDED(object->get_accRole(child, &role)) && role.vt == VT_I4 && role.lVal == ROLE_SYSTEM_LIST;
        VariantClear(&role);
        VariantClear(&child);
    }
    if (m_clicks.OnButton(buttons == down, blank, pt, time) && m_callbacks.onBlankDoubleClick) {
        m_callbacks.onBlankDoubleClick();
    }
}

void DesktopHostManager::UpdateDesktopBounds() noexcept {
    m_tree = ProbeDesktopWindowTree();
    if (m_strategy) {
        m_strategy->UpdateBounds(m_tree.virtualScreenRect);
    }
}

bool DesktopHostManager::IsHostVisible() const noexcept {
    return m_strategy ? m_strategy->IsHostVisible() : false;
}

HostStrategyKind DesktopHostManager::ActiveStrategyKind() const noexcept {
    return m_strategy ? m_strategy->Kind() : HostStrategyKind::None;
}

HWND DesktopHostManager::GetHostHwnd() const noexcept {
    return m_strategy ? m_strategy->GetHostHwnd() : nullptr;
}

HWND DesktopHostManager::GetDesktopOwnerHwnd() const noexcept {
    return m_strategy ? m_strategy->GetDesktopOwnerHwnd() : nullptr;
}

}  // namespace deskmaster::host
