#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace deskmaster::model {

enum class ItemSourceType : uint8_t {
    UserDesktop = 0,
    PublicDesktop = 1,
    VirtualShellItem = 2,
    FolderPortal = 3,
    ManagedDirectory = 4,
};

enum class ItemKind : uint8_t {
    File = 0,
    Directory = 1,
    Shortcut = 2,
    VirtualItem = 3,
};

enum class GroupType : uint8_t {
    VirtualFence = 0,
    FolderPortal = 1,
    Tool = 2,
};

enum class ViewMode : uint8_t {
    Grid = 0,
    List = 1,
    Free = 2,
};

enum class SortMode : uint8_t {
    Custom = 0,
    Name = 1,
    Type = 2,
    Size = 3,
    Mtime = 4,
};

struct RelativeRect {
    float x = 0.02f;
    float y = 0.03f;
    float w = 0.24f;
    float h = 0.40f;
};

struct DesktopItem {
    std::string itemId;           // Stable key (canonical lowercase path or CLSID)
    ItemSourceType source = ItemSourceType::UserDesktop;
    std::wstring canonicalPath;   // Full filesystem path or ::{CLSID}
    std::wstring displayName;
    std::wstring extLower;        // Lowercase extension including '.', e.g. L".pdf"
    ItemKind kind = ItemKind::File;
    uint64_t fileSize = 0;
    int64_t mtimeUtc = 0;         // Windows FILETIME 100ns ticks
    uint32_t attributes = 0;
    uint32_t volumeSerial = 0;
    uint64_t fileIdHigh = 0;
    uint64_t fileIdLow = 0;

    bool isCloudPlaceholder = false;
    bool isReparsePoint = false;
    bool isBrokenShortcut = false;
    bool isMissing = false;
    bool physicalMovable = true;

    // Organization metadata
    bool isPinned = false;
    bool isExcluded = false;
    std::string manualGroupId;
    std::string assignedGroupId;
    std::string portalGroupId;    // Non-empty when source == FolderPortal
    int32_t customOrder = 0;
    float freePosX = 0.0f;
    float freePosY = 0.0f;
};

struct DesktopGroup {
    std::string id;
    GroupType type = GroupType::VirtualFence;
    std::wstring title;
    std::wstring portalRootDirectory;
    std::wstring portalCurrentDirectory;  // Supports subfolder browsing inside Folder Portal
    std::string monitorId;
    RelativeRect rect{};
    int32_t zOrder = 0;
    bool visible = true;
    bool rolledUp = false;
    bool expandOnHover = true;
    bool locked = false;
    ViewMode viewMode = ViewMode::Grid;
    SortMode sortMode = SortMode::Custom;
    bool sortAsc = true;
    bool showRuleBadge = false;
    std::string toolId;
    std::wstring toolText;
};

// In-memory desktop state coordinator for virtual fences, folder portals, ordering & NTFS rename tracking.
class DesktopWorkspaceModel {
public:
    DesktopWorkspaceModel();

    void EnsureDefaultGroups();

    // Find a free area, falling back to the smallest overlap on a crowded desktop.
    [[nodiscard]] RelativeRect SuggestPlacement(float width, float height) const;
    std::string CreateTool(const std::string& toolId, const std::wstring& title, const RelativeRect& rect);
    // Validate the entire selection first. Empty target releases manual overrides.
    bool AssignItems(const std::vector<std::string>& itemIds, const std::string& targetGroupId);

    // Group & Folder Portal CRUD
    std::string CreateVirtualFence(const std::wstring& title, const RelativeRect& rect);
    std::string CreateFolderPortal(const std::wstring& title, const std::wstring& directory, const RelativeRect& rect);
    // Deleting a virtual fence moves its items back to ungrouped/default; deleting a portal ONLY unbinds (never deletes files).
    bool DeleteGroup(const std::string& groupId);
    bool RenameGroup(const std::string& groupId, const std::wstring& newTitle);
    bool SetGroupRolledUp(const std::string& groupId, bool rolledUp);
    bool SetGroupLocked(const std::string& groupId, bool locked);
    bool SetGroupRect(const std::string& groupId, const RelativeRect& rect);
    bool SetGroupViewMode(const std::string& groupId, ViewMode mode);
    bool SetGroupSortMode(const std::string& groupId, SortMode mode, bool ascending);

