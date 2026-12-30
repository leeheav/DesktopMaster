#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace deskmaster::engine {

inline constexpr uint32_t kApiVersion = 1;

struct EngineVersionInfo {
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
    uint32_t apiVersion;
    std::string_view versionString;
};

[[nodiscard]] EngineVersionInfo GetVersionInfo() noexcept;
[[nodiscard]] std::string RunSelfCheckDiagnostics();

}  // namespace deskmaster::engine
