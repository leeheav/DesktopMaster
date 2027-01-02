#include "deskmaster/desktop_model.h"

#include <windows.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace deskmaster::model {
namespace {
using Json = nlohmann::json;

std::string EncodeText(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int length = static_cast<int>(text.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, result.data(), size, nullptr, nullptr)) {
        throw std::invalid_argument("Invalid workspace text");
    }
    return result;
}

std::wstring DecodeText(const Json& value) {
    const auto& text = value.get_ref<const std::string&>();
    if (text.empty()) {
        return {};
    }
    const int length = static_cast<int>(text.size());
    std::wstring result(text.size(), L'\0');
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, result.data(), length);
    if (!size || text.find('\0') != std::string::npos) {
        throw std::invalid_argument("Invalid workspace text");
    }
    result.resize(static_cast<size_t>(size));
    return result;
}

int32_t ReadInt(const Json& value, int32_t min = INT32_MIN, int32_t max = INT32_MAX) {
    if (!value.is_number_integer() || value < min || value > max) {
        throw std::invalid_argument("Invalid workspace integer");
    }
    return value.get<int32_t>();
}

float ReadFloat(const Json& value) {
    if (!value.is_number() || !std::isfinite(value.get<float>())) {
        throw std::invalid_argument("Invalid workspace coordinate");
    }
    return value.get<float>();
}

DesktopGroup ReadGroup(const Json& obj) {
    DesktopGroup g{};
    obj.at("id").get_to(g.id);
    g.type = static_cast<GroupType>(ReadInt(obj.at("type"), 0, 2));
    g.title = DecodeText(obj.at("title"));
    if (g.type == GroupType::Tool) {
        obj.at("toolId").get_to(g.toolId);
        if (obj.contains("toolText")) g.toolText = DecodeText(obj.at("toolText"));
        if (g.toolId.empty() || g.toolText.size() > 4096) {
            throw std::invalid_argument("Invalid tool card");
        }
    }
    g.portalRootDirectory = DecodeText(obj.at("portalRootDirectory"));
    g.portalCurrentDirectory = DecodeText(obj.at("portalCurrentDirectory"));
    obj.at("monitorId").get_to(g.monitorId);
    const auto& rect = obj.at("rect");
    g.rect = {ReadFloat(rect.at("x")), ReadFloat(rect.at("y")), ReadFloat(rect.at("w")), ReadFloat(rect.at("h"))};
    if (g.id.empty() || g.title.empty() || g.rect.x < 0 || g.rect.x >= 1 || g.rect.y < 0 || g.rect.y >= 1 ||
        g.rect.w <= 0 || g.rect.w > 1 || g.rect.h <= 0 || g.rect.h > 1) {
        throw std::invalid_argument("Invalid workspace group");
    }
    g.zOrder = ReadInt(obj.at("zOrder"));
    obj.at("visible").get_to(g.visible);
    obj.at("rolledUp").get_to(g.rolledUp);
    obj.at("expandOnHover").get_to(g.expandOnHover);
    obj.at("locked").get_to(g.locked);
    g.viewMode = static_cast<ViewMode>(ReadInt(obj.at("viewMode"), 0, 2));
    g.sortMode = static_cast<SortMode>(ReadInt(obj.at("sortMode"), 0, 4));
    obj.at("sortAsc").get_to(g.sortAsc);
    obj.at("showRuleBadge").get_to(g.showRuleBadge);
    return g;
}
}  // namespace

