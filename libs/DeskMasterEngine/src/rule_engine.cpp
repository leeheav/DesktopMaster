#include "deskmaster/rule_engine.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>

namespace deskmaster::rules {

namespace {

std::wstring ToLower(std::wstring_view s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

int64_t CurrentFileTimeUtc() noexcept {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    return static_cast<int64_t>(ui.QuadPart);
}

std::wstring JoinPath(const std::wstring& root, const wchar_t* leaf) {
    if (root.empty()) {
        return {};
    }
    return (std::filesystem::path(root) / leaf).wstring();
}

}  // namespace

std::vector<ClassificationRule> CreateDefaultRuleTemplates(const std::wstring& archiveRootDir) {
    std::vector<ClassificationRule> out;

    // 1. 文件夹 (virtual only by default)
    out.push_back(ClassificationRule{
        .id = "tpl-folders",
        .name = "文件夹",
        .priority = 1000,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::Directory},
        .targetGroupId = "grp-folders",
        .allowPhysicalMove = false,
    });

    // 2. 应用快捷方式与系统虚拟项 (virtual only, never auto physical move)
    out.push_back(ClassificationRule{
        .id = "tpl-apps",
        .name = "应用快捷方式",
        .priority = 1010,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::Shortcut, model::ItemKind::VirtualItem},
        .targetGroupId = "grp-apps",
        .allowPhysicalMove = false,
    });

    // 3. 文档 (eligible for physical organize)
    out.push_back(ClassificationRule{
        .id = "tpl-docs",
        .name = "文档",
        .priority = 1020,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::File},
        .extensions = {L".doc", L".docx", L".pdf", L".txt", L".md", L".rtf", L".xls", L".xlsx", L".csv", L".ppt", L".pptx", L".wps"},
        .targetGroupId = "grp-docs",
        .allowPhysicalMove = true,
        .physicalTargetDir = JoinPath(archiveRootDir, L"文档"),
    });

    // 4. 图片 (eligible for physical organize)
    out.push_back(ClassificationRule{
        .id = "tpl-images",
        .name = "图片",
        .priority = 1030,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::File},
        .extensions = {L".png", L".jpg", L".jpeg", L".webp", L".bmp", L".gif", L".svg", L".ico", L".heic", L".tif", L".tiff"},
        .targetGroupId = "grp-images",
        .allowPhysicalMove = true,
        .physicalTargetDir = JoinPath(archiveRootDir, L"图片"),
    });

    // 5. 音频 (eligible for physical organize)
    out.push_back(ClassificationRule{
        .id = "tpl-audio",
        .name = "音频",
        .priority = 1040,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::File},
        .extensions = {L".mp3", L".wav", L".flac", L".aac", L".ogg", L".m4a", L".wma"},
        .targetGroupId = "grp-audio",
        .allowPhysicalMove = true,
        .physicalTargetDir = JoinPath(archiveRootDir, L"音频"),
    });

    // 6. 视频 (eligible for physical organize)
    out.push_back(ClassificationRule{
        .id = "tpl-video",
        .name = "视频",
        .priority = 1050,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::File},
        .extensions = {L".mp4", L".mkv", L".avi", L".mov", L".wmv", L".webm", L".flv"},
        .targetGroupId = "grp-video",
        .allowPhysicalMove = true,
        .physicalTargetDir = JoinPath(archiveRootDir, L"视频"),
    });

    // 7. 压缩包 (eligible for physical organize)
    out.push_back(ClassificationRule{
        .id = "tpl-archives",
        .name = "压缩包",
        .priority = 1060,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::File},
        .extensions = {L".zip", L".rar", L".7z", L".tar", L".gz", L".bz2", L".xz"},
        .targetGroupId = "grp-archives",
        .allowPhysicalMove = true,
        .physicalTargetDir = JoinPath(archiveRootDir, L"压缩包"),
    });

    // 8. 安装包与脚本 (PRD explicit: virtual classify allowed, default physical organize EXCLUDED!)
    out.push_back(ClassificationRule{
        .id = "tpl-installers",
        .name = "安装包与脚本",
        .priority = 1070,
        .isBuiltIn = true,
        .itemKinds = {model::ItemKind::File},
        .extensions = {L".exe", L".msi", L".msix", L".bat", L".cmd", L".ps1", L".vbs", L".scr", L".com"},
        .targetGroupId = "grp-installers",
        .allowPhysicalMove = false,
    });

    // 9. 其他 (fallback virtual group, never auto physical move)
    out.push_back(ClassificationRule{
        .id = "tpl-other",
        .name = "其他",
        .priority = 1999,
        .isBuiltIn = true,
        .targetGroupId = "grp-files",
        .allowPhysicalMove = false,
    });

    return out;
}

