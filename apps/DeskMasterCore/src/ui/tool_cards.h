#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace deskmaster::tools {

// Everything here is local to one card window. Only toolId and user content
// belong to the persistent model. Never serialize live OS counters.
struct State {
    uint64_t sampledAt = 0;
    uint64_t total = 0;
    uint64_t idle = 0;
    std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> interfaces;
    uint64_t startedAt = 0;
    uint64_t elapsedMs = 0;
    uint32_t durationMinutes = 0;
    bool running = false;
    bool finished = false;
    int monthOffset = 0;
};

enum class Layout { Value, Calendar, Note };
struct View {
    Layout layout = Layout::Value;
    std::wstring value;
    std::wstring caption;
    float fraction = -1;
    int firstColumn = 0;
    int days = 0;
    int today = 0;
    std::array<std::wstring, 3> buttons{};
    uint32_t refreshMs = 0;
};

struct Definition {
    const char* id;
    const wchar_t* name;
    const wchar_t* description;
    float width;
    float height;
    View (*read)(State&, uint64_t now);
    void (*click)(State&, int button, uint64_t now) = nullptr;
};

std::span<const Definition> Catalog();
const Definition* Find(std::string_view id);

}  // namespace deskmaster::tools
