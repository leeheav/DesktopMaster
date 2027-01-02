#include "deskmaster/config_store.h"
#include "deskmaster/desktop_model.h"
#include "deskmaster/wallpaper_composer.h"

#include <windows.h>
#include <shlobj.h>
#include <wil/resource.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace deskmaster::config {

namespace {

std::string CurrentUtcIso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm utcTm{};
    gmtime_s(&utcTm, &tt);
    std::ostringstream oss;
    oss << std::put_time(&utcTm, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

std::string CurrentCompactTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    return std::to_string(ms);
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::filesystem::path GetKnownFolderPathSafe(REFKNOWNFOLDERID rfid) {
    wil::unique_cotaskmem_string path;
    if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &path)) && path.get() != nullptr) {
        return std::filesystem::path(path.get());
    }
    return {};
}

nlohmann::json SerializeDocument(const ConfigDocument& doc) {
    nlohmann::json root = nlohmann::json::object();
    if (!doc.rawExtraJson.empty()) {
        try {
            auto parsedExtra = nlohmann::json::parse(doc.rawExtraJson);
            if (parsedExtra.is_object()) {
                root = std::move(parsedExtra);
            }
        } catch (...) {
            // Ignore malformed extra JSON; core fields remain authoritative.
        }
    }

    root["schemaVersion"] = doc.schemaVersion;
    root["configRevision"] = doc.configRevision;
    root["updatedAtUtc"] = doc.updatedAtUtc;
    root["activeProfileId"] = doc.activeProfileId;
    if (!doc.workspaceJson.empty()) {
        root["workspace"] = nlohmann::json::parse(doc.workspaceJson);
    }
    for (const auto& [id, scene] : doc.sceneSettings) {
        auto& entry = root["sceneSettings"][id];
        entry["themeId"] = scene.themeId;
        entry["staticBlurEnabled"] = scene.staticBlurEnabled;
        entry["staticBlurRadiusPx"] = scene.staticBlurRadiusPx;
        entry["groupCornerRadiusDip"] = scene.groupCornerRadiusDip;
        if (scene.wallpaperJson.empty()) {
            entry.erase("wallpaper");
        } else {
            entry["wallpaper"] = nlohmann::json::parse(scene.wallpaperJson);
        }
    }

    nlohmann::json dirsJson = nlohmann::json::array();
    for (const auto& dir : doc.app.managedDirectories) {
        dirsJson.push_back({
            {"id", dir.id},
            {"path", dir.path},
            {"kind", dir.kind},
            {"allowPhysicalMove", dir.allowPhysicalMove},
        });
    }

    root["app"] = {
        {"portableMode", doc.app.portableMode},
        {"autoStart", doc.app.autoStart},
        {"hostStrategy", doc.app.hostStrategy},
        {"hideNativeDesktopIcons", doc.app.hideNativeDesktopIcons},
        {"doubleClickDesktopToToggle", doc.app.doubleClickDesktopToToggle},
        {"reduceMotion", doc.app.reduceMotion},
        {"firstRunCompleted", doc.app.firstRunCompleted},
        {"virtualOrganizeSkipPreview", doc.app.virtualOrganizeSkipPreview},
        {"managedDirectories", std::move(dirsJson)},
        {"cacheLimits",
         {
             {"iconMemoryMaxEntries", doc.app.cacheLimits.iconMemoryMaxEntries},
             {"wallpaperDiskCacheMaxMb", doc.app.cacheLimits.wallpaperDiskCacheMaxMb},
             {"physicalHistoryMaxBatches", doc.app.cacheLimits.physicalHistoryMaxBatches},
         }},
    };

    if (!root.contains("monitors")) {
        root["monitors"] = nlohmann::json::array();
    }
    if (!root.contains("themes")) {
        root["themes"] = nlohmann::json::object();
    }
    if (!root.contains("rules")) {
        root["rules"] = nlohmann::json::array();
    }
    if (!root.contains("profiles")) {
        root["profiles"] = nlohmann::json::array({
            {
                {"id", doc.activeProfileId},
                {"name", "默认场景"},
                {"groups", nlohmann::json::array()},
                {"wallpapers", nlohmann::json::array()},
            },
        });
    }
    return root;
}

