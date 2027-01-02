#include "deskmaster/desktop_model.h"
#include "deskmaster/directory_watcher.h"
#include "deskmaster/shell_enumerator.h"

#include <nlohmann/json.hpp>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace {

class ScopedTempDir {
public:
    ScopedTempDir() {
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        m_dir = std::filesystem::temp_directory_path() / (L"deskmaster_m2_test_" + std::to_wstring(ts));
        std::filesystem::create_directories(m_dir);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(m_dir, ec);
    }
    [[nodiscard]] const std::filesystem::path& Path() const { return m_dir; }

private:
    std::filesystem::path m_dir;
};

}  // namespace

TEST(ShellSyncTest, EnumeratesDirectoryTracksNtfsRenameAndPreservesSortOrder) {
    ScopedTempDir tmp;
    const auto fileA = tmp.Path() / L"alpha.txt";
    const auto fileB = tmp.Path() / L"beta.pdf";
    const auto subDir = tmp.Path() / L"ProjectFolder";
    std::filesystem::create_directories(subDir);
    {
        std::ofstream(fileA) << "hello";
        std::ofstream(fileB) << "world-data";
    }

    auto items = deskmaster::shell::EnumerateDirectory(tmp.Path(), deskmaster::model::ItemSourceType::UserDesktop);
    ASSERT_EQ(items.size(), 3u);

    deskmaster::model::DesktopWorkspaceModel model;
    model.ReconcileDesktopItems(items);

    const std::string customFence = model.CreateVirtualFence(L"重要项目", {0.5f, 0.1f, 0.25f, 0.35f});
    std::string alphaId;
    for (const auto& it : items) {
        if (it.displayName == L"alpha.txt") {
            alphaId = it.itemId;
            EXPECT_NE(it.volumeSerial, 0u);
            EXPECT_TRUE(it.fileIdLow != 0u || it.fileIdHigh != 0u);
        }
    }
    ASSERT_FALSE(alphaId.empty());
    ASSERT_TRUE(model.MoveItemToVirtualGroup(alphaId, customFence, 7));
    ASSERT_TRUE(model.SetItemPinned(alphaId, true));

    // Externally rename alpha.txt -> renamed_alpha.txt on disk; NTFS FileID tracking must keep group & pin!
    const auto renamedA = tmp.Path() / L"renamed_alpha.txt";
    std::filesystem::rename(fileA, renamedA);

    auto itemsAfterRename = deskmaster::shell::EnumerateDirectory(tmp.Path(), deskmaster::model::ItemSourceType::UserDesktop);
    EXPECT_TRUE(model.ReconcileDesktopItems(itemsAfterRename));
    deskmaster::model::DesktopWorkspaceModel restarted;
    ASSERT_TRUE(restarted.ImportStateJson(model.ExportStateJson()));
    EXPECT_FALSE(restarted.ReconcileDesktopItems(itemsAfterRename));
    const auto afterRestart = restarted.GetOrderedItemsForGroup(customFence);
    ASSERT_EQ(afterRestart.size(), 1u);
    EXPECT_TRUE(afterRestart[0]->isPinned);
    EXPECT_EQ(afterRestart[0]->displayName, L"renamed_alpha.txt");

    const auto inCustom = model.GetOrderedItemsForGroup(customFence);
    ASSERT_EQ(inCustom.size(), 1u);
    EXPECT_EQ(inCustom[0]->displayName, L"renamed_alpha.txt");
    EXPECT_TRUE(inCustom[0]->isPinned);
    EXPECT_EQ(inCustom[0]->customOrder, 7);

    // FR-072: Switching custom -> auto sort -> custom preserves customOrder
    ASSERT_TRUE(model.SetGroupSortMode(customFence, deskmaster::model::SortMode::Name, true));
    ASSERT_TRUE(model.SetGroupSortMode(customFence, deskmaster::model::SortMode::Custom, true));
    EXPECT_EQ(model.GetOrderedItemsForGroup(customFence)[0]->customOrder, 7);
}

