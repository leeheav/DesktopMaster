#include "deskmaster/shell_enumerator.h"

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <cwctype>
#include <unordered_set>

namespace deskmaster::shell {

namespace {

constexpr DWORD kAttrRecallOnOpen = 0x00040000u;        // FILE_ATTRIBUTE_RECALL_ON_OPEN
constexpr DWORD kAttrRecallOnDataAccess = 0x00400000u;  // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS

std::string WideToUtf8LowerId(const std::wstring& w) {
    std::wstring lower = w;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    if (lower.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, lower.data(), static_cast<int>(lower.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, lower.data(), static_cast<int>(lower.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring ExtractExtLower(const std::wstring& name) {
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 >= name.size()) {
        return {};
    }
    std::wstring ext = name.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return ext;
}

void QueryNtfsFileIdSafe(const std::wstring& fullPath, model::DesktopItem& item) {
    // Open metadata-only handle (desiredAccess=0) + OPEN_REPARSE_POINT so cloud files NEVER hydrate/download!
    wil::unique_hfile h(CreateFileW(
        fullPath.c_str(),
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!h) {
        return;
    }

    FILE_ID_INFO idInfo{};
    if (GetFileInformationByHandleEx(h.get(), FileIdInfo, &idInfo, sizeof(idInfo))) {
        item.volumeSerial = static_cast<uint32_t>(idInfo.VolumeSerialNumber & 0xFFFFFFFFull);
        static_assert(sizeof(idInfo.FileId.Identifier) == 16);
        std::memcpy(&item.fileIdLow, idInfo.FileId.Identifier, 8);
        std::memcpy(&item.fileIdHigh, idInfo.FileId.Identifier + 8, 8);
    }
}

bool CheckShortcutBrokenSafe(const std::wstring& lnkPath) {
    wil::com_ptr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shellLink)))) {
        return false;
    }
    wil::com_ptr<IPersistFile> persistFile;
    if (FAILED(shellLink->QueryInterface(IID_PPV_ARGS(&persistFile)))) {
        return false;
    }
    if (FAILED(persistFile->Load(lnkPath.c_str(), STGM_READ))) {
        return false;
    }
    wchar_t targetPath[MAX_PATH * 2]{};
    WIN32_FIND_DATAW fd{};
    const HRESULT hr = shellLink->GetPath(targetPath, static_cast<int>(std::size(targetPath)), &fd, SLGP_RAWPATH);
    if (hr != S_OK || targetPath[0] == L'\0') {
        // Store app / shell namespace shortcuts have PIDLs rather than raw file paths -> not broken.
        return false;
    }
    // Expand environment variables like %SystemRoot%
    wchar_t expanded[MAX_PATH * 2]{};
    const DWORD expandedLen = ExpandEnvironmentStringsW(targetPath, expanded, static_cast<DWORD>(std::size(expanded)));
    const wchar_t* checkPath = (expandedLen > 0 && expandedLen < std::size(expanded)) ? expanded : targetPath;
    // Skip UNC network paths to avoid stalling UI thread on offline shares
    if (checkPath[0] == L'\\' && checkPath[1] == L'\\') {
        return false;
    }
    return GetFileAttributesW(checkPath) == INVALID_FILE_ATTRIBUTES;
}

std::filesystem::path GetKnownFolderPath(REFKNOWNFOLDERID id) {
    wil::unique_cotaskmem_string path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)) && path.get() != nullptr) {
        return std::filesystem::path(path.get());
    }
    return {};
}

void EnumerateVirtualShellItems(std::vector<model::DesktopItem>& out, std::unordered_set<std::string>& seenIds) {
    wil::com_ptr<IShellFolder> desktopFolder;
    if (FAILED(SHGetDesktopFolder(&desktopFolder))) {
        return;
    }

    wil::com_ptr<IEnumIDList> enumList;
    const HRESULT hr = desktopFolder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &enumList);
    if (FAILED(hr) || !enumList) {
        return;
    }

    std::unordered_set<std::wstring> seenDisplayNames;
    LPITEMIDLIST pidl = nullptr;
    ULONG fetched = 0;
    while (enumList->Next(1, &pidl, &fetched) == S_OK && fetched == 1) {
        auto freePidl = wil::scope_exit([&] { CoTaskMemFree(pidl); });

        SFGAOF attrs = SFGAO_FILESYSTEM | SFGAO_NONENUMERATED;
        if (FAILED(desktopFolder->GetAttributesOf(1, const_cast<LPCITEMIDLIST*>(&pidl), &attrs))) {
            continue;
        }
        if ((attrs & SFGAO_FILESYSTEM) != 0 || (attrs & SFGAO_NONENUMERATED) != 0) {
            continue;
        }

        STRRET strDisp{};
        wchar_t dispBuf[MAX_PATH]{};
        if (FAILED(desktopFolder->GetDisplayNameOf(pidl, SHGDN_NORMAL, &strDisp)) ||
            FAILED(StrRetToBufW(&strDisp, pidl, dispBuf, static_cast<UINT>(std::size(dispBuf))))) {
            continue;
        }

        STRRET strParse{};
        wchar_t parseBuf[MAX_PATH]{};
        if (FAILED(desktopFolder->GetDisplayNameOf(pidl, SHGDN_FORPARSING, &strParse)) ||
            FAILED(StrRetToBufW(&strParse, pidl, parseBuf, static_cast<UINT>(std::size(parseBuf))))) {
            continue;
        }

        const std::wstring parsePath(parseBuf);
        const std::string itemId = WideToUtf8LowerId(parsePath);
        // Skip Windows Spotlight "Learn about this picture" helper CLSID
        if (itemId.find("2cc5ca98-6485-489a-920e-b3e88a6ccce3") != std::string::npos) {
            continue;
        }
        const std::wstring dispName(dispBuf);
        if (itemId.empty() || !seenIds.insert(itemId).second || !seenDisplayNames.insert(dispName).second) {
            continue;
        }

        model::DesktopItem item{};
        item.itemId = itemId;
        item.source = model::ItemSourceType::VirtualShellItem;
        item.canonicalPath = parsePath;
        item.displayName = dispName;
        item.kind = model::ItemKind::VirtualItem;
        item.physicalMovable = false;
        out.push_back(std::move(item));
    }
}

}  // namespace