std::string DesktopWorkspaceModel::ExportStateJson() const {
    Json groups = Json::array();
    for (const auto& g : m_groups) {
        groups.push_back({
            {"id", g.id}, {"type", g.type}, {"title", EncodeText(g.title)},
            {"portalRootDirectory", EncodeText(g.portalRootDirectory)},
            {"portalCurrentDirectory", EncodeText(g.portalCurrentDirectory)}, {"monitorId", g.monitorId},
            {"rect", {{"x", g.rect.x}, {"y", g.rect.y}, {"w", g.rect.w}, {"h", g.rect.h}}},
            {"zOrder", g.zOrder}, {"visible", g.visible}, {"rolledUp", g.rolledUp},
            {"expandOnHover", g.expandOnHover}, {"locked", g.locked}, {"viewMode", g.viewMode},
            {"sortMode", g.sortMode}, {"sortAsc", g.sortAsc}, {"showRuleBadge", g.showRuleBadge},
        });
        if (g.type == GroupType::Tool) {
            groups.back()["toolId"] = g.toolId;
            groups.back()["toolText"] = EncodeText(g.toolText);
        }
    }
    Json items = Json::object();
    auto save = [&](const std::string& id, const auto& item) {
        items[id] = {
            {"assignedGroupId", item.assignedGroupId}, {"manualGroupId", item.manualGroupId},
            {"isPinned", item.isPinned}, {"isExcluded", item.isExcluded}, {"customOrder", item.customOrder},
            {"freePosX", item.freePosX}, {"freePosY", item.freePosY},
        };
    };
    for (const auto& [id, meta] : m_pendingItemMeta) {
        save(id, meta);
    }
    for (const auto& [id, item] : m_items) {
        if (item.source != ItemSourceType::FolderPortal) {
            save(id, item);
        }
    }
    return Json{{"version", 1}, {"nextGroupSeq", m_nextGroupSeq},
                {"groups", std::move(groups)}, {"items", std::move(items)}}.dump();
}

void DesktopWorkspaceModel::ApplyPersistedMetadata(DesktopItem& item, const PersistedItemMeta& meta) const {
    const auto* assigned = FindGroup(meta.assignedGroupId);
    const auto* manual = FindGroup(meta.manualGroupId);
    item.manualGroupId = manual && manual->type == GroupType::VirtualFence ? manual->id : std::string{};
    item.assignedGroupId = assigned && assigned->type == GroupType::VirtualFence
        ? assigned->id : PickDefaultVirtualGroupId(item);
    item.isPinned = meta.isPinned;
    item.isExcluded = meta.isExcluded;
    item.customOrder = meta.customOrder;
    item.freePosX = meta.freePosX;
    item.freePosY = meta.freePosY;
}

bool DesktopWorkspaceModel::ImportStateJson(const std::string& json) {
    try {
        const auto state = Json::parse(json);
        if (state.at("version") != 1 || !state.at("groups").is_array() || !state.at("items").is_object() ||
            !state.at("nextGroupSeq").is_number_unsigned()) {
            return false;
        }
        DesktopWorkspaceModel next;
        next.m_groups.clear();
        state.at("nextGroupSeq").get_to(next.m_nextGroupSeq);
        if (!next.m_nextGroupSeq || next.m_nextGroupSeq == UINT64_MAX) {
            return false;
        }
        std::unordered_set<std::string> ids;
        for (const auto& obj : state.at("groups")) {
            auto& g = next.m_groups.emplace_back(ReadGroup(obj));
            if (!ids.insert(g.id).second || g.id == "desktop-user" || g.id == "desktop-public") {
                return false;
            }
            if (g.type == GroupType::FolderPortal) {
                if (!std::filesystem::path(g.portalRootDirectory).is_absolute() ||
                    !std::filesystem::path(g.portalCurrentDirectory).is_absolute()) {
                    return false;
                }
                if (g.portalCurrentDirectory != g.portalRootDirectory &&
                    !next.NavigatePortalInto(g.id, g.portalCurrentDirectory)) {
                    return false;
                }
            }
        }
        for (const auto& [id, obj] : state.at("items").items()) {
            auto& meta = next.m_pendingItemMeta[id];
            obj.at("assignedGroupId").get_to(meta.assignedGroupId);
            obj.at("manualGroupId").get_to(meta.manualGroupId);
            obj.at("isPinned").get_to(meta.isPinned);
            obj.at("isExcluded").get_to(meta.isExcluded);
            meta.customOrder = ReadInt(obj.at("customOrder"));
            meta.freePosX = ReadFloat(obj.at("freePosX"));
            meta.freePosY = ReadFloat(obj.at("freePosY"));
        }
        for (const auto& [id, item] : m_items) {
            if (item.source == ItemSourceType::FolderPortal) {
                continue;
            }
            auto& copy = next.m_items.emplace(id, item).first->second;
            auto meta = next.m_pendingItemMeta.find(id);
            if (meta != next.m_pendingItemMeta.end()) {
                next.ApplyPersistedMetadata(copy, meta->second);
                next.m_pendingItemMeta.erase(meta);
            } else {
                next.ApplyPersistedMetadata(copy, {});
            }
        }
        next.RebuildFileIdIndex();
        *this = std::move(next);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace deskmaster::model
