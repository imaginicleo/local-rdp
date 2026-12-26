cmake_minimum_required(VERSION 3.20)
project(LocalRDP LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(LRDP_BUILD_TESTS "Build unit tests" ON)
option(LRDP_BUILD_WIN_BASE "Build Windows B-layer engines, C ABI DLL, and CLI host" ON)

# C Layer: 100% platform-independent common + RDP core
add_subdirectory(common)
add_subdirectory(rdp-core-cpp)

# B Layer: Session + Platform Engines + C ABI (enabled once base/CMakeLists.txt exists)
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/base/CMakeLists.txt")
    add_subdirectory(base)
endif()

# A Layer: Native C++ Apps (e.g. windows-host CLI)
if (WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/windows-host/CMakeLists.txt")
    add_subdirectory(apps/windows-host)
endif()

if (LRDP_BUILD_TESTS)
    enable_testing()
    add_executable(test_common_utils tests/common/test_common_utils.cpp)
    target_link_libraries(test_common_utils PRIVATE lrdp_proto lrdp_utils lrdp_pal)
    if (MSVC)
        target_compile_options(test_common_utils PRIVATE /utf-8)
    endif()
    add_test(NAME test_common_utils COMMAND test_common_utils)
endif()
