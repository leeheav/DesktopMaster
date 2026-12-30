#pragma once

#include "deskmaster/desktop_model.h"
#include "deskmaster/wallpaper_composer.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace deskmaster::layout {

struct ResolvedGroupPlacement {
    std::string groupId;
    std::string effectiveMonitorId;
    bool isTemporarilyMigrated = false;
    wallpaper::RectPx pixelRect{};
    uint32_t monitorDpi = 96;
};

// Deterministic multi-monitor layout resolver (FR-110~FR-114):
// - Matches groups to their bound monitorId
// - When a monitor disconnects, temporarily migrates affected groups to the primary/available monitor's
//   safe work area WITHOUT overwriting their persisted monitorId so reconnecting restores exact screens!
// - Clamps pixel rects across 100%-300% DPI & portrait/landscape flips to prevent off-screen clipping.
class MonitorLayoutCoordinator {
public:
    [[nodiscard]] static std::vector<ResolvedGroupPlacement> ResolvePlacements(
        const std::vector<model::DesktopGroup>& groups,
        const std::vector<wallpaper::MonitorDescriptor>& liveMonitors,
        int32_t minWidthPx = 180,
        int32_t minHeightPx = 120);

    // Explicit manual rebind when monitor topology cannot be uniquely matched (FR-114).
    static bool RebindGroupMonitor(
        model::DesktopWorkspaceModel& model,
        const std::string& groupId,
        const std::string& targetMonitorId);
};

}  // namespace deskmaster::layout
