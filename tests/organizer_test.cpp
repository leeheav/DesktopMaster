#include "deskmaster/config_store.h"
#include "deskmaster/database.h"
#include "deskmaster/desktop_model.h"
#include "deskmaster/organizer.h"
#include "deskmaster/rule_engine.h"
#include "deskmaster/shell_enumerator.h"

#include <windows.h>
#include <wil/resource.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

class ScopedDir {
public:
    ScopedDir() {
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = std::filesystem::temp_directory_path() / (L"deskmaster_m3_test_" + std::to_wstring(ts));
        std::filesystem::create_directories(m_path);
    }
    ~ScopedDir() {
        std::error_code ec;
        std::filesystem::remove_all(m_path, ec);
    }
    [[nodiscard]] const std::filesystem::path& Path() const { return m_path; }

private:
    std::filesystem::path m_path;
};

std::string WideToUtf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

}  // namespace

TEST(OrganizerM3Test, RuleMatchingBenchmark1000ItemsUnder20MsAndPrecedence) {
    deskmaster::rules::CompiledRuleEngine engine;

    deskmaster::rules::ClassificationRule userRule{};
    userRule.id = "user-prd";
    userRule.name = "PRD 专属";
    userRule.priority = 10;
    userRule.extensions = {L".md", L".pdf"};
    userRule.namePatterns = {L"*prd*"};
    userRule.targetGroupId = "grp-prd";
    userRule.allowPhysicalMove = true;

    engine.Compile({userRule}, deskmaster::rules::CreateDefaultRuleTemplates(L"C:\\Archive"));

    // Verify strict FR-032 precedence
    deskmaster::model::DesktopItem pinned{};
    pinned.displayName = L"桌面大师_PRD.md";
    pinned.extLower = L".md";
    pinned.isPinned = true;
    pinned.assignedGroupId = "grp-pinned";
    EXPECT_EQ(engine.Evaluate(pinned).targetGroupId, "grp-pinned");

    deskmaster::model::DesktopItem manual{};
    manual.displayName = L"桌面大师_PRD.md";
    manual.extLower = L".md";
    manual.manualGroupId = "grp-manual";
    EXPECT_EQ(engine.Evaluate(manual).targetGroupId, "grp-manual");

    deskmaster::model::DesktopItem hitUser{};
    hitUser.displayName = L"桌面大师_PRD.md";
    hitUser.extLower = L".md";
    EXPECT_EQ(engine.Evaluate(hitUser).targetGroupId, "grp-prd");

    deskmaster::model::DesktopItem hitDefault{};
    hitDefault.displayName = L"notes.pdf";
    hitDefault.extLower = L".pdf";
    EXPECT_EQ(engine.Evaluate(hitDefault).targetGroupId, "grp-docs");

    deskmaster::model::DesktopItem installer{};
    installer.displayName = L"setup.exe";
    installer.extLower = L".exe";
    const auto instDec = engine.Evaluate(installer);
    EXPECT_EQ(instDec.targetGroupId, "grp-installers");
    EXPECT_FALSE(instDec.allowPhysicalMove);  // Installers NEVER auto physical move

    // Benchmark 1,000 items pure rule matching (NFR-P04 target <= 20 ms)
    std::vector<deskmaster::model::DesktopItem> items(1000);
    std::vector<const deskmaster::model::DesktopItem*> ptrs;
    ptrs.reserve(1000);
    const std::wstring exts[] = {L".pdf", L".png", L".mp3", L".mp4", L".zip", L".exe", L".md", L".unknown"};
    for (size_t i = 0; i < 1000; ++i) {
        items[i].itemId = "it-" + std::to_string(i);
        items[i].displayName = (i % 7 == 0) ? L"proj_PRD_v1.md" : (L"sample_" + std::to_wstring(i) + exts[i % 8]);
        items[i].extLower = exts[i % 8];
        items[i].kind = deskmaster::model::ItemKind::File;
        ptrs.push_back(&items[i]);
    }

    const auto t0 = std::chrono::steady_clock::now();
    const auto decisions = engine.EvaluateBatch(ptrs);
    const auto t1 = std::chrono::steady_clock::now();
    const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    ASSERT_EQ(decisions.size(), 1000u);
    EXPECT_LE(elapsedMs, 20.0) << "1,000-item rule matching took " << elapsedMs << " ms (limit 20 ms)";
}

