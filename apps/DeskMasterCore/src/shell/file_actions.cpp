#include "file_actions.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <cstring>
#include <filesystem>

namespace deskmaster::shell {

namespace {

std::wstring ResolveShortcutTargetIfLnk(const std::wstring& path) {
    if (path.size() < 4 || _wcsicmp(path.c_str() + path.size() - 4, L".lnk") != 0) {
        return path;
    }
    wil::com_ptr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return path;
    }
    wil::com_ptr<IPersistFile> pf;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(&pf))) || FAILED(pf->Load(path.c_str(), STGM_READ))) {
        return path;
    }
    wchar_t target[MAX_PATH * 2]{};
    WIN32_FIND_DATAW fd{};
    if (link->GetPath(target, static_cast<int>(std::size(target)), &fd, SLGP_RAWPATH) == S_OK && target[0] != L'\0') {
        wchar_t expanded[MAX_PATH * 2]{};
        const DWORD len = ExpandEnvironmentStringsW(target, expanded, static_cast<DWORD>(std::size(expanded)));
        return (len > 0 && len < std::size(expanded)) ? std::wstring(expanded) : std::wstring(target);
    }
    return path;
}

void InvokeSystemShellMenuImpl(HWND owner, const wchar_t* parsingPath, POINT screenPt) {
    PIDLIST_ABSOLUTE fullPidl = nullptr;
    if (FAILED(SHParseDisplayName(parsingPath, nullptr, &fullPidl, 0, nullptr)) || fullPidl == nullptr) {
        return;
    }
    auto freeFullPidl = wil::scope_exit([&] { CoTaskMemFree(fullPidl); });

    wil::com_ptr<IShellFolder> parentFolder;
    PCUITEMID_CHILD childPidl = nullptr;
    if (FAILED(SHBindToParent(fullPidl, IID_PPV_ARGS(&parentFolder), &childPidl)) || !parentFolder || childPidl == nullptr) {
        return;
    }

    wil::com_ptr<IContextMenu> ctxMenu;
    if (FAILED(parentFolder->GetUIObjectOf(owner, 1, &childPidl, IID_IContextMenu, nullptr, reinterpret_cast<void**>(&ctxMenu))) ||
        !ctxMenu) {
        return;
    }

    wil::unique_hmenu hMenu(CreatePopupMenu());
    if (!hMenu) {
        return;
    }

    constexpr UINT kIdFirst = 1;
    constexpr UINT kIdLast = 0x7FFF;
    if (FAILED(ctxMenu->QueryContextMenu(hMenu.get(), 0, kIdFirst, kIdLast, CMF_NORMAL | CMF_EXPLORE))) {
        return;
    }

    SetForegroundWindow(owner);
    const UINT cmd = TrackPopupMenuEx(
        hMenu.get(),
        TPM_RETURNCMD | TPM_RIGHTBUTTON,
        screenPt.x,
        screenPt.y,
        owner,
        nullptr);
    PostMessageW(owner, WM_NULL, 0, 0);

    if (cmd >= kIdFirst && cmd <= kIdLast) {
        CMINVOKECOMMANDINFOEX invoke{};
        invoke.cbSize = sizeof(invoke);
        invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        invoke.hwnd = owner;
        invoke.lpVerb = MAKEINTRESOURCEA(cmd - kIdFirst);
        invoke.lpVerbW = MAKEINTRESOURCEW(cmd - kIdFirst);
        invoke.nShow = SW_SHOWNORMAL;
        invoke.ptInvoke = screenPt;
        (void)ctxMenu->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&invoke));
    }
}

// Separate SEH wrapper function (C++ object unwinding cannot coexist with __try in the same function).
void ShowSystemShellContextMenuSeh(HWND owner, const wchar_t* parsingPath, POINT screenPt) {
    __try {
        InvokeSystemShellMenuImpl(owner, parsingPath, screenPt);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Swallow third-party Shell extension crashes cleanly so DeskMasterCore never terminates.
    }
}

}  // namespace

