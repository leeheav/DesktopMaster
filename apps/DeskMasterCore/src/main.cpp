#include "deskmaster/config_store.h"
#include "deskmaster/database.h"
#include "deskmaster/desktop_model.h"
#include "deskmaster/directory_watcher.h"
#include "deskmaster/engine_version.h"
#include "deskmaster/ipc_protocol.h"
#include "deskmaster/organizer.h"
#include "deskmaster/rule_engine.h"
#include "deskmaster/shell_enumerator.h"
#include "deskmaster/theme_profile.h"
#include "deskmaster/wallpaper_composer.h"
#include "host/desktop_host.h"
#include "render/icon_cache.h"
#include "ui/fence_manager.h"

#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cwchar>
#include <future>
#include <optional>
#include <filesystem>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

constexpr wchar_t kMutexName[] = L"Local\\DeskMaster_Core_SingleInstance_v1";
constexpr wchar_t kControlWndClass[] = L"DeskMasterCoreControlWindow_v1";
constexpr UINT kTrayIconId = 1;
constexpr UINT kWmTrayCallback = WM_APP + 100;
constexpr UINT kWmIconReady = WM_APP + 102;
constexpr UINT kWmDirChanged = WM_APP + 103;
constexpr UINT kWmShellNotify = WM_APP + 104;
constexpr UINT kWmIpcExecute = WM_APP + 106;

constexpr UINT_PTR kTimerSaveWorkspace = 7202;
constexpr UINT kCmdTrayOpenHome = 40000;
constexpr UINT kCmdTrayToggleFences = 40001;
constexpr UINT kCmdTrayVirtualOrganize = 40002;
constexpr UINT kCmdTrayNewVirtualFence = 40003;
constexpr UINT kCmdTrayNewFolderPortal = 40004;
constexpr UINT kCmdTrayOpenWallpaper = 40005;
constexpr UINT kCmdTrayOpenHistory = 40006;
constexpr UINT kCmdTrayOpenSettings = 40007;
constexpr UINT kCmdTrayRestoreDesktop = 40008;
constexpr UINT kCmdTrayExit = 40009;
constexpr UINT kCmdTrayOpenArchive = 40010;
constexpr UINT kCmdTrayOpenBackup = 40011;
constexpr UINT kCmdTrayProfileBase = 40100;  // up to +19

constexpr int kHotKeyProfileBase = 7100;
constexpr UINT_PTR kTimerDisplayDebounce = 7201;  // One-shot 500ms timer (killed immediately upon firing!)
constexpr UINT kWmFullscreenCheck = WM_APP + 105;

HWND g_foregroundNotifyHwnd = nullptr;

void CALLBACK ForegroundWinEventProc(
    HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
    if (g_foregroundNotifyHwnd != nullptr) {
        PostMessageW(g_foregroundNotifyHwnd, kWmFullscreenCheck, 0, 0);
    }
}

LONG WINAPI CrashRestoreFilter(EXCEPTION_POINTERS*) {
    deskmaster::host::RestoreNativeDesktopIconsNow();
    return EXCEPTION_CONTINUE_SEARCH;
}

std::filesystem::path GetCurrentExeDir() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buf, buf + len).parent_path();
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::filesystem::path LocateUiSubprocessExe(const std::filesystem::path& coreExeDir) {
    const auto sideBySide = coreExeDir / L"DeskMasterUI.exe";
    if (std::filesystem::exists(sideBySide)) {
        return sideBySide;
    }
    const auto siblingUi = coreExeDir.parent_path() / L"ui" / L"DeskMasterUI.exe";
    if (std::filesystem::exists(siblingUi)) {
        return siblingUi;
    }
    return {};
}

std::wstring PickFolderDialog(HWND owner) {
    wil::com_ptr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return {};
    }
    DWORD opts = 0;
    (void)dlg->GetOptions(&opts);
    (void)dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    (void)dlg->SetTitle(L"选择文件夹卡片要显示的文件夹");
    if (FAILED(dlg->Show(owner))) {
        return {};
    }
    wil::com_ptr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item)) || !item) {
        return {};
    }
    wil::unique_cotaskmem_string path;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) {
        return {};
    }
    return std::wstring(path.get());
}

struct CoreAppState {
    HINSTANCE hInstance = nullptr;
    HWND controlHwnd = nullptr;
    UINT wmTaskbarCreated = 0;
    UINT wmSettings = RegisterWindowMessageW(L"DeskMaster.Settings.Activate.v1");
    wil::unique_handle settingsProcess;
    HWND settingsWindow = nullptr;
    std::optional<WPARAM> pendingSettingsPage;
    ULONG shellNotifyRegId = 0;
    HWINEVENTHOOK foregroundHook = nullptr;
    bool wtsRegistered = false;
    bool sessionLocked = false;
    bool fullscreenSuspended = false;
    NOTIFYICONDATAW trayData{};
    bool trayAdded = false;
    uint32_t syntheticLoadCount = 0;

    std::filesystem::path exeDir;
    std::filesystem::path guardExePath;
    std::unique_ptr<deskmaster::config::ConfigStore> configStore;
    deskmaster::config::ConfigLoadResult configState;
    std::unique_ptr<deskmaster::db::Database> database;
    deskmaster::db::DatabaseOpenResult dbOpenState;

    deskmaster::host::DesktopHostManager hostManager;
    deskmaster::model::DesktopWorkspaceModel workspaceModel;
    deskmaster::rules::CompiledRuleEngine ruleEngine;
    std::unique_ptr<deskmaster::render::AsyncIconCache> iconCache;
    std::unique_ptr<deskmaster::ui::FenceManager> fenceManager;
    std::unique_ptr<deskmaster::shell::DirectoryWatcher> dirWatcher;
    std::unique_ptr<deskmaster::ipc::IpcPipeServer> ipcServer;

    // NOTE: workspaceModel / themes / profiles are owned exclusively by the Win32 UI thread.
    // IPC requests are marshalled onto the UI thread (kWmIpcExecute), so no model mutex is needed.
    std::mutex pendingMutex;
    // The pipe serves one request at a time. Messages carry no client pointers.
    std::optional<std::packaged_task<std::string()>> pendingIpc;
    bool stopping = false;
    bool ipcReady = false;

    std::string DispatchIpc(const std::string& request) {
        std::future<std::string> result;
        {
            std::lock_guard lock(pendingMutex);
            if (stopping || pendingIpc) {
                return R"({"ok":false,"error":"core_unavailable"})";
            }
            pendingIpc.emplace([this, request] { return HandleIpcRequest(request); });
            result = pendingIpc->get_future();
            if (!PostMessageW(controlHwnd, kWmIpcExecute, 0, 0)) {
                pendingIpc.reset();
                return R"({"ok":false,"error":"dispatch_failed"})";
            }
        }
        // Exceptions are propagated to the pipe's JSON error handler.
        return result.get();
    }

    void CancelPendingIpc() {
        std::lock_guard lock(pendingMutex);
        stopping = true;
        pendingIpc.reset();  // A broken promise wakes the worker before we join it.
    }

    void ExecutePendingIpc() {
        ipcReady = false;
        std::optional<std::packaged_task<std::string()>> task;
        {
            std::lock_guard lock(pendingMutex);
            task.swap(pendingIpc);
        }
        if (task) {
            (*task)();
        }
    }

    std::vector<std::string> pendingReadyIcons;
    std::vector<std::string> pendingChangedWatchTags;

    // Pending preview confirmation state (prevents unconfirmed physical execution/undo)
    deskmaster::organizer::VirtualOrganizePlan lastVirtualPlan;
    std::unordered_map<std::string, std::string> pendingPhysicalConfirmTokens;
    std::unordered_map<std::string, std::string> pendingUndoConfirmTokens;

    // M4: Themes, Scene Profiles, and Original Wallpaper Backup
    std::vector<deskmaster::theme::ThemeConfig> themes = deskmaster::theme::CreateDefaultThemes();
    std::vector<deskmaster::theme::SceneProfile> profiles = deskmaster::theme::CreateDefaultProfiles();
    deskmaster::theme::ThemeConfig activeTheme{};
    std::string activeProfileId = "profile-work";
    std::unordered_map<std::string, deskmaster::wallpaper::OriginalWallpaperSnapshot> originalWallpapers;
    std::filesystem::path activeWallpaperPath;
    bool configDirty = false;
    std::unordered_map<std::string, std::wstring> watchedPortals;

    // UI confirmation applies exactly the document previewed, even if the chosen
    // file is replaced or the rollback slot gets overwritten during restoration.
    uint64_t previewId = 0;
    std::optional<deskmaster::config::ConfigDocument> pendingImport;

    bool SaveIfDirty(bool force = false) {
        KillTimer(controlHwnd, kTimerSaveWorkspace);
        if ((!force && !configDirty) || syntheticLoadCount > 0) {
            return true;
        }
        try {
            auto doc = configState.config;
            doc.workspaceJson = workspaceModel.ExportStateJson();
            configStore->Save(doc);
            configState.config = std::move(doc);
            configDirty = false;
            return true;
        } catch (const std::exception&) {
            OutputDebugStringW(L"DeskMaster: failed to save workspace.\n");
            return false;
        }
    }

    void ScheduleSave() {
        if (syntheticLoadCount == 0) {
            configDirty = true;
            if (!SetTimer(controlHwnd, kTimerSaveWorkspace, 350, nullptr)) {
                SaveIfDirty();
            }
        }
    }

