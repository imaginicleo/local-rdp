cmake_minimum_required(VERSION 3.20)
project(LocalRDPClient LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(local_rdp_client
    src/main.cpp
    src/NetClient.cpp
    src/H264Decoder.cpp
    src/D3D11Renderer.cpp
    src/AudioPlayer.cpp
    src/TopBar.cpp
)

target_include_directories(local_rdp_client PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/../proto"
)

target_compile_definitions(local_rdp_client PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

if (MSVC)
    target_compile_options(local_rdp_client PRIVATE /utf-8)
endif()

target_link_libraries(local_rdp_client PRIVATE
    ws2_32
    d3d11
    dxgi
    d3dcompiler
    mfplat
    mfuuid
    mf
    winmm
    user32
    gdi32
    ole32
)
