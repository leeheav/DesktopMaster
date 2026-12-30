#pragma once

#include <windows.h>
#include <ole2.h>

#include <functional>
#include <string>
#include <vector>

namespace deskmaster::shell {

struct DropPayload {
    bool isInternalVirtualDrag = false;
    std::string internalItemId;
    std::vector<std::wstring> externalFilePaths;
    bool preferMove = false;
};

struct FenceDropCallbacks {
    std::function<void(bool active)> onHoverChanged;
    std::function<void(const DropPayload& payload)> onDropped;
};

// Registers a standard OLE IDropTarget on a fence window supporting both internal virtual drags
// and external CF_HDROP file drops (from Explorer, browsers, chat apps, etc.).
[[nodiscard]] IDropTarget* CreateFenceDropTarget(FenceDropCallbacks callbacks);

// Initiates a standard OLE outbound drag (DoDragDrop) so items can be dragged both between
// DeskMaster fences AND out into external apps (WeChat, DingTalk, Chrome, Explorer).
DWORD StartOutboundItemDrag(
    HWND ownerHwnd,
    const std::string& itemId,
    const std::wstring& canonicalPath,
    bool isVirtualShellItem);

}  // namespace deskmaster::shell
