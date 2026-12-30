add_executable(DeskMasterGuard WIN32
    src/main.cpp
)

# Keep DeskMasterGuard ultra-lightweight: link ONLY minimal Win32 libraries
target_link_libraries(DeskMasterGuard
    PRIVATE
        deskmaster_build_options
        kernel32
        user32
)
