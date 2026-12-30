# Redirect downloaded source & build cache to pure ASCII E: drive cache when available
if(DEFINED ENV{DESKMASTER_DEPS_CACHE} AND NOT "$ENV{DESKMASTER_DEPS_CACHE}" STREQUAL "")
    set(FETCHCONTENT_BASE_DIR "$ENV{DESKMASTER_DEPS_CACHE}" CACHE PATH "DeskMaster third-party deps cache" FORCE)
endif()

include(FetchContent)

# Suppress CMake CMP0135 download timestamp warning cleanly
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# 1. Microsoft WIL (Windows Implementation Libraries - header only)
set(WIL_BUILD_PACKAGING OFF CACHE BOOL "" FORCE)
set(WIL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    wil
    URL "https://github.com/microsoft/wil/archive/refs/tags/v1.0.250325.1.zip"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(wil)

# 2. nlohmann/json (header only)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    nlohmann_json
    URL "https://github.com/nlohmann/json/archive/refs/tags/v3.11.3.zip"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

# 3. SQLite3 official amalgamation (compiled statically -> zero external sqlite3.dll!)
FetchContent_Declare(
    sqlite3_amalgamation
    URL "https://www.sqlite.org/2025/sqlite-amalgamation-3490100.zip"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(sqlite3_amalgamation)

add_library(deskmaster_sqlite3 STATIC
    "${sqlite3_amalgamation_SOURCE_DIR}/sqlite3.c"
)
target_include_directories(deskmaster_sqlite3
    SYSTEM PUBLIC
        "${sqlite3_amalgamation_SOURCE_DIR}"
)
target_compile_definitions(deskmaster_sqlite3
    PUBLIC
        SQLITE_THREADSAFE=1
        SQLITE_ENABLE_FTS5
        SQLITE_ENABLE_RTREE
        SQLITE_OMIT_DEPRECATED
)
if(MSVC)
    target_compile_options(deskmaster_sqlite3 PRIVATE /W0 /utf-8 $<$<CONFIG:Release>:/O2 /Gy>)
endif()

# 4. GoogleTest (only when tests are enabled)
if(DESKMASTER_ENABLE_TESTS)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        URL "https://github.com/google/googletest/archive/refs/tags/v1.16.0.zip"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(googletest)
endif()
