#include "fence_manager.h"

#include "deskmaster/shell_enumerator.h"
#include "shell/file_actions.h"
#include "shell/ole_drag_drop.h"

#include <ole2.h>
#include <shellapi.h>
#include <uiautomation.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>

namespace deskmaster::ui {

namespace {

constexpr wchar_t kFenceWndClass[] = L"DeskMasterFenceWindow_v1";
constexpr int kSnapThresholdPx = 10;
constexpr int kMinFenceW = 180;
constexpr int kMinFenceH = 120;
constexpr int kDragStartThresholdPx = 6;

// Context menu command IDs
constexpr UINT kCmdItemOpen = 50001;
constexpr UINT kCmdItemOpenLocation = 50002;
constexpr UINT kCmdItemCopy = 50003;
constexpr UINT kCmdItemCut = 50004;
constexpr UINT kCmdItemRename = 50005;
constexpr UINT kCmdItemTogglePin = 50006;
constexpr UINT kCmdItemRecycle = 50007;
constexpr UINT kCmdItemProperties = 50008;
constexpr UINT kCmdItemSystemMenu = 50009;
constexpr UINT kCmdItemNewCard = 50010;
constexpr UINT kCmdItemAuto = 50011;
constexpr UINT kCmdNewCard = 51100;
constexpr UINT kCmdEditNote = 51101;
constexpr UINT kCmdSizeBase = 51110;
constexpr UINT kCmdToolBase = 51200;
constexpr UINT_PTR kToolTimer = 801;
constexpr UINT kCmdItemMoveGroupBase = 50100;  // up to +99

constexpr UINT kCmdFenceToggleView = 51001;
constexpr UINT kCmdFenceToggleRollUp = 51002;
constexpr UINT kCmdFenceToggleLock = 51003;
constexpr UINT kCmdFencePaste = 51004;
constexpr UINT kCmdFenceOpenPortalDir = 51005;
constexpr UINT kCmdFenceDelete = 51006;
constexpr UINT kCmdFenceRename = 51007;
constexpr UINT kCmdFenceSortCustom = 51010;
constexpr UINT kCmdFenceSortName = 51011;
constexpr UINT kCmdFenceSortType = 51012;
constexpr UINT kCmdFenceSortSize = 51013;
constexpr UINT kCmdFenceSortMtime = 51014;

constexpr UINT kWmInlineRenameFinish = WM_APP + 201;  // wParam: 1=commit, 0=cancel
constexpr wchar_t kPropOrigEditProc[] = L"DMOrigEditProc";
constexpr wchar_t kPropTargetFenceHwnd[] = L"DMTargetFenceHwnd";
constexpr wchar_t kPropRenameHandled[] = L"DMRenameHandled";

std::wstring TrimWhitespace(std::wstring_view sv) {
    const size_t start = sv.find_first_not_of(L" \t\r\n");
    if (start == std::wstring_view::npos) {
        return {};
    }
    const size_t end = sv.find_last_not_of(L" \t\r\n");
    return std::wstring(sv.substr(start, end - start + 1));
}

LRESULT CALLBACK InlineRenameEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto origProc = reinterpret_cast<WNDPROC>(GetPropW(hwnd, kPropOrigEditProc));
    auto targetFence = reinterpret_cast<HWND>(GetPropW(hwnd, kPropTargetFenceHwnd));

    const bool multiline = (GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_MULTILINE) != 0;
    const bool insertLine = multiline && !(GetKeyState(VK_CONTROL) & 0x8000);
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN && !insertLine) {
            if (GetPropW(hwnd, kPropRenameHandled) == nullptr) {
                SetPropW(hwnd, kPropRenameHandled, reinterpret_cast<HANDLE>(1));
                if (targetFence != nullptr) {
                    PostMessageW(targetFence, kWmInlineRenameFinish, 1, 0);
                }
            }
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (GetPropW(hwnd, kPropRenameHandled) == nullptr) {
                SetPropW(hwnd, kPropRenameHandled, reinterpret_cast<HANDLE>(1));
                if (targetFence != nullptr) {
                    PostMessageW(targetFence, kWmInlineRenameFinish, 0, 0);
                }
            }
            return 0;
        }
    } else if (msg == WM_CHAR) {
        if ((!insertLine && (wParam == L'\r' || wParam == L'\n')) || wParam == 27) {
            return 0;
        }
    } else if (msg == WM_KILLFOCUS) {
        if (GetPropW(hwnd, kPropRenameHandled) == nullptr) {
            SetPropW(hwnd, kPropRenameHandled, reinterpret_cast<HANDLE>(1));
            if (targetFence != nullptr) {
                PostMessageW(targetFence, kWmInlineRenameFinish, 1, 0);
            }
        }
    } else if (msg == WM_NCDESTROY) {
        RemovePropW(hwnd, kPropOrigEditProc);
        RemovePropW(hwnd, kPropTargetFenceHwnd);
        RemovePropW(hwnd, kPropRenameHandled);
    }

    return (origProc != nullptr) ? CallWindowProcW(origProc, hwnd, msg, wParam, lParam)
                                 : DefWindowProcW(hwnd, msg, wParam, lParam);
}

float GetDpiScaleForWindow(HWND hwnd) {
    const UINT dpi = (hwnd != nullptr) ? GetDpiForWindow(hwnd) : 96u;
    return (dpi > 0) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
}

bool QuerySystemHighContrast() noexcept {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
        return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return false;
}

// Lightweight UI Automation Provider (FR-132): exposes fence name, item count & focusability to screen readers.
class FenceUiaProvider final : public IRawElementProviderSimple {
public:
    FenceUiaProvider(HWND hwnd, std::wstring name, std::wstring automationId)
        : m_hwnd(hwnd), m_name(std::move(name)), m_automationId(std::move(automationId)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IRawElementProviderSimple) {
            *ppv = static_cast<IRawElementProviderSimple*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --m_ref;
        if (n == 0) {
            delete this;
        }
        return n;
    }

    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* pRetVal) override {
        if (pRetVal == nullptr) {
            return E_INVALIDARG;
        }
        *pRetVal = ProviderOptions_ServerSideProvider;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** pRetVal) override {
        if (pRetVal != nullptr) {
            *pRetVal = nullptr;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID propertyId, VARIANT* pRetVal) override {
        if (pRetVal == nullptr) {
            return E_INVALIDARG;
        }
        VariantInit(pRetVal);
        switch (propertyId) {
            case UIA_ControlTypePropertyId:
                pRetVal->vt = VT_I4;
                pRetVal->lVal = UIA_PaneControlTypeId;
                break;
            case UIA_NamePropertyId:
                pRetVal->vt = VT_BSTR;
                pRetVal->bstrVal = SysAllocString(m_name.c_str());
                break;
            case UIA_AutomationIdPropertyId:
                pRetVal->vt = VT_BSTR;
                pRetVal->bstrVal = SysAllocString(m_automationId.c_str());
                break;
            case UIA_IsKeyboardFocusablePropertyId:
                pRetVal->vt = VT_BOOL;
                pRetVal->boolVal = VARIANT_TRUE;
                break;
            case UIA_HasKeyboardFocusPropertyId:
                pRetVal->vt = VT_BOOL;
                pRetVal->boolVal = (GetFocus() == m_hwnd) ? VARIANT_TRUE : VARIANT_FALSE;
                break;
            default:
                break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** pRetVal) override {
        return UiaHostProviderFromHwnd(m_hwnd, pRetVal);
    }

private:
    std::atomic<ULONG> m_ref{1};
    HWND m_hwnd = nullptr;
    std::wstring m_name;
    std::wstring m_automationId;
};

}  // namespace

struct FenceManager::FenceWindowEntry {
    FenceManager* owner = nullptr;
    std::string groupId;
    HWND hwnd = nullptr;
    wil::com_ptr<IDropTarget> dropTarget;

    RECT pixelRect{};
    float scrollOffsetPx = 0.0f;
    float maxScrollPx = 0.0f;
    int gridColumns = 1;
    int hoveredIndex = -1;
    int selectedIndex = -1;
    bool hasKeyboardFocus = false;
    bool dropHighlight = false;
    bool hoverExpanded = false;
    bool trackingMouseLeave = false;

    // Drag / resize state
    bool draggingWindow = false;
    render::FenceHitRegion resizeMode = render::FenceHitRegion::None;
    POINT dragStartScreen{};
    RECT dragStartRect{};

    // Outbound item drag detection
    bool potentialItemDrag = false;
    int dragItemIndex = -1;
    POINT dragItemStartClient{};

    // Inline rename control (floating WS_POPUP EDIT so it renders crisply over WS_EX_LAYERED fences)
    HWND renameEditHwnd = nullptr;
    HFONT renameFont = nullptr;
    bool renamingGroupTitle = false;
    bool editingNote = false;
    tools::State toolState;
    tools::View toolView;
    bool toolDirty = true;
    UINT refreshMs = 0;
    std::string renamingItemId;

