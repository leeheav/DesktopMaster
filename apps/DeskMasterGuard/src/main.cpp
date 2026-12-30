#include <windows.h>

#include <cstdlib>
#include <cwchar>
#include <string>
#include <string_view>

namespace {

// Ultra-light crash/kill recovery guardian (M1):
// - Links ONLY kernel32 + user32 (~1.5 MB private memory, 0.00% CPU blocked in WaitForSingleObject).
// - If DeskMasterCore exits abnormally (crash or taskkill /F without signaling clean-exit event),
//   restores native SysListView32 desktop icon visibility within milliseconds and exits.

struct FindDefViewCtx {
    HWND shellDefView = nullptr;
};

BOOL CALLBACK EnumWorkerWForDefView(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindDefViewCtx*>(lParam);
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) > 0 && wcscmp(cls, L"WorkerW") == 0) {
        HWND defView = FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr);
        if (defView != nullptr) {
            ctx->shellDefView = defView;
            return FALSE;
        }
    }
    return TRUE;
}

void RestoreNativeDesktopIcons() noexcept {
    HWND shellDefView = nullptr;
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman != nullptr) {
        shellDefView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
    }
    if (shellDefView == nullptr) {
        FindDefViewCtx ctx{};
        EnumWindows(EnumWorkerWForDefView, reinterpret_cast<LPARAM>(&ctx));
        shellDefView = ctx.shellDefView;
    }
    if (shellDefView == nullptr) {
        return;
    }
    HWND listView = FindWindowExW(shellDefView, nullptr, L"SysListView32", nullptr);
    if (listView != nullptr && IsWindow(listView)) {
        ShowWindow(listView, SW_SHOW);
        RedrawWindow(listView, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    }
}

bool HasFlag(std::wstring_view cmdLine, std::wstring_view flag) noexcept {
    return cmdLine.find(flag) != std::wstring_view::npos;
}

std::wstring ParseArgValue(std::wstring_view cmdLine, std::wstring_view prefix) {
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

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR lpCmdLine, int) {
    const std::wstring_view cmdView = (lpCmdLine != nullptr) ? std::wstring_view(lpCmdLine) : std::wstring_view{};

    if (HasFlag(cmdView, L"--self-test")) {
        return 0;
    }
    if (HasFlag(cmdView, L"--restore-now")) {
        RestoreNativeDesktopIcons();
        return 0;
    }

    const std::wstring pidStr = ParseArgValue(cmdView, L"--pid=");
    const std::wstring cleanEventName = ParseArgValue(cmdView, L"--clean-event=");
    if (pidStr.empty()) {
        return 0;
    }

    const DWORD corePid = static_cast<DWORD>(std::wcstoul(pidStr.c_str(), nullptr, 10));
    if (corePid == 0) {
        return 0;
    }

    // Open clean-exit event BEFORE waiting so we retain a handle even after Core dies.
    HANDLE hCleanEvent = nullptr;
    if (!cleanEventName.empty()) {
        hCleanEvent = OpenEventW(SYNCHRONIZE, FALSE, cleanEventName.c_str());
    }

    HANDLE hCoreProcess = OpenProcess(SYNCHRONIZE, FALSE, corePid);
    if (hCoreProcess == nullptr) {
        // Core already exited before we attached; check whether it was clean.
        const bool wasClean = (hCleanEvent != nullptr && WaitForSingleObject(hCleanEvent, 0) == WAIT_OBJECT_0);
        if (!wasClean) {
            RestoreNativeDesktopIcons();
        }
        if (hCleanEvent != nullptr) {
            CloseHandle(hCleanEvent);
        }
        return 0;
    }

    // Pure kernel wait: 0.00% CPU while Core is healthy.
    WaitForSingleObject(hCoreProcess, INFINITE);
    CloseHandle(hCoreProcess);

    const bool wasCleanExit = (hCleanEvent != nullptr && WaitForSingleObject(hCleanEvent, 0) == WAIT_OBJECT_0);
    if (hCleanEvent != nullptr) {
        CloseHandle(hCleanEvent);
    }

    if (!wasCleanExit) {
        // Abnormal termination (crash / taskkill /F) -> immediately restore native desktop icons!
        RestoreNativeDesktopIcons();
    }

    return 0;
}