TEST(OrganizerM3Test, VirtualOrganizeApplyAndUndoDoesNotTouchDisk) {
    ScopedDir tmp;
    const auto desktopDir = tmp.Path() / L"Desktop";
    std::filesystem::create_directories(desktopDir);
    {
        std::ofstream(desktopDir / L"report.pdf") << "pdf";
        std::ofstream(desktopDir / L"photo.png") << "png";
    }

    deskmaster::db::Database db(tmp.Path() / L"deskmaster.db");
    ASSERT_TRUE(db.Open().ok);

    deskmaster::model::DesktopWorkspaceModel model;
    auto items = deskmaster::shell::EnumerateDirectory(desktopDir, deskmaster::model::ItemSourceType::UserDesktop);
    model.ReconcileDesktopItems(items);

    deskmaster::rules::CompiledRuleEngine engine;
    engine.Compile({}, deskmaster::rules::CreateDefaultRuleTemplates());

    const auto plan = deskmaster::organizer::BuildVirtualOrganizePlan(model, engine);
    EXPECT_EQ(plan.changedCount, 2u);

    const std::string snapId = deskmaster::organizer::ApplyVirtualOrganizePlan(model, db, "profile-default", plan);
    EXPECT_FALSE(snapId.empty());
    EXPECT_EQ(model.GetOrderedItemsForGroup("grp-docs").size(), 1u);
    EXPECT_EQ(model.GetOrderedItemsForGroup("grp-images").size(), 1u);

    // Real files must remain completely untouched
    EXPECT_TRUE(std::filesystem::exists(desktopDir / L"report.pdf"));
    EXPECT_TRUE(std::filesystem::exists(desktopDir / L"photo.png"));

    // Undo restores previous virtual grouping
    ASSERT_TRUE(deskmaster::organizer::UndoVirtualOrganize(model, db, snapId));
    EXPECT_EQ(model.GetOrderedItemsForGroup("grp-files").size(), 2u);
}

