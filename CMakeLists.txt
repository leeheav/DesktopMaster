cmake_minimum_required(VERSION 3.28)

project(DeskMaster
    VERSION 1.0.0
    DESCRIPTION "DeskMaster V1.0 Native Windows 11 Desktop Enhancement"
    LANGUAGES C CXX
)

# Enforce x64 Windows 11 target
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "DeskMaster V1.0 only supports Windows 11 x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# With a UTF-8 console and Chinese MSVC, CMake can decode /showIncludes as
# GBK during compiler detection. Ninja then silently records zero headers.
if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^娉ㄦ剰:")
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
endif()

option(DESKMASTER_ENABLE_TESTS "Build DeskMaster GoogleTest unit tests" ON)
option(DESKMASTER_ENABLE_ASAN "Enable MSVC AddressSanitizer in Debug builds" OFF)

# Place all C++ runtime outputs together under build/<preset>/bin for seamless staging
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# Shared strict compiler flags for all DeskMaster C++ targets
add_library(deskmaster_build_options INTERFACE)
target_compile_definitions(deskmaster_build_options INTERFACE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A000010
)

if(MSVC)
    target_compile_options(deskmaster_build_options INTERFACE
        /utf-8
        /W4
        /WX
        /permissive-
        /Zc:__cplusplus
        /EHsc
        $<$<CONFIG:Release>:/O2 /Gy /GL>
    )
    target_link_options(deskmaster_build_options INTERFACE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
    if(DESKMASTER_ENABLE_ASAN)
        target_compile_options(deskmaster_build_options INTERFACE $<$<CONFIG:Debug>:/fsanitize=address>)
    endif()
endif()

include(cmake/Dependencies.cmake)

add_subdirectory(libs/DeskMasterEngine)
add_subdirectory(apps/DeskMasterCore)
add_subdirectory(apps/DeskMasterGuard)

if(DESKMASTER_ENABLE_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