bool OpenDesktopItem(HWND owner, const model::DesktopItem& item) {
    if (item.canonicalPath.empty()) {
        return false;
    }

    if (item.kind == model::ItemKind::VirtualItem) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(item.canonicalPath.c_str(), nullptr, &pidl, 0, nullptr)) || pidl == nullptr) {
            return false;
        }
        auto freePidl = wil::scope_exit([&] { CoTaskMemFree(pidl); });
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_IDLIST;
        sei.hwnd = owner;
        sei.lpIDList = pidl;
        sei.nShow = SW_SHOWNORMAL;
        return ShellExecuteExW(&sei) != FALSE;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.hwnd = owner;
    sei.lpVerb = L"open";
    sei.lpFile = item.canonicalPath.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool OpenItemLocationInExplorer(const model::DesktopItem& item) {
    if (item.canonicalPath.empty() || item.kind == model::ItemKind::VirtualItem) {
        return false;
    }
    const std::wstring targetPath = ResolveShortcutTargetIfLnk(item.canonicalPath);
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(targetPath.c_str(), nullptr, &pidl, 0, nullptr)) || pidl == nullptr) {
        return false;
    }
    auto freePidl = wil::scope_exit([&] { CoTaskMemFree(pidl); });
    return SUCCEEDED(SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0));
}

bool ShowItemPropertiesDialog(HWND owner, const model::DesktopItem& item) {
    if (item.canonicalPath.empty()) {
        return false;
    }
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(item.canonicalPath.c_str(), nullptr, &pidl, 0, nullptr)) || pidl == nullptr) {
        return false;
    }
    auto freePidl = wil::scope_exit([&] { CoTaskMemFree(pidl); });

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_IDLIST;
    sei.hwnd = owner;
    sei.lpVerb = L"properties";
    sei.lpIDList = pidl;
    sei.nShow = SW_SHOW;
    return ShellExecuteExW(&sei) != FALSE;
}

bool MoveItemToRecycleBin(HWND owner, const model::DesktopItem& item) {
    if (item.canonicalPath.empty() || item.kind == model::ItemKind::VirtualItem) {
        return false;
    }

    wil::com_ptr<IFileOperation> fileOp;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fileOp)))) {
        return false;
    }
    // Always route user-initiated Delete to Recycle Bin (never silent permanent delete).
    if (FAILED(fileOp->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE))) {
        return false;
    }
    if (owner != nullptr) {
        (void)fileOp->SetOwnerWindow(owner);
    }

    wil::com_ptr<IShellItem> shellItem;
    if (FAILED(SHCreateItemFromParsingName(item.canonicalPath.c_str(), nullptr, IID_PPV_ARGS(&shellItem)))) {
        return false;
    }
    if (FAILED(fileOp->DeleteItem(shellItem.get(), nullptr))) {
        return false;
    }
    return SUCCEEDED(fileOp->PerformOperations());
}

bool RenameItemOnDisk(HWND owner, const model::DesktopItem& item, const std::wstring& newName) {
    if (item.canonicalPath.empty() || newName.empty() || item.kind == model::ItemKind::VirtualItem) {
        return false;
    }

    wil::com_ptr<IFileOperation> fileOp;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fileOp)))) {
        return false;
    }
    (void)fileOp->SetOperationFlags(FOF_ALLOWUNDO | FOF_RENAMEONCOLLISION);
    if (owner != nullptr) {
        (void)fileOp->SetOwnerWindow(owner);
    }

    wil::com_ptr<IShellItem> shellItem;
    if (FAILED(SHCreateItemFromParsingName(item.canonicalPath.c_str(), nullptr, IID_PPV_ARGS(&shellItem)))) {
        return false;
    }
    if (FAILED(fileOp->RenameItem(shellItem.get(), newName.c_str(), nullptr))) {
        return false;
    }
    return SUCCEEDED(fileOp->PerformOperations());
}