bool TryParseAndValidateFile(const std::filesystem::path& filePath, ConfigDocument& outDoc) {
    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string content = ss.str();
    if (content.empty()) {
        return false;
    }

    nlohmann::json root;
    try {
        root = nlohmann::json::parse(content, [](int depth, auto, auto&) {
            if (depth > 64) throw std::invalid_argument("Configuration is nested too deeply.");
            return true;
        });
    } catch (...) {
        return false;
    }

    if (!root.is_object()) {
        return false;
    }
    if (!root.contains("schemaVersion") || !root["schemaVersion"].is_number_unsigned()) {
        return false;
    }
    const auto schemaVer = root["schemaVersion"].get<uint64_t>();
    if (schemaVer == 0 || schemaVer > kCurrentSchemaVersion) {
        return false;
    }
    if (!root.contains("app") || !root["app"].is_object()) {
        return false;
    }

    ConfigDocument doc{};
    doc.schemaVersion = static_cast<uint32_t>(schemaVer);
    if (root.contains("workspace")) {
        doc.workspaceJson = root.at("workspace").dump();
        if (!model::DesktopWorkspaceModel{}.ImportStateJson(doc.workspaceJson)) {
            return false;
        }
    }
    if (root.contains("sceneSettings")) {
        const auto& settings = root.at("sceneSettings");
        if (!settings.is_object()) {
            return false;
        }
        for (const auto& [id, entry] : settings.items()) {
            auto& scene = doc.sceneSettings[id];
            entry.at("themeId").get_to(scene.themeId);
            entry.at("staticBlurEnabled").get_to(scene.staticBlurEnabled);
            const auto& radius = entry.at("staticBlurRadiusPx");
            const auto& corner = entry.at("groupCornerRadiusDip");
            if (!radius.is_number_integer() || radius < 2 || radius > 32 ||
                !corner.is_number() || corner < 0 || corner > 28) {
                return false;
            }
            radius.get_to(scene.staticBlurRadiusPx);
            corner.get_to(scene.groupCornerRadiusDip);
            if (entry.contains("wallpaper")) {
                scene.wallpaperJson = entry.at("wallpaper").dump();
                wallpaper::WallpaperCanvasSpec spec;
                if (!wallpaper::ParseCanvasSpecFromJson(scene.wallpaperJson, spec)) {
                    return false;
                }
            }
        }
    }
    doc.configRevision = root.value("configRevision", static_cast<uint64_t>(1));
    doc.updatedAtUtc = root.value("updatedAtUtc", std::string{});
    doc.activeProfileId = root.value("activeProfileId", std::string{"profile-default"});

    const auto& app = root["app"];
    doc.app.portableMode = app.value("portableMode", false);
    doc.app.autoStart = app.value("autoStart", false);
    doc.app.hostStrategy = app.value("hostStrategy", std::string{"auto"});
    doc.app.hideNativeDesktopIcons = app.value("hideNativeDesktopIcons", true);
    doc.app.doubleClickDesktopToToggle = app.value("doubleClickDesktopToToggle", true);
    doc.app.reduceMotion = app.value("reduceMotion", false);
    doc.app.firstRunCompleted = app.value("firstRunCompleted", false);
    doc.app.virtualOrganizeSkipPreview = app.value("virtualOrganizeSkipPreview", false);

    if (app.contains("managedDirectories") && app["managedDirectories"].is_array()) {
        for (const auto& item : app["managedDirectories"]) {
            if (!item.is_object()) {
                continue;
            }
            ManagedDirectoryConfig dir{};
            dir.id = item.value("id", std::string{});
            dir.path = item.value("path", std::string{});
            dir.kind = item.value("kind", std::string{"managed_target"});
            dir.allowPhysicalMove = item.value("allowPhysicalMove", true);
            if (!dir.path.empty()) {
                doc.app.managedDirectories.push_back(std::move(dir));
            }
        }
    }

    if (app.contains("cacheLimits") && app["cacheLimits"].is_object()) {
        const auto& cl = app["cacheLimits"];
        doc.app.cacheLimits.iconMemoryMaxEntries = cl.value("iconMemoryMaxEntries", 256u);
        doc.app.cacheLimits.wallpaperDiskCacheMaxMb = cl.value("wallpaperDiskCacheMaxMb", 200u);
        doc.app.cacheLimits.physicalHistoryMaxBatches = cl.value("physicalHistoryMaxBatches", 100u);
    }

    doc.rawExtraJson = root.dump();
    outDoc = std::move(doc);
    return true;
}