    // FR-094 precomputed static frosted-glass backdrop tile (recomputed only on wallpaper/theme/drop change)
    theme::StaticBackdropTile staticBlurTile;
    bool blurTileDirty = true;
};

FenceManager::FenceManager(
    HINSTANCE hInstance,
    model::DesktopWorkspaceModel& model,
    render::AsyncIconCache& iconCache,
    FenceManagerCallbacks callbacks)
    : m_hInstance(hInstance),
      m_model(model),
      m_iconCache(iconCache),
      m_callbacks(std::move(callbacks)) {}

FenceManager::~FenceManager() {
    DetachAll();
}

bool FenceManager::EnsureFenceClassRegistered() {
    WNDCLASSEXW existing{};
    if (GetClassInfoExW(m_hInstance, kFenceWndClass, &existing)) {
        return true;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = FenceWndProc;
    wc.hInstance = m_hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kFenceWndClass;
    return RegisterClassExW(&wc) != 0;
}

void FenceManager::AttachToHost(HWND desktopOwnerHwnd) {
    DetachAll();
    m_desktopHostHwnd = desktopOwnerHwnd;
    m_highContrastActive = QuerySystemHighContrast();
    (void)m_renderer.Initialize();
    SyncAndRenderAll();
}

void FenceManager::DetachAll() noexcept {
    for (auto& [_, entry] : m_windows) {
        if (entry) {
            if (entry->renameEditHwnd != nullptr) {
                DestroyWindow(entry->renameEditHwnd);
                entry->renameEditHwnd = nullptr;
            }
            if (entry->renameFont != nullptr) {
                DeleteObject(entry->renameFont);
                entry->renameFont = nullptr;
            }
            if (entry->hwnd != nullptr) {
                RevokeDragDrop(entry->hwnd);
                DestroyWindow(entry->hwnd);
                entry->hwnd = nullptr;
            }
        }
    }
    m_windows.clear();
    m_desktopHostHwnd = nullptr;
}

RECT FenceManager::ComputeWorkAreaRect() const {
    RECT work{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        return work;
    }
    work.left = 0;
    work.top = 0;
    work.right = GetSystemMetrics(SM_CXSCREEN);
    work.bottom = GetSystemMetrics(SM_CYSCREEN);
    return work;
}

RECT FenceManager::ComputePixelRectForGroup(const model::DesktopGroup& group) const {
    const RECT work = ComputeWorkAreaRect();
    const int workW = std::max(640, static_cast<int>(work.right - work.left));
    const int workH = std::max(480, static_cast<int>(work.bottom - work.top));

    const int x = work.left + static_cast<int>(std::round(group.rect.x * static_cast<float>(workW)));
    const int y = work.top + static_cast<int>(std::round(group.rect.y * static_cast<float>(workH)));
    const int w = std::max(kMinFenceW, static_cast<int>(std::round(group.rect.w * static_cast<float>(workW))));
    const int h = std::max(kMinFenceH, static_cast<int>(std::round(group.rect.h * static_cast<float>(workH))));
    RECT result{x, y, x + w, y + h};
    ConstrainRect(group, result, static_cast<float>(GetDpiForSystem()) / 96);
    return result;
}

void FenceManager::ConstrainRect(const model::DesktopGroup& group, RECT& rect, float dpi) const {
    const auto work = ComputeWorkAreaRect();
    const LONG minW = std::max<LONG>(kMinFenceW, static_cast<LONG>(208 * dpi));
    const LONG minH = std::max<LONG>(kMinFenceH, static_cast<LONG>(
        (group.toolId == "calendar" ? 276 : group.toolId == "timer" ? 176 : 142) * dpi));
    const LONG width = std::min(work.right - work.left, std::max(minW, rect.right - rect.left));
    const LONG height = std::min(work.bottom - work.top, std::max(minH, rect.bottom - rect.top));
    rect.left = std::clamp(rect.left, work.left, work.right - width);
    rect.top = std::clamp(rect.top, work.top, work.bottom - height);
    rect.right = rect.left + width;
    rect.bottom = rect.top + height;
}

bool FenceManager::ResizeGroup(const std::string& id, float width, float height) {
    auto* group = m_model.FindGroup(id);
    const auto it = m_windows.find(id);
    if (!group || group->locked || it == m_windows.end() ||
        !(width >= 0.10f && width <= 1 && height >= 0.08f && height <= 1)) return false;
    auto& entry = *it->second;
    auto resized = *group;
    resized.rect.w = width;
    resized.rect.h = height;
    entry.pixelRect = ComputePixelRectForGroup(resized);
    entry.blurTileDirty = true;
    CommitPixelRectToModel(id, entry.pixelRect);
    RenderGroup(id);
    return true;
}

void FenceManager::ApplyEdgeAndSiblingSnapping(const std::string& movingGroupId, RECT& rect) const {
    const RECT work = ComputeWorkAreaRect();
    const int w = rect.right - rect.left;
    const int h = rect.bottom - rect.top;

    // Snap to work-area screen edges
    if (std::abs(rect.left - work.left) <= kSnapThresholdPx) {
        rect.left = work.left;
        rect.right = rect.left + w;
    } else if (std::abs(rect.right - work.right) <= kSnapThresholdPx) {
        rect.right = work.right;
        rect.left = rect.right - w;
    }
    if (std::abs(rect.top - work.top) <= kSnapThresholdPx) {
        rect.top = work.top;
        rect.bottom = rect.top + h;
    } else if (std::abs(rect.bottom - work.bottom) <= kSnapThresholdPx) {
        rect.bottom = work.bottom;
        rect.top = rect.bottom - h;
    }

    // Snap to sibling fences (left/right/top/bottom alignment + 8px gap)
    constexpr int kGap = 8;
    for (const auto& [id, other] : m_windows) {
        if (id == movingGroupId || !other) {
            continue;
        }
        const RECT& o = other->pixelRect;
        if (std::abs(rect.left - (o.right + kGap)) <= kSnapThresholdPx) {
            rect.left = o.right + kGap;
            rect.right = rect.left + w;
        } else if (std::abs((rect.right + kGap) - o.left) <= kSnapThresholdPx) {
            rect.right = o.left - kGap;
            rect.left = rect.right - w;
        } else if (std::abs(rect.left - o.left) <= kSnapThresholdPx) {
            rect.left = o.left;
            rect.right = rect.left + w;
        }

        if (std::abs(rect.top - (o.bottom + kGap)) <= kSnapThresholdPx) {
            rect.top = o.bottom + kGap;
            rect.bottom = rect.top + h;
        } else if (std::abs((rect.bottom + kGap) - o.top) <= kSnapThresholdPx) {
            rect.bottom = o.top - kGap;
            rect.top = rect.bottom - h;
        } else if (std::abs(rect.top - o.top) <= kSnapThresholdPx) {
            rect.top = o.top;
            rect.bottom = rect.top + h;
        }
    }
}

void FenceManager::CommitPixelRectToModel(const std::string& groupId, const RECT& rect) {
    const RECT work = ComputeWorkAreaRect();
    const float workW = static_cast<float>(std::max(640, static_cast<int>(work.right - work.left)));
    const float workH = static_cast<float>(std::max(480, static_cast<int>(work.bottom - work.top)));

    model::RelativeRect rel{};
    rel.x = std::clamp(static_cast<float>(rect.left - work.left) / workW, 0.0f, 0.95f);
    rel.y = std::clamp(static_cast<float>(rect.top - work.top) / workH, 0.0f, 0.95f);
    rel.w = std::clamp(static_cast<float>(rect.right - rect.left) / workW, 0.10f, 1.0f);
    rel.h = std::clamp(static_cast<float>(rect.bottom - rect.top) / workH, 0.08f, 1.0f);
    (void)m_model.SetGroupRect(groupId, rel);
    if (m_callbacks.onModelMutated) {
        m_callbacks.onModelMutated();
    }
}

void FenceManager::CreateWindowForGroup(const model::DesktopGroup& group) {
    if (!EnsureFenceClassRegistered()) {
        return;
    }

    auto entry = std::make_unique<FenceWindowEntry>();
    entry->owner = this;
    entry->groupId = group.id;
    entry->pixelRect = ComputePixelRectForGroup(group);

    const int w = entry->pixelRect.right - entry->pixelRect.left;
    const int h = entry->pixelRect.bottom - entry->pixelRect.top;

    // Create as TOP-LEVEL WS_POPUP | WS_EX_LAYERED | WS_EX_TOOLWINDOW owned by Progman/WorkerW:
    // - 100% native per-pixel alpha via UpdateLayeredWindow on Win11 22H2/23H2/24H2/26H2
    // - Zero full-screen child overlay over Progman -> NEVER blacks out system wallpaper!
    // - Owned by Progman (GWLP_HWNDPARENT) + pinned to HWND_BOTTOM -> survives Win+D, stays below apps, hidden from Alt+Tab!
    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kFenceWndClass,
        group.title.c_str(),
        WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        entry->pixelRect.left,
        entry->pixelRect.top,
        w,
        h,
        nullptr,
        nullptr,
        m_hInstance,
        entry.get());
    if (hwnd == nullptr) {
        return;
    }
    if (m_desktopHostHwnd != nullptr && IsWindow(m_desktopHostHwnd)) {
        SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(m_desktopHostHwnd));
    }
    SetWindowPos(hwnd, HWND_BOTTOM, entry->pixelRect.left, entry->pixelRect.top, w, h, SWP_NOACTIVATE);
    entry->hwnd = hwnd;

    // Register per-fence OLE IDropTarget for bidirectional drag & drop
    FenceWindowEntry* rawEntry = entry.get();
    entry->dropTarget.attach(shell::CreateFenceDropTarget(shell::FenceDropCallbacks{
        .onHoverChanged =
            [this, rawEntry](bool active) {
                rawEntry->dropHighlight = active;
                RenderGroup(rawEntry->groupId);
            },
        .onDropped =
            [this, rawEntry](const shell::DropPayload& payload) {
                const auto* targetGroup = m_model.FindGroup(rawEntry->groupId);
                if (!targetGroup || targetGroup->type == model::GroupType::Tool) {
                    return;
                }
                if (targetGroup->type == model::GroupType::FolderPortal) {
                    // Drop onto Folder Portal transfers real files safely via IFileOperation
                    if (!payload.externalFilePaths.empty()) {
                        (void)shell::TransferFilesToDirectory(
                            rawEntry->hwnd,
                            payload.externalFilePaths,
                            targetGroup->portalCurrentDirectory,
                            payload.preferMove);
                        if (m_callbacks.onPortalDirectoryChanged) {
                            m_callbacks.onPortalDirectoryChanged(targetGroup->id);
                        }
                    }
                    return;
                }

                // Drop onto Virtual Fence:
                if (payload.isInternalVirtualDrag && !payload.internalItemId.empty()) {
                    // Pure virtual reassignment (zero real file move!)
                    if (m_model.MoveItemToVirtualGroup(payload.internalItemId, targetGroup->id)) {
                        SyncAndRenderAll();
                        if (m_callbacks.onModelMutated) {
                            m_callbacks.onModelMutated();
                        }
                    }
                } else if (!payload.externalFilePaths.empty()) {
                    // External drop into virtual desktop fence -> transfer to User Desktop
                    const auto userDesktop = shell::GetUserDesktopPath();
                    if (!userDesktop.empty()) {
                        (void)shell::TransferFilesToDirectory(
                            rawEntry->hwnd, payload.externalFilePaths, userDesktop.wstring(), payload.preferMove);
                        if (m_callbacks.onRequestRescanDesktop) {
                            m_callbacks.onRequestRescanDesktop();
                        }
                    }
                }
            },
    }));
    if (group.type != model::GroupType::Tool) {
        (void)RegisterDragDrop(hwnd, entry->dropTarget.get());
    }

    const bool shouldShow = m_allVisible && group.visible && !m_profileHiddenGroupIds.contains(group.id);
    ShowWindow(hwnd, shouldShow ? SW_SHOWNOACTIVATE : SW_HIDE);

    const std::string id = group.id;
    m_windows[id] = std::move(entry);
    RenderGroup(id);
}

