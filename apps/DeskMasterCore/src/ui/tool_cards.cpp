#include "tool_cards.h"

#include <winsock2.h>
#include <windows.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <wil/resource.h>

#include <algorithm>
#include <chrono>
#include <format>

namespace deskmaster::tools {
namespace {

View Clock(State&, uint64_t) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    return {.value = std::format(L"{:02}:{:02}:{:02}", t.wHour, t.wMinute, t.wSecond),
            .caption = std::format(L"{} 年 {} 月 {} 日   星期{}", t.wYear, t.wMonth, t.wDay,
                                   L"日一二三四五六"[t.wDayOfWeek]), .refreshMs = 1000};
}

View Calendar(State& state, uint64_t) {
    using namespace std::chrono;
    SYSTEMTIME t{};
    GetLocalTime(&t);
    const year_month current{year{t.wYear}, month{t.wMonth}};
    const year_month ym = current + months{state.monthOffset};
    const auto first = sys_days{ym / day{1}};
    return {.layout = Layout::Calendar,
            .value = std::format(L"{} 年 {} 月", static_cast<int>(ym.year()), static_cast<unsigned>(ym.month())),
            .firstColumn = static_cast<int>(weekday{first}.iso_encoding()) - 1,
            .days = static_cast<int>(static_cast<unsigned>((ym / last).day())),
            .today = ym == current ? static_cast<int>(t.wDay) : 0,
            .buttons = {L"上月", L"今天", L"下月"}, .refreshMs = 60000};
}

void ChangeMonth(State& state, int button, uint64_t) {
    state.monthOffset = button == 1 ? 0 : std::clamp(state.monthOffset + (button == 0 ? -1 : 1), -1200, 1200);
}

uint64_t AsTicks(FILETIME t) {
    return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}

View Cpu(State& state, uint64_t) {
    FILETIME idle{}, kernel{}, user{};
    View view{.value = L"—", .caption = L"CPU 使用率", .refreshMs = 1500};
    if (!GetSystemTimes(&idle, &kernel, &user)) return view;
    const uint64_t total = AsTicks(kernel) + AsTicks(user);
    const uint64_t freeTicks = AsTicks(idle);
    if (state.total && total > state.total && freeTicks >= state.idle) {
        view.fraction = std::clamp(1.0f - static_cast<float>(freeTicks - state.idle) /
                                           static_cast<float>(total - state.total), 0.0f, 1.0f);
        view.value = std::format(L"{:.0f}%", view.fraction * 100);
    }
    state.total = total;
    state.idle = freeTicks;
    return view;
}

View Memory(State&, uint64_t) {
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    View view{.value = L"—", .caption = L"物理内存", .refreshMs = 2000};
    if (GlobalMemoryStatusEx(&mem)) {
        constexpr double gib = 1073741824.0;
        view.value = std::format(L"{}%", mem.dwMemoryLoad);
        view.caption = std::format(L"已用 {:.1f} / {:.1f} GB", static_cast<double>(mem.ullTotalPhys - mem.ullAvailPhys) / gib,
                                  static_cast<double>(mem.ullTotalPhys) / gib);
        view.fraction = static_cast<float>(mem.dwMemoryLoad) / 100;
    }
    return view;
}

std::wstring Rate(uint64_t bytes, uint64_t ms) {
    const double kb = static_cast<double>(bytes) * 1000.0 / static_cast<double>(ms) / 1024.0;
    return kb >= 1024 ? std::format(L"{:.1f} MB/s", kb / 1024) : std::format(L"{:.1f} KB/s", kb);
}

View Network(State& state, uint64_t now) {
    View view{.value = L"—", .caption = L"正在采样", .refreshMs = 1500};
    MIB_IF_TABLE2* table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR) {
        view.caption = L"无法读取网卡";
        return view;
    }
    auto release = wil::scope_exit([&] { FreeMibTable(table); });
    uint64_t down = 0, up = 0;
    decltype(state.interfaces) next;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const auto& row = table->Table[i];
        if (row.OperStatus != IfOperStatusUp || row.Type == IF_TYPE_SOFTWARE_LOOPBACK ||
            !row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
        const auto id = row.InterfaceLuid.Value;
        next[id] = {row.InOctets, row.OutOctets};
        if (auto old = state.interfaces.find(id); old != state.interfaces.end()) {
            if (row.InOctets >= old->second.first) down += row.InOctets - old->second.first;
            if (row.OutOctets >= old->second.second) up += row.OutOctets - old->second.second;
        }
    }
    if (next.empty()) {
        view.caption = L"没有活动的物理网卡";
    } else if (state.sampledAt && now > state.sampledAt) {
        view.value = L"↓ " + Rate(down, now - state.sampledAt);
        view.caption = L"上传   ↑ " + Rate(up, now - state.sampledAt);
    }
    state.sampledAt = now;
    state.interfaces = std::move(next);
    return view;
}