TEST(ShellSyncTest, FolderPortalDeleteDoesNotDeleteRealDirectory) {
    ScopedTempDir tmp;
    const auto portalDir = tmp.Path() / L"RealProject";
    const auto childDir = portalDir / L"Sub";
    std::filesystem::create_directories(childDir);
    {
        std::ofstream(portalDir / L"readme.md") << "# test";
    }

    deskmaster::model::DesktopWorkspaceModel model;
    const std::string portalId = model.CreateFolderPortal(L"项目门户", portalDir.wstring(), {0.3f, 0.3f, 0.25f, 0.3f});
    auto portalItems = deskmaster::shell::EnumerateDirectory(portalDir, deskmaster::model::ItemSourceType::FolderPortal);
    model.ReconcilePortalItems(portalId, portalItems);
    EXPECT_EQ(model.GetOrderedItemsForGroup(portalId).size(), 2u);

    // Navigate into child folder and back up, clamped to portal root
    EXPECT_TRUE(model.NavigatePortalInto(portalId, childDir.wstring()));
    EXPECT_EQ(model.FindGroup(portalId)->portalCurrentDirectory, childDir.wstring());
    EXPECT_TRUE(model.NavigatePortalUp(portalId));
    EXPECT_EQ(model.FindGroup(portalId)->portalCurrentDirectory, portalDir.wstring());
    EXPECT_FALSE(model.NavigatePortalUp(portalId));  // Clamped at root

    // Delete portal container -> real directory and file MUST remain untouched!
    EXPECT_TRUE(model.DeleteGroup(portalId));
    EXPECT_TRUE(std::filesystem::exists(portalDir));
    EXPECT_TRUE(std::filesystem::exists(portalDir / L"readme.md"));
}

TEST(ShellSyncTest, IocpWatcherCoalescesFileStorm) {
    ScopedTempDir tmp;
    std::mutex mtx;
    std::condition_variable cv;
    int callbackCount = 0;
    size_t totalUniqueFiles = 0;

    deskmaster::shell::DirectoryWatcher watcher(
        [&](const deskmaster::shell::DirectoryChangeBatch& batch) {
            std::lock_guard<std::mutex> lock(mtx);
            callbackCount += 1;
            totalUniqueFiles += batch.changedRelativePaths.size();
            cv.notify_all();
        },
        150,
        500);

    ASSERT_TRUE(watcher.AddWatch("storm-test", tmp.Path()));
    ASSERT_TRUE(watcher.Start());

    // Create 120 files in a tight burst to simulate archive extraction notification storm
    for (int i = 0; i < 120; ++i) {
        std::ofstream(tmp.Path() / (L"burst_" + std::to_wstring(i) + L".txt")) << i;
    }

    {
        std::unique_lock<std::mutex> lock(mtx);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(3), [&] { return callbackCount >= 1; }));
    }
    // Wait one extra debounce interval to ensure no runaway storm callbacks
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    watcher.Stop();

    EXPECT_GE(callbackCount, 1);
    EXPECT_LE(callbackCount, 3);  // 120 rapid creations coalesced into 1~3 batches!
    EXPECT_GT(totalUniqueFiles, 0u);
}