    void ModelChanged() {
        lastVirtualPlan = {};
        std::erase_if(watchedPortals, [this](const auto& pair) {
            if (workspaceModel.FindGroup(pair.first)) {
                return false;
            }
            dirWatcher->RemoveWatch(pair.first);
            return true;
        });
        ScheduleSave();
    }

    void SyncChangedGroups() {
        ModelChanged();
        fenceManager->SyncAndRenderAll();
    }

    void RememberScene() {
        auto& scene = configState.config.sceneSettings[activeProfileId];
        scene.themeId = activeTheme.id;
        scene.staticBlurEnabled = activeTheme.staticBlurEnabled;
        scene.staticBlurRadiusPx = activeTheme.staticBlurRadiusPx;
        scene.groupCornerRadiusDip = activeTheme.groupCornerRadiusDip;
        ScheduleSave();
    }

    void RestoreWorkspace() {
        const auto& doc = configState.config;
        workspaceModel = deskmaster::model::DesktopWorkspaceModel{};
        if (syntheticLoadCount == 0 && !doc.workspaceJson.empty()) {
            workspaceModel.ImportStateJson(doc.workspaceJson);
        }
        profiles = deskmaster::theme::CreateDefaultProfiles();
        for (auto& profile : profiles) {
            auto it = doc.sceneSettings.find(profile.id);
            if (it == doc.sceneSettings.end()) {
                continue;
            }
            const auto& scene = it->second;
            if (FindThemeById(scene.themeId)) {
                profile.themeId = scene.themeId;
            }
            if (!scene.wallpaperJson.empty()) {
                deskmaster::wallpaper::WallpaperCanvasSpec spec;
                if (deskmaster::wallpaper::ParseCanvasSpecFromJson(scene.wallpaperJson, spec)) {
                    profile.wallpaperSpec = std::move(spec);
                }
            }
        }
        // Startup/import restores the scene without changing the OS wallpaper.
        if (!SwitchSceneProfile(doc.activeProfileId, false)) {
            SwitchSceneProfile("profile-work", false);
        }
    }

    void LoadWorkspaceWindows() {
        hostManager.EnableBlankClicks(controlHwnd,
            syntheticLoadCount == 0 && configState.config.app.doubleClickDesktopToToggle);
        fenceManager->AttachToHost(hostManager.GetHostHwnd());
        StartDirectoryWatches();
        RefreshDesktopItems();
        for (const auto& group : workspaceModel.GetGroups()) {
            if (group.type == deskmaster::model::GroupType::FolderPortal) {
                RefreshPortalItems(group.id);
            }
        }
    }

    void ApplyConfig(deskmaster::config::ConfigLoadResult loaded) {
        KillTimer(controlHwnd, kTimerSaveWorkspace);
        configDirty = false;
        if (dirWatcher) {
            dirWatcher->Stop();
        }
        watchedPortals.clear();
        lastVirtualPlan = {};
        pendingImport.reset();
        pendingPhysicalConfirmTokens.clear();
        pendingUndoConfirmTokens.clear();
        fenceManager->DetachAll();
        configState = std::move(loaded);
        CompileRules();
        RestoreWorkspace();
        LoadWorkspaceWindows();
    }

    void InitializeThemesAndProfiles() {
        if (!themes.empty()) {
            activeTheme = themes[0];
        }
        const auto monitors = deskmaster::wallpaper::EnumerateMonitors();
        for (const auto& mon : monitors) {
            auto orig = deskmaster::wallpaper::CaptureSystemWallpaper(mon.monitorId);
            if (!orig.wallpaperPath.empty()) {
                if (mon.isPrimary && activeWallpaperPath.empty()) {
                    activeWallpaperPath = orig.wallpaperPath;
                }
                originalWallpapers[mon.monitorId] = std::move(orig);
            }
        }
    }

    void RegisterProfileHotkeys() const {
        if (controlHwnd == nullptr) {
            return;
        }
        for (size_t i = 0; i < profiles.size(); ++i) {
            if (profiles[i].hotkeyVk != 0) {
                (void)RegisterHotKey(controlHwnd, kHotKeyProfileBase + static_cast<int>(i), MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, profiles[i].hotkeyVk);
            }
        }
    }

    void UnregisterProfileHotkeys() const {
        if (controlHwnd == nullptr) {
            return;
        }
        for (size_t i = 0; i < profiles.size(); ++i) {
            if (profiles[i].hotkeyVk != 0) {
                (void)UnregisterHotKey(controlHwnd, kHotKeyProfileBase + static_cast<int>(i));
            }
        }
    }

    const deskmaster::theme::ThemeConfig* FindThemeById(const std::string& id) const {
        for (const auto& t : themes) {
            if (t.id == id) {
                return &t;
            }
        }
        return nullptr;
    }

    bool SwitchSceneProfile(const std::string& profileId, bool userInitiated) {
        const deskmaster::theme::SceneProfile* target = nullptr;
        for (const auto& p : profiles) {
            if (p.id == profileId) {
                target = &p;
                break;
            }
        }
        if (target == nullptr) {
            return false;
        }
        activeProfileId = target->id;
        configState.config.activeProfileId = target->id;
        if (const auto* t = FindThemeById(target->themeId); t != nullptr) {
            activeTheme = *t;
        }
        auto settings = configState.config.sceneSettings.find(activeProfileId);
        if (settings != configState.config.sceneSettings.end() && settings->second.themeId == activeTheme.id) {
            activeTheme.staticBlurEnabled = settings->second.staticBlurEnabled;
            activeTheme.staticBlurRadiusPx = settings->second.staticBlurRadiusPx;
            activeTheme.groupCornerRadiusDip = settings->second.groupCornerRadiusDip;
        }
        if (userInitiated) {
            ScheduleSave();
        }
        if (userInitiated && target->wallpaperSpec.has_value() && configStore) {
            const auto comp = deskmaster::wallpaper::ComposeOrGetCachedWallpaper(
                *target->wallpaperSpec, configStore->GetPaths().cacheDir, database.get());
            if (comp.ok) {
                if (deskmaster::wallpaper::ApplySystemWallpaper(
                        target->wallpaperSpec->monitorId, comp.outputPath, database.get(), comp.cacheKey)) {
                    activeWallpaperPath = comp.outputPath;
                }
            }
        }
        if (fenceManager) {
            fenceManager->ApplyScene(*target, activeTheme, activeWallpaperPath);
        }
        return true;
    }

    void CompileRules() {
        const auto userDesk = deskmaster::shell::GetUserDesktopPath();
        const std::wstring archiveRoot = userDesk.empty() ? L"" : (userDesk / L"桌面大师归档").wstring();
        ruleEngine.Compile({}, deskmaster::rules::CreateDefaultRuleTemplates(archiveRoot));
    }

    void RefreshDesktopItems() {
        if (syntheticLoadCount > 0) {
            PopulateSyntheticLoad(syntheticLoadCount);
            return;
        }
        if (workspaceModel.ReconcileDesktopItems(deskmaster::shell::EnumerateDesktopSources())) {
            ModelChanged();
        }
        if (fenceManager) {
            fenceManager->SyncAndRenderAll();
        }
    }

    void RefreshPortalItems(const std::string& portalGroupId) {
        std::wstring curDir;
        {
            const auto* grp = workspaceModel.FindGroup(portalGroupId);
            if (grp == nullptr || grp->type != deskmaster::model::GroupType::FolderPortal) {
                return;
            }
            curDir = grp->portalCurrentDirectory;
        }
        if (dirWatcher) {
            auto it = watchedPortals.find(portalGroupId);
            if (it != watchedPortals.end() && it->second != curDir) {
                dirWatcher->RemoveWatch(portalGroupId);
                watchedPortals.erase(it);
            }
            if (!watchedPortals.contains(portalGroupId) && dirWatcher->AddWatch(portalGroupId, curDir)) {
                watchedPortals.emplace(portalGroupId, curDir);
            }
        }
        auto items = deskmaster::shell::EnumerateDirectory(curDir, deskmaster::model::ItemSourceType::FolderPortal);
        workspaceModel.ReconcilePortalItems(portalGroupId, std::move(items));
        if (fenceManager) {
            fenceManager->RenderGroup(portalGroupId);
        }
    }

    void PopulateSyntheticLoad(uint32_t itemCount) {
        while (workspaceModel.GetGroups().size() < 10) {
            const size_t idx = workspaceModel.GetGroups().size();
            const float col = static_cast<float>(idx % 5) * 0.195f + 0.01f;
            const float row = static_cast<float>(idx / 5) * 0.46f + 0.03f;
            (void)workspaceModel.CreateVirtualFence(
                L"分组 " + std::to_wstring(idx + 1), deskmaster::model::RelativeRect{col, row, 0.185f, 0.43f});
        }

        std::vector<deskmaster::model::DesktopItem> synthetic;
        synthetic.reserve(itemCount);
        const auto& groups = workspaceModel.GetGroups();
        for (uint32_t i = 0; i < itemCount; ++i) {
            deskmaster::model::DesktopItem it{};
            it.itemId = "synthetic-" + std::to_string(i);
            it.source = deskmaster::model::ItemSourceType::UserDesktop;
            it.canonicalPath = L"C:\\Synthetic\\Item_" + std::to_wstring(i) + L".txt";
            it.displayName = L"测试项目_" + std::to_wstring(i) + L".txt";
            it.extLower = L".txt";
            it.kind = deskmaster::model::ItemKind::File;
            it.isCloudPlaceholder = true;
            it.assignedGroupId = groups[i % groups.size()].id;
            it.customOrder = static_cast<int32_t>(i);
            synthetic.push_back(std::move(it));
        }
        workspaceModel.ReconcileDesktopItems(std::move(synthetic));
        for (uint32_t i = 0; i < itemCount; ++i) {
            (void)workspaceModel.MoveItemToVirtualGroup(
                "synthetic-" + std::to_string(i), groups[i % groups.size()].id, static_cast<int32_t>(i));
        }
        if (fenceManager) {
            fenceManager->SyncAndRenderAll();
        }
    }

