#include "deskmaster/config_store.h"

#include "deskmaster/desktop_model.h"
#include <nlohmann/json.hpp>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

class TempDirGuard {
public:
    TempDirGuard() {
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = std::filesystem::temp_directory_path() / (L"deskmaster_cfg_test_" + std::to_wstring(ts));
        std::filesystem::create_directories(m_path);
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(m_path, ec);
    }

    [[nodiscard]] const std::filesystem::path& Path() const { return m_path; }

private:
    std::filesystem::path m_path;
};

}  // namespace

TEST(ConfigStoreTest, DetectsPortableModeAndStandardMode) {
    TempDirGuard tmp;
    const auto exeDir = tmp.Path() / L"app";
    const auto localAppData = tmp.Path() / L"localappdata";
    std::filesystem::create_directories(exeDir);
    std::filesystem::create_directories(localAppData);

    // Without portable.flag -> standard mode
    const auto stdPaths = deskmaster::config::ConfigStore::ResolveDataPaths(exeDir, localAppData);
    EXPECT_FALSE(stdPaths.isPortable);
    EXPECT_EQ(stdPaths.dataDir, localAppData / L"DeskMaster");

    // With portable.flag -> portable mode
    {
        std::ofstream flag(exeDir / L"portable.flag");
        flag << "1";
    }
    const auto portPaths = deskmaster::config::ConfigStore::ResolveDataPaths(exeDir, localAppData);
    EXPECT_TRUE(portPaths.isPortable);
    EXPECT_EQ(portPaths.dataDir, exeDir / L"data");
}

TEST(ConfigStoreTest, AtomicSaveRotatesUpToFiveBackupsAndRecoversFromCorruption) {
    TempDirGuard tmp;
    const auto exeDir = tmp.Path() / L"app";
    std::filesystem::create_directories(exeDir);
    {
        std::ofstream flag(exeDir / L"portable.flag");
        flag << "1";
    }

    const auto paths = deskmaster::config::ConfigStore::ResolveDataPaths(exeDir);
    deskmaster::config::ConfigStore store(paths);

    // 1. Fresh load creates default config
    auto firstLoad = store.Load();
    EXPECT_TRUE(firstLoad.createdDefault);
    EXPECT_FALSE(firstLoad.recoveredFromBackup);
    EXPECT_TRUE(std::filesystem::exists(paths.configFile));

    // 2. Save 6 revisions so backups 1..5 are populated
    auto doc = firstLoad.config;
    for (int i = 1; i <= 6; ++i) {
        doc.activeProfileId = "profile-v" + std::to_string(i);
        doc.app.reduceMotion = (i % 2 == 0);
        store.Save(doc);
    }
    EXPECT_TRUE(std::filesystem::exists(paths.backupDir / L"config.bak.1.json"));
    EXPECT_TRUE(std::filesystem::exists(paths.backupDir / L"config.bak.5.json"));

    // 3. Fault injection: truncate/corrupt primary config.json
    {
        std::ofstream bad(paths.configFile, std::ios::binary | std::ios::trunc);
        bad << "{ \"schemaVersion\": 1, \"app\": { \"broken_truncated";
    }

    // 4. Reload must preserve corrupt file and roll back to bak.1 (profile-v5)
    auto recovered = store.Load();
    EXPECT_TRUE(recovered.recoveredFromBackup);
    EXPECT_FALSE(recovered.corruptArchivePath.empty());
    EXPECT_EQ(recovered.config.activeProfileId, "profile-v5");

    // 5. Double fault injection: corrupt both config.json and bak.1 -> must recover from bak.2 (profile-v4)
    {
        std::ofstream bad1(paths.configFile, std::ios::binary | std::ios::trunc);
        bad1 << "not json at all";
        std::ofstream bad2(paths.backupDir / L"config.bak.1.json", std::ios::binary | std::ios::trunc);
        bad2 << "{\"schemaVersion\": 999}";
    }
    auto recovered2 = store.Load();
    EXPECT_TRUE(recovered2.recoveredFromBackup);
    EXPECT_EQ(recovered2.config.activeProfileId, "profile-v4");
}

