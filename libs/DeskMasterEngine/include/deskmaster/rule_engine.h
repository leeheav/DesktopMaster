#pragma once

#include "deskmaster/desktop_model.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace deskmaster::rules {

struct ClassificationRule {
    std::string id;
    std::string name;
    bool enabled = true;
    int32_t priority = 100;  // Lower number = higher priority
    bool isBuiltIn = false;

    // Metadata-only conditions (never reads file content!)
    std::vector<model::ItemKind> itemKinds;
    std::vector<std::wstring> extensions;    // Lowercase with leading '.', e.g. L".pdf"
    std::vector<std::wstring> namePatterns;  // Wildcard globs, e.g. L"*PRD*"
    std::wstring sourceDirPrefix;
    std::optional<uint64_t> minSizeBytes;
    std::optional<uint64_t> maxSizeBytes;
    std::optional<int32_t> modifiedWithinDays;

    // Action
    std::string targetGroupId;
    bool allowPhysicalMove = false;
    std::wstring physicalTargetDir;  // Optional target dir for physical organize
};

enum class MatchSource : uint8_t {
    PinnedOrExcluded = 0,
    ManualAssignment = 1,
    UserRule = 2,
    DefaultTemplate = 3,
    UnmatchedFallback = 4,
};

struct RuleMatchDecision {
    MatchSource source = MatchSource::UnmatchedFallback;
    std::string targetGroupId;
    std::string matchedRuleId;
    std::string matchedRuleName;
    bool allowPhysicalMove = false;
    std::wstring physicalTargetDir;
};

// Returns the 9 built-in PRD default templates (folders, shortcuts, docs, images, audio, video, archives, installers, other).
[[nodiscard]] std::vector<ClassificationRule> CreateDefaultRuleTemplates(
    const std::wstring& archiveRootDir = {});

// Pre-compiled O(1) extension-indexed rule evaluator (target <= 20ms for 1,000 items).
// Enforces FR-032 strict precedence: Pinned/Excluded > Manual > User Rules > Default Templates > Fallback.
class CompiledRuleEngine {
public:
    void Compile(std::vector<ClassificationRule> userRules, std::vector<ClassificationRule> defaultTemplates);

    [[nodiscard]] RuleMatchDecision Evaluate(
        const model::DesktopItem& item,
        int64_t nowFileTimeUtc = 0) const;

    [[nodiscard]] std::vector<RuleMatchDecision> EvaluateBatch(
        const std::vector<const model::DesktopItem*>& items) const;

private:
    struct CompiledRule {
        ClassificationRule rule;
        std::wstring sourceDirPrefixLower;
        std::vector<std::wstring> namePatternsLower;
        bool hasExtensionFilter = false;
    };

    std::vector<CompiledRule> m_userRules;
    std::vector<CompiledRule> m_defaultRules;
    std::unordered_map<std::wstring, std::vector<size_t>> m_userExtIndex;
    std::vector<size_t> m_userGenericIndices;
    std::unordered_map<std::wstring, std::vector<size_t>> m_defaultExtIndex;
    std::vector<size_t> m_defaultGenericIndices;

    static bool MatchesConditions(
        const CompiledRule& cr,
        const model::DesktopItem& item,
        const std::wstring& nameLower,
        const std::wstring& pathLower,
        int64_t nowFileTimeUtc) noexcept;

    static bool WildcardMatch(std::wstring_view pattern, std::wstring_view text) noexcept;

    const CompiledRule* FindBestMatch(
        const std::vector<CompiledRule>& rules,
        const std::unordered_map<std::wstring, std::vector<size_t>>& extIndex,
        const std::vector<size_t>& genericIndices,
        const model::DesktopItem& item,
        const std::wstring& nameLower,
        const std::wstring& pathLower,
        int64_t nowFileTimeUtc) const noexcept;
};

}  // namespace deskmaster::rules