    void StartDirectoryWatches() {
        if (syntheticLoadCount > 0) {
            return;
        }
        dirWatcher = std::make_unique<deskmaster::shell::DirectoryWatcher>(
            [this](const deskmaster::shell::DirectoryChangeBatch& batch) {
                {
                    std::lock_guard<std::mutex> lock(pendingMutex);
                    pendingChangedWatchTags.push_back(batch.watchTag);
                }
                if (controlHwnd != nullptr) {
                    PostMessageW(controlHwnd, kWmDirChanged, 0, 0);
                }
            },
            200,
            800);

        const auto userDesk = deskmaster::shell::GetUserDesktopPath();
        const auto pubDesk = deskmaster::shell::GetPublicDesktopPath();
        if (!userDesk.empty()) {
            (void)dirWatcher->AddWatch("desktop-user", userDesk);
        }
        if (!pubDesk.empty()) {
            (void)dirWatcher->AddWatch("desktop-public", pubDesk);
        }
        (void)dirWatcher->Start();
    }

    void RegisterShellChangeNotify() {
        if (controlHwnd == nullptr || syntheticLoadCount > 0) {
            return;
        }
        PIDLIST_ABSOLUTE desktopPidl = nullptr;
        if (SUCCEEDED(SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &desktopPidl)) && desktopPidl != nullptr) {
            SHChangeNotifyEntry entry{desktopPidl, FALSE};
            shellNotifyRegId = SHChangeNotifyRegister(
                controlHwnd,
                SHCNRF_ShellLevel | SHCNRF_NewDelivery,
                SHCNE_RENAMEITEM | SHCNE_CREATE | SHCNE_DELETE | SHCNE_UPDATEITEM | SHCNE_UPDATEDIR,
                kWmShellNotify,
                1,
                &entry);
            CoTaskMemFree(desktopPidl);
        }
    }

    bool OwnsSettingsWindow(HWND window) const {
        DWORD owner = 0;
        return window && settingsProcess && WaitForSingleObject(settingsProcess.get(), 0) == WAIT_TIMEOUT &&
               GetWindowThreadProcessId(window, &owner) && owner == GetProcessId(settingsProcess.get());
    }

    void ActivateSettings(WPARAM page) const {
        if (IsIconic(settingsWindow)) ShowWindowAsync(settingsWindow, SW_RESTORE);
        SetForegroundWindow(settingsWindow);
        PostMessageW(settingsWindow, wmSettings, page, 0);
    }

    void LaunchOrFocusSettingsUi(const std::wstring& route = L"home") {
        if (wmSettings && settingsProcess && WaitForSingleObject(settingsProcess.get(), 0) == WAIT_TIMEOUT) {
            // Order matches SettingsActivation.cs. Coalesce clicks while WinUI starts.
            static constexpr std::wstring_view pages[] = {
                L"home", L"organize", L"archive", L"history", L"themes", L"wallpaper", L"backup"};
            WPARAM page = 0;
            for (size_t i = 0; i < std::size(pages); ++i) {
                if (pages[i] == route) page = i;
            }
            if (OwnsSettingsWindow(settingsWindow)) {
                ActivateSettings(page);
                return;
            }
            if (!settingsWindow) {
                pendingSettingsPage = page;
                return;
            }
        }
        const auto uiExe = LocateUiSubprocessExe(exeDir);
        if (uiExe.empty() || !ipcServer) {
            return;
        }
        std::wostringstream cmd;
        cmd << L"\"" << uiExe.wstring() << L"\" --route=" << route << L" --pipe=" << ipcServer->GetPipeName()
            << L" --notify-hwnd=" << reinterpret_cast<UINT_PTR>(controlHwnd);
        std::wstring cmdMutable = cmd.str();

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(
                uiExe.c_str(),
                cmdMutable.data(),
                nullptr,
                nullptr,
                FALSE,
                0,
                nullptr,
                uiExe.parent_path().c_str(),
                &si,
                &pi)) {
            CloseHandle(pi.hThread);
            settingsProcess.reset(pi.hProcess);
            settingsWindow = nullptr;
            pendingSettingsPage.reset();
        }
    }

    void RegisterTrayIcon() {
        if (controlHwnd == nullptr) {
            return;
        }
        trayData = {};
        trayData.cbSize = sizeof(trayData);
        trayData.hWnd = controlHwnd;
        trayData.uID = kTrayIconId;
        trayData.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        trayData.uCallbackMessage = kWmTrayCallback;
        trayData.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wcscpy_s(trayData.szTip, L"桌面大师 V1.0");
        trayAdded = (Shell_NotifyIconW(NIM_ADD, &trayData) == TRUE);
    }

    std::string BuildRuntimeStateJson() {
        const auto& tree = hostManager.GetDesktopTree();
        const auto& val = hostManager.GetLastValidation();
        size_t portalCount = 0;
        size_t groupCount = 0;
        size_t itemCount = 0;
        {
            groupCount = workspaceModel.GetGroups().size();
            itemCount = workspaceModel.TotalItemCount();
            for (const auto& g : workspaceModel.GetGroups()) {
                if (g.type == deskmaster::model::GroupType::FolderPortal) {
                    ++portalCount;
                }
            }
        }
        nlohmann::json resp = {
            {"ok", true},
            {"engineVersion", deskmaster::engine::GetVersionInfo().versionString},
            {"win11Build", tree.osBuild},
            {"isRaisedDesktop", tree.isRaisedDesktop},
            {"hostMode", deskmaster::host::ToString(hostManager.ActiveStrategyKind())},
            {"hostValid", val.valid},
            {"hostVisible", hostManager.IsHostVisible()},
            {"desktopClickRegistered", hostManager.BlankClicksEnabled()},
            {"fencesVisible", fenceManager ? fenceManager->AreFencesVisible() : false},
            {"excludedFromAltTab", val.excludedFromAltTab},
            {"attachedToDesktopParent", val.attachedToDesktopParent},
            {"nativeIconsHidden", hostManager.AreNativeIconsHidden()},
            {"guardPid", hostManager.GetGuardPid()},
            {"corePid", GetCurrentProcessId()},
            {"portableMode", configStore ? configStore->GetPaths().isPortable : false},
            {"activeProfileId", activeProfileId},
            {"activeThemeId", activeTheme.id},
            {"staticBlurEnabled", activeTheme.staticBlurEnabled},
            {"staticBlurRadiusPx", activeTheme.staticBlurRadiusPx},
            {"groupCornerRadiusDip", activeTheme.groupCornerRadiusDip},
            {"configRevision", configState.config.configRevision},
            {"configDirty", configDirty},
            {"configRecovered", configState.recoveredFromBackup},
            {"dbRecovered", dbOpenState.recoveredFromBackup},
            {"interruptedBatches", dbOpenState.interruptedBatchesDetected},
            {"itemCount", itemCount},
            {"groupCount", groupCount},
            {"portalCount", portalCount},
            {"migratedGroupsCount", fenceManager ? fenceManager->GetTemporarilyMigratedGroupCount() : 0u},
            {"highContrastActive", fenceManager ? fenceManager->IsHighContrastActive() : false},
            {"sessionLocked", sessionLocked},
            {"fullscreenSuspended", fullscreenSuspended},
            {"iconCacheCount", iconCache ? iconCache->CachedCount() : 0u},
            {"renderSuccessCount", fenceManager ? fenceManager->GetSuccessfulRenderCount() : 0ull},
            {"pipeName", ipcServer ? WideToUtf8(ipcServer->GetPipeName()) : ""},
        };
        return resp.dump();
    }

    nlohmann::json PreviewImport(deskmaster::config::ConfigDocument doc) {
        using Json = nlohmann::json;
        const auto before = Json::parse(workspaceModel.ExportStateJson());
        const auto after = Json::parse(doc.workspaceJson);
        std::unordered_map<std::string, const Json*> existing;
        for (const auto& group : before.at("groups")) {
            existing.emplace(group.at("id").get<std::string>(), &group);
        }
        size_t added = 0, changed = 0, tools = 0, portals = 0;
        for (const auto& group : after.at("groups")) {
            auto it = existing.find(group.at("id").get<std::string>());
            if (it == existing.end()) {
                ++added;
            } else {
                if (*it->second != group) ++changed;
                existing.erase(it);
            }
            if (group.at("type") == deskmaster::model::GroupType::Tool) ++tools;
            if (group.at("type") == deskmaster::model::GroupType::FolderPortal) ++portals;
        }
        size_t reassigned = 0;
        const auto& items = before.at("items");
        for (const auto& [id, meta] : after.at("items").items()) {
            auto old = items.find(id);
            if (old != items.end() && (old->at("assignedGroupId") != meta.at("assignedGroupId") ||
                                       old->at("manualGroupId") != meta.at("manualGroupId"))) {
                ++reassigned;
            }
        }
        const auto defaults = deskmaster::theme::CreateDefaultProfiles();
        auto profile = std::find_if(defaults.begin(), defaults.end(),
            [&](const auto& p) { return p.id == doc.activeProfileId; });
        if (profile == defaults.end()) profile = defaults.begin();
        auto scene = doc.sceneSettings.find(profile->id);
        const auto& themeId = scene != doc.sceneSettings.end() && FindThemeById(scene->second.themeId)
            ? scene->second.themeId : profile->themeId;
        Json summary{
            {"ok", true}, {"previewId", ++previewId}, {"updatedAtUtc", doc.updatedAtUtc},
            {"currentCount", before.at("groups").size()}, {"reassigned", reassigned},
            {"groupCount", after.at("groups").size()}, {"added", added},
            {"removed", existing.size()}, {"changed", changed}, {"toolCount", tools},
            {"portalCount", portals}, {"profile", profile->name}, {"hideAll", profile->hideAllFences},
            {"currentThemeId", activeTheme.id}, {"themeId", themeId}
        };
        pendingImport = std::move(doc);
        return summary;
    }

    nlohmann::json HandleBackup(const std::string& method, const nlohmann::json& req) {
        using namespace deskmaster::config;
        const auto error = [](const char* code) { return nlohmann::json{{"ok", false}, {"error", code}}; };
        if (!configStore || syntheticLoadCount > 0) return error("save_unavailable");
        if (method == "config.backupStatus") {
            const auto describe = [&](Snapshot slot) -> nlohmann::json {
                ConfigDocument doc;
                if (!ConfigStore::TryReadFile(configStore->SnapshotPath(slot), doc) || doc.workspaceJson.empty()) {
                    return nullptr;
                }
                return {{"updatedAtUtc", doc.updatedAtUtc},
                        {"groupCount", nlohmann::json::parse(doc.workspaceJson).at("groups").size()}};
            };
            return {{"ok", true}, {"manual", describe(Snapshot::Manual)},
                    {"previous", describe(Snapshot::BeforeRestore)}, {"groupCount", workspaceModel.GetGroups().size()},
                    {"themeId", activeTheme.id}};
        }
        if (method == "config.save" || method == "config.exportFile") {
            if (!SaveIfDirty(method == "config.save" || configState.config.workspaceJson.empty())) {
                return error("save_failed");
            }
            try {
                if (method == "config.save") {
                    configStore->SaveSnapshot(Snapshot::Manual, configState.config);
                } else {
                    const auto target = Utf8ToWide(req.value("targetPath", std::string{}));
                    auto current = configState.config;
                    current.workspaceJson = workspaceModel.ExportStateJson();
                    configStore->ExportBackup(target, current);
                }
            } catch (const std::invalid_argument&) {
                return error("invalid_target_path");
            } catch (const std::exception&) {
                return error(method == "config.save" ? "save_failed" : "export_failed");
            }
            return {{"ok", true}, {"configRevision", configState.config.configRevision}};
        }

        ConfigLoadResult imported;
        if (method == "config.importFile" && req.contains("previewId")) {
            if (!pendingImport || req.at("previewId") != previewId) return error("preview_expired");
            imported.config = std::move(*pendingImport);
            pendingImport.reset();
        } else {
            const auto slot = req.value("slot", std::string{});
            std::filesystem::path src;
            if (slot == "manual") src = configStore->SnapshotPath(Snapshot::Manual);
            else if (slot == "previous") src = configStore->SnapshotPath(Snapshot::BeforeRestore);
            else if (slot.empty()) src = Utf8ToWide(req.value("sourcePath", std::string{}));
            else return error("invalid_config");
            std::error_code ec;
            if (src.empty() || src.native().find(L'\0') != std::wstring::npos ||
                !std::filesystem::is_regular_file(src, ec)) return error("source_not_found");
            if (!ConfigStore::TryReadFile(src, imported.config) || imported.config.workspaceJson.empty()) {
                return error("invalid_config");
            }
            if (method == "config.previewImport") return PreviewImport(std::move(imported.config));
        }

        // Desktop backups never grant new file-move permissions or change local startup settings.
        auto& incoming = imported.config;
        const auto& local = configState.config.app;
        incoming.app.managedDirectories = local.managedDirectories;
        incoming.app.autoStart = local.autoStart;
        incoming.app.hostStrategy = local.hostStrategy;
        incoming.app.hideNativeDesktopIcons = local.hideNativeDesktopIcons;
        incoming.app.cacheLimits = local.cacheLimits;
        incoming.app.firstRunCompleted = local.firstRunCompleted;
        auto previous = configState;
        previous.config.workspaceJson = workspaceModel.ExportStateJson();
        incoming.configRevision = previous.config.configRevision;
        try {
            configStore->SaveSnapshot(Snapshot::BeforeRestore, previous.config);
        } catch (const std::exception&) {
            return error("backup_failed");
        }
        try {
            configStore->Save(incoming);
        } catch (const std::exception&) {
            return error("save_failed");
        }
        try {
            ApplyConfig(std::move(imported));
        } catch (const std::exception&) {
            try {
                configStore->Save(previous.config);
                ApplyConfig(std::move(previous));
                return error("apply_failed");
            } catch (const std::exception&) {
                return error("rollback_failed");
            }
        }
        return {{"ok", true}};
    }

    std::string HandleIpcRequest(const std::string& requestJson) {
        const auto req = nlohmann::json::parse(requestJson);
        const std::string method = req.value("method", std::string{});

        if (method == "core.getRuntimeState") {
            return BuildRuntimeStateJson();
        }
        if (method == "desktop.toggleHost") {
            hostManager.SetHostVisible(!hostManager.IsHostVisible());
            return R"({"ok":true})";
        }
        if (method == "desktop.toggleAllFences") {
            fenceManager->ToggleAllFencesVisible();
            return R"({"ok":true})";
        }
        if (method == "group.list") {
            nlohmann::json arr = nlohmann::json::array();
            {
                for (const auto& g : workspaceModel.GetGroups()) {
                    const auto items = workspaceModel.GetOrderedItemsForGroup(g.id);
                    arr.push_back({
                        {"id", g.id},
                        {"title", WideToUtf8(g.title)},
                        {"type", g.type == deskmaster::model::GroupType::FolderPortal ? "portal" :
                                 g.type == deskmaster::model::GroupType::Tool ? "tool" : "virtual"},
                        {"toolId", g.toolId},
                        {"width", g.rect.w}, {"height", g.rect.h},
                        {"itemCount", items.size()},
                        {"rolledUp", g.rolledUp},
                        {"locked", g.locked},
                        {"visible", g.visible},
                        {"portalDirectory", WideToUtf8(g.portalCurrentDirectory)},
                    });
                }
            }
            return nlohmann::json{{"ok", true}, {"groups", std::move(arr)}}.dump();
        }
        if (method == "tool.list") {
            auto choices = nlohmann::json::array();
            for (const auto& tool : deskmaster::tools::Catalog()) {
                choices.push_back({{"id", tool.id}, {"name", WideToUtf8(tool.name)},
                                   {"description", WideToUtf8(tool.description)}});
            }
            return nlohmann::json{{"ok", true}, {"tools", std::move(choices)}}.dump();
        }
        if (method == "tool.create") {
            const auto* def = deskmaster::tools::Find(req.value("toolId", std::string{}));
            if (!def) return R"({"ok":false,"error":"unknown_tool"})";
            const auto id = workspaceModel.CreateTool(def->id, def->name,
                workspaceModel.SuggestPlacement(def->width, def->height));
            SyncChangedGroups();
            return nlohmann::json{{"ok", true}, {"groupId", id}}.dump();
        }
        if (method == "group.resize") {
            const auto id = req.value("groupId", std::string{});
            const bool ok = fenceManager->ResizeGroup(id, req.value("width", 0.0f), req.value("height", 0.0f));
            return nlohmann::json{{"ok", ok}}.dump();
        }
        if (method == "desktop.items") {
            auto items = nlohmann::json::array();
            for (const auto* item : workspaceModel.GetAllNonPortalItems()) {
                const auto* group = workspaceModel.FindGroup(item->assignedGroupId);
                items.push_back({{"id", item->itemId}, {"name", WideToUtf8(item->displayName)},
                                 {"group", group ? WideToUtf8(group->title) : "未归类"},
                                 {"manual", !item->manualGroupId.empty()}});
            }
            return nlohmann::json{{"ok", true}, {"items", std::move(items)}}.dump();
        }
        if (method == "group.assign") {
            auto target = req.value("groupId", std::string{});
            const auto title = Utf8ToWide(req.value("newTitle", std::string{}));
            const auto ids = req.at("itemIds").get<std::vector<std::string>>();
            const bool release = req.value("release", false);
            if (ids.empty() || (static_cast<int>(release) + !target.empty() + !title.empty()) != 1) {
                return R"({"ok":false,"error":"invalid_selection"})";
            }
            if (!title.empty()) {
                if (title.size() > 128 || title.find_first_not_of(L" \t\r\n") == std::wstring::npos) {
                    return R"({"ok":false,"error":"invalid_title"})";
                }
                target = workspaceModel.CreateVirtualFence(title, workspaceModel.SuggestPlacement(0.24f, 0.36f));
            }
            if (!workspaceModel.AssignItems(ids, target)) {
                if (!title.empty()) workspaceModel.DeleteGroup(target);
                return R"({"ok":false,"error":"invalid_item_or_group"})";
            }
            SyncChangedGroups();
            return nlohmann::json{{"ok", true}, {"groupId", target}, {"count", ids.size()}}.dump();
        }
        if (method == "group.rename") {
            const std::string id = req.value("groupId", std::string{});
            const std::string titleUtf8 = req.value("newTitle", std::string{});
            std::wstring newTitle = Utf8ToWide(titleUtf8);
            const size_t s = newTitle.find_first_not_of(L" \t\r\n");
            const size_t e = newTitle.find_last_not_of(L" \t\r\n");
            if (s == std::wstring::npos || e == std::wstring::npos) {
                return R"({"ok":false,"error":"empty_title"})";
            }
            newTitle = newTitle.substr(s, e - s + 1);
            const bool ok = workspaceModel.RenameGroup(id, newTitle);
            if (ok) {
                SyncChangedGroups();
            }
            return nlohmann::json{{"ok", ok}, {"groupId", id}, {"title", WideToUtf8(newTitle)}}.dump();
        }
        if (method == "group.createVirtual") {
            const std::wstring title = Utf8ToWide(req.value("title", std::string{"新建分组卡片"}));
            const auto id = workspaceModel.CreateVirtualFence(title, workspaceModel.SuggestPlacement(0.24f, 0.36f));
            SyncChangedGroups();
            return nlohmann::json{{"ok", true}, {"groupId", id}}.dump();
        }
        if (method == "group.createPortal") {
            const std::wstring title = Utf8ToWide(req.value("title", std::string{}));
            const std::wstring dir = Utf8ToWide(req.value("directory", std::string{}));
            if (!std::filesystem::path(dir).is_absolute() || !std::filesystem::is_directory(dir)) {
                return R"({"ok":false,"error":"directory_not_found"})";
            }
            const auto id = workspaceModel.CreateFolderPortal(title, dir, workspaceModel.SuggestPlacement(0.28f, 0.44f));
            RefreshPortalItems(id);
            SyncChangedGroups();
            return nlohmann::json{{"ok", true}, {"groupId", id}}.dump();
        }
        if (method == "group.delete") {
            const std::string id = req.value("groupId", std::string{});
            const bool ok = workspaceModel.DeleteGroup(id);
            if (ok) {
                SyncChangedGroups();
            }
            return nlohmann::json{{"ok", ok}}.dump();
        }

        // ---- M3 Organize & Undo IPC Methods ----
        if (method == "organize.previewVirtual") {
            deskmaster::organizer::VirtualOrganizePlan plan;
            {
                plan = deskmaster::organizer::BuildVirtualOrganizePlan(workspaceModel, ruleEngine);
                lastVirtualPlan = plan;
            }
            nlohmann::json itemsJson = nlohmann::json::array();
            for (const auto& it : plan.items) {
                itemsJson.push_back({
                    {"itemId", it.itemId},
                    {"displayName", it.displayName},
                    {"fromGroupId", it.fromGroupId},
                    {"toGroupId", it.toGroupId},
                    {"matchedRuleId", it.matchedRuleId},
                    {"matchedRuleName", it.matchedRuleName},
                    {"willChange", it.willChange},
                });
            }
            return nlohmann::json{
                {"ok", true},
                {"planId", plan.planId},
                {"changedCount", plan.changedCount},
                {"items", std::move(itemsJson)},
            }
                .dump();
        }
        if (method == "organize.applyVirtual") {
            std::string snapId;
            {
                if (lastVirtualPlan.planId.empty()) {
                    lastVirtualPlan = deskmaster::organizer::BuildVirtualOrganizePlan(workspaceModel, ruleEngine);
                }
                snapId = deskmaster::organizer::ApplyVirtualOrganizePlan(
                    workspaceModel, *database, configState.config.activeProfileId, lastVirtualPlan);
            }
            SyncChangedGroups();
            return nlohmann::json{{"ok", true}, {"snapshotId", snapId}}.dump();
        }
        if (method == "organize.undoVirtual") {
            const std::string snapId = req.value("snapshotId", std::string{});
            const bool ok = deskmaster::organizer::UndoVirtualOrganize(workspaceModel, *database, snapId);
            if (ok) {
                SyncChangedGroups();
            }
            return nlohmann::json{{"ok", ok}}.dump();
        }
        if (method == "organize.buildPhysicalPlan") {
            std::unordered_set<std::string> keepBothIds;
            if (req.contains("keepBothItemIds") && req["keepBothItemIds"].is_array()) {
                for (const auto& s : req["keepBothItemIds"]) {
                    if (s.is_string()) {
                        keepBothIds.insert(s.get<std::string>());
                    }
                }
            }

            deskmaster::organizer::PhysicalOrganizePlan plan;
            {
                const auto items = workspaceModel.GetAllNonPortalItems();
                plan = deskmaster::organizer::BuildPhysicalOrganizePlan(
                    items, ruleEngine, configState.config.app.managedDirectories, *database, keepBothIds);
                pendingPhysicalConfirmTokens[plan.batchId] = plan.confirmToken;
            }

            nlohmann::json itemsJson = nlohmann::json::array();
            for (const auto& it : plan.items) {
                itemsJson.push_back({
                    {"opId", it.opId},
                    {"seqNo", it.seqNo},
                    {"subBatchNo", it.subBatchNo},
                    {"itemId", it.itemId},
                    {"displayName", it.displayName},
                    {"srcPath", it.srcPath},
                    {"dstPath", it.dstPath},
                    {"matchedRuleName", it.matchedRuleName},
                    {"status", it.status},
                    {"hasConflict", it.hasConflict},
                    {"conflictPolicy", it.conflictPolicy},
                    {"reason", it.reason},
                });
            }
            return nlohmann::json{
                {"ok", true},
                {"batchId", plan.batchId},
                {"confirmToken", plan.confirmToken},
                {"executableCount", plan.executableCount},
                {"conflictCount", plan.conflictCount},
                {"skippedCount", plan.skippedCount},
                {"items", std::move(itemsJson)},
            }
                .dump();
        }
        if (method == "organize.executePhysical") {
            const std::string batchId = req.value("batchId", std::string{});
            const std::string token = req.value("confirmToken", std::string{});
            std::unordered_set<int64_t> excludedOpIds;
            if (req.contains("excludedOpIds") && req["excludedOpIds"].is_array()) {
                for (const auto& v : req["excludedOpIds"]) {
                    if (v.is_number_integer()) {
                        excludedOpIds.insert(v.get<int64_t>());
                    }
                }
            }

            std::string expectedToken;
            {
                auto it = pendingPhysicalConfirmTokens.find(batchId);
                if (it != pendingPhysicalConfirmTokens.end()) {
                    expectedToken = it->second;
                    pendingPhysicalConfirmTokens.erase(it);
                }
            }

            const auto execRes = deskmaster::organizer::ExecutePhysicalBatch(
                *database, batchId, token, expectedToken, excludedOpIds);
            RefreshDesktopItems();
            return nlohmann::json{
                {"ok", execRes.finalStatus != "REJECTED"},
                {"batchId", execRes.batchId},
                {"finalStatus", execRes.finalStatus},
                {"succeeded", execRes.succeeded},
                {"skipped", execRes.skipped},
                {"failed", execRes.failed},
                {"stopReason", execRes.stopReason},
            }
                .dump();
        }
        if (method == "organize.listBatches") {
            const auto batches = database->ListPhysicalBatches(100);
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& b : batches) {
                arr.push_back({
                    {"batchId", b.batchId},
                    {"status", b.status},
                    {"totalItems", b.totalItems},
                    {"succeededItems", b.succeededItems},
                    {"skippedItems", b.skippedItems},
                    {"failedItems", b.failedItems},
                    {"stopReason", b.stopReason},
                    {"createdAtUtc", b.createdAtUtc},
                    {"finishedAtUtc", b.finishedAtUtc},
                });
            }
            return nlohmann::json{{"ok", true}, {"batches", std::move(arr)}}.dump();
        }
        if (method == "organize.previewUndoPhysical") {
            const std::string batchId = req.value("batchId", std::string{});
            const auto undoPlan = deskmaster::organizer::BuildPhysicalUndoPlan(*database, batchId);
            {
                pendingUndoConfirmTokens[batchId] = undoPlan.confirmToken;
            }
            nlohmann::json itemsJson = nlohmann::json::array();
            for (const auto& it : undoPlan.items) {
                itemsJson.push_back({
                    {"opId", it.opId},
                    {"srcPath", it.srcPath},
                    {"currentPath", it.currentPath},
                    {"undoStatus", it.undoStatus},
                    {"externallyModifiedWarning", it.externallyModifiedWarning},
                    {"detail", it.detail},
                });
            }
            return nlohmann::json{
                {"ok", true},
                {"batchId", undoPlan.batchId},
                {"confirmToken", undoPlan.confirmToken},
                {"readyCount", undoPlan.readyCount},
                {"conflictCount", undoPlan.conflictCount},
                {"missingCount", undoPlan.missingCount},
                {"items", std::move(itemsJson)},
            }
                .dump();
        }
        if (method == "organize.executeUndoPhysical") {
            const std::string batchId = req.value("batchId", std::string{});
            const std::string token = req.value("confirmToken", std::string{});
            std::unordered_set<int64_t> selectedOpIds;
            if (req.contains("selectedOpIds") && req["selectedOpIds"].is_array()) {
                for (const auto& v : req["selectedOpIds"]) {
                    if (v.is_number_integer()) {
                        selectedOpIds.insert(v.get<int64_t>());
                    }
                }
            }

            std::string expectedToken;
            {
                auto it = pendingUndoConfirmTokens.find(batchId);
                if (it != pendingUndoConfirmTokens.end()) {
                    expectedToken = it->second;
                    pendingUndoConfirmTokens.erase(it);
                }
            }

            const auto undoRes = deskmaster::organizer::ExecutePhysicalUndo(
                *database, batchId, token, expectedToken, selectedOpIds);
            RefreshDesktopItems();
            return nlohmann::json{
                {"ok", undoRes.finalBatchStatus != "REJECTED"},
                {"batchId", undoRes.batchId},
                {"finalBatchStatus", undoRes.finalBatchStatus},
                {"restored", undoRes.restored},
                {"conflicts", undoRes.conflicts},
                {"missing", undoRes.missing},
                {"failed", undoRes.failed},
            }
                .dump();
        }

        // ---- M4 Wallpaper, Theme, Profile & Backup IPC Methods ----
        if (method == "wallpaper.getMonitors") {
            const auto mons = deskmaster::wallpaper::EnumerateMonitors();
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& m : mons) {
                arr.push_back({
                    {"monitorId", m.monitorId},
                    {"friendlyName", m.friendlyName},
                    {"isPrimary", m.isPrimary},
                    {"widthPx", m.screenRect.w},
                    {"heightPx", m.screenRect.h},
                    {"workAreaLocalPx",
                     {{"x", m.workAreaRect.x}, {"y", m.workAreaRect.y}, {"w", m.workAreaRect.w}, {"h", m.workAreaRect.h}}},
                    {"dpi", m.dpi},
                });
            }
            return nlohmann::json{{"ok", true}, {"monitors", std::move(arr)}}.dump();
        }
        if (method == "wallpaper.applyCanvas") {
            deskmaster::wallpaper::WallpaperCanvasSpec spec{};
            const std::string specStr = req.contains("spec") ? req["spec"].dump() : requestJson;
            if (!deskmaster::wallpaper::ParseCanvasSpecFromJson(specStr, spec)) {
                return R"({"ok":false,"error":"invalid_wallpaper_spec"})";
            }
            if (originalWallpapers.find(spec.monitorId) == originalWallpapers.end()) {
                originalWallpapers[spec.monitorId] = deskmaster::wallpaper::CaptureSystemWallpaper(spec.monitorId);
            }
            const auto comp = deskmaster::wallpaper::ComposeOrGetCachedWallpaper(
                spec, configStore->GetPaths().cacheDir, database.get());
            if (!comp.ok) {
                return nlohmann::json{{"ok", false}, {"error", comp.errorMessage}}.dump();
            }
            const bool applied = deskmaster::wallpaper::ApplySystemWallpaper(
                spec.monitorId, comp.outputPath, database.get(), comp.cacheKey);
            if (applied) {
                activeWallpaperPath = comp.outputPath;
                for (auto& profile : profiles) {
                    if (profile.id == activeProfileId) {
                        profile.wallpaperSpec = spec;
                        break;
                    }
                }
                configState.config.sceneSettings[activeProfileId].wallpaperJson = specStr;
                RememberScene();
                fenceManager->SetCurrentWallpaperPath(activeWallpaperPath);
            }
            return nlohmann::json{
                {"ok", applied},
                {"cacheHit", comp.cacheHit},
                {"cacheKey", comp.cacheKey},
                {"renderedPath", WideToUtf8(comp.outputPath.wstring())},
                {"elapsedMs", comp.elapsedMs},
            }
                .dump();
        }
        if (method == "wallpaper.restoreOriginal") {
            int restoredCount = 0;
            for (const auto& [_, snap] : originalWallpapers) {
                if (deskmaster::wallpaper::RestoreSystemWallpaper(snap)) {
                    ++restoredCount;
                    activeWallpaperPath = snap.wallpaperPath;
                }
            }
            if (restoredCount > 0) {
                for (auto& profile : profiles) {
                    if (profile.id == activeProfileId) {
                        profile.wallpaperSpec.reset();
                    }
                }
                configState.config.sceneSettings[activeProfileId].wallpaperJson.clear();
                RememberScene();
                fenceManager->SetCurrentWallpaperPath(activeWallpaperPath);
            }
            return nlohmann::json{{"ok", restoredCount > 0}, {"restoredMonitors", restoredCount}}.dump();
        }
        if (method == "wallpaper.clearInactiveCache") {
            const int32_t removed = database->PruneInactiveWallpaperCache(0, true);
            return nlohmann::json{{"ok", true}, {"removedEntries", removed}}.dump();
        }
        if (method == "wallpaper.alignGroupsToAreas") {
            deskmaster::wallpaper::WallpaperCanvasSpec spec{};
            if (!req.contains("spec") || !deskmaster::wallpaper::ParseCanvasSpecFromJson(req["spec"].dump(), spec)) {
                return R"({"ok":false,"error":"invalid_areas"})";
            }
            fenceManager->AlignGroupsToWallpaperAreas(spec.areas);
            ModelChanged();
            return nlohmann::json{{"ok", true}, {"alignedCount", spec.areas.size()}}.dump();
        }
        if (method == "theme.list") {
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& t : themes) {
                arr.push_back({
                    {"id", t.id},
                    {"name", t.name},
                    {"description", t.description},
                    {"visualStyle", static_cast<int>(t.visualStyle)},
                    {"colorMode", static_cast<int>(t.colorMode)},
                    {"staticBlurEnabled", t.staticBlurEnabled},
                    {"staticBlurRadiusPx", t.staticBlurRadiusPx},
                    {"groupCornerRadiusDip", t.groupCornerRadiusDip},
                    {"iconSizeDip", t.iconSizeDip},
                });
            }
            return nlohmann::json{
                {"ok", true},
                {"activeThemeId", activeTheme.id},
                {"activeStaticBlurEnabled", activeTheme.staticBlurEnabled},
                {"activeStaticBlurRadiusPx", activeTheme.staticBlurRadiusPx},
                {"activeGroupCornerRadiusDip", activeTheme.groupCornerRadiusDip},
                {"themes", std::move(arr)},
            }
                .dump();
        }
        if (method == "theme.apply") {
            const std::string themeId = req.value("themeId", activeTheme.id);
            {
                const auto* found = FindThemeById(themeId);
                if (!found) {
                    return R"({"ok":false,"error":"unknown_theme"})";
                }
                if (req.contains("themeId")) {
                    activeTheme = *found;
                }
                if (req.contains("staticBlurEnabled") && req["staticBlurEnabled"].is_boolean()) {
                    activeTheme.staticBlurEnabled = req["staticBlurEnabled"].get<bool>();
                }
                if (req.contains("staticBlurRadiusPx") && req["staticBlurRadiusPx"].is_number_integer()) {
                    activeTheme.staticBlurRadiusPx = std::clamp(req["staticBlurRadiusPx"].get<int32_t>(), 2, 32);
                }
                if (req.contains("groupCornerRadiusDip") && req["groupCornerRadiusDip"].is_number()) {
                    activeTheme.groupCornerRadiusDip = std::clamp(req["groupCornerRadiusDip"].get<float>(), 0.0f, 28.0f);
                }
            }
            for (auto& profile : profiles) {
                if (profile.id == activeProfileId) {
                    profile.themeId = activeTheme.id;
                }
            }
            RememberScene();
            fenceManager->SetActiveTheme(activeTheme);
            return nlohmann::json{
                {"ok", true},
                {"activeThemeId", activeTheme.id},
                {"staticBlurEnabled", activeTheme.staticBlurEnabled},
                {"staticBlurRadiusPx", activeTheme.staticBlurRadiusPx},
                {"groupCornerRadiusDip", activeTheme.groupCornerRadiusDip},
            }
                .dump();
        }
        if (method == "profile.list") {
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& p : profiles) {
                arr.push_back({
                    {"id", p.id},
                    {"name", p.name},
                    {"hotkeyLabel", p.hotkeyLabel},
                    {"themeId", p.themeId},
                    {"hideAllFences", p.hideAllFences},
                });
            }
            return nlohmann::json{{"ok", true}, {"activeProfileId", activeProfileId}, {"profiles", std::move(arr)}}.dump();
        }
        if (method == "profile.switch") {
            const std::string pid = req.value("profileId", std::string{});
            const bool ok = SwitchSceneProfile(pid, true);
            return nlohmann::json{{"ok", ok}, {"activeProfileId", activeProfileId}}.dump();
        }
        if (method == "config.save" || method == "config.exportFile" || method == "config.importFile" ||
            method == "config.backupStatus" || method == "config.previewImport") {
            return HandleBackup(method, req).dump();
        }

        if (method == "desktop.restoreSystem") {
            fenceManager->SetAllFencesVisible(false);
            hostManager.RestoreNativeIconsAndDismissGuard();
            hostManager.SetHostVisible(false);
            return R"({"ok":true})";
        }
        if (method == "config.reloadAndApply") {
            if (!SaveIfDirty()) {
                return R"({"ok":false,"error":"save_failed"})";
            }
            ApplyConfig(configStore->Load());
            return R"({"ok":true})";
        }
        if (method == "core.shutdown") {
            PostMessageW(controlHwnd, WM_CLOSE, 0, 0);
            return R"({"ok":true})";
        }
        return nlohmann::json{{"ok", false}, {"error", "unknown_method"}, {"method", method}}.dump();
    }
};

