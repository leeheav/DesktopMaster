add_executable(DeskMasterCore WIN32
    src/main.cpp
    src/host/desktop_host.cpp
    src/render/icon_cache.cpp
    src/render/fence_renderer.cpp
    src/shell/file_actions.cpp
    src/shell/ole_drag_drop.cpp
    src/ui/fence_manager.cpp
    src/ui/tool_cards.cpp
    resources/DeskMasterCore.manifest
)

target_include_directories(DeskMasterCore
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(DeskMasterCore
    PRIVATE
        DeskMasterEngineStatic
        user32
        iphlpapi
        gdi32
        shell32
        shlwapi
        ole32
        oleaut32
        oleacc
        dcomp
        d2d1
        dwrite
        windowscodecs
        wtsapi32
        uiautomationcore
)
