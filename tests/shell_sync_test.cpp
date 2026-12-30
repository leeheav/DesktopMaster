#include "deskmaster/desktop_model.h"
#include "deskmaster/directory_watcher.h"
#include "deskmaster/shell_enumerator.h"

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
    model.ReconcileDesktopItems(itemsAfterRename);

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
