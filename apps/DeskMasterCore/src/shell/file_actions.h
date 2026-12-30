#pragma once

#include "deskmaster/desktop_model.h"

#include <windows.h>

#include <string>
#include <vector>

namespace deskmaster::shell {

// Double-click / Enter open via system Shell (never elevates by default).
bool OpenDesktopItem(HWND owner, const model::DesktopItem& item);

// Opens Explorer selecting the item (or shortcut target if .lnk).
bool OpenItemLocationInExplorer(const model::DesktopItem& item);

// Shows native Windows file properties dialog.
bool ShowItemPropertiesDialog(HWND owner, const model::DesktopItem& item);

// User-initiated Delete -> moves to Windows Recycle Bin via IFileOperation (never silent permanent delete).
bool MoveItemToRecycleBin(HWND owner, const model::DesktopItem& item);

// User-initiated F2 rename via IFileOperation.
bool RenameItemOnDisk(HWND owner, const model::DesktopItem& item, const std::wstring& newName);

// Clipboard Ctrl+C / Ctrl+X / Ctrl+V using standard CF_HDROP + Preferred DropEffect.
bool CopyPathsToClipboard(HWND owner, const std::vector<std::wstring>& paths, bool isCut);
bool PasteClipboardIntoDirectory(HWND owner, const std::wstring& targetDirectory);

// Copies or moves external dropped files into a Folder Portal or Desktop directory via IFileOperation.
bool TransferFilesToDirectory(
    HWND owner,
    const std::vector<std::wstring>& sourcePaths,
    const std::wstring& targetDirectory,
    bool moveFiles);

// FR-027: On-demand System Full Shell Context Menu wrapped in SEH isolation so third-party
// Shell extensions cannot crash DeskMasterCore.
void ShowSystemShellContextMenuIsolated(HWND owner, const std::wstring& parsingPath, POINT screenPt);

}  // namespace deskmaster::shell
