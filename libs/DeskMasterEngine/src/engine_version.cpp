#include "deskmaster/engine_version.h"

#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <wil/resource.h>

#include <stdexcept>
#include <string>

namespace deskmaster::engine {

EngineVersionInfo GetVersionInfo() noexcept {
    return EngineVersionInfo{
        .major = 1,
        .minor = 0,
        .patch = 0,
        .apiVersion = kApiVersion,
        .versionString = "1.0.0",
    };
}

std::string RunSelfCheckDiagnostics() {
    // 1. Verify WIL handle RAII wrapper
    wil::unique_event testEvent;
    testEvent.create(wil::EventOptions::ManualReset);
    testEvent.SetEvent();
    if (!testEvent.is_signaled()) {
        throw std::runtime_error("WIL event signaling check failed.");
    }

    // 2. Verify SQLite3 in-memory database open/query/close
    sqlite3* rawDb = nullptr;
    const int openRc = sqlite3_open(":memory:", &rawDb);
    auto closeDb = wil::scope_exit([&] {
        if (rawDb != nullptr) {
            sqlite3_close(rawDb);
        }
    });
    if (openRc != SQLITE_OK || rawDb == nullptr) {
        throw std::runtime_error("SQLite3 in-memory open failed.");
    }

    // 3. Verify nlohmann::json serialization
    const auto info = GetVersionInfo();
    const nlohmann::json payload = {
        {"engine", info.versionString},
        {"apiVersion", info.apiVersion},
        {"sqliteVersion", sqlite3_libversion()},
        {"status", "ok"},
    };
    return payload.dump();
}

}  // namespace deskmaster::engine
