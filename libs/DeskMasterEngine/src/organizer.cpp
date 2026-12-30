#include "deskmaster/organizer.h"

#include <windows.h>
#include <wil/resource.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <sstream>
#include <unordered_map>

namespace deskmaster::organizer {

namespace {

std::atomic<uint64_t> g_idSeq{1};

int64_t CurrentEpochSeconds() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string MakeUniqueId(const char* prefix) {
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const uint64_t seq = g_idSeq.fetch_add(1);
    return std::string(prefix) + "-" + std::to_string(nowMs) + "-" + std::to_string(seq);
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

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

bool IsPathWithinRoot(const std::filesystem::path& path, const std::filesystem::path& root) {
    std::error_code ec;
    const auto normP = std::filesystem::weakly_canonical(path, ec);
    const auto normR = std::filesystem::weakly_canonical(root, ec);
    if (ec) {
        return false;
    }
    const std::wstring pStr = ToLower(normP.wstring());
    const std::wstring rStr = ToLower(normR.wstring());
    if (pStr.size() < rStr.size() || pStr.compare(0, rStr.size(), rStr) != 0) {
        return false;
    }
    return pStr.size() == rStr.size() || pStr[rStr.size()] == L'\\' || (!rStr.empty() && rStr.back() == L'\\');
}

bool IsWithinAuthorizedManagedDirs(
    const std::filesystem::path& path,
    const std::vector<config::ManagedDirectoryConfig>& managedDirs) {
    for (const auto& dir : managedDirs) {
        if (!dir.allowPhysicalMove || dir.path.empty()) {
            continue;
        }
        if (IsPathWithinRoot(path, std::filesystem::path(Utf8ToWide(dir.path)))) {
            return true;
        }
    }
    return false;
}

std::wstring GetVolumeRootLower(const std::filesystem::path& p) {
    // Walk up until an existing ancestor is found so GetVolumePathNameW succeeds for not-yet-created target dirs
    std::error_code ec;
    std::filesystem::path probe = p;
    while (!probe.empty() && !std::filesystem::exists(probe, ec)) {
        const auto parent = probe.parent_path();
        if (parent == probe) {
            break;
        }
        probe = parent;
    }
    wchar_t volBuf[MAX_PATH]{};
    if (!probe.empty() && GetVolumePathNameW(probe.c_str(), volBuf, static_cast<DWORD>(std::size(volBuf)))) {
        return ToLower(volBuf);
    }
    // Fallback to drive root (e.g. "c:\")
    return ToLower(p.root_path().wstring());
}

bool IsDangerousPhysicalExtension(const std::wstring& extLower) {
    static const std::unordered_set<std::wstring> kBlocked = {
        L".exe", L".msi", L".msix", L".bat", L".cmd", L".ps1", L".vbs", L".js", L".jse", L".scr", L".com", L".lnk", L".url",
    };
    return kBlocked.count(extLower) > 0;
}

std::filesystem::path GenerateKeepBothPath(const std::filesystem::path& desiredDst) {
    std::error_code ec;
    if (!std::filesystem::exists(desiredDst, ec)) {
        return desiredDst;
    }
    const auto parent = desiredDst.parent_path();
    const auto stem = desiredDst.stem().wstring();
    const auto ext = desiredDst.extension().wstring();
    for (int i = 1; i <= 9999; ++i) {
        const auto candidate = parent / (stem + L" (" + std::to_wstring(i) + L")" + ext);
        if (!std::filesystem::exists(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

bool QueryFileIdentityAndMtime(const std::filesystem::path& path, uint64_t& idHigh, uint64_t& idLow, int64_t& mtimeUtc) {
    idHigh = 0;
    idLow = 0;
    mtimeUtc = 0;
    wil::unique_hfile h(CreateFileW(
        path.c_str(),
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!h) {
        return false;
    }
    FILE_ID_INFO idInfo{};
    if (GetFileInformationByHandleEx(h.get(), FileIdInfo, &idInfo, sizeof(idInfo))) {
        std::memcpy(&idLow, idInfo.FileId.Identifier, 8);
        std::memcpy(&idHigh, idInfo.FileId.Identifier + 8, 8);
    }
    FILE_BASIC_INFO basicInfo{};
    if (GetFileInformationByHandleEx(h.get(), FileBasicInfo, &basicInfo, sizeof(basicInfo))) {
        mtimeUtc = basicInfo.LastWriteTime.QuadPart;
    }
    return true;
}

std::wstring DefaultGroupTitleForId(const std::string& groupId) {
    static const std::unordered_map<std::string, std::wstring> kTitles = {
        {"grp-apps", L"应用与系统"},
        {"grp-folders", L"文件夹"},
        {"grp-docs", L"文档"},
        {"grp-images", L"图片"},
        {"grp-audio", L"音频"},
        {"grp-video", L"视频"},
        {"grp-archives", L"压缩包"},
        {"grp-installers", L"安装包与脚本"},
        {"grp-files", L"其他文件"},
    };
    auto it = kTitles.find(groupId);
    return (it != kTitles.end()) ? it->second : Utf8ToWide(groupId);
}

}  // namespace

VirtualOrganizePlan BuildVirtualOrganizePlan(
    const model::DesktopWorkspaceModel& model,
    const rules::CompiledRuleEngine& engine) {
    VirtualOrganizePlan plan{};
    plan.planId = MakeUniqueId("vplan");

    const auto items = model.GetAllNonPortalItems();
    const auto decisions = engine.EvaluateBatch(items);

    plan.items.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        const auto* item = items[i];
        const auto& dec = decisions[i];
        if (item == nullptr) {
            continue;
        }
        const bool willChange = !dec.targetGroupId.empty() && (dec.targetGroupId != item->assignedGroupId);
        if (willChange) {
            ++plan.changedCount;
        }
        plan.items.push_back(VirtualOrganizeItemPlan{
            .itemId = item->itemId,
            .displayName = WideToUtf8(item->displayName),
            .fromGroupId = item->assignedGroupId,
            .toGroupId = dec.targetGroupId,
            .matchedRuleId = dec.matchedRuleId,
            .matchedRuleName = dec.matchedRuleName,
            .willChange = willChange,
        });
    }
    return plan;
}

std::string ApplyVirtualOrganizePlan(
    model::DesktopWorkspaceModel& model,
    const db::Database& db,
    const std::string& activeProfileId,
    const VirtualOrganizePlan& plan) {
    // Capture pre-organize snapshot (never modifies real files)
    nlohmann::json snapItems = nlohmann::json::array();
    for (const auto* item : model.GetAllNonPortalItems()) {
        snapItems.push_back({
            {"itemId", item->itemId},
            {"assignedGroupId", item->assignedGroupId},
            {"customOrder", item->customOrder},
        });
    }

    const std::string snapshotId = MakeUniqueId("vsnap");
    if (db.IsOpen()) {
        db::VirtualSnapshotRecord rec{};
        rec.snapshotId = snapshotId;
        rec.profileId = activeProfileId;
        rec.triggerType = "VIRTUAL_ORGANIZE";
        rec.summary = "虚拟整理前快照 (" + std::to_string(plan.changedCount) + " 项变更)";
        rec.payloadJson = nlohmann::json{{"items", std::move(snapItems)}}.dump();
        rec.createdAtUtc = CurrentEpochSeconds();
        (void)db.InsertVirtualSnapshot(rec);
    }

    // Apply virtual reassignments (pinned/excluded/manual already preserved by CompiledRuleEngine)
    for (const auto& entry : plan.items) {
        if (!entry.willChange || entry.toGroupId.empty()) {
            continue;
        }
        (void)model.EnsureVirtualGroupWithId(entry.toGroupId, DefaultGroupTitleForId(entry.toGroupId));
        (void)model.SetItemAutoGroup(entry.itemId, entry.toGroupId);
    }
    return snapshotId;
}

bool UndoVirtualOrganize(
    model::DesktopWorkspaceModel& model,
    const db::Database& db,
    const std::string& snapshotId) {
    auto snapOpt = snapshotId.empty() ? db.GetLatestVirtualSnapshot() : db.GetVirtualSnapshot(snapshotId);
    if (!snapOpt.has_value()) {
        return false;
    }

    try {
        const auto root = nlohmann::json::parse(snapOpt->payloadJson);
        if (!root.contains("items") || !root["items"].is_array()) {
            return false;
        }
        for (const auto& entry : root["items"]) {
            const std::string itemId = entry.value("itemId", std::string{});
            const std::string groupId = entry.value("assignedGroupId", std::string{});
            const int32_t order = entry.value("customOrder", -1);
            if (!itemId.empty() && !groupId.empty()) {
                (void)model.EnsureVirtualGroupWithId(groupId, DefaultGroupTitleForId(groupId));
                (void)model.SetItemAutoGroup(itemId, groupId, order);
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

PhysicalOrganizePlan BuildPhysicalOrganizePlan(
    const std::vector<const model::DesktopItem*>& items,
    const rules::CompiledRuleEngine& engine,
    const std::vector<config::ManagedDirectoryConfig>& managedDirs,
    const db::Database& db,
    const std::unordered_set<std::string>& keepBothItemIds) {
    PhysicalOrganizePlan plan{};
    plan.batchId = MakeUniqueId("pbatch");
    plan.confirmToken = MakeUniqueId("confirm");

    const auto decisions = engine.EvaluateBatch(items);
    std::vector<db::PhysicalOpRecord> dbOps;

    int32_t seqNo = 0;
    int32_t execIdx = 0;
    std::error_code ec;

    for (size_t i = 0; i < items.size(); ++i) {
        const auto* item = items[i];
        const auto& dec = decisions[i];
        if (item == nullptr) {
            continue;
        }

        // Strict eligibility gate: only regular files with physicalMovable=true & rule allowPhysicalMove=true
        if (!dec.allowPhysicalMove || dec.physicalTargetDir.empty()) {
            continue;
        }
        if (!item->physicalMovable || item->kind != model::ItemKind::File ||
            item->isCloudPlaceholder || item->isReparsePoint ||
            item->isPinned || item->isExcluded ||
            IsDangerousPhysicalExtension(item->extLower)) {
            continue;
        }

        const std::filesystem::path srcPath(item->canonicalPath);
        const std::filesystem::path targetDir(dec.physicalTargetDir);
        const std::filesystem::path dstPath = targetDir / srcPath.filename();

        // Already in target folder -> nothing to move
        if (ToLower(srcPath.parent_path().wstring()) == ToLower(targetDir.wstring())) {
            continue;
        }

        PhysicalPlanPreviewItem preview{};
        preview.seqNo = ++seqNo;
        preview.itemId = item->itemId;
        preview.displayName = WideToUtf8(item->displayName);
        preview.srcPath = WideToUtf8(srcPath.wstring());
        preview.dstPath = WideToUtf8(dstPath.wstring());
        preview.matchedRuleName = dec.matchedRuleName;

        db::PhysicalOpRecord op{};
        op.seqNo = preview.seqNo;
        op.itemId = item->itemId;
        op.matchedRuleId = dec.matchedRuleId;
        op.srcPath = preview.srcPath;
        op.dstPath = preview.dstPath;
        op.srcFileIdHigh = item->fileIdHigh;
        op.srcFileIdLow = item->fileIdLow;
        op.srcMtimeUtc = item->mtimeUtc;

        // Guard 1: Authorized managed directories (both source and target)
        if (!IsWithinAuthorizedManagedDirs(srcPath, managedDirs) ||
            !IsWithinAuthorizedManagedDirs(targetDir, managedDirs)) {
            preview.status = "SKIPPED_UNAUTHORIZED";
            preview.reason = "来源或目标不在受管目录白名单内";
            op.status = preview.status;
            op.errorMessage = preview.reason;
            ++plan.skippedCount;
        }
        // Guard 2: Same-volume check (FR-052: reject cross-volume moves in V1.0)
        else if (GetVolumeRootLower(srcPath) != GetVolumeRootLower(targetDir)) {
            preview.status = "SKIPPED_CROSS_VOLUME";
            preview.reason = "V1.0 禁止自动跨磁盘卷移动";
            op.status = preview.status;
            op.errorMessage = preview.reason;
            ++plan.skippedCount;
        }
        // Guard 3: Name collision check (FR-053: default SKIP, never silent overwrite)
        else if (std::filesystem::exists(dstPath, ec)) {
            preview.hasConflict = true;
            ++plan.conflictCount;
            if (keepBothItemIds.count(item->itemId) > 0) {
                preview.conflictPolicy = "KEEP_BOTH";
                preview.status = "PENDING";
                preview.reason = "目标存在同名文件，已选择保留两者（自动编号）";
                preview.subBatchNo = (execIdx / kMaxPhysicalSubBatchSize) + 1;
                ++execIdx;
                ++plan.executableCount;
                op.conflictPolicy = "KEEP_BOTH";
                op.status = "PENDING";
                op.subBatchNo = preview.subBatchNo;
            } else {
                preview.conflictPolicy = "SKIP";
                preview.status = "SKIPPED_CONFLICT";
                preview.reason = "目标已存在同名文件（默认跳过，绝不覆盖）";
                op.conflictPolicy = "SKIP";
                op.status = "SKIPPED_CONFLICT";
                op.errorMessage = preview.reason;
                ++plan.skippedCount;
            }
        } else {
            preview.status = "PENDING";
            preview.conflictPolicy = "SKIP";
            preview.reason = "就绪";
            preview.subBatchNo = (execIdx / kMaxPhysicalSubBatchSize) + 1;
            ++execIdx;
            ++plan.executableCount;
            op.status = "PENDING";
            op.conflictPolicy = "SKIP";
            op.subBatchNo = preview.subBatchNo;
        }

        dbOps.push_back(std::move(op));
        plan.items.push_back(std::move(preview));
    }

    if (db.IsOpen() && !dbOps.empty()) {
        db::PhysicalBatchRecord batch{};
        batch.batchId = plan.batchId;
        batch.status = "PLANNED";
        batch.batchSizeLimit = kMaxPhysicalSubBatchSize;
        batch.totalItems = static_cast<int32_t>(dbOps.size());
        batch.skippedItems = plan.skippedCount;
        batch.createdAtUtc = CurrentEpochSeconds();
        if (db.InsertPhysicalBatch(batch, dbOps)) {
            for (size_t i = 0; i < dbOps.size() && i < plan.items.size(); ++i) {
                plan.items[i].opId = dbOps[i].opId;
            }
            db.PruneOldPhysicalBatches(100);
        }
    }

    return plan;
}

PhysicalExecutionResult ExecutePhysicalBatch(
    const db::Database& db,
    const std::string& batchId,
    const std::string& confirmToken,
    const std::string& expectedConfirmToken,
    const std::unordered_set<int64_t>& excludedOpIds,
    const std::atomic<bool>* cancelFlag,
    const std::function<void(const PhysicalProgressEvent&)>& onProgress) {
    PhysicalExecutionResult res{};
    res.batchId = batchId;

    // FR-051: Require explicit non-empty confirmation token
    if (confirmToken.empty() || confirmToken != expectedConfirmToken) {
        res.finalStatus = "REJECTED";
        res.stopReason = "missing_or_invalid_confirm_token";
        return res;
    }

    const auto batchOpt = db.GetPhysicalBatch(batchId);
    if (!batchOpt.has_value() || batchOpt->status != "PLANNED") {
        res.finalStatus = "REJECTED";
        res.stopReason = "batch_not_in_planned_state";
        return res;
    }

    auto ops = db.GetPhysicalOpsForBatch(batchId);
    const int64_t startedAt = CurrentEpochSeconds();
    (void)db.UpdatePhysicalBatchStatus(batchId, "EXECUTING", 0, 0, 0, "", startedAt, 0);

    // Group ops by subBatchNo (each <= 10 executable items)
    int32_t maxSubBatch = 0;
    for (const auto& op : ops) {
        if (op.status == "PENDING") {
            maxSubBatch = std::max(maxSubBatch, op.subBatchNo);
        }
    }

    // Count already pre-skipped items
    int32_t succeeded = 0;
    int32_t skipped = 0;
    int32_t failed = 0;
    for (const auto& op : ops) {
        if (op.status != "PENDING") {
            ++skipped;
        }
    }

    int32_t processed = 0;
    const int32_t totalOps = static_cast<int32_t>(ops.size());
    bool haltedOnError = false;
    bool cancelled = false;
    std::string stopReason;

    for (int32_t sb = 1; sb <= maxSubBatch; ++sb) {
        if (cancelFlag != nullptr && cancelFlag->load()) {
            cancelled = true;
            stopReason = "cancelled_by_user_before_sub_batch_" + std::to_string(sb);
            break;
        }

        std::vector<db::PhysicalOpRecord*> subBatchMoved;
        bool subBatchFailed = false;

        for (auto& op : ops) {
            if (op.status != "PENDING" || op.subBatchNo != sb) {
                continue;
            }

            if (excludedOpIds.count(op.opId) > 0) {
                op.status = "SKIPPED_EXCLUDED";
                op.errorMessage = "用户在执行前排除了此项";
                op.executedAtUtc = CurrentEpochSeconds();
                (void)db.UpdatePhysicalOpResult(op);
                ++skipped;
                ++processed;
                continue;
            }

            const std::filesystem::path srcPath(Utf8ToWide(op.srcPath));
            const std::filesystem::path plannedDst(Utf8ToWide(op.dstPath));
            std::error_code ec;

            if (!std::filesystem::exists(srcPath, ec)) {
                op.status = "FAILED";
                op.errorCode = ERROR_FILE_NOT_FOUND;
                op.errorMessage = "来源文件已不存在";
                op.executedAtUtc = CurrentEpochSeconds();
                (void)db.UpdatePhysicalOpResult(op);
                ++failed;
                ++processed;
                subBatchFailed = true;
                stopReason = "source_missing_in_sub_batch_" + std::to_string(sb);
                break;
            }

            std::filesystem::create_directories(plannedDst.parent_path(), ec);
            if (ec) {
                op.status = "FAILED";
                op.errorCode = ec.value();
                op.errorMessage = "无法创建目标目录";
                op.executedAtUtc = CurrentEpochSeconds();
                (void)db.UpdatePhysicalOpResult(op);
                ++failed;
                ++processed;
                subBatchFailed = true;
                stopReason = "target_dir_create_failed_in_sub_batch_" + std::to_string(sb);
                break;
            }

            std::filesystem::path actualDst = plannedDst;
            if (std::filesystem::exists(actualDst, ec)) {
                if (op.conflictPolicy == "KEEP_BOTH") {
                    actualDst = GenerateKeepBothPath(plannedDst);
                    if (actualDst.empty()) {
                        op.status = "SKIPPED_CONFLICT";
                        op.errorMessage = "无法生成不冲突的新文件名";
                        op.executedAtUtc = CurrentEpochSeconds();
                        (void)db.UpdatePhysicalOpResult(op);
                        ++skipped;
                        ++processed;
                        continue;
                    }
                } else {
                    op.status = "SKIPPED_CONFLICT";
                    op.errorMessage = "目标存在同名文件，已安全跳过";
                    op.executedAtUtc = CurrentEpochSeconds();
                    (void)db.UpdatePhysicalOpResult(op);
                    ++skipped;
                    ++processed;
                    continue;
                }
            }

            // Capture fresh pre-move FileID & mtime for cross-restart undo verification
            (void)QueryFileIdentityAndMtime(srcPath, op.srcFileIdHigh, op.srcFileIdLow, op.srcMtimeUtc);

            // OS-enforced same-volume atomic move with ZERO overwrite flags (no MOVEFILE_REPLACE_EXISTING, no MOVEFILE_COPY_ALLOWED)
            if (MoveFileExW(srcPath.c_str(), actualDst.c_str(), 0)) {
                op.actualDstPath = WideToUtf8(actualDst.wstring());
                op.status = "MOVED";
                op.errorCode = 0;
                op.errorMessage.clear();
                op.executedAtUtc = CurrentEpochSeconds();
                (void)db.UpdatePhysicalOpResult(op);
                ++succeeded;
                subBatchMoved.push_back(&op);
            } else {
                const DWORD err = GetLastError();
                op.status = "FAILED";
                op.errorCode = static_cast<int32_t>(err);
                op.errorMessage = "移动失败 (Win32 错误码 " + std::to_string(err) + ")";
                op.executedAtUtc = CurrentEpochSeconds();
                (void)db.UpdatePhysicalOpResult(op);
                ++failed;
                subBatchFailed = true;
                stopReason = "move_failed_win32_" + std::to_string(err) + "_in_sub_batch_" + std::to_string(sb);
            }

            ++processed;
            if (onProgress) {
                onProgress(PhysicalProgressEvent{
                    .batchId = batchId,
                    .subBatchNo = sb,
                    .processed = processed,
                    .total = totalOps,
                    .lastSrcPath = op.srcPath,
                    .lastStatus = op.status,
                });
            }

            if (subBatchFailed) {
                break;
            }
        }

        // Post-sub-batch verification (FR-054): confirm every moved file exists at its recorded actualDstPath
        for (auto* movedOp : subBatchMoved) {
            std::error_code verEc;
            if (!std::filesystem::exists(std::filesystem::path(Utf8ToWide(movedOp->actualDstPath)), verEc)) {
                subBatchFailed = true;
                stopReason = "post_batch_verification_failed_sub_batch_" + std::to_string(sb);
                break;
            }
        }

        if (subBatchFailed) {
            haltedOnError = true;
            break;
        }
    }

    const std::string finalStatus = haltedOnError ? "PAUSED_ON_ERROR" : (cancelled ? "CANCELLED_PARTIAL" : "COMPLETED");
    (void)db.UpdatePhysicalBatchStatus(
        batchId, finalStatus, succeeded, skipped, failed, stopReason, 0, CurrentEpochSeconds());
    (void)db.CreateHotBackup();

    res.finalStatus = finalStatus;
    res.succeeded = succeeded;
    res.skipped = skipped;
    res.failed = failed;
    res.stopReason = stopReason;
    return res;
}

PhysicalUndoPlan BuildPhysicalUndoPlan(const db::Database& db, const std::string& batchId) {
    PhysicalUndoPlan plan{};
    plan.batchId = batchId;
    plan.confirmToken = MakeUniqueId("undo");

    const auto ops = db.GetPhysicalOpsForBatch(batchId);
    std::error_code ec;

    for (const auto& op : ops) {
        if (op.status != "MOVED") {
            continue;
        }

        const std::filesystem::path origSrc(Utf8ToWide(op.srcPath));
        const std::filesystem::path movedDst(Utf8ToWide(op.actualDstPath.empty() ? op.dstPath : op.actualDstPath));

        PhysicalUndoItemPreview item{};
        item.opId = op.opId;
        item.srcPath = op.srcPath;
        item.currentPath = WideToUtf8(movedDst.wstring());

        if (!std::filesystem::exists(movedDst, ec)) {
            item.undoStatus = "UNDO_MISSING";
            item.detail = "目标位置文件已缺失或被外部移走，无法回滚";
            ++plan.missingCount;
        } else if (std::filesystem::exists(origSrc, ec)) {
            item.undoStatus = "UNDO_CONFLICT";
            item.detail = "原位置已被其他文件占用，禁止覆盖";
            ++plan.conflictCount;
        } else {
            uint64_t curHigh = 0;
            uint64_t curLow = 0;
            int64_t curMtime = 0;
            (void)QueryFileIdentityAndMtime(movedDst, curHigh, curLow, curMtime);
            if (op.srcMtimeUtc != 0 && curMtime != 0 && curMtime != op.srcMtimeUtc) {
                item.externallyModifiedWarning = true;
                item.detail = "可恢复（提示：文件移动后曾被外部修改）";
            } else {
                item.detail = "可安全恢复至原位置";
            }
            item.undoStatus = "UNDO_READY";
            ++plan.readyCount;
        }

        plan.items.push_back(std::move(item));
    }
    return plan;
}

PhysicalUndoResult ExecutePhysicalUndo(
    const db::Database& db,
    const std::string& batchId,
    const std::string& confirmToken,
    const std::string& expectedConfirmToken,
    const std::unordered_set<int64_t>& selectedOpIds) {
    PhysicalUndoResult res{};
    res.batchId = batchId;

    if (confirmToken.empty() || confirmToken != expectedConfirmToken) {
        res.finalBatchStatus = "REJECTED";
        return res;
    }

    auto ops = db.GetPhysicalOpsForBatch(batchId);
    int32_t totalMovedCandidates = 0;
    std::error_code ec;

    // Reverse order for clean undo semantics
    for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
        auto& op = *it;
        if (op.status != "MOVED") {
            continue;
        }
        ++totalMovedCandidates;
        if (!selectedOpIds.empty() && selectedOpIds.count(op.opId) == 0) {
            continue;
        }

        const std::filesystem::path origSrc(Utf8ToWide(op.srcPath));
        const std::filesystem::path movedDst(Utf8ToWide(op.actualDstPath.empty() ? op.dstPath : op.actualDstPath));

        if (!std::filesystem::exists(movedDst, ec)) {
            op.status = "UNDO_MISSING";
            op.errorMessage = "撤销时目标文件已不存在";
            op.undoneAtUtc = CurrentEpochSeconds();
            (void)db.UpdatePhysicalOpResult(op);
            ++res.missing;
            continue;
        }
        if (std::filesystem::exists(origSrc, ec)) {
            op.status = "UNDO_CONFLICT";
            op.errorMessage = "撤销时原路径存在同名冲突，拒绝覆盖";
            op.undoneAtUtc = CurrentEpochSeconds();
            (void)db.UpdatePhysicalOpResult(op);
            ++res.conflicts;
            continue;
        }

        std::filesystem::create_directories(origSrc.parent_path(), ec);
        if (MoveFileExW(movedDst.c_str(), origSrc.c_str(), 0)) {
            op.status = "UNDONE";
            op.errorCode = 0;
            op.errorMessage.clear();
            op.undoneAtUtc = CurrentEpochSeconds();
            (void)db.UpdatePhysicalOpResult(op);
            ++res.restored;
        } else {
            const DWORD err = GetLastError();
            op.errorCode = static_cast<int32_t>(err);
            op.errorMessage = "逆向移动失败 (Win32 错误码 " + std::to_string(err) + ")";
            (void)db.UpdatePhysicalOpResult(op);
            ++res.failed;
        }
    }

    const bool allRestored = (totalMovedCandidates > 0 && res.restored == totalMovedCandidates &&
                              res.conflicts == 0 && res.missing == 0 && res.failed == 0);
    res.finalBatchStatus = allRestored ? "UNDONE" : "PARTIALLY_UNDONE";

    if (const auto batchOpt = db.GetPhysicalBatch(batchId); batchOpt.has_value()) {
        (void)db.UpdatePhysicalBatchStatus(
            batchId,
            res.finalBatchStatus,
            batchOpt->succeededItems,
            batchOpt->skippedItems,
            batchOpt->failedItems,
            batchOpt->stopReason,
            0,
            CurrentEpochSeconds());
    }
    (void)db.CreateHotBackup();
    return res;
}

}  // namespace deskmaster::organizer