TEST(ShellSyncTest, WorkspaceRoundTripBeforeAndAfterEnumeration) {
    using namespace deskmaster::model;
    ScopedTempDir tmp;
    const auto child = tmp.Path() / L"子目录";
    std::filesystem::create_directory(child);
    DesktopWorkspaceModel model;
    const auto group = model.CreateVirtualFence(L"笔记 📚", {0.4f, 0.2f, 0.3f, 0.5f});
    ASSERT_TRUE(model.SetGroupLocked(group, true));
    ASSERT_TRUE(model.SetGroupRolledUp(group, true));
    ASSERT_TRUE(model.SetGroupSortMode(group, SortMode::Size, false));
    ASSERT_TRUE(model.SetGroupViewMode(group, ViewMode::List));
    const auto portal = model.CreateFolderPortal(L"项目", tmp.Path().wstring(), {});
    ASSERT_TRUE(model.NavigatePortalInto(portal, child.wstring()));
    DesktopItem item{};
    item.itemId = "example";
    model.ReconcileDesktopItems({item});
    ASSERT_TRUE(model.MoveItemToVirtualGroup(item.itemId, group, 12));
    ASSERT_TRUE(model.SetItemPinned(item.itemId, true));
    ASSERT_TRUE(model.SetItemExcluded(item.itemId, true));
    model.ReconcilePortalItems(portal, {item});
    ASSERT_EQ(model.TotalItemCount(), 2u);
    const auto saved = model.ExportStateJson();

    for (bool enumerated : {true, false}) {
        DesktopWorkspaceModel restored;
        if (enumerated) {
            restored.ReconcileDesktopItems({item});
        }
        ASSERT_TRUE(restored.ImportStateJson(saved));
        EXPECT_EQ(restored.ExportStateJson(), saved);
        restored.ReconcileDesktopItems({item});
        EXPECT_EQ(restored.TotalItemCount(), 1u);
        EXPECT_EQ(restored.ExportStateJson(), saved);
        const auto* g = restored.FindGroup(group);
        ASSERT_NE(g, nullptr);
        EXPECT_EQ(g->title, L"笔记 📚");
        EXPECT_FLOAT_EQ(g->rect.x, 0.4f);
        EXPECT_TRUE(g->locked && g->rolledUp && !g->sortAsc);
        EXPECT_EQ(g->sortMode, SortMode::Size);
        EXPECT_EQ(g->viewMode, ViewMode::List);
        ASSERT_NE(restored.FindGroup(portal), nullptr);
        EXPECT_EQ(restored.FindGroup(portal)->portalCurrentDirectory, child.wstring());
        const auto* file = restored.FindItem(item.itemId);
        ASSERT_NE(file, nullptr);
        EXPECT_TRUE(file->isExcluded && file->isPinned);
        EXPECT_EQ(file->assignedGroupId, group);
        EXPECT_EQ(file->manualGroupId, group);
        EXPECT_EQ(file->customOrder, 12);
        EXPECT_NE(restored.CreateVirtualFence(L"新增", {}), group);
    }
}

TEST(ShellSyncTest, InvalidWorkspaceDoesNotReplaceLiveGroups) {
    deskmaster::model::DesktopWorkspaceModel model;
    const auto saved = model.ExportStateJson();
    auto invalid = nlohmann::json::parse(saved);
    invalid["groups"][0]["rect"]["w"] = -1;
    EXPECT_FALSE(model.ImportStateJson(invalid.dump()));
    invalid = nlohmann::json::parse(saved);
    invalid["groups"][1]["id"] = invalid["groups"][0]["id"];
    EXPECT_FALSE(model.ImportStateJson(invalid.dump()));
    EXPECT_FALSE(model.ImportStateJson("{}"));
    EXPECT_EQ(model.ExportStateJson(), saved);
}

TEST(ShellSyncTest, WatcherDrainsPendingIoWhenReplacingAndStopping) {
    ScopedTempDir tmp;
    std::mutex mutex;
    std::condition_variable cv;
    bool seen = false;
    deskmaster::shell::DirectoryWatcher watcher([&](const auto& batch) {
        std::lock_guard lock(mutex);
        for (const auto& file : batch.changedRelativePaths) {
            if (file == L"last.txt") {
                seen = true;
                cv.notify_one();
            }
        }
    }, 20, 100);
    ASSERT_TRUE(watcher.Start());
    for (int i = 0; i < 80; ++i) {
        ASSERT_TRUE(watcher.AddWatch("portal", tmp.Path()));
        std::ofstream(tmp.Path() / L"data.txt") << i;
        watcher.RemoveWatch("portal");
    }
    ASSERT_TRUE(watcher.AddWatch("portal", tmp.Path()));
    std::ofstream(tmp.Path() / L"last.txt") << "done";
    {
        std::unique_lock lock(mutex);
        EXPECT_TRUE(cv.wait_for(lock, std::chrono::seconds(3), [&] { return seen; }));
    }
    watcher.Stop();
    ASSERT_TRUE(watcher.Start());
    ASSERT_TRUE(watcher.AddWatch("portal", tmp.Path()));
    watcher.Stop();
}
