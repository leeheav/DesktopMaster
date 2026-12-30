#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deskmaster::db {

struct VirtualSnapshotRecord {
    std::string snapshotId;
    std::string profileId;
    std::string triggerType;
    std::string summary;
    std::string payloadJson;
    int64_t createdAtUtc = 0;
};

struct PhysicalBatchRecord {
    std::string batchId;
    std::string status;  // PLANNED | EXECUTING | COMPLETED | PAUSED_ON_ERROR | CANCELLED_PARTIAL | INTERRUPTED | UNDONE | PARTIALLY_UNDONE
    int32_t batchSizeLimit = 10;
    int32_t totalItems = 0;
    int32_t succeededItems = 0;
    int32_t skippedItems = 0;
    int32_t failedItems = 0;
    std::string stopReason;
    int64_t createdAtUtc = 0;
    int64_t startedAtUtc = 0;
    int64_t finishedAtUtc = 0;
};

struct PhysicalOpRecord {
    int64_t opId = 0;
    std::string batchId;
    int32_t seqNo = 0;
    int32_t subBatchNo = 1;
    std::string itemId;
    std::string matchedRuleId;
    std::string srcPath;
    std::string dstPath;
    std::string actualDstPath;
    std::string conflictPolicy = "SKIP";  // SKIP | KEEP_BOTH (never OVERWRITE)
    uint64_t srcFileIdHigh = 0;
    uint64_t srcFileIdLow = 0;
    int64_t srcMtimeUtc = 0;
    std::string status = "PENDING";  // PENDING | MOVED | SKIPPED_CONFLICT | SKIPPED_EXCLUDED | SKIPPED_CROSS_VOLUME | SKIPPED_UNAUTHORIZED | FAILED | UNDONE | UNDO_CONFLICT | UNDO_MISSING
    int32_t errorCode = 0;
    std::string errorMessage;
    int64_t executedAtUtc = 0;
    int64_t undoneAtUtc = 0;
};

struct WallpaperCacheRecord {
    std::string cacheKey;
    std::string monitorId;
    std::string filePath;
    int64_t byteSize = 0;
    bool isActiveLock = false;
    int64_t lastUsedAtUtc = 0;
    int64_t createdAtUtc = 0;
};

struct DatabaseOpenResult {
    bool ok = false;
    bool recoveredFromBackup = false;
    std::string corruptArchivePath;
    int32_t interruptedBatchesDetected = 0;
    std::string errorMessage;
};

// SQLite3 (WAL mode, cache_size=-2048) repository with hot-backup corruption recovery
// and persistent physical batch/undo state machine storage.
class Database {
public:
    explicit Database(std::filesystem::path dbPath);
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    [[nodiscard]] DatabaseOpenResult Open();
    void Close() noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;

    // Creates an atomic hot backup via sqlite3_backup API (deskmaster.db.last_good).
    bool CreateHotBackup() const;

    // Virtual snapshots (FR-024, FR-042)
    bool InsertVirtualSnapshot(const VirtualSnapshotRecord& snap) const;
    [[nodiscard]] std::optional<VirtualSnapshotRecord> GetVirtualSnapshot(const std::string& snapshotId) const;
    [[nodiscard]] std::optional<VirtualSnapshotRecord> GetLatestVirtualSnapshot() const;

    // Physical organize batches & sub-operations (FR-050~FR-064)
    bool InsertPhysicalBatch(const PhysicalBatchRecord& batch, std::vector<PhysicalOpRecord>& ops) const;
    bool UpdatePhysicalBatchStatus(
        const std::string& batchId,
        const std::string& status,
        int32_t succeeded,
        int32_t skipped,
        int32_t failed,
        const std::string& stopReason,
        int64_t startedAtUtc,
        int64_t finishedAtUtc) const;
    bool UpdatePhysicalOpResult(const PhysicalOpRecord& op) const;
    [[nodiscard]] std::optional<PhysicalBatchRecord> GetPhysicalBatch(const std::string& batchId) const;
    [[nodiscard]] std::vector<PhysicalBatchRecord> ListPhysicalBatches(int32_t limit = 100) const;
    [[nodiscard]] std::vector<PhysicalOpRecord> GetPhysicalOpsForBatch(const std::string& batchId) const;
    void PruneOldPhysicalBatches(int32_t keepMax = 100) const;
    bool ClearAllPhysicalHistory() const;

    // Wallpaper cache with active-wallpaper deletion lock (FR-106, FR-107)
    bool UpsertWallpaperCache(const WallpaperCacheRecord& rec) const;
    [[nodiscard]] std::optional<WallpaperCacheRecord> FindWallpaperCache(const std::string& cacheKey) const;
    bool MarkActiveWallpaperForMonitor(const std::string& monitorId, const std::string& activeCacheKey) const;
    [[nodiscard]] std::vector<WallpaperCacheRecord> ListWallpaperCache() const;
    // Removes inactive cached files (never deletes is_active_lock=1!) until under maxBytes (or all inactive if clearAllInactive=true).
    int32_t PruneInactiveWallpaperCache(int64_t maxBytes, bool clearAllInactive = false) const;

    // Exposed for custom queries/migrations
    bool ExecuteSql(const std::string& sql) const;

    [[nodiscard]] const std::filesystem::path& GetPath() const noexcept { return m_dbPath; }

private:
    struct Impl;
    std::filesystem::path m_dbPath;
    std::unique_ptr<Impl> m_impl;

    bool InitializeSchemaAndPragmas() const;
    int32_t MarkExecutingBatchesInterrupted() const;
    [[nodiscard]] std::filesystem::path GetLastGoodBackupPath() const;
};

}  // namespace deskmaster::db