void WriteFileDurable(const std::filesystem::path& targetPath, const std::string& bytes, DWORD creation = CREATE_ALWAYS) {
    wil::unique_hfile file(CreateFileW(
        targetPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        creation,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
        nullptr));
    if (!file) {
        throw std::runtime_error("CreateFileW failed for atomic config temp file.");
    }

    DWORD totalWritten = 0;
    while (totalWritten < bytes.size()) {
        DWORD chunkWritten = 0;
        const DWORD remaining = static_cast<DWORD>(bytes.size() - totalWritten);
        if (!WriteFile(file.get(), bytes.data() + totalWritten, remaining, &chunkWritten, nullptr)) {
            throw std::runtime_error("WriteFile failed while writing atomic config temp file.");
        }
        totalWritten += chunkWritten;
    }

    if (!FlushFileBuffers(file.get())) {
        throw std::runtime_error("FlushFileBuffers failed for atomic config temp file.");
    }
}

// Stage beside the destination so a failed write never truncates an existing backup.
void WriteBackupAtomically(const std::filesystem::path& target, ConfigDocument doc) {
    if (doc.workspaceJson.empty()) throw std::invalid_argument("Missing workspace");
    doc.updatedAtUtc = CurrentUtcIso8601();
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, static_cast<int>(std::size(name)))) {
        throw std::runtime_error("Could not create backup name");
    }
    const auto temp = target.parent_path() / (std::wstring(name) + L".tmp");
    const auto cleanup = wil::scope_exit([&] { DeleteFileW(temp.c_str()); });
    WriteFileDurable(temp, SerializeDocument(doc).dump(2), CREATE_NEW);
    ConfigDocument verified;
    if (!ConfigStore::TryReadFile(temp, verified) ||
        !MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw std::runtime_error("Could not commit backup");
    }
}

}  // namespace

ConfigStore::ConfigStore(DataPaths paths) : m_paths(std::move(paths)) {}

DataPaths ConfigStore::ResolveDataPaths(
    const std::filesystem::path& exeDir,
    const std::filesystem::path& localAppDataOverride) {
    const std::filesystem::path portableFlag = exeDir / L"portable.flag";
    const std::filesystem::path portableConfig = exeDir / L"data" / L"config.json";
    const bool isPortable = std::filesystem::exists(portableFlag) || std::filesystem::exists(portableConfig);

    std::filesystem::path dataDir;
    if (isPortable) {
        dataDir = exeDir / L"data";
    } else if (!localAppDataOverride.empty()) {
        dataDir = localAppDataOverride / L"DeskMaster";
    } else {
        const auto localAppData = GetKnownFolderPathSafe(FOLDERID_LocalAppData);
        dataDir = localAppData.empty() ? (exeDir / L"data") : (localAppData / L"DeskMaster");
    }

    DataPaths paths{};
    paths.isPortable = isPortable;
    paths.dataDir = dataDir;
    paths.configFile = dataDir / L"config.json";
    paths.backupDir = dataDir / L"backups";
    paths.dbFile = dataDir / L"deskmaster.db";
    paths.cacheDir = dataDir / L"cache";
    return paths;
}