void FenceManager::SyncAndRenderAll() {
    // Remove windows for deleted groups
    for (auto it = m_windows.begin(); it != m_windows.end();) {
        if (m_model.FindGroup(it->first) == nullptr) {
            if (it->second) {
                if (it->second->renameEditHwnd != nullptr) {
                    DestroyWindow(it->second->renameEditHwnd);
                    it->second->renameEditHwnd = nullptr;
                }
                if (it->second->renameFont != nullptr) {
                    DeleteObject(it->second->renameFont);
                    it->second->renameFont = nullptr;
                }
                if (it->second->hwnd != nullptr) {
                    RevokeDragDrop(it->second->hwnd);
                    DestroyWindow(it->second->hwnd);
                }
            }
            it = m_windows.erase(it);
        } else {
            ++it;
        }
    }

    // Create missing windows and re-render all active groups
    for (const auto& group : m_model.GetGroups()) {
        auto it = m_windows.find(group.id);
        if (it == m_windows.end()) {
            CreateWindowForGroup(group);
        } else {
            SetWindowTextW(it->second->hwnd, group.title.c_str());
            const bool hiddenByProfile = m_profileHiddenGroupIds.count(group.id) > 0;
            const bool shouldShow = m_allVisible && group.visible && !hiddenByProfile;
            ShowWindow(it->second->hwnd, shouldShow ? SW_SHOWNOACTIVATE : SW_HIDE);
            if (shouldShow) {
                RenderGroup(group.id);
            }
        }
    }
}

void FenceManager::RefreshStaticBlurTileForEntry(FenceWindowEntry& entry) {
    entry.blurTileDirty = false;
    const auto effTheme = theme::ResolveEffectiveTheme(m_activeTheme);
    if (!effTheme.staticBlurEnabled || m_currentWallpaperPath.empty()) {
        entry.staticBlurTile = {};
        return;
    }
    const int screenW = std::max(1, GetSystemMetrics(SM_CXSCREEN));
    const int screenH = std::max(1, GetSystemMetrics(SM_CYSCREEN));
    const int w = std::max(kMinFenceW, static_cast<int>(entry.pixelRect.right - entry.pixelRect.left));
    const int h = std::max(kMinFenceH, static_cast<int>(entry.pixelRect.bottom - entry.pixelRect.top));
    entry.staticBlurTile = theme::ComputeStaticBlurredBackdropTile(
        m_currentWallpaperPath,
        screenW,
        screenH,
        entry.pixelRect.left,
        entry.pixelRect.top,
        w,
        h,
        effTheme.staticBlurRadiusPx,
        effTheme.groupBackgroundArgb,
        effTheme.staticBlurTintOpacity);
}

void FenceManager::InvalidateAllStaticBlurTiles() {
    for (auto& [_, entry] : m_windows) {
        if (entry) {
            entry->blurTileDirty = true;
        }
    }
}

void FenceManager::SetActiveTheme(const theme::ThemeConfig& theme) {
    m_activeTheme = theme;
    InvalidateAllStaticBlurTiles();
    SyncAndRenderAll();
}

void FenceManager::SetCurrentWallpaperPath(const std::filesystem::path& wallpaperPath) {
    m_currentWallpaperPath = wallpaperPath;
    InvalidateAllStaticBlurTiles();
    SyncAndRenderAll();
}

void FenceManager::ApplyScene(const theme::SceneProfile& profile, const theme::ThemeConfig& theme,
                              const std::filesystem::path& wallpaperPath) {
    m_allVisible = !profile.hideAllFences;
    m_profileHiddenGroupIds = profile.hiddenGroupIds;
    m_activeTheme = theme;
    m_currentWallpaperPath = wallpaperPath;
    InvalidateAllStaticBlurTiles();
    if (!m_windows.empty()) {
        SyncAndRenderAll();
    }
}

void FenceManager::AlignGroupsToWallpaperAreas(const std::vector<wallpaper::WallpaperAreaSpec>& areas) {
    if (areas.empty()) {
        return;
    }
    const RECT work = ComputeWorkAreaRect();
    const int workW = std::max(640, static_cast<int>(work.right - work.left));
    const int workH = std::max(480, static_cast<int>(work.bottom - work.top));

    m_wallpaperSnapAreasPx.clear();
    for (const auto& a : areas) {
        const int left = work.left + static_cast<int>(std::round(a.x * workW));
        const int top = work.top + static_cast<int>(std::round(a.y * workH));
        const int w = std::max(kMinFenceW, static_cast<int>(std::round(a.w * workW)));
        const int h = std::max(kMinFenceH, static_cast<int>(std::round(a.h * workH)));
        m_wallpaperSnapAreasPx.push_back(RECT{left, top, left + w, top + h});
    }

    // Align existing unlocked groups to wallpaper areas (pad slightly inward by 12px for clean visual breathing room)
    size_t areaIdx = 0;
    for (const auto& g : m_model.GetGroups()) {
        if (areaIdx >= areas.size()) {
            break;
        }
        if (g.locked) {
            continue;
        }
        const auto& a = areas[areaIdx++];
        model::RelativeRect aligned{};
        aligned.x = std::clamp(a.x + 0.01f, 0.0f, 0.86f);
        aligned.y = std::clamp(a.y + 0.015f, 0.0f, 0.86f);
        aligned.w = std::clamp(a.w - 0.02f, 0.14f, 1.0f - aligned.x);
        aligned.h = std::clamp(a.h - 0.03f, 0.14f, 1.0f - aligned.y);
        (void)m_model.SetGroupRect(g.id, aligned);
        if (auto it = m_windows.find(g.id); it != m_windows.end() && it->second) {
            it->second->pixelRect = ComputePixelRectForGroup(*m_model.FindGroup(g.id));
            it->second->blurTileDirty = true;
        }
    }
    SyncAndRenderAll();
}