TEST(OrganizerM3Test, PhysicalOrganizeSafetyConflictLockedStopAndCrossRestartUndo) {
    ScopedDir tmp;
    const auto deskDir = tmp.Path() / L"Desktop";
    const auto archiveDir = deskDir / L"Archive";
    const auto docsArchive = archiveDir / L"文档";
    std::filesystem::create_directories(docsArchive);

    // Pre-create a colliding file in destination to verify FR-053 (default SKIP, zero overwrite!)
    {
        std::ofstream(docsArchive / L"conflict.pdf") << "EXISTING_DO_NOT_OVERWRITE";
        std::ofstream(deskDir / L"conflict.pdf") << "NEW_SOURCE";
        std::ofstream(deskDir / L"installer.exe") << "EXE_MUST_NOT_MOVE";
    }

    // Create 15 normal documents so batch splits into SubBatch 1 (10 items) + SubBatch 2 (5 items)
    for (int i = 1; i <= 15; ++i) {
        std::ofstream(deskDir / (L"doc_" + std::to_wstring(i) + L".pdf")) << "content_" << i;
    }

    const auto dbPath = tmp.Path() / L"deskmaster.db";
    deskmaster::db::Database db(dbPath);
    ASSERT_TRUE(db.Open().ok);

    std::vector<deskmaster::config::ManagedDirectoryConfig> managedDirs = {
        {.id = "d1", .path = WideToUtf8(deskDir.wstring()), .kind = "user_desktop", .allowPhysicalMove = true},
    };

    deskmaster::rules::CompiledRuleEngine engine;
    engine.Compile({}, deskmaster::rules::CreateDefaultRuleTemplates(archiveDir.wstring()));

    auto items = deskmaster::shell::EnumerateDirectory(deskDir, deskmaster::model::ItemSourceType::UserDesktop);
    std::vector<const deskmaster::model::DesktopItem*> ptrs;
    for (const auto& it : items) {
        ptrs.push_back(&it);
    }

    const auto plan = deskmaster::organizer::BuildPhysicalOrganizePlan(ptrs, engine, managedDirs, db);
    EXPECT_EQ(plan.conflictCount, 1);
    EXPECT_EQ(plan.executableCount, 15);  // installer.exe excluded, conflict.pdf skipped

    // Reject execution with invalid confirmToken
    const auto rejected = deskmaster::organizer::ExecutePhysicalBatch(db, plan.batchId, "wrong", plan.confirmToken);
    EXPECT_EQ(rejected.finalStatus, "REJECTED");

    // Fault Injection #1: Hold exclusive lock (dwShareMode=0) on one file in SubBatch 2 so SubBatch 1 succeeds and SubBatch 2 halts!
    std::wstring lockedTarget;
    for (const auto& pi : plan.items) {
        if (pi.status == "PENDING" && pi.subBatchNo == 2) {
            lockedTarget = std::filesystem::path(deskDir / std::filesystem::path(pi.srcPath).filename()).wstring();
            break;
        }
    }
    ASSERT_FALSE(lockedTarget.empty());
    wil::unique_hfile lockHandle(CreateFileW(
        lockedTarget.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    ASSERT_TRUE(lockHandle.is_valid());

    const auto execRes = deskmaster::organizer::ExecutePhysicalBatch(db, plan.batchId, plan.confirmToken, plan.confirmToken);
    lockHandle.reset();  // Release lock after batch execution halts

    EXPECT_EQ(execRes.finalStatus, "PAUSED_ON_ERROR");
    EXPECT_EQ(execRes.succeeded, 10);  // SubBatch 1 (10 items) completed & verified
    EXPECT_EQ(execRes.failed, 1);      // Halted immediately on locked item in SubBatch 2!
    EXPECT_TRUE(std::filesystem::exists(deskDir / L"installer.exe"));

    // Verify existing colliding file was NOT overwritten
    {
        std::ifstream ifs(docsArchive / L"conflict.pdf");
        std::string body;
        std::getline(ifs, body);
        EXPECT_EQ(body, "EXISTING_DO_NOT_OVERWRITE");
    }

    // Close DB to simulate process restart, then test Cross-Restart Undo + Conflict protection!
    db.Close();

    deskmaster::db::Database dbReopened(dbPath);
    ASSERT_TRUE(dbReopened.Open().ok);

    // Occupy original src_path of 1 moved file to verify Undo NEVER overwrites conflicts!
    const auto movedOps = dbReopened.GetPhysicalOpsForBatch(plan.batchId);
    std::filesystem::path occupiedOrigSrc;
    for (const auto& op : movedOps) {
        if (op.status == "MOVED") {
            occupiedOrigSrc = std::filesystem::path(Utf8ToWide(op.srcPath));
            std::ofstream(occupiedOrigSrc) << "NEW_USER_FILE_DO_NOT_OVERWRITE";
            break;
        }
    }

    const auto undoPlan = deskmaster::organizer::BuildPhysicalUndoPlan(dbReopened, plan.batchId);
    EXPECT_EQ(undoPlan.readyCount, 9);
    EXPECT_EQ(undoPlan.conflictCount, 1);

    const auto undoRes = deskmaster::organizer::ExecutePhysicalUndo(
        dbReopened, plan.batchId, undoPlan.confirmToken, undoPlan.confirmToken);
    EXPECT_EQ(undoRes.finalBatchStatus, "PARTIALLY_UNDONE");
    EXPECT_EQ(undoRes.restored, 9);
    EXPECT_EQ(undoRes.conflicts, 1);

    // Occupied file must remain completely untouched
    {
        std::ifstream ifs(occupiedOrigSrc);
        std::string body;
        std::getline(ifs, body);
        EXPECT_EQ(body, "NEW_USER_FILE_DO_NOT_OVERWRITE");
    }
}

TEST(OrganizerM3Test, DatabaseInterruptedBatchDetectionAndCorruptionRecovery) {
    ScopedDir tmp;
    const auto dbPath = tmp.Path() / L"deskmaster.db";

    // 1. Create a batch stuck in EXECUTING (simulating crash mid-execution) and trigger hot backup
    {
        deskmaster::db::Database db(dbPath);
        ASSERT_TRUE(db.Open().ok);
        deskmaster::db::PhysicalBatchRecord b{};
        b.batchId = "crash-batch-1";
        b.status = "EXECUTING";
        b.totalItems = 2;
        std::vector<deskmaster::db::PhysicalOpRecord> ops(1);
        ops[0].seqNo = 1;
        ops[0].subBatchNo = 1;
        ops[0].srcPath = "C:\\a.txt";
        ops[0].dstPath = "C:\\b.txt";
        ops[0].status = "MOVED";
        ASSERT_TRUE(db.InsertPhysicalBatch(b, ops));
        ASSERT_TRUE(db.CreateHotBackup());
    }

    // 2. Reopen -> FR-057 must transition EXECUTING -> INTERRUPTED (never auto-resume!)
    {
        deskmaster::db::Database db(dbPath);
        const auto openRes = db.Open();
        ASSERT_TRUE(openRes.ok);
        EXPECT_EQ(openRes.interruptedBatchesDetected, 1);
        const auto batch = db.GetPhysicalBatch("crash-batch-1");
        ASSERT_TRUE(batch.has_value());
        EXPECT_EQ(batch->status, "INTERRUPTED");
        ASSERT_TRUE(db.CreateHotBackup());
    }

    // 3. Fault injection: corrupt primary deskmaster.db bytes -> must recover cleanly from .last_good!
    {
        std::ofstream corrupt(dbPath, std::ios::binary | std::ios::trunc);
        corrupt << "CORRUPTED_SQLITE_HEADER_BYTES_1234567890";
    }
    {
        deskmaster::db::Database db(dbPath);
        const auto openRes = db.Open();
        ASSERT_TRUE(openRes.ok);
        EXPECT_TRUE(openRes.recoveredFromBackup);
        EXPECT_FALSE(openRes.corruptArchivePath.empty());
        const auto batch = db.GetPhysicalBatch("crash-batch-1");
        ASSERT_TRUE(batch.has_value());
        EXPECT_EQ(batch->status, "INTERRUPTED");
    }
}