void ShowTrayOrBlankMenu(CoreAppState* state, POINT pt) {
    if (state == nullptr || state->controlHwnd == nullptr) {
        return;
    }
    wil::unique_hmenu menu(CreatePopupMenu());
    if (!menu) {
        return;
    }

    const bool fencesVis = state->fenceManager ? state->fenceManager->AreFencesVisible() : false;
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayOpenHome, L"卡片管理…");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayToggleFences, fencesVis ? L"隐藏全部卡片" : L"显示全部卡片");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayNewVirtualFence, L"添加分组卡片");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayNewFolderPortal, L"添加文件夹卡片…");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayVirtualOrganize, L"图标归类…");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayOpenArchive, L"文件归档…");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayOpenHistory, L"归档记录…");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayOpenSettings, L"主题与场景…");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayOpenWallpaper, L"分块壁纸…");

    wil::unique_hmenu profMenu(CreatePopupMenu());
    if (profMenu) {
        for (size_t i = 0; i < state->profiles.size() && i < 16; ++i) {
            const auto& p = state->profiles[i];
            std::wstring label = Utf8ToWide(p.name);
            if (!p.hotkeyLabel.empty()) {
                label += L" (" + Utf8ToWide(p.hotkeyLabel) + L")";
            }
            AppendMenuW(
                profMenu.get(),
                MF_STRING | (p.id == state->activeProfileId ? MF_CHECKED : 0),
                kCmdTrayProfileBase + static_cast<UINT>(i),
                label.c_str());
        }
        AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(profMenu.release()), L"切换场景");
    }

    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayOpenBackup, L"桌面备份…");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayRestoreDesktop, L"恢复系统桌面");
    AppendMenuW(menu.get(), MF_STRING, kCmdTrayExit, L"退出桌面大师");

    SetForegroundWindow(state->controlHwnd);
    TrackPopupMenu(menu.get(), TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, state->controlHwnd, nullptr);
    PostMessageW(state->controlHwnd, WM_NULL, 0, 0);
}

