#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace deskmaster::config {

inline constexpr uint32_t kCurrentSchemaVersion = 1;
inline constexpr size_t kMaxBackupSnapshots = 5;

struct ManagedDirectoryConfig {
    std::string id;
    std::string path;
    std::string kind = "user_desktop";
    bool allowPhysicalMove = true;
};

struct CacheLimitsConfig {
    uint32_t iconMemoryMaxEntries = 256;
    uint32_t wallpaperDiskCacheMaxMb = 200;
    uint32_t physicalHistoryMaxBatches = 100;
};

struct AppSettings {
    bool portableMode = false;
    bool autoStart = false;
    std::string hostStrategy = "auto";  // auto | raised_desktop | classic_workerw | fallback
    bool hideNativeDesktopIcons = true;
    bool doubleClickDesktopToToggle = true;
    bool reduceMotion = false;
    bool firstRunCompleted = false;
    bool virtualOrganizeSkipPreview = false;
    std::vector<ManagedDirectoryConfig> managedDirectories;
    CacheLimitsConfig cacheLimits;
};

struct SceneSettings {
    std::string themeId;
    bool staticBlurEnabled = true;
    int32_t staticBlurRadiusPx = 18;
    float groupCornerRadiusDip = 22.0f;
    std::string wallpaperJson;
};

struct ConfigDocument {
    uint32_t schemaVersion = kCurrentSchemaVersion;
    uint64_t configRevision = 1;
    std::string updatedAtUtc;
    AppSettings app;
    std::string activeProfileId = "profile-default";
    std::string workspaceJson;
    std::unordered_map<std::string, SceneSettings> sceneSettings;
    std::string rawExtraJson;  // Preserves future/UI sections (monitors/themes/rules/profiles) verbatim
};

struct DataPaths {
    bool isPortable = false;
    std::filesystem::path dataDir;
    std::filesystem::path configFile;
    std::filesystem::path backupDir;
    std::filesystem::path dbFile;
    std::filesystem::path cacheDir;
};

struct ConfigLoadResult {
    ConfigDocument config;
    bool createdDefault = false;
    bool recoveredFromBackup = false;
    std::string recoveredSource;
    std::string corruptArchivePath;
    std::string warningMessage;
};

// Named restore points are independent of the rotating autosave history.
enum class Snapshot { Manual, BeforeRestore };

class ConfigStore {
public:
    explicit ConfigStore(DataPaths paths);

    [[nodiscard]] static DataPaths ResolveDataPaths(
        const std::filesystem::path& exeDir,
        const std::filesystem::path& localAppDataOverride = {});

    [[nodiscard]] static ConfigDocument CreateDefaultConfig(bool isPortable);

    [[nodiscard]] ConfigLoadResult Load() const;
    // Read without replacing the live config or rotating backups.
    [[nodiscard]] static bool TryReadFile(const std::filesystem::path& file, ConfigDocument& doc);

    // Atomically writes config.json with FlushFileBuffers + ReplaceFileW and rotates up to 5 backups.
    void Save(ConfigDocument& doc) const;

    [[nodiscard]] std::filesystem::path SnapshotPath(Snapshot slot) const;
    void SaveSnapshot(Snapshot slot, const ConfigDocument& doc) const;
    void ExportBackup(const std::filesystem::path& target, const ConfigDocument& doc) const;

    [[nodiscard]] const DataPaths& GetPaths() const noexcept { return m_paths; }

private:
    DataPaths m_paths;

    [[nodiscard]] std::filesystem::path GetBackupPath(size_t index) const;
    void EnsureDirectories() const;
    void RotateBackupsBeforeReplace() const;
    [[nodiscard]] std::string ArchiveCorruptFile(const std::filesystem::path& badFile) const;
};

}  // namespace deskmaster::config
