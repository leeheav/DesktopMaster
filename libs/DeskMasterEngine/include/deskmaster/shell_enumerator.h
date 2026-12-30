#pragma once

#include "deskmaster/desktop_model.h"

#include <filesystem>
#include <vector>

namespace deskmaster::shell {

struct DesktopEnumerationOptions {
    bool includeUserDesktop = true;
    bool includePublicDesktop = true;
    bool includeVirtualShellItems = true;
    bool includeHiddenFiles = false;
};

// Enumerates User Desktop, Public Desktop, and System Virtual Icons (This PC, Recycle Bin, etc.).
// Never reads file body content and never triggers download of OneDrive/cloud placeholders.
[[nodiscard]] std::vector<model::DesktopItem> EnumerateDesktopSources(
    const DesktopEnumerationOptions& options = {});

// Enumerates a specific local directory (used by Folder Portals and unit tests).
[[nodiscard]] std::vector<model::DesktopItem> EnumerateDirectory(
    const std::filesystem::path& directory,
    model::ItemSourceType sourceType,
    bool includeHidden = false);

// Helper to query Windows Known Folder paths for User & Public Desktops.
[[nodiscard]] std::filesystem::path GetUserDesktopPath();
[[nodiscard]] std::filesystem::path GetPublicDesktopPath();

}  // namespace deskmaster::shell
