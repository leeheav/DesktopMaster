#include "deskmaster/config_store.h"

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