LRESULT CALLBACK ControlWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<CoreAppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (state && state->wmSettings && msg == state->wmSettings) {
        HWND window = reinterpret_cast<HWND>(lParam);
        if (state->OwnsSettingsWindow(window)) {
            state->settingsWindow = window;
            if (state->pendingSettingsPage) {
                state->ActivateSettings(*state->pendingSettingsPage);
                state->pendingSettingsPage.reset();
            }
        }
        return 0;
    }

    if (state != nullptr && state->wmTaskbarCreated != 0 && msg == state->wmTaskbarCreated) {
        state->RegisterTrayIcon();
        if (state->hostManager.ReMountOnExplorerRestart(state->hInstance, state->configState.config.app.hostStrategy)) {
            if (state->fenceManager) {
                state->fenceManager->AttachToHost(state->hostManager.GetHostHwnd());
            }
        }
        return 0;
    }

    switch (msg) {
        case WM_CREATE: {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return 0;
        }
        case WM_INPUT:
            if (state && !state->sessionLocked && !state->fullscreenSuspended) {
                state->hostManager.OnRawMouseInput(reinterpret_cast<HRAWINPUT>(lParam));
            }
            break;  // DefWindowProc handles foreground raw input cleanup.
        case kWmIpcExecute:
            // A modal menu or OLE drag can pump messages while holding model
            // references. Only run mutations back in the outer message loop.
            if (state) {
                state->ipcReady = true;
            }
            return 0;
        case kWmTrayCallback: {
            if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
                POINT pt{};
                GetCursorPos(&pt);
                ShowTrayOrBlankMenu(state, pt);
            } else if (LOWORD(lParam) == WM_LBUTTONDBLCLK && state != nullptr) {
                state->LaunchOrFocusSettingsUi(L"home");
            }
            return 0;
        }
        case kWmIconReady: {
            if (state != nullptr && state->fenceManager) {
                std::vector<std::string> readyIds;
                {
                    std::lock_guard<std::mutex> lock(state->pendingMutex);
                    readyIds.swap(state->pendingReadyIcons);
                }
                for (const auto& id : readyIds) {
                    state->fenceManager->OnIconReady(id);
                }
            }
            return 0;
        }
        case kWmDirChanged: {
            if (state != nullptr) {
                std::vector<std::string> tags;
                {
                    std::lock_guard<std::mutex> lock(state->pendingMutex);
                    tags.swap(state->pendingChangedWatchTags);
                }
                bool needDesktopRescan = false;
                for (const auto& tag : tags) {
                    if (tag == "desktop-user" || tag == "desktop-public") {
                        needDesktopRescan = true;
                    } else {
                        state->RefreshPortalItems(tag);
                    }
                }
                if (needDesktopRescan) {
                    state->RefreshDesktopItems();
                }
            }
            return 0;
        }
        case kWmShellNotify: {
            if (state != nullptr) {
                state->RefreshDesktopItems();
            }
            return 0;
        }
        case WM_HOTKEY: {
            if (state != nullptr) {
                const int idx = static_cast<int>(wParam) - kHotKeyProfileBase;
                if (idx >= 0 && static_cast<size_t>(idx) < state->profiles.size()) {
                    const std::string pid = state->profiles[static_cast<size_t>(idx)].id;
                    (void)state->SwitchSceneProfile(pid, true);
                }
            }
            return 0;
        }
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED: {
            // FR-113: Coalesce rapid display topology/DPI messages with a 500ms one-shot timer (0 idle timers!)
            SetTimer(hwnd, kTimerDisplayDebounce, 500, nullptr);
            return 0;
        }
        case WM_SETTINGCHANGE: {
            if (state != nullptr && state->fenceManager) {
                state->fenceManager->RefreshAccessibilityState();
                if (wParam == SPI_SETWORKAREA ||
                    (lParam != 0 && _wcsicmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0)) {
                    SetTimer(hwnd, kTimerDisplayDebounce, 500, nullptr);
                }
            }
            return 0;
        }
        case WM_TIMER: {
            if (wParam == kTimerSaveWorkspace && state) {
                state->SaveIfDirty();
                return 0;
            }
            if (wParam == kTimerDisplayDebounce) {
                // Immediately kill one-shot timer so idle CPU stays strictly 0.00%
                KillTimer(hwnd, kTimerDisplayDebounce);
                if (state != nullptr) {
                    state->hostManager.UpdateDesktopBounds();
                    if (state->fenceManager) {
                        state->fenceManager->RefreshAccessibilityState();
                        state->fenceManager->RelayoutForMonitors(deskmaster::wallpaper::EnumerateMonitors());
                    }
                }
                return 0;
            }
            break;
        }
        case WM_WTSSESSION_CHANGE: {
            if (state != nullptr) {
                const bool lockedNow = (wParam == WTS_SESSION_LOCK || wParam == WTS_REMOTE_DISCONNECT || wParam == WTS_CONSOLE_DISCONNECT);
                const bool unlockedNow = (wParam == WTS_SESSION_UNLOCK || wParam == WTS_REMOTE_CONNECT || wParam == WTS_CONSOLE_CONNECT);
                if (lockedNow && !state->sessionLocked) {
                    state->sessionLocked = true;
                    if (state->fenceManager) state->fenceManager->SetToolsPaused(true);
                    if (state->iconCache) {
                        state->iconCache->SetPaused(true);
                    }
                    if (state->fenceManager) {
                        state->fenceManager->ReleaseTransientCachesForLowPower();
                    }
                } else if (unlockedNow && state->sessionLocked) {
                    state->sessionLocked = false;
                    if (state->fenceManager) state->fenceManager->SetToolsPaused(state->fullscreenSuspended);
                    if (state->iconCache && !state->fullscreenSuspended) {
                        state->iconCache->SetPaused(false);
                    }
                    if (state->fenceManager) {
                        state->fenceManager->SyncAndRenderAll();
                    }
                }
            }
            return 0;
        }
        case kWmFullscreenCheck: {
            if (state != nullptr) {
                QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
                if (SUCCEEDED(SHQueryUserNotificationState(&quns))) {
                    const bool isFullscreen = (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_BUSY);
                    if (isFullscreen != state->fullscreenSuspended) {
                        state->fullscreenSuspended = isFullscreen;
                        if (state->fenceManager) state->fenceManager->SetToolsPaused(isFullscreen || state->sessionLocked);
                        if (state->iconCache) {
                            state->iconCache->SetPaused(state->sessionLocked || state->fullscreenSuspended);
                        }
                        if (isFullscreen && state->fenceManager) {
                            state->fenceManager->ReleaseTransientCachesForLowPower();
                        }
                    }
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            if (state == nullptr) {
                break;
            }
            switch (LOWORD(wParam)) {
                case kCmdTrayOpenHome:
                    state->LaunchOrFocusSettingsUi(L"home");
                    return 0;
                case kCmdTrayToggleFences:
                    if (state->fenceManager) {
                        state->fenceManager->ToggleAllFencesVisible();
                    }
                    return 0;
                case kCmdTrayVirtualOrganize:
                    state->LaunchOrFocusSettingsUi(L"organize");
                    return 0;
                case kCmdTrayNewVirtualFence: {
                    (void)state->workspaceModel.CreateVirtualFence(L"新建分组卡片", state->workspaceModel.SuggestPlacement(0.24f, 0.36f));
                    state->SyncChangedGroups();
                    return 0;
                }
                case kCmdTrayNewFolderPortal: {
                    const std::wstring dir = PickFolderDialog(hwnd);
                    if (!dir.empty()) {
                        const auto pid = state->workspaceModel.CreateFolderPortal(L"", dir, state->workspaceModel.SuggestPlacement(0.28f, 0.44f));
                        state->RefreshPortalItems(pid);
                        state->SyncChangedGroups();
                    }
                    return 0;
                }
                case kCmdTrayOpenWallpaper:
                    state->LaunchOrFocusSettingsUi(L"wallpaper");
                    return 0;
                case kCmdTrayOpenArchive:
                    state->LaunchOrFocusSettingsUi(L"archive");
                    return 0;
                case kCmdTrayOpenBackup:
                    state->LaunchOrFocusSettingsUi(L"backup");
                    return 0;
                case kCmdTrayOpenHistory:
                    state->LaunchOrFocusSettingsUi(L"history");
                    return 0;
                case kCmdTrayOpenSettings:
                    state->LaunchOrFocusSettingsUi(L"themes");
                    return 0;
                case kCmdTrayRestoreDesktop:
                    if (state->fenceManager) {
                        state->fenceManager->SetAllFencesVisible(false);
                    }
                    state->hostManager.RestoreNativeIconsAndDismissGuard();
                    state->hostManager.SetHostVisible(false);
                    return 0;
                case kCmdTrayExit:
                    DestroyWindow(hwnd);
                    return 0;
                default:
                    if (LOWORD(wParam) >= kCmdTrayProfileBase &&
                        LOWORD(wParam) < kCmdTrayProfileBase + state->profiles.size()) {
                        const auto& pid = state->profiles[LOWORD(wParam) - kCmdTrayProfileBase].id;
                        (void)state->SwitchSceneProfile(pid, true);
                        return 0;
                    }
                    break;
            }
            break;
        }
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wParam == TRUE && state != nullptr) {
                state->SaveIfDirty();
                if (state->fenceManager) {
                    state->fenceManager->DetachAll();
                }
                state->hostManager.RestoreNativeIconsAndDismissGuard();
                state->hostManager.Unmount();
            }
            return 0;
        case WM_DESTROY: {
            if (state != nullptr) {
                KillTimer(hwnd, kTimerDisplayDebounce);
                state->SaveIfDirty();
                if (state->foregroundHook != nullptr) {
                    UnhookWinEvent(state->foregroundHook);
                    state->foregroundHook = nullptr;
                }
                g_foregroundNotifyHwnd = nullptr;
                if (state->wtsRegistered) {
                    WTSUnRegisterSessionNotification(hwnd);
                    state->wtsRegistered = false;
                }
                state->hostManager.EnableBlankClicks(nullptr, false);
                state->UnregisterProfileHotkeys();
                if (state->shellNotifyRegId != 0) {
                    SHChangeNotifyDeregister(state->shellNotifyRegId);
                    state->shellNotifyRegId = 0;
                }
                if (state->dirWatcher) {
                    state->dirWatcher->Stop();
                }
                state->CancelPendingIpc();
                if (state->iconCache) {
                    state->iconCache->Stop();
                }
                if (state->fenceManager) {
                    state->fenceManager->DetachAll();
                }
                if (state->database) {
                    state->database->Close();
                }
                state->hostManager.RestoreNativeIconsAndDismissGuard();
                state->hostManager.Unmount();
                if (state->trayAdded) {
                    Shell_NotifyIconW(NIM_DELETE, &state->trayData);
                    state->trayAdded = false;
                }
            }
            PostQuitMessage(0);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool HasCommandLineFlag(std::wstring_view cmdLine, std::wstring_view flag) noexcept {
    return cmdLine.find(flag) != std::wstring_view::npos;
}

std::wstring ParseFlagValue(std::wstring_view cmdLine, std::wstring_view prefix) {
    const size_t pos = cmdLine.find(prefix);
    if (pos == std::wstring_view::npos) {
        return {};
    }
    size_t start = pos + prefix.size();
    size_t end = start;
    while (end < cmdLine.size() && cmdLine[end] != L' ' && cmdLine[end] != L'\t') {
        ++end;
    }
    return std::wstring(cmdLine.substr(start, end - start));
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    const std::wstring_view cmdLine = (lpCmdLine != nullptr) ? std::wstring_view(lpCmdLine) : std::wstring_view{};

    if (HasCommandLineFlag(cmdLine, L"--restore-desktop")) {
        (void)deskmaster::host::RestoreNativeDesktopIconsNow();
        return 0;
    }

    SetUnhandledExceptionFilter(CrashRestoreFilter);

    const HRESULT oleHr = OleInitialize(nullptr);
    const bool oleOwned = SUCCEEDED(oleHr);
    auto uninitOle = wil::scope_exit([&] {
        if (oleOwned) {
            OleUninitialize();
        }
    });

    const bool smokeTest = HasCommandLineFlag(cmdLine, L"--smoke-test");
    const bool noHideIcons = HasCommandLineFlag(cmdLine, L"--no-hide-icons");
    const std::wstring customPipeSuffix = ParseFlagValue(cmdLine, L"--pipe-suffix=");
    const std::wstring syntheticStr = ParseFlagValue(cmdLine, L"--synthetic-load=");

    try {
        (void)deskmaster::engine::RunSelfCheckDiagnostics();
    } catch (...) {
        return 2;
    }

    wil::unique_handle instanceMutex(CreateMutexW(nullptr, TRUE, kMutexName));
    if (!instanceMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        return smokeTest ? 3 : 0;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ControlWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kControlWndClass;
    if (RegisterClassExW(&wc) == 0) {
        return 4;
    }

    CoreAppState state{};
    state.hInstance = hInstance;
    state.wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    state.exeDir = GetCurrentExeDir();
    state.guardExePath = state.exeDir / L"DeskMasterGuard.exe";
    if (!syntheticStr.empty()) {
        state.syntheticLoadCount = static_cast<uint32_t>(std::wcstoul(syntheticStr.c_str(), nullptr, 10));
    }

    const auto dataPaths = deskmaster::config::ConfigStore::ResolveDataPaths(state.exeDir);
    state.configStore = std::make_unique<deskmaster::config::ConfigStore>(dataPaths);
    state.configState = state.configStore->Load();

    state.database = std::make_unique<deskmaster::db::Database>(dataPaths.dbFile);
    state.dbOpenState = state.database->Open();
    state.CompileRules();
    state.InitializeThemesAndProfiles();

    wil::unique_hwnd controlHwnd(CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kControlWndClass,
        L"DeskMasterCoreControl",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr,
        nullptr,
        hInstance,
        &state));
    if (!controlHwnd) {
        return 5;
    }
    state.controlHwnd = controlHwnd.get();

    deskmaster::host::DesktopHostCallbacks hostCallbacks{};
    hostCallbacks.onBlankDoubleClick = [&state]() {
        if (state.configState.config.app.doubleClickDesktopToToggle && state.fenceManager) {
            state.fenceManager->ToggleAllFencesVisible();
        }
    };
    hostCallbacks.onBlankContextMenu = [&state](POINT pt) { ShowTrayOrBlankMenu(&state, pt); };

    if (!state.hostManager.Mount(hInstance, state.configState.config.app.hostStrategy, std::move(hostCallbacks))) {
        DestroyWindow(controlHwnd.release());
        return 6;
    }

    if (smokeTest) {
        const bool valid = state.hostManager.GetLastValidation().valid && state.dbOpenState.ok;
        state.database->Close();
        state.hostManager.Unmount();
        DestroyWindow(controlHwnd.release());
        return valid ? 0 : 7;
    }

    const size_t maxIcons = state.configState.config.app.cacheLimits.iconMemoryMaxEntries;
    state.iconCache = std::make_unique<deskmaster::render::AsyncIconCache>(
        maxIcons,
        [&state](const std::string& itemId) {
            {
                std::lock_guard<std::mutex> lock(state.pendingMutex);
                state.pendingReadyIcons.push_back(itemId);
            }
            if (state.controlHwnd != nullptr) {
                PostMessageW(state.controlHwnd, kWmIconReady, 0, 0);
            }
        });
    state.iconCache->Start();

    state.fenceManager = std::make_unique<deskmaster::ui::FenceManager>(
        hInstance,
        state.workspaceModel,
        *state.iconCache,
        deskmaster::ui::FenceManagerCallbacks{
            .onModelMutated = [&state] { state.ModelChanged(); },
            .onPortalDirectoryChanged =
                [&state](const std::string& portalId) {
                    state.RefreshPortalItems(portalId);
                    state.ScheduleSave();
                },
            .onRequestRescanDesktop = [&state]() { state.RefreshDesktopItems(); },
        });

    // Accept connections during startup. Requests run once the UI loop is ready.
    const std::wstring pipeName = deskmaster::ipc::BuildDefaultPipeName(customPipeSuffix);
    state.ipcServer = std::make_unique<deskmaster::ipc::IpcPipeServer>(
        pipeName,
        [&state](const std::string& requestJson, const deskmaster::ipc::ClientContext&) -> std::string {
            return state.DispatchIpc(requestJson);
        });
    (void)state.ipcServer->Start();

    state.RegisterTrayIcon();

    state.RestoreWorkspace();
    state.LoadWorkspaceWindows();
    state.RegisterShellChangeNotify();
    state.RegisterProfileHotkeys();

    // NFR-P07: Register session lock/unlock & foreground fullscreen game auto-suspend (0 polling)
    state.wtsRegistered = (WTSRegisterSessionNotification(state.controlHwnd, NOTIFY_FOR_THIS_SESSION) == TRUE);
    g_foregroundNotifyHwnd = state.controlHwnd;
    state.foregroundHook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND,
        nullptr,
        ForegroundWinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    if (!noHideIcons && state.configState.config.app.hideNativeDesktopIcons) {
        (void)state.hostManager.HideNativeIconsWithGuard(state.guardExePath);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (state.ipcReady) {
            state.ExecutePendingIpc();
        }
    }
    // Join outside the window procedure so destruction during a nested
    // message loop cannot deadlock a worker awaiting the current task.
    state.CancelPendingIpc();
    state.ipcServer->Stop();

    controlHwnd.release();
    return static_cast<int>(msg.wParam);
}