void FenceManager::RelayoutForMonitors(const std::vector<wallpaper::MonitorDescriptor>& liveMonitors) {
    const auto placements = layout::MonitorLayoutCoordinator::ResolvePlacements(
        m_model.GetGroups(), liveMonitors, kMinFenceW, kMinFenceH);

    m_migratedGroupCount = 0;
    for (const auto& p : placements) {
        if (p.isTemporarilyMigrated) {
            ++m_migratedGroupCount;
        }
        if (auto it = m_windows.find(p.groupId); it != m_windows.end() && it->second) {
            // Top-level WS_POPUP fences use virtual screen coordinates directly
            it->second->pixelRect = RECT{p.pixelRect.x, p.pixelRect.y, p.pixelRect.x + p.pixelRect.w, p.pixelRect.y + p.pixelRect.h};
            it->second->blurTileDirty = true;
        }
    }
    SyncAndRenderAll();
}

void FenceManager::ReleaseTransientCachesForLowPower() {
    // Drop precomputed frosted-glass tiles during lock screen / fullscreen games to free RAM immediately
    for (auto& [_, entry] : m_windows) {
        if (entry) {
            entry->staticBlurTile = {};
            entry->blurTileDirty = true;
        }
    }
}

void FenceManager::RefreshAccessibilityState() {
    const bool hc = QuerySystemHighContrast();
    if (hc != m_highContrastActive) {
        m_highContrastActive = hc;
        InvalidateAllStaticBlurTiles();
        SyncAndRenderAll();
    }
}

void FenceManager::FocusNextVisibleFence(const std::string& currentGroupId, bool reverse) {
    std::vector<FenceWindowEntry*> visibleEntries;
    for (const auto& g : m_model.GetGroups()) {
        auto it = m_windows.find(g.id);
        if (it != m_windows.end() && it->second && it->second->hwnd != nullptr && IsWindowVisible(it->second->hwnd)) {
            visibleEntries.push_back(it->second.get());
        }
    }
    if (visibleEntries.size() <= 1) {
        return;
    }
    size_t curIdx = 0;
    for (size_t i = 0; i < visibleEntries.size(); ++i) {
        if (visibleEntries[i]->groupId == currentGroupId) {
            curIdx = i;
            break;
        }
    }
    const size_t nextIdx = reverse
        ? ((curIdx + visibleEntries.size() - 1) % visibleEntries.size())
        : ((curIdx + 1) % visibleEntries.size());
    SetFocus(visibleEntries[nextIdx]->hwnd);
}

void FenceManager::SetToolsPaused(bool paused) {
    if (paused == m_toolsPaused) return;
    m_toolsPaused = paused;
    for (auto& [id, window] : m_windows) {
        const auto* group = m_model.FindGroup(id);
        if (!group || group->type != model::GroupType::Tool) continue;
        KillTimer(window->hwnd, kToolTimer);
        window->refreshMs = 0;
        window->toolDirty = true;
        if (!paused && IsWindowVisible(window->hwnd)) RenderGroup(id);
    }
}

void FenceManager::RenderGroup(const std::string& groupId) {
    auto it = m_windows.find(groupId);
    const auto* group = m_model.FindGroup(groupId);
    if (it == m_windows.end() || !it->second || it->second->hwnd == nullptr || group == nullptr) {
        return;
    }

    auto& entry = *it->second;
    if (entry.blurTileDirty && !entry.draggingWindow && entry.resizeMode == render::FenceHitRegion::None) {
        RefreshStaticBlurTileForEntry(entry);
    }

    const float dpi = GetDpiScaleForWindow(entry.hwnd);
    const bool effectivelyRolledUp = group->rolledUp && !entry.hoverExpanded;

    const int w = std::max(kMinFenceW, static_cast<int>(entry.pixelRect.right - entry.pixelRect.left));
    const int fullH = std::max(kMinFenceH, static_cast<int>(entry.pixelRect.bottom - entry.pixelRect.top));
    const int h = effectivelyRolledUp
        ? static_cast<int>(std::ceil(render::FenceRenderer::ComputeTitleBarHeightPx(dpi))) + 2
        : fullH;

    model::DesktopGroup effectiveGroup = *group;
    effectiveGroup.rolledUp = effectivelyRolledUp;

    render::FenceRenderInput input{};
    input.group = &effectiveGroup;
    if (group->type == model::GroupType::Tool) {
        const bool active = !effectivelyRolledUp && !m_toolsPaused && IsWindowVisible(entry.hwnd);
        if (active && entry.toolDirty) {
            const auto* def = tools::Find(group->toolId);
            entry.toolView = def ? def->read(entry.toolState, GetTickCount64()) : tools::View{.value = L"工具不可用"};
            entry.toolDirty = false;
        }
        if (!active) entry.toolDirty = true;
        const UINT interval = active ? entry.toolView.refreshMs : 0;
        if (interval != entry.refreshMs) {
            KillTimer(entry.hwnd, kToolTimer);
            entry.refreshMs = interval;
            if (interval) SetTimer(entry.hwnd, kToolTimer, interval, nullptr);
        }
        input.tool = &entry.toolView;
    }
    input.theme = &m_activeTheme;
    input.staticBlurTile = entry.staticBlurTile.bgraPremultiplied.empty() ? nullptr : &entry.staticBlurTile;
    input.items = m_model.GetOrderedItemsForGroup(groupId);
    input.widthPx = w;
    input.heightPx = h;
    input.dpiScale = dpi;
    input.scrollOffsetPx = entry.scrollOffsetPx;
    input.hoveredItemIndex = entry.hoveredIndex;
    input.selectedItemIndex = entry.selectedIndex;
    input.isDropTargetActive = entry.dropHighlight;
    input.hasKeyboardFocus = entry.hasKeyboardFocus;
    input.highContrastMode = m_highContrastActive;

    POINT pos{entry.pixelRect.left, entry.pixelRect.top};
    render::FenceLayoutMetrics metrics{};
    if (m_renderer.RenderToLayeredWindow(entry.hwnd, pos, input, m_iconCache, &metrics)) {
        entry.maxScrollPx = metrics.contentMaxScrollPx;
        entry.gridColumns = std::max(1, metrics.gridColumns);
        entry.scrollOffsetPx = std::clamp(entry.scrollOffsetPx, 0.0f, entry.maxScrollPx);
        ++m_renderSuccessCount;
    }
}

void FenceManager::OnIconReady(const std::string& itemId) {
    const auto* item = m_model.FindItem(itemId);
    if (item != nullptr && !item->assignedGroupId.empty()) {
        RenderGroup(item->assignedGroupId);
    }
}

void FenceManager::SetAllFencesVisible(bool visible) {
    m_allVisible = visible;
    SyncAndRenderAll();
}

void FenceManager::ToggleAllFencesVisible() {
    SetAllFencesVisible(!m_allVisible);
}

void FenceManager::FinishInlineRename(FenceWindowEntry& entry, bool commit) {
    if (entry.renameEditHwnd == nullptr) {
        return;
    }

    wchar_t buf[4097]{};
    if (commit) {
        GetWindowTextW(entry.renameEditHwnd, buf, static_cast<int>(std::size(buf)));
    }
    const bool wasGroupRename = entry.renamingGroupTitle;
    const bool wasNote = entry.editingNote;
    entry.editingNote = false;
    const std::string itemId = entry.renamingItemId;

    HWND editToDestroy = entry.renameEditHwnd;
    entry.renameEditHwnd = nullptr;
    entry.renamingGroupTitle = false;
    entry.renamingItemId.clear();
    DestroyWindow(editToDestroy);

    if (entry.renameFont != nullptr) {
        DeleteObject(entry.renameFont);
        entry.renameFont = nullptr;
    }

    if (!commit) {
        return;
    }

    if (wasNote) {
        if (auto* group = m_model.FindGroup(entry.groupId); group && group->toolId == "note") {
            group->toolText = buf;
            RenderGroup(entry.groupId);
            if (m_callbacks.onModelMutated) m_callbacks.onModelMutated();
        }
        return;
    }
    const std::wstring trimmed = TrimWhitespace(buf);
    if (trimmed.empty()) {
        return;
    }

    if (wasGroupRename) {
        if (m_model.RenameGroup(entry.groupId, trimmed)) {
            if (entry.hwnd != nullptr) {
                SetWindowTextW(entry.hwnd, trimmed.c_str());
            }
            RenderGroup(entry.groupId);
            if (m_callbacks.onModelMutated) {
                m_callbacks.onModelMutated();
            }
        }
    } else if (!itemId.empty()) {
        if (const auto* item = m_model.FindItem(itemId); item != nullptr) {
            if (shell::RenameItemOnDisk(entry.hwnd, *item, trimmed) && m_callbacks.onRequestRescanDesktop) {
                m_callbacks.onRequestRescanDesktop();
            }
        }
    }
}