void CompiledRuleEngine::Compile(
    std::vector<ClassificationRule> userRules,
    std::vector<ClassificationRule> defaultTemplates) {
    auto compileBucket = [](std::vector<ClassificationRule>& raw,
                            std::vector<CompiledRule>& outRules,
                            std::unordered_map<std::wstring, std::vector<size_t>>& extIndex,
                            std::vector<size_t>& genericIndices) {
        outRules.clear();
        extIndex.clear();
        genericIndices.clear();

        std::stable_sort(raw.begin(), raw.end(), [](const ClassificationRule& a, const ClassificationRule& b) {
            return a.priority < b.priority;
        });

        for (auto& r : raw) {
            if (!r.enabled) {
                continue;
            }
            CompiledRule cr{};
            cr.sourceDirPrefixLower = ToLower(r.sourceDirPrefix);
            for (const auto& pat : r.namePatterns) {
                if (!pat.empty()) {
                    cr.namePatternsLower.push_back(ToLower(pat));
                }
            }
            cr.hasExtensionFilter = !r.extensions.empty();
            std::vector<std::wstring> normalizedExts;
            normalizedExts.reserve(r.extensions.size());
            for (const auto& ext : r.extensions) {
                std::wstring e = ToLower(ext);
                if (!e.empty() && e[0] != L'.') {
                    e.insert(e.begin(), L'.');
                }
                if (!e.empty()) {
                    normalizedExts.push_back(std::move(e));
                }
            }
            r.extensions = std::move(normalizedExts);
            cr.rule = std::move(r);

            const size_t idx = outRules.size();
            if (cr.hasExtensionFilter) {
                for (const auto& ext : cr.rule.extensions) {
                    extIndex[ext].push_back(idx);
                }
            } else {
                genericIndices.push_back(idx);
            }
            outRules.push_back(std::move(cr));
        }
    };

    compileBucket(userRules, m_userRules, m_userExtIndex, m_userGenericIndices);
    compileBucket(defaultTemplates, m_defaultRules, m_defaultExtIndex, m_defaultGenericIndices);
}

bool CompiledRuleEngine::WildcardMatch(std::wstring_view pattern, std::wstring_view text) noexcept {
    size_t p = 0;
    size_t t = 0;
    size_t starIdx = std::wstring_view::npos;
    size_t matchIdx = 0;

    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == L'?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == L'*') {
            starIdx = p++;
            matchIdx = t;
        } else if (starIdx != std::wstring_view::npos) {
            p = starIdx + 1;
            t = ++matchIdx;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == L'*') {
        ++p;
    }
    return p == pattern.size();
}

bool CompiledRuleEngine::MatchesConditions(
    const CompiledRule& cr,
    const model::DesktopItem& item,
    const std::wstring& nameLower,
    const std::wstring& pathLower,
    int64_t nowFileTimeUtc) noexcept {
    const auto& r = cr.rule;

    if (!r.itemKinds.empty()) {
        if (std::find(r.itemKinds.begin(), r.itemKinds.end(), item.kind) == r.itemKinds.end()) {
            return false;
        }
    }

    if (r.minSizeBytes.has_value() && item.fileSize < *r.minSizeBytes) {
        return false;
    }
    if (r.maxSizeBytes.has_value() && item.fileSize > *r.maxSizeBytes) {
        return false;
    }

    if (r.modifiedWithinDays.has_value() && *r.modifiedWithinDays > 0 && nowFileTimeUtc > 0) {
        constexpr int64_t kTicksPerDay = 86400ll * 10000000ll;
        const int64_t cutoff = nowFileTimeUtc - static_cast<int64_t>(*r.modifiedWithinDays) * kTicksPerDay;
        if (item.mtimeUtc < cutoff) {
            return false;
        }
    }

    if (!cr.sourceDirPrefixLower.empty()) {
        if (pathLower.size() < cr.sourceDirPrefixLower.size() ||
            pathLower.compare(0, cr.sourceDirPrefixLower.size(), cr.sourceDirPrefixLower) != 0) {
            return false;
        }
    }

    if (!cr.namePatternsLower.empty()) {
        bool anyMatched = false;
        for (const auto& pat : cr.namePatternsLower) {
            if (WildcardMatch(pat, nameLower)) {
                anyMatched = true;
                break;
            }
        }
        if (!anyMatched) {
            return false;
        }
    }

    return true;
}

