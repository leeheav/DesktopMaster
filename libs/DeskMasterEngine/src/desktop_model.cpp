#include "deskmaster/desktop_model.h"

#include <algorithm>
#include <cwctype>
#include <limits>
#include <filesystem>

namespace deskmaster::model {

namespace {

std::wstring ToLowerCopy(const std::wstring& s) {
    std::wstring out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

bool IsSubPathOf(const std::filesystem::path& child, const std::filesystem::path& root) {
    std::error_code ec;
    const auto normChild = std::filesystem::weakly_canonical(child, ec);
    if (ec || normChild.empty()) {
        return false;
    }
    const auto normRoot = std::filesystem::weakly_canonical(root, ec);
    if (ec || normRoot.empty()) {
        return false;
    }
    const std::wstring cStr = ToLowerCopy(normChild.wstring());
    const std::wstring rStr = ToLowerCopy(normRoot.wstring());
    if (cStr.size() < rStr.size()) {
        return false;
    }
    if (cStr.compare(0, rStr.size(), rStr) != 0) {
        return false;
    }
    return cStr.size() == rStr.size() || cStr[rStr.size()] == L'\\' || rStr.back() == L'\\';
}

}  // namespace

size_t DesktopWorkspaceModel::FileIdKeyHash::operator()(const FileIdKey& k) const noexcept {
    size_t h = std::hash<uint32_t>{}(k.volumeSerial);
    h ^= std::hash<uint64_t>{}(k.high) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h ^= std::hash<uint64_t>{}(k.low) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

DesktopWorkspaceModel::DesktopWorkspaceModel() {
    EnsureDefaultGroups();
}

void DesktopWorkspaceModel::EnsureDefaultGroups() {
    if (!m_groups.empty()) {
        return;
    }
    m_groups.push_back(DesktopGroup{
        .id = "grp-apps",
        .type = GroupType::VirtualFence,
        .title = L"应用与系统",
        .rect = RelativeRect{0.02f, 0.04f, 0.24f, 0.42f},
        .zOrder = 1,
        .viewMode = ViewMode::Grid,
        .sortMode = SortMode::Custom,
    });
    m_groups.push_back(DesktopGroup{
        .id = "grp-folders",
        .type = GroupType::VirtualFence,
        .title = L"文件夹",
        .rect = RelativeRect{0.02f, 0.49f, 0.24f, 0.40f},
        .zOrder = 2,
        .viewMode = ViewMode::Grid,
        .sortMode = SortMode::Custom,
    });
    m_groups.push_back(DesktopGroup{
        .id = "grp-files",
        .type = GroupType::VirtualFence,
        .title = L"文档与文件",
        .rect = RelativeRect{0.28f, 0.04f, 0.26f, 0.42f},
        .zOrder = 3,
        .viewMode = ViewMode::Grid,
        .sortMode = SortMode::Custom,
    });
}

RelativeRect DesktopWorkspaceModel::SuggestPlacement(float width, float height) const {
    RelativeRect best{0.02f, 0.04f, width, height};
    float cost = std::numeric_limits<float>::max();
    for (int row = 2; row <= 49; ++row) {
        const float y = row * 0.02f;
        if (y + height > 0.99f) break;
        for (int col = 1; col <= 49; ++col) {
            const float x = col * 0.02f;
            if (x + width > 0.99f) break;
            float overlap = 0;
            for (const auto& g : m_groups) {
                const auto& other = g.rect;
                const float w = std::min(x + width, other.x + other.w + 0.012f) - std::max(x, other.x - 0.012f);
                const float h = std::min(y + height, other.y + other.h + 0.02f) - std::max(y, other.y - 0.02f);
                if (w > 0 && h > 0) overlap += w * h;
            }
            if (overlap < cost) {
                cost = overlap;
                best = {x, y, width, height};
                if (cost == 0) return best;
            }
        }
    }
    return best;
}

std::string DesktopWorkspaceModel::CreateTool(
    const std::string& toolId, const std::wstring& title, const RelativeRect& rect) {
    if (toolId.empty() || title.empty()) return {};
    std::string id;
    do {
        id = "tool-" + std::to_string(m_nextGroupSeq++);
    } while (FindGroup(id));
    m_groups.push_back(DesktopGroup{.id = id, .type = GroupType::Tool, .title = title,
        .rect = rect, .zOrder = static_cast<int32_t>(m_groups.size() + 1), .toolId = toolId});
    return id;
}

bool DesktopWorkspaceModel::AssignItems(const std::vector<std::string>& itemIds, const std::string& targetGroupId) {
    const auto* target = FindGroup(targetGroupId);
    if (itemIds.empty() || (!targetGroupId.empty() && (!target || target->type != GroupType::VirtualFence))) {
        return false;
    }
    for (const auto& id : itemIds) {
        const auto* item = FindItem(id);
        if (!item || item->source == ItemSourceType::FolderPortal) return false;
    }
    for (const auto& id : itemIds) {
        auto& item = m_items.at(id);
        item.manualGroupId = targetGroupId;
        if (target) item.assignedGroupId = targetGroupId;
    }
    return true;
}

std::string DesktopWorkspaceModel::CreateVirtualFence(const std::wstring& title, const RelativeRect& rect) {
    std::string id;
    do {
        id = "grp-custom-" + std::to_string(m_nextGroupSeq++);
    } while (FindGroup(id));
    m_groups.push_back(DesktopGroup{
        .id = id,
        .type = GroupType::VirtualFence,
        .title = title.empty() ? L"新建分组" : title,
        .rect = rect,
        .zOrder = static_cast<int32_t>(m_groups.size() + 1),
    });
    return id;
}

std::string DesktopWorkspaceModel::CreateFolderPortal(
    const std::wstring& title,
    const std::wstring& directory,
    const RelativeRect& rect) {
    std::string id;
    do {
        id = "portal-" + std::to_string(m_nextGroupSeq++);
    } while (FindGroup(id));
    std::wstring displayTitle = title;
    if (displayTitle.empty()) {
        const std::filesystem::path p(directory);
        displayTitle = p.filename().wstring();
        if (displayTitle.empty()) {
            displayTitle = directory;
        }
    }
    m_groups.push_back(DesktopGroup{
        .id = id,
        .type = GroupType::FolderPortal,
        .title = std::move(displayTitle),
        .portalRootDirectory = directory,
        .portalCurrentDirectory = directory,
        .rect = rect,
        .zOrder = static_cast<int32_t>(m_groups.size() + 1),
        .viewMode = ViewMode::List,
        .sortMode = SortMode::Name,
    });
    return id;
}

bool DesktopWorkspaceModel::DeleteGroup(const std::string& groupId) {
    auto it = std::find_if(m_groups.begin(), m_groups.end(), [&](const DesktopGroup& g) { return g.id == groupId; });
    if (it == m_groups.end()) {
        return false;
    }

    if (it->type == GroupType::Tool) {
        m_groups.erase(it);
        return true;
    }
    const bool isPortal = (it->type == GroupType::FolderPortal);
    m_groups.erase(it);

    if (isPortal) {
        // Folder portal deletion ONLY unbinds mapping; remove portal item refs from memory without touching disk.
        for (auto itemIt = m_items.begin(); itemIt != m_items.end();) {
            if (itemIt->second.source == ItemSourceType::FolderPortal && itemIt->second.portalGroupId == groupId) {
                itemIt = m_items.erase(itemIt);
            } else {
                ++itemIt;
            }
        }
    } else {
        // Virtual fence deletion reassigns items back to remaining default fence (real files untouched).
        std::string fallbackId;
        for (const auto& g : m_groups) {
            if (g.type == GroupType::VirtualFence) {
                fallbackId = g.id;
                break;
            }
        }
        for (auto& [_, item] : m_items) {
            if (item.assignedGroupId == groupId) {
                item.assignedGroupId = fallbackId;
            }
            if (item.manualGroupId == groupId) {
                item.manualGroupId.clear();
            }
        }
    }
    RebuildFileIdIndex();
    return true;
}

bool DesktopWorkspaceModel::RenameGroup(const std::string& groupId, const std::wstring& newTitle) {
    auto* g = FindGroup(groupId);
    if (g == nullptr || newTitle.empty()) {
        return false;
    }
    g->title = newTitle;
    return true;
}

bool DesktopWorkspaceModel::SetGroupRolledUp(const std::string& groupId, bool rolledUp) {
    auto* g = FindGroup(groupId);
    if (g == nullptr) {
        return false;
    }
    g->rolledUp = rolledUp;
    return true;
}

bool DesktopWorkspaceModel::SetGroupLocked(const std::string& groupId, bool locked) {
    auto* g = FindGroup(groupId);
    if (g == nullptr) {
        return false;
    }
    g->locked = locked;
    return true;
}

bool DesktopWorkspaceModel::SetGroupRect(const std::string& groupId, const RelativeRect& rect) {
    auto* g = FindGroup(groupId);
    if (g == nullptr || g->locked) {
        return false;
    }
    g->rect = rect;
    return true;
}

bool DesktopWorkspaceModel::SetGroupViewMode(const std::string& groupId, ViewMode mode) {
    auto* g = FindGroup(groupId);
    if (g == nullptr) {
        return false;
    }
    g->viewMode = mode;
    return true;
}

bool DesktopWorkspaceModel::SetGroupSortMode(const std::string& groupId, SortMode mode, bool ascending) {
    auto* g = FindGroup(groupId);
    if (g == nullptr) {
        return false;
    }
    // FR-072: switching between Custom and auto sort preserves item.customOrder automatically!
    g->sortMode = mode;
    g->sortAsc = ascending;
    return true;
}

bool DesktopWorkspaceModel::NavigatePortalInto(const std::string& groupId, const std::wstring& childDir) {
    auto* g = FindGroup(groupId);
    if (g == nullptr || g->type != GroupType::FolderPortal) {
        return false;
    }
    if (!IsSubPathOf(childDir, g->portalRootDirectory)) {
        return false;
    }
    g->portalCurrentDirectory = childDir;
    return true;
}

bool DesktopWorkspaceModel::NavigatePortalUp(const std::string& groupId) {
    auto* g = FindGroup(groupId);
    if (g == nullptr || g->type != GroupType::FolderPortal) {
        return false;
    }
    const std::filesystem::path cur(g->portalCurrentDirectory);
    const std::filesystem::path parent = cur.parent_path();
    if (parent.empty() || !IsSubPathOf(parent, g->portalRootDirectory)) {
        g->portalCurrentDirectory = g->portalRootDirectory;
        return false;
    }
    g->portalCurrentDirectory = parent.wstring();
    return true;
}

std::string DesktopWorkspaceModel::PickDefaultVirtualGroupId(const DesktopItem& item) const {
    auto hasGroup = [&](const char* id) {
        return FindGroup(id) != nullptr && FindGroup(id)->type == GroupType::VirtualFence;
    };

    if ((item.kind == ItemKind::Shortcut || item.kind == ItemKind::VirtualItem) && hasGroup("grp-apps")) {
        return "grp-apps";
    }
    if (item.kind == ItemKind::Directory && hasGroup("grp-folders")) {
        return "grp-folders";
    }
    if (hasGroup("grp-files")) {
        return "grp-files";
    }
    for (const auto& g : m_groups) {
        if (g.type == GroupType::VirtualFence) {
            return g.id;
        }
    }
    return {};
}

bool DesktopWorkspaceModel::ReconcileDesktopItems(std::vector<DesktopItem> freshItems) {
    std::unordered_map<std::string, DesktopItem> nextDesktopMap;
    bool renamed = false;
    int64_t nextOrder = 1;
    for (const auto& [_, item] : m_items) {
        if (item.source != ItemSourceType::FolderPortal) {
            nextOrder = std::max(nextOrder, static_cast<int64_t>(item.customOrder) + 1);
        }
    }
    for (const auto& [_, meta] : m_pendingItemMeta) {
        nextOrder = std::max(nextOrder, static_cast<int64_t>(meta.customOrder) + 1);
    }

    for (auto& item : freshItems) {
        const DesktopItem* previous = nullptr;
        auto byId = m_items.find(item.itemId);
        if (byId != m_items.end()) {
            previous = &byId->second;
        } else if (item.volumeSerial != 0 && (item.fileIdHigh != 0 || item.fileIdLow != 0)) {
            // NTFS 128-bit FileID rename tracking: preserve user's group/pin/order across external renames!
            const FileIdKey key{item.volumeSerial, item.fileIdHigh, item.fileIdLow};
            auto byFid = m_fileIdIndex.find(key);
            if (byFid != m_fileIdIndex.end()) {
                auto oldIt = m_items.find(byFid->second);
                if (oldIt != m_items.end()) {
                    previous = &oldIt->second;
                    renamed = true;
                }
            }
        }

        if (previous != nullptr) {
            item.isPinned = previous->isPinned;
            item.isExcluded = previous->isExcluded;
            item.manualGroupId = previous->manualGroupId;
            item.assignedGroupId = (!previous->assignedGroupId.empty() && FindGroup(previous->assignedGroupId) != nullptr)
                ? previous->assignedGroupId
                : PickDefaultVirtualGroupId(item);
            item.customOrder = previous->customOrder;
            item.freePosX = previous->freePosX;
            item.freePosY = previous->freePosY;
        } else if (auto meta = m_pendingItemMeta.find(item.itemId); meta != m_pendingItemMeta.end()) {
            ApplyPersistedMetadata(item, meta->second);
        } else {
            item.assignedGroupId = PickDefaultVirtualGroupId(item);
            item.customOrder = static_cast<int32_t>(std::min<int64_t>(nextOrder++, INT32_MAX));
        }
        item.isMissing = false;
        nextDesktopMap[item.itemId] = std::move(item);
    }

    // Preserve Folder Portal items untouched; replace non-portal items with reconciled truth from filesystem.
    for (auto it = m_items.begin(); it != m_items.end();) {
        if (it->second.source != ItemSourceType::FolderPortal) {
            it = m_items.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& [k, v] : nextDesktopMap) {
        m_items[k] = std::move(v);
    }
    // Restored metadata is only meaningful for the first enumeration after a restore.
    m_pendingItemMeta.clear();
    RebuildFileIdIndex();
    return renamed;
}

void DesktopWorkspaceModel::ReconcilePortalItems(const std::string& groupId, std::vector<DesktopItem> freshItems) {
    if (FindGroup(groupId) == nullptr) {
        return;
    }
    for (auto it = m_items.begin(); it != m_items.end();) {
        if (it->second.source == ItemSourceType::FolderPortal && it->second.portalGroupId == groupId) {
            it = m_items.erase(it);
        } else {
            ++it;
        }
    }
    int32_t order = 1;
    for (auto& item : freshItems) {
        // The same file can also be on the desktop or in another portal.
        item.itemId = "portal:" + groupId + ":" + item.itemId;
        item.source = ItemSourceType::FolderPortal;
        item.portalGroupId = groupId;
        item.assignedGroupId = groupId;
        item.customOrder = order++;
        m_items[item.itemId] = std::move(item);
    }
    RebuildFileIdIndex();
}

bool DesktopWorkspaceModel::MoveItemToVirtualGroup(
    const std::string& itemId,
    const std::string& targetGroupId,
    int32_t insertOrder) {
    auto it = m_items.find(itemId);
    const auto* group = FindGroup(targetGroupId);
    if (it == m_items.end() || group == nullptr || group->type != GroupType::VirtualFence) {
        return false;
    }
    if (it->second.source == ItemSourceType::FolderPortal) {
        return false;
    }
    it->second.manualGroupId = targetGroupId;
    it->second.assignedGroupId = targetGroupId;
    if (insertOrder >= 0) {
        it->second.customOrder = insertOrder;
    }
    return true;
}

bool DesktopWorkspaceModel::SetItemAutoGroup(
    const std::string& itemId,
    const std::string& targetGroupId,
    int32_t customOrder) {
    auto it = m_items.find(itemId);
    const auto* group = FindGroup(targetGroupId);
    if (it == m_items.end() || group == nullptr || group->type != GroupType::VirtualFence) {
        return false;
    }
    if (it->second.source == ItemSourceType::FolderPortal) {
        return false;
    }
    it->second.assignedGroupId = targetGroupId;
    if (customOrder >= 0) {
        it->second.customOrder = customOrder;
    }
    return true;
}

bool DesktopWorkspaceModel::EnsureVirtualGroupWithId(const std::string& groupId, const std::wstring& title) {
    if (groupId.empty()) {
        return false;
    }
    if (const auto* existing = FindGroup(groupId)) {
        return existing->type == GroupType::VirtualFence;
    }
    const size_t idx = m_groups.size();
    const float col = static_cast<float>(idx % 3) * 0.28f + 0.02f;
    const float row = static_cast<float>((idx / 3) % 2) * 0.45f + 0.04f;
    m_groups.push_back(DesktopGroup{
        .id = groupId,
        .type = GroupType::VirtualFence,
        .title = title.empty() ? L"分类分组" : title,
        .rect = RelativeRect{col, row, 0.25f, 0.40f},
        .zOrder = static_cast<int32_t>(idx + 1),
    });
    return true;
}

std::vector<const DesktopItem*> DesktopWorkspaceModel::GetAllNonPortalItems() const {
    std::vector<const DesktopItem*> out;
    out.reserve(m_items.size());
    for (const auto& [_, item] : m_items) {
        if (item.source != ItemSourceType::FolderPortal) {
            out.push_back(&item);
        }
    }
    return out;
}

bool DesktopWorkspaceModel::SetItemPinned(const std::string& itemId, bool pinned) {
    auto it = m_items.find(itemId);
    if (it == m_items.end()) {
        return false;
    }
    it->second.isPinned = pinned;
    return true;
}

bool DesktopWorkspaceModel::SetItemExcluded(const std::string& itemId, bool excluded) {
    auto it = m_items.find(itemId);
    if (it == m_items.end()) {
        return false;
    }
    it->second.isExcluded = excluded;
    return true;
}

DesktopGroup* DesktopWorkspaceModel::FindGroup(const std::string& groupId) noexcept {
    for (auto& g : m_groups) {
        if (g.id == groupId) {
            return &g;
        }
    }
    return nullptr;
}

const DesktopGroup* DesktopWorkspaceModel::FindGroup(const std::string& groupId) const noexcept {
    for (const auto& g : m_groups) {
        if (g.id == groupId) {
            return &g;
        }
    }
    return nullptr;
}

const DesktopItem* DesktopWorkspaceModel::FindItem(const std::string& itemId) const noexcept {
    auto it = m_items.find(itemId);
    return (it != m_items.end()) ? &it->second : nullptr;
}

std::vector<const DesktopItem*> DesktopWorkspaceModel::GetOrderedItemsForGroup(const std::string& groupId) const {
    std::vector<const DesktopItem*> out;
    const auto* group = FindGroup(groupId);
    if (group == nullptr) {
        return out;
    }
    for (const auto& [_, item] : m_items) {
        if (item.assignedGroupId == groupId) {
            out.push_back(&item);
        }
    }

    const bool asc = group->sortAsc;
    const SortMode mode = group->sortMode;
    std::stable_sort(out.begin(), out.end(), [mode, asc](const DesktopItem* a, const DesktopItem* b) {
        int cmp = 0;
        switch (mode) {
            case SortMode::Custom:
                cmp = (a->customOrder < b->customOrder) ? -1 : ((a->customOrder > b->customOrder) ? 1 : 0);
                break;
            case SortMode::Name: {
                const auto na = ToLowerCopy(a->displayName);
                const auto nb = ToLowerCopy(b->displayName);
                cmp = na.compare(nb);
                break;
            }
            case SortMode::Type: {
                if (a->kind != b->kind) {
                    cmp = (static_cast<int>(a->kind) < static_cast<int>(b->kind)) ? -1 : 1;
                } else {
                    cmp = a->extLower.compare(b->extLower);
                }
                break;
            }
            case SortMode::Size:
                cmp = (a->fileSize < b->fileSize) ? -1 : ((a->fileSize > b->fileSize) ? 1 : 0);
                break;
            case SortMode::Mtime:
                cmp = (a->mtimeUtc < b->mtimeUtc) ? -1 : ((a->mtimeUtc > b->mtimeUtc) ? 1 : 0);
                break;
        }
        if (cmp == 0) {
            cmp = ToLowerCopy(a->displayName).compare(ToLowerCopy(b->displayName));
        }
        return asc ? (cmp < 0) : (cmp > 0);
    });
    return out;
}

void DesktopWorkspaceModel::RebuildFileIdIndex() {
    m_fileIdIndex.clear();
    for (const auto& [id, item] : m_items) {
        if (item.source != ItemSourceType::FolderPortal && item.volumeSerial != 0 &&
            (item.fileIdHigh != 0 || item.fileIdLow != 0)) {
            m_fileIdIndex[FileIdKey{item.volumeSerial, item.fileIdHigh, item.fileIdLow}] = id;
        }
    }
}

}  // namespace deskmaster::model