void FenceManager::BeginGroupRename(FenceWindowEntry& entry, bool editNote) {
    const auto* group = m_model.FindGroup(entry.groupId);
    if (group == nullptr) {
        return;
    }
    FinishInlineRename(entry, false);

    entry.editingNote = editNote;
    entry.renamingGroupTitle = !editNote;
    entry.renamingItemId.clear();

    const float dpi = GetDpiScaleForWindow(entry.hwnd);
    const int titleH = static_cast<int>(render::FenceRenderer::ComputeTitleBarHeightPx(dpi));
    const int editH = static_cast<int>(28.0f * dpi);
    const int editX = entry.pixelRect.left + static_cast<int>(14.0f * dpi);
    const int editY = entry.pixelRect.top + std::max(4, (titleH - editH) / 2);
    const int cardW = static_cast<int>(entry.pixelRect.right - entry.pixelRect.left);
    const int editW = std::clamp(cardW - static_cast<int>(92.0f * dpi), 130, 360);

    entry.renameEditHwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_CLIENTEDGE,
        L"EDIT",
        editNote ? group->toolText.c_str() : group->title.c_str(),
        WS_POPUP | WS_VISIBLE | (editNote ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL : ES_AUTOHSCROLL),
        editX,
        editNote ? entry.pixelRect.top + titleH : editY,
        editNote ? cardW - static_cast<int>(28 * dpi) : editW,
        editNote ? entry.pixelRect.bottom - entry.pixelRect.top - titleH - static_cast<int>(12 * dpi) : editH,
        nullptr,
        nullptr,
        m_hInstance,
        nullptr);
    if (entry.renameEditHwnd != nullptr) {
        entry.renameFont = CreateFontW(
            -static_cast<int>(14.0f * dpi), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        if (entry.renameFont != nullptr) {
            SendMessageW(entry.renameEditHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(entry.renameFont), TRUE);
        }
        auto origProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(entry.renameEditHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(InlineRenameEditProc)));
        SetPropW(entry.renameEditHwnd, kPropOrigEditProc, reinterpret_cast<HANDLE>(origProc));
        SetPropW(entry.renameEditHwnd, kPropTargetFenceHwnd, reinterpret_cast<HANDLE>(entry.hwnd));
        SetForegroundWindow(entry.renameEditHwnd);
        SetFocus(entry.renameEditHwnd);
        SendMessageW(entry.renameEditHwnd, EM_SETLIMITTEXT, editNote ? 4096 : 128, 0);
        SendMessageW(entry.renameEditHwnd, EM_SETSEL, editNote ? -1 : 0, -1);
    }
}

void FenceManager::BeginInlineRename(FenceWindowEntry& entry, const model::DesktopItem& item) {
    if (item.kind == model::ItemKind::VirtualItem) {
        return;
    }
    FinishInlineRename(entry, false);

    const std::filesystem::path p(item.canonicalPath);
    const std::wstring currentFileName = p.filename().wstring();
    entry.renamingGroupTitle = false;
    entry.renamingItemId = item.itemId;

    const float dpi = GetDpiScaleForWindow(entry.hwnd);
    const int editW = std::max(150, static_cast<int>(entry.pixelRect.right - entry.pixelRect.left) - 28);
    const int editH = static_cast<int>(28.0f * dpi);
    const int editX = entry.pixelRect.left + 14;
    const int editY = entry.pixelRect.top + static_cast<int>(render::FenceRenderer::ComputeTitleBarHeightPx(dpi)) + 8;

    entry.renameEditHwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_CLIENTEDGE,
        L"EDIT",
        currentFileName.c_str(),
        WS_POPUP | WS_VISIBLE | ES_AUTOHSCROLL,
        editX,
        editY,
        editW,
        editH,
        nullptr,
        nullptr,
        m_hInstance,
        nullptr);
    if (entry.renameEditHwnd != nullptr) {
        entry.renameFont = CreateFontW(
            -static_cast<int>(13.0f * dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        if (entry.renameFont != nullptr) {
            SendMessageW(entry.renameEditHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(entry.renameFont), TRUE);
        }
        auto origProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(entry.renameEditHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(InlineRenameEditProc)));
        SetPropW(entry.renameEditHwnd, kPropOrigEditProc, reinterpret_cast<HANDLE>(origProc));
        SetPropW(entry.renameEditHwnd, kPropTargetFenceHwnd, reinterpret_cast<HANDLE>(entry.hwnd));
        SetForegroundWindow(entry.renameEditHwnd);
        SetFocus(entry.renameEditHwnd);
        SendMessageW(entry.renameEditHwnd, EM_SETSEL, 0, -1);
    }
}

void FenceManager::ShowItemContextMenu(FenceWindowEntry& entry, const model::DesktopItem& item, POINT screenPt) {
    wil::unique_hmenu menu(CreatePopupMenu());
    if (!menu) {
        return;
    }

    AppendMenuW(menu.get(), MF_STRING, kCmdItemOpen, L"打开");
    if (item.kind != model::ItemKind::VirtualItem) {
        AppendMenuW(menu.get(), MF_STRING, kCmdItemOpenLocation, L"打开文件所在位置");
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu.get(), MF_STRING, kCmdItemCopy, L"复制 (Ctrl+C)");
        AppendMenuW(menu.get(), MF_STRING, kCmdItemCut, L"剪切 (Ctrl+X)");
        AppendMenuW(menu.get(), MF_STRING, kCmdItemRename, L"重命名 (F2)");
    }

    // Virtual group management options
    std::vector<std::string> moveTargetGroupIds;
    if (item.source != model::ItemSourceType::FolderPortal) {
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(
            menu.get(),
            MF_STRING | (item.isPinned ? MF_CHECKED : 0),
            kCmdItemTogglePin,
            L"固定在当前分组卡片（自动归类时保留）");

        wil::unique_hmenu subMove(CreatePopupMenu());
        if (subMove) {
            UINT idx = 0;
            for (const auto& g : m_model.GetGroups()) {
                if (g.type == model::GroupType::VirtualFence && g.id != entry.groupId && idx < 90) {
                    AppendMenuW(subMove.get(), MF_STRING, kCmdItemMoveGroupBase + idx, g.title.c_str());
                    moveTargetGroupIds.push_back(g.id);
                    ++idx;
                }
            }
            if (!moveTargetGroupIds.empty()) AppendMenuW(subMove.get(), MF_SEPARATOR, 0, nullptr);
            AppendMenuW(subMove.get(), MF_STRING, kCmdItemNewCard, L"新建分组卡片并归入…");
            if (!item.manualGroupId.empty()) {
                AppendMenuW(subMove.get(), MF_STRING, kCmdItemAuto, L"取消手动归类");
            }
            AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(subMove.release()), L"手动归类到");
        }
    }

    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    if (item.kind != model::ItemKind::VirtualItem) {
        AppendMenuW(menu.get(), MF_STRING, kCmdItemRecycle, L"移入回收站 (Delete)");
    }
    AppendMenuW(menu.get(), MF_STRING, kCmdItemProperties, L"属性");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, kCmdItemSystemMenu, L"系统完整右键菜单...");

    SetForegroundWindow(entry.hwnd);
    const UINT cmd = TrackPopupMenuEx(
        menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, entry.hwnd, nullptr);
    PostMessageW(entry.hwnd, WM_NULL, 0, 0);

    switch (cmd) {
        case kCmdItemNewCard: {
            const auto itemId = item.itemId;
            const auto id = m_model.CreateVirtualFence(L"新建分组卡片", m_model.SuggestPlacement(0.24f, 0.36f));
            m_model.AssignItems({itemId}, id);
            SyncAndRenderAll();
            if (m_callbacks.onModelMutated) m_callbacks.onModelMutated();
            if (m_windows.contains(id)) BeginGroupRename(*m_windows.at(id));
            return;
        }
        case kCmdItemAuto:
            if (m_model.AssignItems({item.itemId}, {}) && m_callbacks.onModelMutated) m_callbacks.onModelMutated();
            return;
        case kCmdItemOpen:
            (void)shell::OpenDesktopItem(entry.hwnd, item);
            break;
        case kCmdItemOpenLocation:
            (void)shell::OpenItemLocationInExplorer(item);
            break;
        case kCmdItemCopy:
            (void)shell::CopyPathsToClipboard(entry.hwnd, {item.canonicalPath}, false);
            break;
        case kCmdItemCut:
            (void)shell::CopyPathsToClipboard(entry.hwnd, {item.canonicalPath}, true);
            break;
        case kCmdItemRename:
            BeginInlineRename(entry, item);
            break;
        case kCmdItemTogglePin:
            (void)m_model.SetItemPinned(item.itemId, !item.isPinned);
            RenderGroup(entry.groupId);
            if (m_callbacks.onModelMutated) {
                m_callbacks.onModelMutated();
            }
            break;
        case kCmdItemRecycle:
            if (shell::MoveItemToRecycleBin(entry.hwnd, item) && m_callbacks.onRequestRescanDesktop) {
                m_callbacks.onRequestRescanDesktop();
            }
            break;
        case kCmdItemProperties:
            (void)shell::ShowItemPropertiesDialog(entry.hwnd, item);
            break;
        case kCmdItemSystemMenu:
            // FR-027: Explicit on-demand isolated System Shell Context Menu
            shell::ShowSystemShellContextMenuIsolated(entry.hwnd, item.canonicalPath, screenPt);
            break;
        default:
            if (cmd >= kCmdItemMoveGroupBase && cmd < kCmdItemMoveGroupBase + moveTargetGroupIds.size()) {
                const std::string& targetId = moveTargetGroupIds[cmd - kCmdItemMoveGroupBase];
                if (m_model.MoveItemToVirtualGroup(item.itemId, targetId)) {
                    SyncAndRenderAll();
                    if (m_callbacks.onModelMutated) {
                        m_callbacks.onModelMutated();
                    }
                }
            }
            break;
    }
}