bool CopyPathsToClipboard(HWND owner, const std::vector<std::wstring>& paths, bool isCut) {
    if (paths.empty()) {
        return false;
    }
    size_t totalChars = 1;  // Double null terminator
    for (const auto& p : paths) {
        totalChars += p.size() + 1;
    }

    const size_t dropBytes = sizeof(DROPFILES) + totalChars * sizeof(wchar_t);
    HGLOBAL hDrop = GlobalAlloc(GHND | GMEM_SHARE, dropBytes);
    if (hDrop == nullptr) {
        return false;
    }
    auto* df = static_cast<DROPFILES*>(GlobalLock(hDrop));
    if (df == nullptr) {
        GlobalFree(hDrop);
        return false;
    }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
    for (const auto& p : paths) {
        std::memcpy(dst, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
        dst += p.size() + 1;
    }
    *dst = L'\0';
    GlobalUnlock(hDrop);

    HGLOBAL hEffect = GlobalAlloc(GHND | GMEM_SHARE, sizeof(DWORD));
    if (hEffect == nullptr) {
        GlobalFree(hDrop);
        return false;
    }
    if (auto* eff = static_cast<DWORD*>(GlobalLock(hEffect)); eff != nullptr) {
        *eff = isCut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
        GlobalUnlock(hEffect);
    }

    if (!OpenClipboard(owner)) {
        GlobalFree(hDrop);
        GlobalFree(hEffect);
        return false;
    }
    EmptyClipboard();
    if (SetClipboardData(CF_HDROP, hDrop) == nullptr) {
        GlobalFree(hDrop);
    }
    const UINT cfEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    if (cfEffect == 0 || SetClipboardData(cfEffect, hEffect) == nullptr) {
        GlobalFree(hEffect);
    }
    CloseClipboard();
    return true;
}

bool PasteClipboardIntoDirectory(HWND owner, const std::wstring& targetDirectory) {
    if (targetDirectory.empty() || !OpenClipboard(owner)) {
        return false;
    }

    std::vector<std::wstring> paths;
    bool isMove = false;

    if (HANDLE hDrop = GetClipboardData(CF_HDROP); hDrop != nullptr) {
        const auto drop = static_cast<HDROP>(hDrop);
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            if (len > 0) {
                std::wstring p(len, L'\0');
                DragQueryFileW(drop, i, p.data(), len + 1);
                paths.push_back(std::move(p));
            }
        }
    }

    const UINT cfEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    if (cfEffect != 0) {
        if (HANDLE hEff = GetClipboardData(cfEffect); hEff != nullptr) {
            if (const auto* eff = static_cast<const DWORD*>(GlobalLock(hEff)); eff != nullptr) {
                isMove = ((*eff & DROPEFFECT_MOVE) != 0);
                GlobalUnlock(hEff);
            }
        }
    }
    CloseClipboard();

    if (paths.empty()) {
        return false;
    }
    return TransferFilesToDirectory(owner, paths, targetDirectory, isMove);
}

bool TransferFilesToDirectory(
    HWND owner,
    const std::vector<std::wstring>& sourcePaths,
    const std::wstring& targetDirectory,
    bool moveFiles) {
    if (sourcePaths.empty() || targetDirectory.empty()) {
        return false;
    }

    wil::com_ptr<IFileOperation> fileOp;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fileOp)))) {
        return false;
    }
    // Never silently overwrite: rename on collision or allow Windows confirmation UI
    (void)fileOp->SetOperationFlags(FOF_ALLOWUNDO | FOF_RENAMEONCOLLISION);
    if (owner != nullptr) {
        (void)fileOp->SetOwnerWindow(owner);
    }

    wil::com_ptr<IShellItem> dstFolder;
    if (FAILED(SHCreateItemFromParsingName(targetDirectory.c_str(), nullptr, IID_PPV_ARGS(&dstFolder)))) {
        return false;
    }

    for (const auto& src : sourcePaths) {
        wil::com_ptr<IShellItem> srcItem;
        if (FAILED(SHCreateItemFromParsingName(src.c_str(), nullptr, IID_PPV_ARGS(&srcItem)))) {
            continue;
        }
        if (moveFiles) {
            (void)fileOp->MoveItem(srcItem.get(), dstFolder.get(), nullptr, nullptr);
        } else {
            (void)fileOp->CopyItem(srcItem.get(), dstFolder.get(), nullptr, nullptr);
        }
    }
    return SUCCEEDED(fileOp->PerformOperations());
}

void ShowSystemShellContextMenuIsolated(HWND owner, const std::wstring& parsingPath, POINT screenPt) {
    if (parsingPath.empty()) {
        return;
    }
    ShowSystemShellContextMenuSeh(owner, parsingPath.c_str(), screenPt);
}

}  // namespace deskmaster::shell