ConfigDocument ConfigStore::CreateDefaultConfig(bool isPortable) {
    ConfigDocument doc{};
    doc.schemaVersion = kCurrentSchemaVersion;
    doc.configRevision = 1;
    doc.updatedAtUtc = CurrentUtcIso8601();
    doc.app.portableMode = isPortable;
    doc.app.autoStart = false;
    doc.app.hostStrategy = "auto";
    doc.app.hideNativeDesktopIcons = true;

    const auto desktopPath = GetKnownFolderPathSafe(FOLDERID_Desktop);
    if (!desktopPath.empty()) {
        doc.app.managedDirectories.push_back(ManagedDirectoryConfig{
            .id = "dir-user-desktop",
            .path = WideToUtf8(desktopPath.wstring()),
            .kind = "user_desktop",
            .allowPhysicalMove = true,
        });
    }
    return doc;
}

std::filesystem::path ConfigStore::GetBackupPath(size_t index) const {
    return m_paths.backupDir / (L"config.bak." + std::to_wstring(index) + L".json");
}

void ConfigStore::EnsureDirectories() const {
    std::filesystem::create_directories(m_paths.dataDir);
    std::filesystem::create_directories(m_paths.backupDir);
    std::filesystem::create_directories(m_paths.cacheDir);
}

void ConfigStore::RotateBackupsBeforeReplace() const {
    std::error_code ec;
    // Shift bak.4 -> bak.5, bak.3 -> bak.4, ..., bak.1 -> bak.2
    for (size_t i = kMaxBackupSnapshots; i >= 2; --i) {
        const auto dst = GetBackupPath(i);
        const auto src = GetBackupPath(i - 1);
        if (std::filesystem::exists(src, ec)) {
            MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        }
    }
}

std::string ConfigStore::ArchiveCorruptFile(const std::filesystem::path& badFile) const {
    std::error_code ec;
    if (!std::filesystem::exists(badFile, ec)) {
        return {};
    }
    const auto ts = CurrentCompactTimestamp();
    const auto archivePath = m_paths.dataDir / (L"config.json.corrupt." + std::wstring(ts.begin(), ts.end()));
    MoveFileExW(badFile.c_str(), archivePath.c_str(), MOVEFILE_REPLACE_EXISTING);
    return WideToUtf8(archivePath.wstring());
}

bool ConfigStore::TryReadFile(const std::filesystem::path& file, ConfigDocument& doc) {
    try {
        return TryParseAndValidateFile(file, doc);
    } catch (const std::exception&) {
        return false;
    }
}

ConfigLoadResult ConfigStore::Load() const {
    EnsureDirectories();
    ConfigLoadResult result{};

    // Case 1: Primary config.json exists and is valid.
    if (std::filesystem::exists(m_paths.configFile)) {
        if (TryReadFile(m_paths.configFile, result.config)) {
            result.config.app.portableMode = m_paths.isPortable;
            return result;
        }

        // Primary config.json is corrupted: preserve for diagnostics and roll back to backups.
        result.corruptArchivePath = ArchiveCorruptFile(m_paths.configFile);
        for (size_t i = 1; i <= kMaxBackupSnapshots; ++i) {
            const auto bakPath = GetBackupPath(i);
            if (std::filesystem::exists(bakPath) && TryReadFile(bakPath, result.config)) {
                result.config.app.portableMode = m_paths.isPortable;
                result.recoveredFromBackup = true;
                result.recoveredSource = WideToUtf8(bakPath.wstring());
                result.warningMessage = "Primary config.json was corrupted and automatically restored from snapshot.";
                // Restore clean copy back to config.json immediately
                std::error_code ec;
                std::filesystem::copy_file(bakPath, m_paths.configFile, std::filesystem::copy_options::overwrite_existing, ec);
                return result;
            }
        }

        // No valid backup available -> fall back safely to default config.
        result.config = CreateDefaultConfig(m_paths.isPortable);
        result.createdDefault = true;
        result.warningMessage = "Primary config.json and all backups were invalid; initialized default config.";
        Save(result.config);
        return result;
    }

    // Case 2: Primary config.json missing, check if backup exists (e.g. crash right after rename).
    for (size_t i = 1; i <= kMaxBackupSnapshots; ++i) {
        const auto bakPath = GetBackupPath(i);
        if (std::filesystem::exists(bakPath) && TryReadFile(bakPath, result.config)) {
            result.config.app.portableMode = m_paths.isPortable;
            result.recoveredFromBackup = true;
            result.recoveredSource = WideToUtf8(bakPath.wstring());
            result.warningMessage = "Primary config.json was missing and automatically restored from snapshot.";
            std::error_code ec;
            std::filesystem::copy_file(bakPath, m_paths.configFile, std::filesystem::copy_options::overwrite_existing, ec);
            return result;
        }
    }

    // Case 3: Fresh first launch -> initialize default config (FR-001: never touches user files).
    result.config = CreateDefaultConfig(m_paths.isPortable);
    result.createdDefault = true;
    Save(result.config);
    return result;
}

