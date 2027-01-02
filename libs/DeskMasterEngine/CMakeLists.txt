# Static C++20 core engine library (linked directly by DeskMasterCore & Tests)
add_library(DeskMasterEngineStatic STATIC
    src/engine_version.cpp
    src/config_store.cpp
    src/ipc_protocol.cpp
    src/desktop_model.cpp
    src/desktop_model_persistence.cpp
    src/shell_enumerator.cpp
    src/directory_watcher.cpp
    src/database.cpp
    src/rule_engine.cpp
    src/organizer.cpp
    src/wallpaper_composer.cpp
    src/theme_profile.cpp
    src/monitor_layout.cpp
)

target_include_directories(DeskMasterEngineStatic
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(DeskMasterEngineStatic
    PUBLIC
        deskmaster_build_options
        WIL::WIL
        deskmaster_sqlite3
        nlohmann_json::nlohmann_json
        advapi32
        shell32
        shlwapi
        shcore
        ole32
        d2d1
        windowscodecs
)

# Thin C ABI DLL (loaded via P/Invoke by on-demand C# WinUI 3 DeskMasterUI)
add_library(DeskMasterEngine SHARED
    src/engine_capi.cpp
)

target_compile_definitions(DeskMasterEngine
    PRIVATE
        DESKMASTER_ENGINE_EXPORTS
)

target_link_libraries(DeskMasterEngine
    PUBLIC
        DeskMasterEngineStatic
)