const CompiledRuleEngine::CompiledRule* CompiledRuleEngine::FindBestMatch(
    const std::vector<CompiledRule>& rules,
    const std::unordered_map<std::wstring, std::vector<size_t>>& extIndex,
    const std::vector<size_t>& genericIndices,
    const model::DesktopItem& item,
    const std::wstring& nameLower,
    const std::wstring& pathLower,
    int64_t nowFileTimeUtc) const noexcept {
    // Merge-check candidate indices from O(1) extension bucket + generic bucket by lowest index (= highest priority)
    size_t bestIdx = rules.size();

    if (!item.extLower.empty()) {
        auto it = extIndex.find(item.extLower);
        if (it != extIndex.end()) {
            for (size_t idx : it->second) {
                if (idx >= bestIdx) {
                    break;
                }
                if (MatchesConditions(rules[idx], item, nameLower, pathLower, nowFileTimeUtc)) {
                    bestIdx = idx;
                    break;
                }
            }
        }
    }

    for (size_t idx : genericIndices) {
        if (idx >= bestIdx) {
            break;
        }
        if (MatchesConditions(rules[idx], item, nameLower, pathLower, nowFileTimeUtc)) {
            bestIdx = idx;
            break;
        }
    }

    return (bestIdx < rules.size()) ? &rules[bestIdx] : nullptr;
}

RuleMatchDecision CompiledRuleEngine::Evaluate(const model::DesktopItem& item, int64_t nowFileTimeUtc) const {
    RuleMatchDecision decision{};

    // FR-032 Priority 1: Excluded or Pinned always beats everything else
    if (item.isExcluded || item.isPinned) {
        decision.source = MatchSource::PinnedOrExcluded;
        decision.targetGroupId = item.assignedGroupId;
        decision.matchedRuleName = item.isExcluded ? "已排除自动整理" : "已固定在当前分组";
        decision.allowPhysicalMove = false;
        return decision;
    }

    // FR-032 Priority 2: Explicit manual group assignment beats automatic rules
    if (!item.manualGroupId.empty()) {
        decision.source = MatchSource::ManualAssignment;
        decision.targetGroupId = item.manualGroupId;
        decision.matchedRuleName = "手动指定分组";
        decision.allowPhysicalMove = false;
        return decision;
    }

    const int64_t nowFt = (nowFileTimeUtc > 0) ? nowFileTimeUtc : CurrentFileTimeUtc();
    const std::wstring nameLower = ToLower(item.displayName);
    const std::wstring pathLower = ToLower(item.canonicalPath);

    // FR-032 Priority 3: User-defined rules
    if (const auto* ur = FindBestMatch(m_userRules, m_userExtIndex, m_userGenericIndices, item, nameLower, pathLower, nowFt);
        ur != nullptr) {
        decision.source = MatchSource::UserRule;
        decision.targetGroupId = ur->rule.targetGroupId;
        decision.matchedRuleId = ur->rule.id;
        decision.matchedRuleName = ur->rule.name;
        decision.allowPhysicalMove = ur->rule.allowPhysicalMove;
        decision.physicalTargetDir = ur->rule.physicalTargetDir;
        return decision;
    }

    // FR-032 Priority 4: Default built-in templates
    if (const auto* dr = FindBestMatch(m_defaultRules, m_defaultExtIndex, m_defaultGenericIndices, item, nameLower, pathLower, nowFt);
        dr != nullptr) {
        decision.source = MatchSource::DefaultTemplate;
        decision.targetGroupId = dr->rule.targetGroupId;
        decision.matchedRuleId = dr->rule.id;
        decision.matchedRuleName = dr->rule.name;
        decision.allowPhysicalMove = dr->rule.allowPhysicalMove;
        decision.physicalTargetDir = dr->rule.physicalTargetDir;
        return decision;
    }

    // FR-034 Priority 5: Unmatched fallback (never auto moves physically)
    decision.source = MatchSource::UnmatchedFallback;
    decision.targetGroupId = item.assignedGroupId.empty() ? "grp-files" : item.assignedGroupId;
    decision.matchedRuleName = "未命中规则（保持原状）";
    decision.allowPhysicalMove = false;
    return decision;
}

std::vector<RuleMatchDecision> CompiledRuleEngine::EvaluateBatch(
    const std::vector<const model::DesktopItem*>& items) const {
    const int64_t nowFt = CurrentFileTimeUtc();
    std::vector<RuleMatchDecision> out;
    out.reserve(items.size());
    for (const auto* item : items) {
        out.push_back(item != nullptr ? Evaluate(*item, nowFt) : RuleMatchDecision{});
    }
    return out;
}

}  // namespace deskmaster::rules
