add_executable(DeskMasterEngineTests
    engine_smoke_test.cpp
    config_store_test.cpp
    ipc_protocol_test.cpp
    shell_sync_test.cpp
    organizer_test.cpp
    wallpaper_theme_test.cpp
    monitor_accessibility_test.cpp
    tool_cards_test.cpp
    ../apps/DeskMasterCore/src/ui/tool_cards.cpp
)

target_link_libraries(DeskMasterEngineTests
    PRIVATE
        DeskMasterEngine
        iphlpapi
        GTest::gtest_main
)

# Register directly with CTest (avoids gtest_discover_tests narrow-char JSON path issues on non-ASCII dirs)
add_test(
    NAME DeskMasterEngineTests
    COMMAND $<TARGET_FILE:DeskMasterEngineTests> --gtest_color=no
)