    // Folder Portal navigation (enter child folder / navigate up to parent, clamped to portalRootDirectory)
    bool NavigatePortalInto(const std::string& groupId, const std::wstring& childDir);
    bool NavigatePortalUp(const std::string& groupId);

    // Sync items discovered from filesystem/shell while preserving manual assignments, pin/exclude & customOrder.
    // Returns true if an NTFS rename changed a persistent item key.
    bool ReconcileDesktopItems(std::vector<DesktopItem> freshItems);
    void ReconcilePortalItems(const std::string& groupId, std::vector<DesktopItem> freshItems);

    // Item organization actions (virtual only - never moves real files)
    bool MoveItemToVirtualGroup(const std::string& itemId, const std::string& targetGroupId, int32_t insertOrder = -1);
    bool SetItemAutoGroup(const std::string& itemId, const std::string& targetGroupId, int32_t customOrder = -1);
    bool EnsureVirtualGroupWithId(const std::string& groupId, const std::wstring& title);
    bool SetItemPinned(const std::string& itemId, bool pinned);
    bool SetItemExcluded(const std::string& itemId, bool excluded);

    [[nodiscard]] const std::vector<DesktopGroup>& GetGroups() const noexcept { return m_groups; }
    [[nodiscard]] std::vector<const DesktopItem*> GetAllNonPortalItems() const;
    [[nodiscard]] DesktopGroup* FindGroup(const std::string& groupId) noexcept;
    [[nodiscard]] const DesktopGroup* FindGroup(const std::string& groupId) const noexcept;
    [[nodiscard]] const DesktopItem* FindItem(const std::string& itemId) const noexcept;

    // Returns sorted items belonging to a specific virtual fence or folder portal.
    [[nodiscard]] std::vector<const DesktopItem*> GetOrderedItemsForGroup(const std::string& groupId) const;
    [[nodiscard]] size_t TotalItemCount() const noexcept { return m_items.size(); }

    // ---- Persistence (implemented in desktop_model_persistence.cpp) ----
    // Serializes groups (layout, title, portal binding, view/sort/lock/roll-up) and per-item organization
    // metadata (assigned/manual group, pin, exclude, custom order) to a UTF-8 JSON string.
    [[nodiscard]] std::string ExportStateJson() const;
    // Restores state produced by ExportStateJson(). Item metadata is applied to items already present and
    // remembered for items discovered by the next ReconcileDesktopItems(). Folder Portal items are dropped
    // (they must be re-enumerated). Returns false (and leaves the model untouched) on invalid input.
    bool ImportStateJson(const std::string& json);

private:
    struct PersistedItemMeta {
        std::string assignedGroupId;
        std::string manualGroupId;
        bool isPinned = false;
        bool isExcluded = false;
        int32_t customOrder = 0;
        float freePosX = 0.0f;
        float freePosY = 0.0f;
    };

    struct FileIdKey {
        uint32_t volumeSerial = 0;
        uint64_t high = 0;
        uint64_t low = 0;
        bool operator==(const FileIdKey&) const = default;
    };

    struct FileIdKeyHash {
        size_t operator()(const FileIdKey& k) const noexcept;
    };

    std::vector<DesktopGroup> m_groups;
    std::unordered_map<std::string, DesktopItem> m_items;
    std::unordered_map<FileIdKey, std::string, FileIdKeyHash> m_fileIdIndex;
    // Metadata restored from disk for items not yet enumerated; consumed by the next ReconcileDesktopItems().
    std::unordered_map<std::string, PersistedItemMeta> m_pendingItemMeta;
    uint64_t m_nextGroupSeq = 1;

    std::string PickDefaultVirtualGroupId(const DesktopItem& item) const;
    void ApplyPersistedMetadata(DesktopItem& item, const PersistedItemMeta& meta) const;
    void RebuildFileIdIndex();
};

}  // namespace deskmaster::model
