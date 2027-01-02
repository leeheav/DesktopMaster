#include "deskmaster/desktop_model.h"
#include "deskmaster/rule_engine.h"
#include "../apps/DeskMasterCore/src/ui/tool_cards.h"

#include <gtest/gtest.h>

#include <unordered_set>

namespace {
using namespace deskmaster;

TEST(CardTest, ManualSelectionIsAtomicAndOnlyVirtualCardsReceiveItems) {
    model::DesktopWorkspaceModel model;
    model.ReconcileDesktopItems({{.itemId = "file1"}, {.itemId = "file2"}});
    const auto id = model.CreateVirtualFence(L"开发", model.SuggestPlacement(0.24f, 0.36f));
    const auto tool = model.CreateTool("cpu", L"CPU", model.SuggestPlacement(0.2f, 0.25f));
    EXPECT_FALSE(model.AssignItems({"file1", "missing"}, id));
    EXPECT_TRUE(model.FindItem("file1")->manualGroupId.empty());
    EXPECT_FALSE(model.AssignItems({"file1"}, tool));
    EXPECT_TRUE(model.AssignItems({"file1", "file2"}, id));
    EXPECT_EQ(model.GetOrderedItemsForGroup(id).size(), 2u);
    rules::CompiledRuleEngine rules;
    const auto decision = rules.Evaluate(*model.FindItem("file1"));
    EXPECT_EQ(decision.targetGroupId, id);
    EXPECT_FALSE(decision.allowPhysicalMove);
    EXPECT_TRUE(model.AssignItems({"file1"}, {}));
    EXPECT_TRUE(model.FindItem("file1")->manualGroupId.empty());
    EXPECT_EQ(model.FindItem("file2")->manualGroupId, id);
}

TEST(CardTest, ToolTextAndDimensionsRoundTripWithoutReceivingDesktopFiles) {
    model::DesktopWorkspaceModel model;
    auto id = model.CreateTool("note", L"备忘录", model.SuggestPlacement(0.22f, 0.32f));
    ASSERT_FALSE(id.empty());
    model.FindGroup(id)->toolText = L"会议记录\r\n周五复盘";
    EXPECT_TRUE(model.SetGroupRect(id, {0.52f, 0.43f, 0.31f, 0.32f}));
    EXPECT_TRUE(model.SetGroupLocked(id, true));
    EXPECT_FALSE(model.SetGroupRect(id, {}));
    auto saved = model.ExportStateJson();
    model::DesktopWorkspaceModel next;
    ASSERT_TRUE(next.ImportStateJson(saved));
    const auto* note = next.FindGroup(id);
    ASSERT_NE(note, nullptr);
    EXPECT_EQ(note->toolText, L"会议记录\r\n周五复盘");
    EXPECT_EQ(note->toolId, "note");
    EXPECT_FLOAT_EQ(note->rect.w, 0.31f);
    EXPECT_TRUE(note->locked);
    next.ReconcileDesktopItems({{.itemId = "example"}});
    EXPECT_TRUE(next.GetOrderedItemsForGroup(id).empty());
    EXPECT_TRUE(next.DeleteGroup(id));
    EXPECT_EQ(next.TotalItemCount(), 1u);
}

TEST(CardTest, CatalogHasDistinctKeysAndFunctionalReaders) {
    std::unordered_set<std::string> ids;
    for (const auto& def : tools::Catalog()) {
        tools::State state;
        EXPECT_TRUE(ids.insert(def.id).second);
        EXPECT_EQ(tools::Find(def.id), &def);
        auto first = def.read(state, 1);
        auto next = def.read(state, 1501);
        if (next.layout != tools::Layout::Note) EXPECT_FALSE(next.value.empty());
        if (next.layout == tools::Layout::Calendar) {
            EXPECT_GE(next.days, 28);
            EXPECT_LE(next.days, 31);
            EXPECT_GT(next.today, 0);
            def.click(state, 2, 1501);
            EXPECT_NE(def.read(state, 1501).value, first.value);
            def.click(state, 1, 1501);
            EXPECT_EQ(def.read(state, 1501).value, first.value);
        }
    }
    EXPECT_GE(ids.size(), 7u);
    EXPECT_EQ(tools::Find("unsupported"), nullptr);
}

TEST(CardTest, StopwatchAndCountdownUseElapsedTimeAcrossMissedTicks) {
    const auto* timer = tools::Find("timer");
    ASSERT_NE(timer, nullptr);
    tools::State state;
    EXPECT_EQ(timer->read(state, 1).refreshMs, 0u);
    timer->click(state, 0, 1000);
    EXPECT_EQ(timer->read(state, 62000).value, L"00:01:01");
    timer->click(state, 0, 63000);
    EXPECT_EQ(timer->read(state, 90000).value, L"00:01:02");
    timer->click(state, 1, 91000);
    timer->click(state, 2, 92000);
    EXPECT_EQ(timer->read(state, 93000).value, L"00:05:00");
    timer->click(state, 0, 94000);
    EXPECT_EQ(timer->read(state, 500000).value, L"00:00:00");
    EXPECT_TRUE(state.finished);
    EXPECT_EQ(timer->read(state, 500000).refreshMs, 0u);
}
}  // namespace
