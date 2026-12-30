#include "deskmaster/database.h"

#include <windows.h>
#include <sqlite3.h>

#include <chrono>
#include <mutex>
#include <string>

namespace deskmaster::db {

namespace {

int64_t CurrentEpochSeconds() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string ColText(sqlite3_stmt* stmt, int col) {
    const unsigned char* txt = sqlite3_column_text(stmt, col);
    return (txt != nullptr) ? reinterpret_cast<const char*>(txt) : std::string{};
}

constexpr const char* kSchemaDdl = R"SQL(
CREATE TABLE IF NOT EXISTS schema_meta (
    key         TEXT PRIMARY KEY,
    value       TEXT NOT NULL,
    updated_at  INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS item_refs (
    item_id           TEXT PRIMARY KEY,
    source_type       INTEGER NOT NULL,
    canonical_path    TEXT NOT NULL UNIQUE,
    volume_serial     INTEGER,
    file_id_high      INTEGER,
    file_id_low       INTEGER,
    display_name      TEXT NOT NULL,
    item_kind         INTEGER NOT NULL,
    ext_lower         TEXT DEFAULT '',
    file_size         INTEGER DEFAULT 0,
    mtime_utc         INTEGER DEFAULT 0,
    attributes        INTEGER DEFAULT 0,
    is_missing        INTEGER NOT NULL DEFAULT 0,
    is_broken_lnk     INTEGER NOT NULL DEFAULT 0,
    is_pinned         INTEGER NOT NULL DEFAULT 0,
    is_excluded       INTEGER NOT NULL DEFAULT 0,
    manual_group_id   TEXT,
    assigned_group_id TEXT,
    matched_rule_id   TEXT,
    custom_order      INTEGER NOT NULL DEFAULT 0,
    manual_pos_x      REAL,
    manual_pos_y      REAL,
    updated_at        INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_item_refs_group ON item_refs(assigned_group_id, custom_order);
CREATE INDEX IF NOT EXISTS idx_item_refs_source ON item_refs(source_type, is_missing);

CREATE TABLE IF NOT EXISTS virtual_snapshots (
    snapshot_id   TEXT PRIMARY KEY,
    profile_id    TEXT NOT NULL,
    trigger_type  TEXT NOT NULL,
    summary       TEXT NOT NULL,
    payload_json  TEXT NOT NULL,
    created_at    INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_virtual_snapshots_time ON virtual_snapshots(created_at DESC);

CREATE TABLE IF NOT EXISTS physical_batches (
    batch_id         TEXT PRIMARY KEY,
    status           TEXT NOT NULL,
    batch_size_limit INTEGER NOT NULL DEFAULT 10,
    total_items      INTEGER NOT NULL,
    succeeded_items  INTEGER NOT NULL DEFAULT 0,
    skipped_items    INTEGER NOT NULL DEFAULT 0,
    failed_items     INTEGER NOT NULL DEFAULT 0,
    stop_reason      TEXT DEFAULT '',
    created_at       INTEGER NOT NULL,
    started_at       INTEGER DEFAULT 0,
    finished_at      INTEGER DEFAULT 0
);

CREATE INDEX IF NOT EXISTS idx_physical_batches_time ON physical_batches(created_at DESC);

CREATE TABLE IF NOT EXISTS physical_ops (
    op_id            INTEGER PRIMARY KEY AUTOINCREMENT,
    batch_id         TEXT NOT NULL REFERENCES physical_batches(batch_id) ON DELETE CASCADE,
    seq_no           INTEGER NOT NULL,
    sub_batch_no     INTEGER NOT NULL,
    item_id          TEXT DEFAULT '',
    matched_rule_id  TEXT DEFAULT '',
    src_path         TEXT NOT NULL,
    dst_path         TEXT NOT NULL,
    actual_dst_path  TEXT DEFAULT '',
    conflict_policy  TEXT NOT NULL DEFAULT 'SKIP',
    src_file_id_high INTEGER DEFAULT 0,
    src_file_id_low  INTEGER DEFAULT 0,
    src_mtime_utc    INTEGER DEFAULT 0,
    status           TEXT NOT NULL,
    error_code       INTEGER DEFAULT 0,
    error_message    TEXT DEFAULT '',
    executed_at      INTEGER DEFAULT 0,
    undone_at        INTEGER DEFAULT 0
);

CREATE INDEX IF NOT EXISTS idx_physical_ops_batch ON physical_ops(batch_id, seq_no);

CREATE TABLE IF NOT EXISTS wallpaper_cache (
    cache_key       TEXT PRIMARY KEY,
    monitor_id      TEXT NOT NULL,
    file_path       TEXT NOT NULL UNIQUE,
    byte_size       INTEGER NOT NULL,
    is_active_lock  INTEGER NOT NULL DEFAULT 0,
    last_used_at    INTEGER NOT NULL,
    created_at      INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_wallpaper_cache_lru ON wallpaper_cache(is_active_lock, last_used_at ASC);
)SQL";

}  // namespace

struct Database::Impl {
    mutable std::mutex mutex;
    sqlite3* handle = nullptr;
};

Database::Database(std::filesystem::path dbPath)
    : m_dbPath(std::move(dbPath)), m_impl(std::make_unique<Impl>()) {}

Database::~Database() {
    Close();
}

std::filesystem::path Database::GetLastGoodBackupPath() const {
    auto p = m_dbPath;
    p += L".last_good";
    return p;
}

bool Database::IsOpen() const noexcept {
    return m_impl && m_impl->handle != nullptr;
}

void Database::Close() noexcept {
    if (!m_impl) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle != nullptr) {
        sqlite3_close(m_impl->handle);
        m_impl->handle = nullptr;
    }
}

bool Database::InitializeSchemaAndPragmas() const {
    sqlite3* db = m_impl->handle;
    if (db == nullptr) {
        return false;
    }

    // Strict WAL + bounded 2 MB page cache + strong durability for physical undo logs
    constexpr const char* kPragmas =
        "PRAGMA journal_mode = WAL;"
        "PRAGMA synchronous = FULL;"
        "PRAGMA foreign_keys = ON;"
        "PRAGMA temp_store = MEMORY;"
        "PRAGMA cache_size = -2048;"
        "PRAGMA auto_vacuum = INCREMENTAL;";

    if (sqlite3_exec(db, kPragmas, nullptr, nullptr, nullptr) != SQLITE_OK) {
        return false;
    }

    // Verify database integrity via quick_check(1)
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "PRAGMA quick_check(1);", -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    bool intact = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        intact = (ColText(stmt, 0) == "ok");
    }
    sqlite3_finalize(stmt);
    if (!intact) {
        return false;
    }

    if (sqlite3_exec(db, kSchemaDdl, nullptr, nullptr, nullptr) != SQLITE_OK) {
        return false;
    }

    // Stamp schema version
    sqlite3_stmt* metaStmt = nullptr;
    if (sqlite3_prepare_v2(
            db,
            "INSERT INTO schema_meta(key, value, updated_at) VALUES('schema_version', '1', ?1) "
            "ON CONFLICT(key) DO UPDATE SET value='1', updated_at=?1;",
            -1,
            &metaStmt,
            nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(metaStmt, 1, CurrentEpochSeconds());
        (void)sqlite3_step(metaStmt);
        sqlite3_finalize(metaStmt);
    }
    return true;
}

int32_t Database::MarkExecutingBatchesInterrupted() const {
    sqlite3* db = m_impl->handle;
    if (db == nullptr) {
        return 0;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            db,
            "UPDATE physical_batches SET status = 'INTERRUPTED', "
            "stop_reason = 'process_terminated_during_execution', finished_at = ?1 "
            "WHERE status = 'EXECUTING';",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return 0;
    }
    sqlite3_bind_int64(stmt, 1, CurrentEpochSeconds());
    (void)sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return sqlite3_changes(db);
}

DatabaseOpenResult Database::Open() {
    Close();
    DatabaseOpenResult res{};

    std::error_code ec;
    if (m_dbPath.has_parent_path()) {
        std::filesystem::create_directories(m_dbPath.parent_path(), ec);
    }

    const std::string utf8Path = WideToUtf8(m_dbPath.wstring());
    auto tryOpenCurrent = [&]() -> bool {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (sqlite3_open_v2(utf8Path.c_str(), &m_impl->handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
            if (m_impl->handle != nullptr) {
                sqlite3_close(m_impl->handle);
                m_impl->handle = nullptr;
            }
            return false;
        }
        if (!InitializeSchemaAndPragmas()) {
            sqlite3_close(m_impl->handle);
            m_impl->handle = nullptr;
            return false;
        }
        return true;
    };

    if (!tryOpenCurrent()) {
        // Primary DB corrupted: archive corrupt file (+ wal/shm) for diagnostics and restore from last_good hot backup.
        const std::wstring ts = std::to_wstring(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
        std::filesystem::path corruptPath = m_dbPath;
        corruptPath += L".corrupt." + ts;
        MoveFileExW(m_dbPath.c_str(), corruptPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        res.corruptArchivePath = WideToUtf8(corruptPath.wstring());

        std::filesystem::path walPath = m_dbPath;
        walPath += L"-wal";
        std::filesystem::path shmPath = m_dbPath;
        shmPath += L"-shm";
        std::filesystem::remove(walPath, ec);
        std::filesystem::remove(shmPath, ec);

        const auto backupPath = GetLastGoodBackupPath();
        if (std::filesystem::exists(backupPath, ec)) {
            std::filesystem::copy_file(backupPath, m_dbPath, std::filesystem::copy_options::overwrite_existing, ec);
            if (!ec && tryOpenCurrent()) {
                res.recoveredFromBackup = true;
            }
        }

        if (!IsOpen()) {
            // Backup missing or also invalid -> initialize clean empty database so app remains launchable.
            std::filesystem::remove(m_dbPath, ec);
            if (!tryOpenCurrent()) {
                res.errorMessage = "Failed to initialize SQLite database.";
                return res;
            }
        }
    }

    // FR-057: Never auto-resume interrupted physical batches; mark them INTERRUPTED for user inspection/undo.
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        res.interruptedBatchesDetected = MarkExecutingBatchesInterrupted();
    }

    if (!std::filesystem::exists(GetLastGoodBackupPath(), ec)) {
        (void)CreateHotBackup();
    }

    res.ok = true;
    return res;
}

bool Database::CreateHotBackup() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }

    std::filesystem::path tmpBak = GetLastGoodBackupPath();
    tmpBak += L".tmp";
    const std::string utf8Tmp = WideToUtf8(tmpBak.wstring());

    sqlite3* dstDb = nullptr;
    if (sqlite3_open_v2(utf8Tmp.c_str(), &dstDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        if (dstDb != nullptr) {
            sqlite3_close(dstDb);
        }
        return false;
    }

    sqlite3_backup* backup = sqlite3_backup_init(dstDb, "main", m_impl->handle, "main");
    bool ok = false;
    if (backup != nullptr) {
        const int stepRc = sqlite3_backup_step(backup, -1);
        const int finRc = sqlite3_backup_finish(backup);
        ok = (stepRc == SQLITE_DONE && finRc == SQLITE_OK);
    }
    sqlite3_close(dstDb);

    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(tmpBak, ec);
        return false;
    }
    return MoveFileExW(tmpBak.c_str(), GetLastGoodBackupPath().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

bool Database::InsertVirtualSnapshot(const VirtualSnapshotRecord& snap) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "INSERT INTO virtual_snapshots(snapshot_id, profile_id, trigger_type, summary, payload_json, created_at) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6);",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, snap.snapshotId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, snap.profileId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, snap.triggerType.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, snap.summary.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, snap.payloadJson.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 6, snap.createdAtUtc > 0 ? snap.createdAtUtc : CurrentEpochSeconds());
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::optional<VirtualSnapshotRecord> Database::GetVirtualSnapshot(const std::string& snapshotId) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return std::nullopt;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT snapshot_id, profile_id, trigger_type, summary, payload_json, created_at "
            "FROM virtual_snapshots WHERE snapshot_id = ?1;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, snapshotId.c_str(), -1, SQLITE_TRANSIENT);
    std::optional<VirtualSnapshotRecord> out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out = VirtualSnapshotRecord{
            .snapshotId = ColText(stmt, 0),
            .profileId = ColText(stmt, 1),
            .triggerType = ColText(stmt, 2),
            .summary = ColText(stmt, 3),
            .payloadJson = ColText(stmt, 4),
            .createdAtUtc = sqlite3_column_int64(stmt, 5),
        };
    }
    sqlite3_finalize(stmt);
    return out;
}

std::optional<VirtualSnapshotRecord> Database::GetLatestVirtualSnapshot() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return std::nullopt;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT snapshot_id, profile_id, trigger_type, summary, payload_json, created_at "
            "FROM virtual_snapshots ORDER BY created_at DESC, rowid DESC LIMIT 1;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    std::optional<VirtualSnapshotRecord> out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out = VirtualSnapshotRecord{
            .snapshotId = ColText(stmt, 0),
            .profileId = ColText(stmt, 1),
            .triggerType = ColText(stmt, 2),
            .summary = ColText(stmt, 3),
            .payloadJson = ColText(stmt, 4),
            .createdAtUtc = sqlite3_column_int64(stmt, 5),
        };
    }
    sqlite3_finalize(stmt);
    return out;
}