std::filesystem::path ConfigStore::SnapshotPath(Snapshot slot) const {
    return m_paths.backupDir / (slot == Snapshot::Manual ? L"manual.json" : L"before-restore.json");
}

void ConfigStore::SaveSnapshot(Snapshot slot, const ConfigDocument& doc) const {
    EnsureDirectories();
    WriteBackupAtomically(SnapshotPath(slot), doc);
}

void ConfigStore::ExportBackup(const std::filesystem::path& target, const ConfigDocument& doc) const {
    if (!target.is_absolute() || _wcsicmp(target.extension().c_str(), L".json") != 0 ||
        target.native().find(L'\0') != std::wstring::npos ||
        target.filename().native().find(L':') != std::wstring::npos ||
        std::filesystem::equivalent(target.parent_path(), m_paths.backupDir) ||
        (std::filesystem::equivalent(target.parent_path(), m_paths.dataDir) &&
         _wcsicmp(target.filename().c_str(), m_paths.configFile.filename().c_str()) == 0) ||
        (std::filesystem::exists(target) && std::filesystem::exists(m_paths.configFile) &&
         std::filesystem::equivalent(target, m_paths.configFile))) {
        throw std::invalid_argument("Choose a separate JSON backup file");
    }
    WriteBackupAtomically(target, doc);
}

void ConfigStore::Save(ConfigDocument& doc) const {
    EnsureDirectories();

    doc.schemaVersion = kCurrentSchemaVersion;
    doc.configRevision += 1;
    doc.updatedAtUtc = CurrentUtcIso8601();
    doc.app.portableMode = m_paths.isPortable;

    const nlohmann::json jsonObj = SerializeDocument(doc);
    const std::string serialized = jsonObj.dump(2);

    // Self-check round-trip parse before touching disk
    (void)nlohmann::json::parse(serialized);

    const std::filesystem::path tmpPath = m_paths.dataDir / L"config.json.tmp";
    WriteFileDurable(tmpPath, serialized);

    std::error_code ec;
    if (std::filesystem::exists(m_paths.configFile, ec)) {
        RotateBackupsBeforeReplace();
        const auto bak1 = GetBackupPath(1);
        if (!ReplaceFileW(
                m_paths.configFile.c_str(),
                tmpPath.c_str(),
                bak1.c_str(),
                REPLACEFILE_WRITE_THROUGH | REPLACEFILE_IGNORE_MERGE_ERRORS,
                nullptr,
                nullptr)) {
            // Fallback if volume does not support ReplaceFileW backup semantics
            std::filesystem::copy_file(m_paths.configFile, bak1, std::filesystem::copy_options::overwrite_existing, ec);
            if (!MoveFileExW(tmpPath.c_str(), m_paths.configFile.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                throw std::runtime_error("Atomic config replacement failed.");
            }
        }
    } else {
        if (!MoveFileExW(tmpPath.c_str(), m_paths.configFile.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::runtime_error("Atomic initial config creation failed.");
        }
    }
}

}  // namespace deskmaster::config