void FenceManager::ShowFenceContextMenu(FenceWindowEntry& entry, POINT screenPt) {
    const auto* group = m_model.FindGroup(entry.groupId);
    if (group == nullptr) {
        return;
    }
    wil::unique_hmenu menu(CreatePopupMenu());
    if (!menu) {
        return;
    }

    AppendMenuW(menu.get(), MF_STRING, kCmdNewCard, L"添加分组卡片…");
    wil::unique_hmenu toolsMenu(CreatePopupMenu());
    UINT toolIndex = 0;
    for (const auto& def : tools::Catalog()) {
        AppendMenuW(toolsMenu.get(), MF_STRING, kCmdToolBase + toolIndex++, def.name);
    }
    AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(toolsMenu.release()), L"添加工具卡片");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    if (group->toolId == "note") AppendMenuW(menu.get(), MF_STRING, kCmdEditNote, L"编辑备忘录…");
    if (!group->locked) {
        wil::unique_hmenu sizes(CreatePopupMenu());
        AppendMenuW(sizes.get(), MF_STRING, kCmdSizeBase, L"紧凑");
        AppendMenuW(sizes.get(), MF_STRING, kCmdSizeBase + 1, L"标准");
        AppendMenuW(sizes.get(), MF_STRING, kCmdSizeBase + 2, L"宽大");
        AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(sizes.release()), L"调整大小");
    }
    AppendMenuW(menu.get(), MF_STRING, kCmdFenceRename, L"重命名卡片…（双击标题栏）");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    if (group->type != model::GroupType::Tool) {
        AppendMenuW(
            menu.get(),
            MF_STRING,
            kCmdFenceToggleView,
            (group->viewMode == model::ViewMode::List) ? L"切换为网格视图" : L"切换为列表视图");
    }
    AppendMenuW(
        menu.get(),
        MF_STRING | (group->rolledUp ? MF_CHECKED : 0),
        kCmdFenceToggleRollUp,
        L"卷起折叠为标题栏");
    AppendMenuW(
        menu.get(),
        MF_STRING | (group->locked ? MF_CHECKED : 0),
        kCmdFenceToggleLock,
        L"锁定卡片位置和大小");

    wil::unique_hmenu sortMenu(CreatePopupMenu());
    if (sortMenu && group->type != model::GroupType::Tool) {
        AppendMenuW(sortMenu.get(), MF_STRING | (group->sortMode == model::SortMode::Custom ? MF_CHECKED : 0), kCmdFenceSortCustom, L"自定义顺序");
        AppendMenuW(sortMenu.get(), MF_STRING | (group->sortMode == model::SortMode::Name ? MF_CHECKED : 0), kCmdFenceSortName, L"按名称");
        AppendMenuW(sortMenu.get(), MF_STRING | (group->sortMode == model::SortMode::Type ? MF_CHECKED : 0), kCmdFenceSortType, L"按类型");
        AppendMenuW(sortMenu.get(), MF_STRING | (group->sortMode == model::SortMode::Size ? MF_CHECKED : 0), kCmdFenceSortSize, L"按大小");
        AppendMenuW(sortMenu.get(), MF_STRING | (group->sortMode == model::SortMode::Mtime ? MF_CHECKED : 0), kCmdFenceSortMtime, L"按修改时间");
        AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(sortMenu.release()), L"排序方式");
    }

    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    if (group->type != model::GroupType::Tool) {
        AppendMenuW(menu.get(), MF_STRING, kCmdFencePaste, L"粘贴到此区域 (Ctrl+V)");
    }
    if (group->type == model::GroupType::FolderPortal) {
        AppendMenuW(menu.get(), MF_STRING, kCmdFenceOpenPortalDir, L"在资源管理器中打开文件夹");
    }
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(
        menu.get(),
        MF_STRING,
        kCmdFenceDelete,
        group->type == model::GroupType::Tool ? L"移除卡片" : L"移除卡片（保留原文件）");

    SetForegroundWindow(entry.hwnd);
    const UINT cmd = TrackPopupMenuEx(
        menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, entry.hwnd, nullptr);
    PostMessageW(entry.hwnd, WM_NULL, 0, 0);

    if (cmd == kCmdNewCard || (cmd >= kCmdToolBase && cmd - kCmdToolBase < tools::Catalog().size())) {
        std::string id;
        if (cmd == kCmdNewCard) {
            id = m_model.CreateVirtualFence(L"新建分组卡片", m_model.SuggestPlacement(0.24f, 0.36f));
        } else {
            const auto& def = tools::Catalog()[cmd - kCmdToolBase];
            id = m_model.CreateTool(def.id, def.name, m_model.SuggestPlacement(def.width, def.height));
        }
        SyncAndRenderAll();
        if (m_callbacks.onModelMutated) m_callbacks.onModelMutated();
        if (cmd == kCmdNewCard && m_windows.contains(id)) BeginGroupRename(*m_windows.at(id));
        return;
    }
    switch (cmd) {
        case kCmdEditNote:
            BeginGroupRename(entry, true);
            return;
        case kCmdSizeBase:
            ResizeGroup(entry.groupId, 0.18f, 0.23f);
            return;
        case kCmdSizeBase + 1:
            ResizeGroup(entry.groupId, 0.24f, 0.40f);
            return;
        case kCmdSizeBase + 2:
            ResizeGroup(entry.groupId, 0.36f, 0.54f);
            return;
        case kCmdFenceRename:
            BeginGroupRename(entry);
            return;
        case kCmdFenceToggleView: {
            const auto next = (group->viewMode == model::ViewMode::List) ? model::ViewMode::Grid : model::ViewMode::List;
            (void)m_model.SetGroupViewMode(entry.groupId, next);
            RenderGroup(entry.groupId);
            break;
        }
        case kCmdFenceToggleRollUp:
            (void)m_model.SetGroupRolledUp(entry.groupId, !group->rolledUp);
            entry.hoverExpanded = false;
            RenderGroup(entry.groupId);
            break;
        case kCmdFenceToggleLock:
            (void)m_model.SetGroupLocked(entry.groupId, !group->locked);
            RenderGroup(entry.groupId);
            break;
        case kCmdFenceSortCustom:
            (void)m_model.SetGroupSortMode(entry.groupId, model::SortMode::Custom, true);
            RenderGroup(entry.groupId);
            break;
        case kCmdFenceSortName:
            (void)m_model.SetGroupSortMode(entry.groupId, model::SortMode::Name, true);
            RenderGroup(entry.groupId);
            break;
        case kCmdFenceSortType:
            (void)m_model.SetGroupSortMode(entry.groupId, model::SortMode::Type, true);
            RenderGroup(entry.groupId);
            break;
        case kCmdFenceSortSize:
            (void)m_model.SetGroupSortMode(entry.groupId, model::SortMode::Size, false);
            RenderGroup(entry.groupId);
            break;
        case kCmdFenceSortMtime:
            (void)m_model.SetGroupSortMode(entry.groupId, model::SortMode::Mtime, false);
            RenderGroup(entry.groupId);
            break;
        case kCmdFencePaste: {
            const std::wstring targetDir = (group->type == model::GroupType::FolderPortal)
                ? group->portalCurrentDirectory
                : shell::GetUserDesktopPath().wstring();
            (void)shell::PasteClipboardIntoDirectory(entry.hwnd, targetDir);
            break;
        }
        case kCmdFenceOpenPortalDir:
            if (group->type == model::GroupType::FolderPortal) {
                ShellExecuteW(entry.hwnd, L"open", group->portalCurrentDirectory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            break;
        case kCmdFenceDelete: {
            if (group->toolId == "note" && !group->toolText.empty() &&
                MessageBoxW(entry.hwnd, L"移除备忘录卡片并删除其中的文字？", L"桌面大师",
                            MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) return;
            const std::string idToDelete = entry.groupId;
            if (m_model.DeleteGroup(idToDelete)) {
                SyncAndRenderAll();
                if (m_callbacks.onModelMutated) {
                    m_callbacks.onModelMutated();
                }
            }
            return;
        }
        default:
            return;
    }

    if (m_callbacks.onModelMutated) {
        m_callbacks.onModelMutated();
    }
}

LRESULT CALLBACK FenceManager::FenceWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* entry = reinterpret_cast<FenceWindowEntry*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_CREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return 0;
    }
    if (entry == nullptr || entry->owner == nullptr) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    FenceManager* mgr = entry->owner;
    const auto buildHitInput = [&]() -> render::FenceRenderInput {
        render::FenceRenderInput in{};
        in.group = mgr->m_model.FindGroup(entry->groupId);
        in.tool = &entry->toolView;
        in.items = mgr->m_model.GetOrderedItemsForGroup(entry->groupId);
        in.widthPx = entry->pixelRect.right - entry->pixelRect.left;
        const float dpi = GetDpiScaleForWindow(hwnd);
        const bool effRolled = (in.group != nullptr && in.group->rolledUp && !entry->hoverExpanded);
        in.heightPx = effRolled
            ? static_cast<int>(std::ceil(render::FenceRenderer::ComputeTitleBarHeightPx(dpi))) + 2
            : (entry->pixelRect.bottom - entry->pixelRect.top);
        in.dpiScale = dpi;
        in.scrollOffsetPx = entry->scrollOffsetPx;
        return in;
    };

    switch (msg) {
        case WM_SHOWWINDOW:
            if (!wParam) {
                KillTimer(hwnd, kToolTimer);
                entry->refreshMs = 0;
                entry->toolDirty = true;
            }
            break;
        case WM_TIMER:
            if (wParam == kToolTimer && entry->refreshMs && IsWindowVisible(hwnd)) {
                entry->toolDirty = true;
                mgr->RenderGroup(entry->groupId);
            }
            return 0;
        case WM_SETCURSOR: {
            POINT pt{};
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            const auto region = render::FenceRenderer::HitTest(buildHitInput(), pt).region;
            LPCWSTR cursor = IDC_ARROW;
            if (region == render::FenceHitRegion::ResizeBottomRight) cursor = IDC_SIZENWSE;
            if (region == render::FenceHitRegion::ResizeRight) cursor = IDC_SIZEWE;
            if (region == render::FenceHitRegion::ResizeBottom) cursor = IDC_SIZENS;
            if (region == render::FenceHitRegion::ToolButton) cursor = IDC_HAND;
            SetCursor(LoadCursorW(nullptr, cursor));
            return TRUE;
        }
        case WM_CAPTURECHANGED:
            if (entry->draggingWindow || entry->resizeMode != render::FenceHitRegion::None) {
                entry->draggingWindow = false;
                entry->resizeMode = render::FenceHitRegion::None;
                entry->pixelRect = entry->dragStartRect;
                mgr->RenderGroup(entry->groupId);
            }
            return 0;
        case WM_WINDOWPOSCHANGING: {
            // Pin top-level desktop fences strictly below normal application windows (at desktop layer)
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            if ((wp->flags & SWP_NOZORDER) == 0 || wp->hwndInsertAfter != HWND_BOTTOM) {
                wp->hwndInsertAfter = HWND_BOTTOM;
                wp->flags &= ~SWP_NOZORDER;
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            const short delta = GET_WHEEL_DELTA_WPARAM(wParam);
            entry->scrollOffsetPx = std::clamp(
                entry->scrollOffsetPx - (static_cast<float>(delta) / 120.0f) * 48.0f,
                0.0f,
                entry->maxScrollPx);
            mgr->RenderGroup(entry->groupId);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!entry->trackingMouseLeave) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                entry->trackingMouseLeave = true;
            }
            const auto* grp = mgr->m_model.FindGroup(entry->groupId);
            if (grp != nullptr && grp->rolledUp && grp->expandOnHover && !entry->hoverExpanded) {
                entry->hoverExpanded = true;
                mgr->RenderGroup(entry->groupId);
            }

            if (entry->draggingWindow) {
                POINT pt{};
                GetCursorPos(&pt);
                const int dx = pt.x - entry->dragStartScreen.x;
                const int dy = pt.y - entry->dragStartScreen.y;
                RECT next = entry->dragStartRect;
                OffsetRect(&next, dx, dy);
                mgr->ApplyEdgeAndSiblingSnapping(entry->groupId, next);
                entry->pixelRect = next;
                mgr->RenderGroup(entry->groupId);
                return 0;
            }
            if (entry->resizeMode != render::FenceHitRegion::None) {
                POINT pt{};
                GetCursorPos(&pt);
                const int dx = pt.x - entry->dragStartScreen.x;
                const int dy = pt.y - entry->dragStartScreen.y;
                RECT next = entry->dragStartRect;
                if (entry->resizeMode == render::FenceHitRegion::ResizeRight ||
                    entry->resizeMode == render::FenceHitRegion::ResizeBottomRight) {
                    next.right = std::max(next.left + kMinFenceW, entry->dragStartRect.right + dx);
                }
                if (entry->resizeMode == render::FenceHitRegion::ResizeBottom ||
                    entry->resizeMode == render::FenceHitRegion::ResizeBottomRight) {
                    next.bottom = std::max(next.top + kMinFenceH, entry->dragStartRect.bottom + dy);
                }
                if (grp) mgr->ConstrainRect(*grp, next, GetDpiScaleForWindow(hwnd));
                entry->pixelRect = next;
                mgr->RenderGroup(entry->groupId);
                return 0;
            }

            const POINT clientPt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            if (entry->potentialItemDrag && (wParam & MK_LBUTTON) != 0) {
                const int dx = std::abs(clientPt.x - entry->dragItemStartClient.x);
                const int dy = std::abs(clientPt.y - entry->dragItemStartClient.y);
                if (dx >= kDragStartThresholdPx || dy >= kDragStartThresholdPx) {
                    entry->potentialItemDrag = false;
                    const auto items = mgr->m_model.GetOrderedItemsForGroup(entry->groupId);
                    if (entry->dragItemIndex >= 0 && entry->dragItemIndex < static_cast<int>(items.size())) {
                        const auto* item = items[static_cast<size_t>(entry->dragItemIndex)];
                        (void)shell::StartOutboundItemDrag(
                            hwnd, item->itemId, item->canonicalPath, item->kind == model::ItemKind::VirtualItem);
                    }
                    return 0;
                }
            }

            const auto hit = render::FenceRenderer::HitTest(buildHitInput(), clientPt);
            const int nextHover = (hit.region == render::FenceHitRegion::Item) ? hit.itemIndex : -1;
            if (nextHover != entry->hoveredIndex) {
                entry->hoveredIndex = nextHover;
                mgr->RenderGroup(entry->groupId);
            }
            return 0;
        }
        case WM_MOUSELEAVE: {
            entry->trackingMouseLeave = false;
            bool needRedraw = false;
            if (entry->hoveredIndex != -1) {
                entry->hoveredIndex = -1;
                needRedraw = true;
            }
            if (entry->hoverExpanded) {
                entry->hoverExpanded = false;
                needRedraw = true;
            }
            if (needRedraw) {
                mgr->RenderGroup(entry->groupId);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            const POINT clientPt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            const auto in = buildHitInput();
            const auto hit = render::FenceRenderer::HitTest(in, clientPt);
            const auto* grp = in.group;
            if (grp == nullptr) {
                return 0;
            }

            if (hit.region == render::FenceHitRegion::ToolButton) {
                const auto* def = tools::Find(grp->toolId);
                if (def && def->click) {
                    def->click(entry->toolState, hit.itemIndex, GetTickCount64());
                    entry->toolDirty = true;
                    mgr->RenderGroup(entry->groupId);
                }
                return 0;
            }
            if (hit.region == render::FenceHitRegion::RollUpButton) {
                (void)mgr->m_model.SetGroupRolledUp(entry->groupId, !grp->rolledUp);
                entry->hoverExpanded = false;
                mgr->RenderGroup(entry->groupId);
                if (mgr->m_callbacks.onModelMutated) {
                    mgr->m_callbacks.onModelMutated();
                }
                return 0;
            }
            if (hit.region == render::FenceHitRegion::ViewModeButton) {
                const auto next = (grp->viewMode == model::ViewMode::List) ? model::ViewMode::Grid : model::ViewMode::List;
                (void)mgr->m_model.SetGroupViewMode(entry->groupId, next);
                mgr->RenderGroup(entry->groupId);
                if (mgr->m_callbacks.onModelMutated) {
                    mgr->m_callbacks.onModelMutated();
                }
                return 0;
            }
            if (hit.region == render::FenceHitRegion::PortalUpButton) {
                if (mgr->m_model.NavigatePortalUp(entry->groupId) && mgr->m_callbacks.onPortalDirectoryChanged) {
                    mgr->m_callbacks.onPortalDirectoryChanged(entry->groupId);
                }
                return 0;
            }
            if (hit.region == render::FenceHitRegion::TitleBar && !grp->locked) {
                entry->draggingWindow = true;
                GetCursorPos(&entry->dragStartScreen);
                entry->dragStartRect = entry->pixelRect;
                SetCapture(hwnd);
                return 0;
            }
            if ((hit.region == render::FenceHitRegion::ResizeRight ||
                 hit.region == render::FenceHitRegion::ResizeBottom ||
                 hit.region == render::FenceHitRegion::ResizeBottomRight) &&
                !grp->locked) {
                entry->resizeMode = hit.region;
                GetCursorPos(&entry->dragStartScreen);
                entry->dragStartRect = entry->pixelRect;
                SetCapture(hwnd);
                return 0;
            }
            if (hit.region == render::FenceHitRegion::Item) {
                entry->selectedIndex = hit.itemIndex;
                entry->potentialItemDrag = true;
                entry->dragItemIndex = hit.itemIndex;
                entry->dragItemStartClient = clientPt;
                mgr->RenderGroup(entry->groupId);
                return 0;
            }
            if (entry->selectedIndex != -1) {
                entry->selectedIndex = -1;
                mgr->RenderGroup(entry->groupId);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            entry->potentialItemDrag = false;
            if (entry->draggingWindow || entry->resizeMode != render::FenceHitRegion::None) {
                entry->draggingWindow = false;
                entry->resizeMode = render::FenceHitRegion::None;
                ReleaseCapture();
                mgr->CommitPixelRectToModel(entry->groupId, entry->pixelRect);
                // Recompute static frosted-glass backdrop once drag/resize finishes (FR-094)
                entry->blurTileDirty = true;
                mgr->RenderGroup(entry->groupId);
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            const POINT clientPt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            const auto in = buildHitInput();
            const auto hit = render::FenceRenderer::HitTest(in, clientPt);
            if (in.group && in.group->toolId == "note" && hit.region == render::FenceHitRegion::ContentEmpty) {
                mgr->BeginGroupRename(*entry, true);
                return 0;
            }
            if (hit.region == render::FenceHitRegion::TitleBar && in.group != nullptr) {
                mgr->BeginGroupRename(*entry);
                return 0;
            }
            if (hit.region == render::FenceHitRegion::Item && hit.itemIndex >= 0 &&
                hit.itemIndex < static_cast<int>(in.items.size())) {
                const auto* item = in.items[static_cast<size_t>(hit.itemIndex)];
                if (in.group != nullptr && in.group->type == model::GroupType::FolderPortal &&
                    item->kind == model::ItemKind::Directory) {
                    if (mgr->m_model.NavigatePortalInto(entry->groupId, item->canonicalPath) &&
                        mgr->m_callbacks.onPortalDirectoryChanged) {
                        mgr->m_callbacks.onPortalDirectoryChanged(entry->groupId);
                    }
                } else {
                    (void)shell::OpenDesktopItem(hwnd, *item);
                }
            }
            return 0;
        }
        case WM_RBUTTONUP: {
            const POINT clientPt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            POINT screenPt = clientPt;
            ClientToScreen(hwnd, &screenPt);
            const auto in = buildHitInput();
            const auto hit = render::FenceRenderer::HitTest(in, clientPt);
            if (hit.region == render::FenceHitRegion::Item && hit.itemIndex >= 0 &&
                hit.itemIndex < static_cast<int>(in.items.size())) {
                entry->selectedIndex = hit.itemIndex;
                mgr->RenderGroup(entry->groupId);
                mgr->ShowItemContextMenu(*entry, *in.items[static_cast<size_t>(hit.itemIndex)], screenPt);
            } else {
                mgr->ShowFenceContextMenu(*entry, screenPt);
            }
            return 0;
        }
        case WM_SETFOCUS: {
            entry->hasKeyboardFocus = true;
            mgr->RenderGroup(entry->groupId);
            return 0;
        }
        case WM_KILLFOCUS: {
            entry->hasKeyboardFocus = false;
            mgr->RenderGroup(entry->groupId);
            return 0;
        }
        case WM_GETOBJECT: {
            if (static_cast<LONG>(lParam) == UiaRootObjectId) {
                const auto* grp = mgr->m_model.FindGroup(entry->groupId);
                const auto items = mgr->m_model.GetOrderedItemsForGroup(entry->groupId);
                std::wstring name = grp ? grp->title : L"桌面分组";
                name += L" (" + std::to_wstring(items.size()) + L" 项)";
                if (entry->selectedIndex >= 0 && entry->selectedIndex < static_cast<int>(items.size())) {
                    name += L" - 已选: " + items[static_cast<size_t>(entry->selectedIndex)]->displayName;
                }
                const std::wstring autoId(entry->groupId.begin(), entry->groupId.end());
                wil::com_ptr<IRawElementProviderSimple> provider;
                provider.attach(new FenceUiaProvider(hwnd, std::move(name), autoId));
                return UiaReturnRawElementProvider(hwnd, wParam, lParam, provider.get());
            }
            break;
        }
        case WM_KEYDOWN: {
            const auto items = mgr->m_model.GetOrderedItemsForGroup(entry->groupId);
            const bool ctrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const model::DesktopItem* selItem =
                (entry->selectedIndex >= 0 && entry->selectedIndex < static_cast<int>(items.size()))
                    ? items[static_cast<size_t>(entry->selectedIndex)]
                    : nullptr;

            // FR-131: Full keyboard navigation across fences (Tab) and items (Arrows / Home / End / Apps)
            if (wParam == VK_TAB) {
                mgr->FocusNextVisibleFence(entry->groupId, shiftDown);
                return 0;
            }
            if (!items.empty() &&
                (wParam == VK_LEFT || wParam == VK_RIGHT || wParam == VK_UP || wParam == VK_DOWN ||
                 wParam == VK_HOME || wParam == VK_END)) {
                const int count = static_cast<int>(items.size());
                const int cols = std::max(1, entry->gridColumns);
                int idx = (entry->selectedIndex < 0) ? 0 : entry->selectedIndex;
                if (wParam == VK_LEFT) {
                    idx = std::max(0, idx - 1);
                } else if (wParam == VK_RIGHT) {
                    idx = std::min(count - 1, idx + 1);
                } else if (wParam == VK_UP) {
                    idx = std::max(0, idx - cols);
                } else if (wParam == VK_DOWN) {
                    idx = std::min(count - 1, idx + cols);
                } else if (wParam == VK_HOME) {
                    idx = 0;
                } else if (wParam == VK_END) {
                    idx = count - 1;
                }
                entry->selectedIndex = idx;
                mgr->RenderGroup(entry->groupId);
                return 0;
            }
            if (wParam == VK_APPS || (shiftDown && wParam == VK_F10)) {
                POINT pt{entry->pixelRect.left + 24, entry->pixelRect.top + 40};
                if (selItem != nullptr) {
                    mgr->ShowItemContextMenu(*entry, *selItem, pt);
                } else {
                    mgr->ShowFenceContextMenu(*entry, pt);
                }
                return 0;
            }

            if (wParam == VK_RETURN && selItem != nullptr) {
                (void)shell::OpenDesktopItem(hwnd, *selItem);
                return 0;
            }
            if (wParam == VK_F2 && selItem != nullptr) {
                mgr->BeginInlineRename(*entry, *selItem);
                return 0;
            }
            if (wParam == VK_DELETE && selItem != nullptr) {
                if (shell::MoveItemToRecycleBin(hwnd, *selItem) && mgr->m_callbacks.onRequestRescanDesktop) {
                    mgr->m_callbacks.onRequestRescanDesktop();
                }
                return 0;
            }
            if (ctrlDown && wParam == 'C' && selItem != nullptr) {
                (void)shell::CopyPathsToClipboard(hwnd, {selItem->canonicalPath}, false);
                return 0;
            }
            if (ctrlDown && wParam == 'X' && selItem != nullptr) {
                (void)shell::CopyPathsToClipboard(hwnd, {selItem->canonicalPath}, true);
                return 0;
            }
            if (ctrlDown && wParam == 'V') {
                const auto* grp = mgr->m_model.FindGroup(entry->groupId);
                if (grp && grp->type != model::GroupType::Tool) {
                    const std::wstring dst = (grp->type == model::GroupType::FolderPortal)
                        ? grp->portalCurrentDirectory
                        : shell::GetUserDesktopPath().wstring();
                    (void)shell::PasteClipboardIntoDirectory(hwnd, dst);
                }
                return 0;
            }
            if (wParam == VK_ESCAPE && entry->renameEditHwnd != nullptr) {
                DestroyWindow(entry->renameEditHwnd);
                entry->renameEditHwnd = nullptr;
                return 0;
            }
            break;
        }
        case kWmInlineRenameFinish: {
            mgr->FinishInlineRename(*entry, wParam != 0);
            return 0;
        }
        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace deskmaster::ui