bool Database::InsertPhysicalBatch(const PhysicalBatchRecord& batch, std::vector<PhysicalOpRecord>& ops) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }

    if (sqlite3_exec(m_impl->handle, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return false;
    }

    auto rollback = [&] { sqlite3_exec(m_impl->handle, "ROLLBACK;", nullptr, nullptr, nullptr); };

    sqlite3_stmt* bStmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "INSERT INTO physical_batches(batch_id, status, batch_size_limit, total_items, succeeded_items, "
            "skipped_items, failed_items, stop_reason, created_at, started_at, finished_at) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11);",
            -1,
            &bStmt,
            nullptr) != SQLITE_OK) {
        rollback();
        return false;
    }

    sqlite3_bind_text(bStmt, 1, batch.batchId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(bStmt, 2, batch.status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(bStmt, 3, batch.batchSizeLimit);
    sqlite3_bind_int(bStmt, 4, batch.totalItems);
    sqlite3_bind_int(bStmt, 5, batch.succeededItems);
    sqlite3_bind_int(bStmt, 6, batch.skippedItems);
    sqlite3_bind_int(bStmt, 7, batch.failedItems);
    sqlite3_bind_text(bStmt, 8, batch.stopReason.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(bStmt, 9, batch.createdAtUtc > 0 ? batch.createdAtUtc : CurrentEpochSeconds());
    sqlite3_bind_int64(bStmt, 10, batch.startedAtUtc);
    sqlite3_bind_int64(bStmt, 11, batch.finishedAtUtc);
    const bool batchOk = (sqlite3_step(bStmt) == SQLITE_DONE);
    sqlite3_finalize(bStmt);
    if (!batchOk) {
        rollback();
        return false;
    }

    sqlite3_stmt* oStmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "INSERT INTO physical_ops(batch_id, seq_no, sub_batch_no, item_id, matched_rule_id, "
            "src_path, dst_path, actual_dst_path, conflict_policy, src_file_id_high, src_file_id_low, "
            "src_mtime_utc, status, error_code, error_message, executed_at, undone_at) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17);",
            -1,
            &oStmt,
            nullptr) != SQLITE_OK) {
        rollback();
        return false;
    }

    for (auto& op : ops) {
        sqlite3_reset(oStmt);
        sqlite3_bind_text(oStmt, 1, batch.batchId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(oStmt, 2, op.seqNo);
        sqlite3_bind_int(oStmt, 3, op.subBatchNo);
        sqlite3_bind_text(oStmt, 4, op.itemId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(oStmt, 5, op.matchedRuleId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(oStmt, 6, op.srcPath.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(oStmt, 7, op.dstPath.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(oStmt, 8, op.actualDstPath.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(oStmt, 9, op.conflictPolicy.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(oStmt, 10, static_cast<int64_t>(op.srcFileIdHigh));
        sqlite3_bind_int64(oStmt, 11, static_cast<int64_t>(op.srcFileIdLow));
        sqlite3_bind_int64(oStmt, 12, op.srcMtimeUtc);
        sqlite3_bind_text(oStmt, 13, op.status.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(oStmt, 14, op.errorCode);
        sqlite3_bind_text(oStmt, 15, op.errorMessage.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(oStmt, 16, op.executedAtUtc);
        sqlite3_bind_int64(oStmt, 17, op.undoneAtUtc);
        if (sqlite3_step(oStmt) != SQLITE_DONE) {
            sqlite3_finalize(oStmt);
            rollback();
            return false;
        }
        op.opId = sqlite3_last_insert_rowid(m_impl->handle);
        op.batchId = batch.batchId;
    }
    sqlite3_finalize(oStmt);

    return sqlite3_exec(m_impl->handle, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool Database::UpdatePhysicalBatchStatus(
    const std::string& batchId,
    const std::string& status,
    int32_t succeeded,
    int32_t skipped,
    int32_t failed,
    const std::string& stopReason,
    int64_t startedAtUtc,
    int64_t finishedAtUtc) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "UPDATE physical_batches SET status=?1, succeeded_items=?2, skipped_items=?3, failed_items=?4, "
            "stop_reason=?5, started_at=CASE WHEN ?6 > 0 THEN ?6 ELSE started_at END, "
            "finished_at=CASE WHEN ?7 > 0 THEN ?7 ELSE finished_at END WHERE batch_id=?8;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, succeeded);
    sqlite3_bind_int(stmt, 3, skipped);
    sqlite3_bind_int(stmt, 4, failed);
    sqlite3_bind_text(stmt, 5, stopReason.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 6, startedAtUtc);
    sqlite3_bind_int64(stmt, 7, finishedAtUtc);
    sqlite3_bind_text(stmt, 8, batchId.c_str(), -1, SQLITE_TRANSIENT);
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

bool Database::UpdatePhysicalOpResult(const PhysicalOpRecord& op) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "UPDATE physical_ops SET actual_dst_path=?1, conflict_policy=?2, src_file_id_high=?3, "
            "src_file_id_low=?4, src_mtime_utc=?5, status=?6, error_code=?7, error_message=?8, "
            "executed_at=?9, undone_at=?10 WHERE op_id=?11;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, op.actualDstPath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, op.conflictPolicy.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, static_cast<int64_t>(op.srcFileIdHigh));
    sqlite3_bind_int64(stmt, 4, static_cast<int64_t>(op.srcFileIdLow));
    sqlite3_bind_int64(stmt, 5, op.srcMtimeUtc);
    sqlite3_bind_text(stmt, 6, op.status.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 7, op.errorCode);
    sqlite3_bind_text(stmt, 8, op.errorMessage.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 9, op.executedAtUtc);
    sqlite3_bind_int64(stmt, 10, op.undoneAtUtc);
    sqlite3_bind_int64(stmt, 11, op.opId);
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::optional<PhysicalBatchRecord> Database::GetPhysicalBatch(const std::string& batchId) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return std::nullopt;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT batch_id, status, batch_size_limit, total_items, succeeded_items, skipped_items, "
            "failed_items, stop_reason, created_at, started_at, finished_at "
            "FROM physical_batches WHERE batch_id=?1;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, batchId.c_str(), -1, SQLITE_TRANSIENT);
    std::optional<PhysicalBatchRecord> out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out = PhysicalBatchRecord{
            .batchId = ColText(stmt, 0),
            .status = ColText(stmt, 1),
            .batchSizeLimit = sqlite3_column_int(stmt, 2),
            .totalItems = sqlite3_column_int(stmt, 3),
            .succeededItems = sqlite3_column_int(stmt, 4),
            .skippedItems = sqlite3_column_int(stmt, 5),
            .failedItems = sqlite3_column_int(stmt, 6),
            .stopReason = ColText(stmt, 7),
            .createdAtUtc = sqlite3_column_int64(stmt, 8),
            .startedAtUtc = sqlite3_column_int64(stmt, 9),
            .finishedAtUtc = sqlite3_column_int64(stmt, 10),
        };
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<PhysicalBatchRecord> Database::ListPhysicalBatches(int32_t limit) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::vector<PhysicalBatchRecord> out;
    if (m_impl->handle == nullptr) {
        return out;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT batch_id, status, batch_size_limit, total_items, succeeded_items, skipped_items, "
            "failed_items, stop_reason, created_at, started_at, finished_at "
            "FROM physical_batches ORDER BY created_at DESC, rowid DESC LIMIT ?1;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return out;
    }
    sqlite3_bind_int(stmt, 1, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(PhysicalBatchRecord{
            .batchId = ColText(stmt, 0),
            .status = ColText(stmt, 1),
            .batchSizeLimit = sqlite3_column_int(stmt, 2),
            .totalItems = sqlite3_column_int(stmt, 3),
            .succeededItems = sqlite3_column_int(stmt, 4),
            .skippedItems = sqlite3_column_int(stmt, 5),
            .failedItems = sqlite3_column_int(stmt, 6),
            .stopReason = ColText(stmt, 7),
            .createdAtUtc = sqlite3_column_int64(stmt, 8),
            .startedAtUtc = sqlite3_column_int64(stmt, 9),
            .finishedAtUtc = sqlite3_column_int64(stmt, 10),
        });
    }
    sqlite3_finalize(stmt);
    return out;
}

std::vector<PhysicalOpRecord> Database::GetPhysicalOpsForBatch(const std::string& batchId) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::vector<PhysicalOpRecord> out;
    if (m_impl->handle == nullptr) {
        return out;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT op_id, batch_id, seq_no, sub_batch_no, item_id, matched_rule_id, src_path, dst_path, "
            "actual_dst_path, conflict_policy, src_file_id_high, src_file_id_low, src_mtime_utc, "
            "status, error_code, error_message, executed_at, undone_at "
            "FROM physical_ops WHERE batch_id=?1 ORDER BY seq_no ASC;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return out;
    }
    sqlite3_bind_text(stmt, 1, batchId.c_str(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(PhysicalOpRecord{
            .opId = sqlite3_column_int64(stmt, 0),
            .batchId = ColText(stmt, 1),
            .seqNo = sqlite3_column_int(stmt, 2),
            .subBatchNo = sqlite3_column_int(stmt, 3),
            .itemId = ColText(stmt, 4),
            .matchedRuleId = ColText(stmt, 5),
            .srcPath = ColText(stmt, 6),
            .dstPath = ColText(stmt, 7),
            .actualDstPath = ColText(stmt, 8),
            .conflictPolicy = ColText(stmt, 9),
            .srcFileIdHigh = static_cast<uint64_t>(sqlite3_column_int64(stmt, 10)),
            .srcFileIdLow = static_cast<uint64_t>(sqlite3_column_int64(stmt, 11)),
            .srcMtimeUtc = sqlite3_column_int64(stmt, 12),
            .status = ColText(stmt, 13),
            .errorCode = sqlite3_column_int(stmt, 14),
            .errorMessage = ColText(stmt, 15),
            .executedAtUtc = sqlite3_column_int64(stmt, 16),
            .undoneAtUtc = sqlite3_column_int64(stmt, 17),
        });
    }
    sqlite3_finalize(stmt);
    return out;
}

void Database::PruneOldPhysicalBatches(int32_t keepMax) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr || keepMax <= 0) {
        return;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "DELETE FROM physical_batches WHERE batch_id NOT IN "
            "(SELECT batch_id FROM physical_batches ORDER BY created_at DESC, rowid DESC LIMIT ?1);",
            -1,
            &stmt,
            nullptr) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, keepMax);
        (void)sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
}

bool Database::ClearAllPhysicalHistory() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }
    return sqlite3_exec(m_impl->handle, "DELETE FROM physical_batches;", nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool Database::UpsertWallpaperCache(const WallpaperCacheRecord& rec) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }
    const int64_t now = CurrentEpochSeconds();
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "INSERT INTO wallpaper_cache(cache_key, monitor_id, file_path, byte_size, is_active_lock, last_used_at, created_at) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7) "
            "ON CONFLICT(cache_key) DO UPDATE SET monitor_id=?2, file_path=?3, byte_size=?4, "
            "is_active_lock=MAX(is_active_lock, ?5), last_used_at=?6;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt, 1, rec.cacheKey.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, rec.monitorId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, rec.filePath.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 4, rec.byteSize);
    sqlite3_bind_int(stmt, 5, rec.isActiveLock ? 1 : 0);
    sqlite3_bind_int64(stmt, 6, rec.lastUsedAtUtc > 0 ? rec.lastUsedAtUtc : now);
    sqlite3_bind_int64(stmt, 7, rec.createdAtUtc > 0 ? rec.createdAtUtc : now);
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_finalize(stmt);
    return ok;
}

std::optional<WallpaperCacheRecord> Database::FindWallpaperCache(const std::string& cacheKey) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return std::nullopt;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT cache_key, monitor_id, file_path, byte_size, is_active_lock, last_used_at, created_at "
            "FROM wallpaper_cache WHERE cache_key=?1;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(stmt, 1, cacheKey.c_str(), -1, SQLITE_TRANSIENT);
    std::optional<WallpaperCacheRecord> out;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out = WallpaperCacheRecord{
            .cacheKey = ColText(stmt, 0),
            .monitorId = ColText(stmt, 1),
            .filePath = ColText(stmt, 2),
            .byteSize = sqlite3_column_int64(stmt, 3),
            .isActiveLock = sqlite3_column_int(stmt, 4) != 0,
            .lastUsedAtUtc = sqlite3_column_int64(stmt, 5),
            .createdAtUtc = sqlite3_column_int64(stmt, 6),
        };
    }
    sqlite3_finalize(stmt);

    if (out.has_value()) {
        sqlite3_stmt* touchStmt = nullptr;
        if (sqlite3_prepare_v2(
                m_impl->handle,
                "UPDATE wallpaper_cache SET last_used_at=?1 WHERE cache_key=?2;",
                -1,
                &touchStmt,
                nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(touchStmt, 1, CurrentEpochSeconds());
            sqlite3_bind_text(touchStmt, 2, cacheKey.c_str(), -1, SQLITE_TRANSIENT);
            (void)sqlite3_step(touchStmt);
            sqlite3_finalize(touchStmt);
        }
    }
    return out;
}

bool Database::MarkActiveWallpaperForMonitor(const std::string& monitorId, const std::string& activeCacheKey) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }
    if (sqlite3_exec(m_impl->handle, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_stmt* s1 = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "UPDATE wallpaper_cache SET is_active_lock=0 WHERE monitor_id=?1;",
            -1,
            &s1,
            nullptr) == SQLITE_OK) {
        sqlite3_bind_text(s1, 1, monitorId.c_str(), -1, SQLITE_TRANSIENT);
        (void)sqlite3_step(s1);
        sqlite3_finalize(s1);
    }
    if (!activeCacheKey.empty()) {
        sqlite3_stmt* s2 = nullptr;
        if (sqlite3_prepare_v2(
                m_impl->handle,
                "UPDATE wallpaper_cache SET is_active_lock=1, last_used_at=?1 WHERE cache_key=?2;",
                -1,
                &s2,
                nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(s2, 1, CurrentEpochSeconds());
            sqlite3_bind_text(s2, 2, activeCacheKey.c_str(), -1, SQLITE_TRANSIENT);
            (void)sqlite3_step(s2);
            sqlite3_finalize(s2);
        }
    }
    return sqlite3_exec(m_impl->handle, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK;
}

std::vector<WallpaperCacheRecord> Database::ListWallpaperCache() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    std::vector<WallpaperCacheRecord> out;
    if (m_impl->handle == nullptr) {
        return out;
    }
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT cache_key, monitor_id, file_path, byte_size, is_active_lock, last_used_at, created_at "
            "FROM wallpaper_cache ORDER BY is_active_lock DESC, last_used_at DESC;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return out;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        out.push_back(WallpaperCacheRecord{
            .cacheKey = ColText(stmt, 0),
            .monitorId = ColText(stmt, 1),
            .filePath = ColText(stmt, 2),
            .byteSize = sqlite3_column_int64(stmt, 3),
            .isActiveLock = sqlite3_column_int(stmt, 4) != 0,
            .lastUsedAtUtc = sqlite3_column_int64(stmt, 5),
            .createdAtUtc = sqlite3_column_int64(stmt, 6),
        });
    }
    sqlite3_finalize(stmt);
    return out;
}

