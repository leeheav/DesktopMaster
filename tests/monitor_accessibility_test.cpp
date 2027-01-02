#include "deskmaster/monitor_layout.h"

#include "../apps/DeskMasterCore/src/host/desktop_click.h"
#include <gtest/gtest.h>

TEST(MonitorLayoutM5Test, DisconnectMigratesTemporarilyAndReconnectRestoresOriginalScreen) {
    deskmaster::model::DesktopWorkspaceModel model;
    const std::string g1 = model.CreateVirtualFence(L"主屏组", {0.05f, 0.05f, 0.25f, 0.35f});
    const std::string g2 = model.CreateVirtualFence(L"副屏组", {0.10f, 0.10f, 0.30f, 0.40f});
    ASSERT_TRUE(deskmaster::layout::MonitorLayoutCoordinator::RebindGroupMonitor(model, g1, "MON-PRIMARY"));
    ASSERT_TRUE(deskmaster::layout::MonitorLayoutCoordinator::RebindGroupMonitor(model, g2, "MON-SECOND"));

    deskmaster::wallpaper::MonitorDescriptor primary{
        .monitorId = "MON-PRIMARY",
        .friendlyName = "Primary 4K",
        .isPrimary = true,
        .screenRect = {0, 0, 3840, 2160},
        .workAreaRect = {0, 0, 3840, 2088},
        .dpi = 144,
    };
    deskmaster::wallpaper::MonitorDescriptor secondary{
        .monitorId = "MON-SECOND",
        .friendlyName = "Secondary Portrait 1080p",
        .isPrimary = false,
        .screenRect = {3840, 0, 1080, 1920},
        .workAreaRect = {0, 0, 1080, 1880},
        .dpi = 120,
    };

    // 1. Both monitors connected -> g2 placed on secondary monitor (x >= 3840)
    const auto dualPlacements = deskmaster::layout::MonitorLayoutCoordinator::ResolvePlacements(
        model.GetGroups(), {primary, secondary});
    bool foundG2Dual = false;
    for (const auto& p : dualPlacements) {
        if (p.groupId == g2) {
            foundG2Dual = true;
            EXPECT_FALSE(p.isTemporarilyMigrated);
            EXPECT_EQ(p.effectiveMonitorId, "MON-SECOND");
            EXPECT_GE(p.pixelRect.x, 3840);
        }
    }
    ASSERT_TRUE(foundG2Dual);

    // 2. Secondary monitor disconnects -> g2 temporarily migrates onto primary screen work area (0..3840)
    const auto singlePlacements = deskmaster::layout::MonitorLayoutCoordinator::ResolvePlacements(
        model.GetGroups(), {primary});
    bool foundG2Single = false;
    for (const auto& p : singlePlacements) {
        if (p.groupId == g2) {
            foundG2Single = true;
            EXPECT_TRUE(p.isTemporarilyMigrated);
            EXPECT_EQ(p.effectiveMonitorId, "MON-PRIMARY");
            EXPECT_GE(p.pixelRect.x, 0);
            EXPECT_LE(p.pixelRect.x + p.pixelRect.w, 3840);
        }
    }
    ASSERT_TRUE(foundG2Single);

    // Original monitorId persisted on model must NOT be overwritten during temporary migration!
    EXPECT_EQ(model.FindGroup(g2)->monitorId, "MON-SECOND");

    // 3. Secondary monitor reconnects -> g2 automatically snaps back to MON-SECOND!
    const auto reconnectedPlacements = deskmaster::layout::MonitorLayoutCoordinator::ResolvePlacements(
        model.GetGroups(), {primary, secondary});
    for (const auto& p : reconnectedPlacements) {
        if (p.groupId == g2) {
            EXPECT_FALSE(p.isTemporarilyMigrated);
            EXPECT_EQ(p.effectiveMonitorId, "MON-SECOND");
        }
    }
}

TEST(DesktopClickTest, OnlyTwoNearbyBlankClicksToggleOnce) {
    deskmaster::host::DesktopClickTracker tracker;
    auto click = [&](DWORD time, bool blank = true, LONG x = -100) {
        EXPECT_FALSE(tracker.OnButton(true, blank, {x, 50}, time));
        return tracker.OnButton(false, blank, {x, 50}, time + 1);
    };
    EXPECT_FALSE(click(1));
    EXPECT_FALSE(click(3, false));
    EXPECT_FALSE(click(5));
    EXPECT_TRUE(click(7));
    EXPECT_FALSE(click(9));
    EXPECT_FALSE(click(11, true, 200));
    EXPECT_FALSE(click(13, true, -100));
    EXPECT_FALSE(click(14 + GetDoubleClickTime()));
    tracker.Reset();
    EXPECT_FALSE(click(MAXDWORD - 2));
    EXPECT_TRUE(click(1));
}