std::filesystem::path GetUserDesktopPath() {
    return GetKnownFolderPath(FOLDERID_Desktop);
}

std::filesystem::path GetPublicDesktopPath() {
    return GetKnownFolderPath(FOLDERID_PublicDesktop);
}

std::vector<model::DesktopItem> EnumerateDirectory(
    const std::filesystem::path& directory,
    model::ItemSourceType sourceType,
    bool includeHidden) {
    std::vector<model::DesktopItem> items;
    if (directory.empty()) {
        return items;
    }

    const std::wstring pattern = (directory / L"*").wstring();
    WIN32_FIND_DATAW fd{};
    wil::unique_hfind hFind(FindFirstFileExW(
        pattern.c_str(),
        FindExInfoBasic,
        &fd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH));
    if (!hFind) {
        return items;
    }

    do {
        const std::wstring name(fd.cFileName);
        if (name == L"." || name == L"..") {
            continue;
        }
        // Always skip desktop.ini
        if (_wcsicmp(name.c_str(), L"desktop.ini") == 0) {
            continue;
        }

        const DWORD attrs = fd.dwFileAttributes;
        const bool isHidden = (attrs & FILE_ATTRIBUTE_HIDDEN) != 0;
        const bool isSystem = (attrs & FILE_ATTRIBUTE_SYSTEM) != 0;
        if (!includeHidden && (isHidden || isSystem)) {
            continue;
        }

        const std::filesystem::path fullPath = directory / name;
        const std::wstring fullPathStr = fullPath.wstring();

        model::DesktopItem item{};
        item.itemId = WideToUtf8LowerId(fullPathStr);
        item.source = sourceType;
        item.canonicalPath = fullPathStr;
        item.attributes = attrs;

        const bool isDir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        item.extLower = isDir ? std::wstring{} : ExtractExtLower(name);
        if (isDir) {
            item.kind = model::ItemKind::Directory;
            item.displayName = name;
        } else if (item.extLower == L".lnk" || item.extLower == L".url") {
            item.kind = model::ItemKind::Shortcut;
            // Strip .lnk/.url suffix for clean desktop display name
            item.displayName = name.substr(0, name.size() - item.extLower.size());
        } else {
            item.kind = model::ItemKind::File;
            item.displayName = name;
        }

        item.fileSize = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        ULARGE_INTEGER mtime{};
        mtime.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        mtime.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        item.mtimeUtc = static_cast<int64_t>(mtime.QuadPart);

        item.isReparsePoint = (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        item.isCloudPlaceholder =
            (attrs & (kAttrRecallOnOpen | kAttrRecallOnDataAccess | FILE_ATTRIBUTE_OFFLINE)) != 0;

        // FR-015 & FR-016: Public desktop, hidden/system, reparse points, cloud placeholders & shortcuts default non-movable
        item.physicalMovable =
            (sourceType == model::ItemSourceType::UserDesktop || sourceType == model::ItemSourceType::ManagedDirectory) &&
            !isHidden && !isSystem && !item.isReparsePoint && !item.isCloudPlaceholder &&
            item.kind != model::ItemKind::Shortcut && item.kind != model::ItemKind::VirtualItem;

        QueryNtfsFileIdSafe(fullPathStr, item);

        if (item.extLower == L".lnk" && !item.isCloudPlaceholder) {
            item.isBrokenShortcut = CheckShortcutBrokenSafe(fullPathStr);
        }

        items.push_back(std::move(item));
    } while (FindNextFileW(hFind.get(), &fd));

    return items;
}

std::vector<model::DesktopItem> EnumerateDesktopSources(const DesktopEnumerationOptions& options) {
    // Ensure COM is initialized on calling thread for IShellFolder / IShellLinkW
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool comOwned = SUCCEEDED(comHr);
    auto uninitCom = wil::scope_exit([&] {
        if (comOwned) {
            CoUninitialize();
        }
    });

    std::vector<model::DesktopItem> result;
    std::unordered_set<std::string> seenIds;

    auto appendUnique = [&](std::vector<model::DesktopItem>&& batch) {
        for (auto& item : batch) {
            if (seenIds.insert(item.itemId).second) {
                result.push_back(std::move(item));
            }
        }
    };

    if (options.includeVirtualShellItems) {
        EnumerateVirtualShellItems(result, seenIds);
    }
    if (options.includeUserDesktop) {
        appendUnique(EnumerateDirectory(GetUserDesktopPath(), model::ItemSourceType::UserDesktop, options.includeHiddenFiles));
    }
    if (options.includePublicDesktop) {
        appendUnique(EnumerateDirectory(GetPublicDesktopPath(), model::ItemSourceType::PublicDesktop, options.includeHiddenFiles));
    }

    return result;
}

}  // namespace deskmaster::shell
