#pragma once

#include "deskmaster/config_store.h"
#include "deskmaster/database.h"
#include "deskmaster/desktop_model.h"
#include "deskmaster/rule_engine.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace deskmaster::organizer {

inline constexpr int32_t kMaxPhysicalSubBatchSize = 10;

// ---- Virtual Organize (default, zero real file changes) ----

struct VirtualOrganizeItemPlan {
    std::string itemId;
    std::string displayName;
    std::string fromGroupId;
    std::string toGroupId;
    std::string matchedRuleId;
    std::string matchedRuleName;
    bool willChange = false;
};

struct VirtualOrganizePlan {
    std::string planId;
    std::vector<VirtualOrganizeItemPlan> items;
    size_t changedCount = 0;
};

[[nodiscard]] VirtualOrganizePlan BuildVirtualOrganizePlan(
    const model::DesktopWorkspaceModel& model,
    const rules::CompiledRuleEngine& engine);

// Saves pre-organize snapshot into SQLite virtual_snapshots and applies virtual group changes.
[[nodiscard]] std::string ApplyVirtualOrganizePlan(
    model::DesktopWorkspaceModel& model,
    const db::Database& db,
    const std::string& activeProfileId,
    const VirtualOrganizePlan& plan);

[[nodiscard]] bool UndoVirtualOrganize(
    model::DesktopWorkspaceModel& model,
    const db::Database& db,
    const std::string& snapshotId);

// ---- Physical Organize (explicit confirmation, same-volume, <=10/batch, undoable) ----

struct PhysicalPlanPreviewItem {
    int64_t opId = 0;
    int32_t seqNo = 0;
    int32_t subBatchNo = 1;
    std::string itemId;
    std::string displayName;
    std::string srcPath;
    std::string dstPath;
    std::string matchedRuleName;
    std::string status;  // PENDING | SKIPPED_CONFLICT | SKIPPED_CROSS_VOLUME | SKIPPED_UNAUTHORIZED | SKIPPED_EXCLUDED
    bool hasConflict = false;
    std::string conflictPolicy = "SKIP";  // SKIP | KEEP_BOTH
    std::string reason;
};

struct PhysicalOrganizePlan {
    std::string batchId;
    std::string confirmToken;
    std::vector<PhysicalPlanPreviewItem> items;
    int32_t executableCount = 0;
    int32_t conflictCount = 0;
    int32_t skippedCount = 0;
};

struct PhysicalProgressEvent {
    std::string batchId;
    int32_t subBatchNo = 1;
    int32_t processed = 0;
    int32_t total = 0;
    std::string lastSrcPath;
    std::string lastStatus;
};

struct PhysicalExecutionResult {
    std::string batchId;
    std::string finalStatus;  // COMPLETED | PAUSED_ON_ERROR | CANCELLED_PARTIAL | REJECTED
    int32_t succeeded = 0;
    int32_t skipped = 0;
    int32_t failed = 0;
    std::string stopReason;
};

[[nodiscard]] PhysicalOrganizePlan BuildPhysicalOrganizePlan(
    const std::vector<const model::DesktopItem*>& items,
    const rules::CompiledRuleEngine& engine,
    const std::vector<config::ManagedDirectoryConfig>& managedDirs,
    const db::Database& db,
    const std::unordered_set<std::string>& keepBothItemIds = {});

[[nodiscard]] PhysicalExecutionResult ExecutePhysicalBatch(
    const db::Database& db,
    const std::string& batchId,
    const std::string& confirmToken,
    const std::string& expectedConfirmToken,
    const std::unordered_set<int64_t>& excludedOpIds = {},
    const std::atomic<bool>* cancelFlag = nullptr,
    const std::function<void(const PhysicalProgressEvent&)>& onProgress = nullptr);

// ---- Cross-Restart Physical Undo (re-verifies live disk state before moving) ----

struct PhysicalUndoItemPreview {
    int64_t opId = 0;
    std::string srcPath;        // Original location to restore back to
    std::string currentPath;    // actual_dst_path where file was moved
    std::string undoStatus;     // UNDO_READY | UNDO_CONFLICT | UNDO_MISSING | ALREADY_UNDONE
    bool externallyModifiedWarning = false;
    std::string detail;
};

struct PhysicalUndoPlan {
    std::string batchId;
    std::string confirmToken;
    std::vector<PhysicalUndoItemPreview> items;
    int32_t readyCount = 0;
    int32_t conflictCount = 0;
    int32_t missingCount = 0;
};

struct PhysicalUndoResult {
    std::string batchId;
    std::string finalBatchStatus;  // UNDONE | PARTIALLY_UNDONE | REJECTED
    int32_t restored = 0;
    int32_t conflicts = 0;
    int32_t missing = 0;
    int32_t failed = 0;
};

[[nodiscard]] PhysicalUndoPlan BuildPhysicalUndoPlan(const db::Database& db, const std::string& batchId);

[[nodiscard]] PhysicalUndoResult ExecutePhysicalUndo(
    const db::Database& db,
    const std::string& batchId,
    const std::string& confirmToken,
    const std::string& expectedConfirmToken,
    const std::unordered_set<int64_t>& selectedOpIds = {});

}  // namespace deskmaster::organizer