View Timer(State& state, uint64_t now) {
    uint64_t ms = state.elapsedMs + (state.running ? now - state.startedAt : 0);
    const uint64_t duration = state.durationMinutes * 60000ull;
    if (duration && ms >= duration) {
        state.running = false;
        state.finished = true;
        state.elapsedMs = ms = duration;
    }
    const uint64_t sec = duration ? (duration - ms + 999) / 1000 : ms / 1000;
    return {.value = std::format(L"{:02}:{:02}:{:02}", sec / 3600, sec / 60 % 60, sec % 60),
            .caption = state.finished ? L"时间到" : (duration ? L"倒计时" : L"正计时"),
            .buttons = {state.running ? L"暂停" : (state.finished ? L"再来" : (ms ? L"继续" : L"开始")),
                        L"归零", duration ? std::format(L"{} 分钟", state.durationMinutes) : L"切换模式"},
            .refreshMs = state.running ? 1000u : 0u};
}

void ControlTimer(State& state, int button, uint64_t now) {
    if (button == 0) {
        if (state.running) {
            state.elapsedMs += now - state.startedAt;
        } else {
            if (state.finished) state.elapsedMs = 0;
            state.finished = false;
            state.startedAt = now;
        }
        state.running = !state.running;
    } else {
        if (button == 2) {
            if (state.running) return;
            const auto m = state.durationMinutes;
            state.durationMinutes = m == 0 ? 5 : m == 5 ? 15 : m == 15 ? 25 : 0;
        }
        state.running = state.finished = false;
        state.elapsedMs = 0;
    }
}

View Note(State&, uint64_t) {
    return {.layout = Layout::Note};
}

// Add a reader and one entry here. Both the desktop menu and WinUI use this catalog.
constexpr Definition catalog[] = {
    {"timer", L"计时器", L"正计时，或切换 5 / 15 / 25 分钟倒计时", 0.22f, 0.28f, Timer, ControlTimer},
    {"cpu", L"CPU", L"实时查看处理器使用率", 0.19f, 0.23f, Cpu},
    {"memory", L"内存", L"物理内存用量和总容量", 0.19f, 0.23f, Memory},
    {"network", L"网速", L"活动物理网卡的下载和上传速率", 0.21f, 0.23f, Network},
    {"calendar", L"日历", L"按月浏览，快速返回今天", 0.23f, 0.43f, Calendar, ChangeMonth},
    {"clock", L"时钟", L"本地时间、日期和星期", 0.21f, 0.22f, Clock},
    {"note", L"备忘录", L"双击正文编辑，点击别处保存", 0.22f, 0.32f, Note},
};
}  // namespace

std::span<const Definition> Catalog() { return catalog; }
const Definition* Find(std::string_view id) {
    for (const auto& tool : catalog) {
        if (tool.id == id) return &tool;
    }
    return nullptr;
}

}  // namespace deskmaster::tools
