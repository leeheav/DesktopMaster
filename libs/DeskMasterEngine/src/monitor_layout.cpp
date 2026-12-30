#include "deskmaster/monitor_layout.h"

#include <algorithm>
#include <cmath>

namespace deskmaster::layout {

namespace {

const wallpaper::MonitorDescriptor* FindPrimaryOrFirst(const std::vector<wallpaper::MonitorDescriptor>& monitors) {
    if (monitors.empty()) {
        return nullptr;
    }
    for (const auto& m : monitors) {
        if (m.isPrimary) {
            return &m;
        }
    }
    return &monitors.front();
}

const wallpaper::MonitorDescriptor* FindMonitorById(
    const std::vector<wallpaper::MonitorDescriptor>& monitors,
    const std::string& id) {
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& m : monitors) {
        if (m.monitorId == id) {
            return &m;
        }
    }
    return nullptr;
}

}  // namespace

std::vector<ResolvedGroupPlacement> MonitorLayoutCoordinator::ResolvePlacements(
    const std::vector<model::DesktopGroup>& groups,
    const std::vector<wallpaper::MonitorDescriptor>& liveMonitors,
    int32_t minWidthPx,
    int32_t minHeightPx) {
    std::vector<ResolvedGroupPlacement> result;
    const auto* primary = FindPrimaryOrFirst(liveMonitors);
    if (primary == nullptr) {
        return result;
    }

    int32_t migratedCascadeIdx = 0;
    result.reserve(groups.size());

    for (const auto& g : groups) {
        const auto* matched = FindMonitorById(liveMonitors, g.monitorId);
        const bool migrated = (!g.monitorId.empty() && matched == nullptr);
        const auto* targetMon = (matched != nullptr) ? matched : primary;

        const int32_t workOriginX = targetMon->screenRect.x + targetMon->workAreaRect.x;
        const int32_t workOriginY = targetMon->screenRect.y + targetMon->workAreaRect.y;
        const int32_t workW = std::max(minWidthPx, targetMon->workAreaRect.w > 0 ? targetMon->workAreaRect.w : targetMon->screenRect.w);
        const int32_t workH = std::max(minHeightPx, targetMon->workAreaRect.h > 0 ? targetMon->workAreaRect.h : targetMon->screenRect.h);

        int32_t w = std::clamp(static_cast<int32_t>(std::round(g.rect.w * static_cast<float>(workW))), minWidthPx, workW);
        int32_t h = std::clamp(static_cast<int32_t>(std::round(g.rect.h * static_cast<float>(workH))), minHeightPx, workH);
        int32_t x = workOriginX + static_cast<int32_t>(std::round(g.rect.x * static_cast<float>(workW)));
        int32_t y = workOriginY + static_cast<int32_t>(std::round(g.rect.y * static_cast<float>(workH)));

        if (migrated) {
            // Place disconnected-screen groups neatly in a non-overlapping temporary cascade area on the available screen
            const int32_t offset = (migratedCascadeIdx++ % 6) * 28;
            x = workOriginX + std::max(12, workW - w - 24 - offset);
            y = workOriginY + 24 + offset;
        }

        // Hard clamp inside target monitor work area (survives portrait/landscape & 100%-300% DPI changes)
        x = std::clamp(x, workOriginX, workOriginX + std::max(0, workW - w));
        y = std::clamp(y, workOriginY, workOriginY + std::max(0, workH - h));

        result.push_back(ResolvedGroupPlacement{
            .groupId = g.id,
            .effectiveMonitorId = targetMon->monitorId,
            .isTemporarilyMigrated = migrated,
            .pixelRect = wallpaper::RectPx{x, y, w, h},
            .monitorDpi = targetMon->dpi > 0 ? targetMon->dpi : 96u,
        });
    }
    return result;
}

bool MonitorLayoutCoordinator::RebindGroupMonitor(
    model::DesktopWorkspaceModel& model,
    const std::string& groupId,
    const std::string& targetMonitorId) {
    auto* g = model.FindGroup(groupId);
    if (g == nullptr || targetMonitorId.empty()) {
        return false;
    }
    g->monitorId = targetMonitorId;
    return true;
}

}  // namespace deskmaster::layout