TEST(ConfigStoreTest, NamedSnapshotsRemainIndependentOfAutosavesAndExports) {
    TempDirGuard tmp;
    using namespace deskmaster::config;
    ConfigStore store(ConfigStore::ResolveDataPaths(tmp.Path(), tmp.Path()));
    auto doc = store.Load().config;
    deskmaster::model::DesktopWorkspaceModel model;
    const auto note = model.CreateTool("note", L"备忘录", {0.5f, 0.2f, 0.24f, 0.3f});
    model.FindGroup(note)->toolText = L"计划\n整理文档";
    doc.workspaceJson = model.ExportStateJson();
    store.SaveSnapshot(Snapshot::Manual, doc);
    const auto exported = tmp.Path() / L"桌面备份 01.json";
    store.ExportBackup(exported, doc);
    const auto saved = doc.workspaceJson;

    ASSERT_TRUE(model.DeleteGroup(note));
    doc.workspaceJson = model.ExportStateJson();
    store.SaveSnapshot(Snapshot::BeforeRestore, doc);
    for (int i = 0; i < 8; ++i) store.Save(doc);
    ConfigDocument loaded;
    for (const auto& file : {store.SnapshotPath(Snapshot::Manual), exported}) {
        ASSERT_TRUE(ConfigStore::TryReadFile(file, loaded));
        EXPECT_EQ(loaded.workspaceJson, saved);
    }
    ASSERT_TRUE(ConfigStore::TryReadFile(store.SnapshotPath(Snapshot::BeforeRestore), loaded));
    EXPECT_EQ(loaded.workspaceJson, doc.workspaceJson);
    store.ExportBackup(exported, doc);
    ASSERT_TRUE(ConfigStore::TryReadFile(exported, loaded));
    EXPECT_EQ(loaded.workspaceJson, doc.workspaceJson);
}

TEST(ConfigStoreTest, FailedExportsDoNotOverwriteBackupsOrLiveConfig) {
    TempDirGuard tmp;
    using namespace deskmaster::config;
    ConfigStore store(ConfigStore::ResolveDataPaths(tmp.Path(), tmp.Path()));
    auto doc = store.Load().config;
    doc.workspaceJson = deskmaster::model::DesktopWorkspaceModel{}.ExportStateJson();
    const auto exported = tmp.Path() / L"saved.json";
    store.ExportBackup(exported, doc);
    store.SaveSnapshot(Snapshot::Manual, doc);
    EXPECT_THROW(store.ExportBackup(store.GetPaths().configFile, doc), std::invalid_argument);
    EXPECT_THROW(store.ExportBackup(store.SnapshotPath(Snapshot::Manual), doc), std::invalid_argument);
    EXPECT_THROW(store.ExportBackup(tmp.Path() / L"not-json.txt", doc), std::invalid_argument);
    const auto validState = doc.workspaceJson;
    doc.workspaceJson = "{}";
    EXPECT_THROW(store.ExportBackup(exported, doc), std::runtime_error);
    EXPECT_THROW(store.SaveSnapshot(Snapshot::Manual, doc), std::runtime_error);
    ConfigDocument checked;
    ASSERT_TRUE(ConfigStore::TryReadFile(exported, checked));
    EXPECT_EQ(checked.workspaceJson, validState);
    ASSERT_TRUE(ConfigStore::TryReadFile(store.SnapshotPath(Snapshot::Manual), checked));
    EXPECT_EQ(checked.workspaceJson, validState);
    EXPECT_TRUE(store.Load().config.workspaceJson.empty());
}

TEST(ConfigStoreTest, WorkspaceAndSceneSurviveRestartAndRejectBadImports) {
    TempDirGuard tmp;
    using namespace deskmaster::config;
    const auto paths = ConfigStore::ResolveDataPaths(tmp.Path(), tmp.Path());
    ConfigStore store(paths);
    auto doc = store.Load().config;
    deskmaster::model::DesktopWorkspaceModel model;
    ASSERT_TRUE(model.RenameGroup("grp-files", L"文档项目"));
    doc.workspaceJson = model.ExportStateJson();
    doc.activeProfileId = "profile-game";
    doc.sceneSettings[doc.activeProfileId] = SceneSettings{
        "theme-cartoon-pop", false, 11, 5.5f, R"({"areas":[],"widthPx":1920})"};
    doc.rawExtraJson = R"({"futureSection":{"test":true}})";
    store.Save(doc);
    const auto loaded = store.Load().config;
    EXPECT_EQ(loaded.workspaceJson, doc.workspaceJson);
    EXPECT_EQ(loaded.activeProfileId, "profile-game");
    const auto& scene = loaded.sceneSettings.at(loaded.activeProfileId);
    EXPECT_EQ(scene.themeId, "theme-cartoon-pop");
    EXPECT_FALSE(scene.staticBlurEnabled);
    EXPECT_EQ(scene.staticBlurRadiusPx, 11);
    EXPECT_FLOAT_EQ(scene.groupCornerRadiusDip, 5.5f);
    EXPECT_EQ(scene.wallpaperJson, doc.sceneSettings.at(doc.activeProfileId).wallpaperJson);
    EXPECT_EQ(nlohmann::json::parse(loaded.rawExtraJson)["futureSection"]["test"], true);

    const auto bad = tmp.Path() / L"invalid.json";
    std::ofstream(bad) << R"({"schemaVersion":1,"app":{"autoStart":"oops"}})";
    EXPECT_FALSE(ConfigStore::TryReadFile(bad, doc));
    std::ofstream(bad) << R"({"schemaVersion":1,"app":{},"workspace":{}})";
    EXPECT_FALSE(ConfigStore::TryReadFile(bad, doc));
    EXPECT_EQ(store.Load().config.configRevision, loaded.configRevision);
    EXPECT_EQ(doc.workspaceJson, loaded.workspaceJson);
}