int32_t Database::PruneInactiveWallpaperCache(int64_t maxBytes, bool clearAllInactive) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return 0;
    }

    int64_t totalBytes = 0;
    std::vector<WallpaperCacheRecord> inactive;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(
            m_impl->handle,
            "SELECT cache_key, monitor_id, file_path, byte_size, is_active_lock, last_used_at, created_at "
            "FROM wallpaper_cache ORDER BY last_used_at ASC;",
            -1,
            &stmt,
            nullptr) != SQLITE_OK) {
        return 0;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        WallpaperCacheRecord rec{
            .cacheKey = ColText(stmt, 0),
            .monitorId = ColText(stmt, 1),
            .filePath = ColText(stmt, 2),
            .byteSize = sqlite3_column_int64(stmt, 3),
            .isActiveLock = sqlite3_column_int(stmt, 4) != 0,
            .lastUsedAtUtc = sqlite3_column_int64(stmt, 5),
            .createdAtUtc = sqlite3_column_int64(stmt, 6),
        };
        totalBytes += rec.byteSize;
        // FR-106: Strictly protect active wallpapers (is_active_lock=1) from ever being pruned!
        if (!rec.isActiveLock) {
            inactive.push_back(std::move(rec));
        }
    }
    sqlite3_finalize(stmt);

    int32_t removed = 0;
    for (const auto& rec : inactive) {
        if (!clearAllInactive && totalBytes <= maxBytes) {
            break;
        }
        // Convert UTF-8 path to wide path for safe Unicode removal
        const int wlen = MultiByteToWideChar(CP_UTF8, 0, rec.filePath.data(), static_cast<int>(rec.filePath.size()), nullptr, 0);
        if (wlen > 0) {
            std::wstring wp(static_cast<size_t>(wlen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, rec.filePath.data(), static_cast<int>(rec.filePath.size()), wp.data(), wlen);
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(wp), ec);
        }

        sqlite3_stmt* delStmt = nullptr;
        if (sqlite3_prepare_v2(
                m_impl->handle,
                "DELETE FROM wallpaper_cache WHERE cache_key=?1 AND is_active_lock=0;",
                -1,
                &delStmt,
                nullptr) == SQLITE_OK) {
            sqlite3_bind_text(delStmt, 1, rec.cacheKey.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(delStmt) == SQLITE_DONE) {
                totalBytes -= rec.byteSize;
                ++removed;
            }
            sqlite3_finalize(delStmt);
        }
    }
    return removed;
}

bool Database::ExecuteSql(const std::string& sql) const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->handle == nullptr) {
        return false;
    }
    return sqlite3_exec(m_impl->handle, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK;
}

}  // namespace deskmaster::db
