# B Layer: Session State Machines + Platform Engines + Pure C ABI DLL

add_library(lrdp_base_session STATIC
    session/viewer_session.cpp
    session/host_session.cpp
)
target_include_directories(lrdp_base_session PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/session")
target_link_libraries(lrdp_base_session PUBLIC lrdp_proto lrdp_pal lrdp_utils)
target_compile_features(lrdp_base_session PUBLIC cxx_std_23)
if (MSVC)
    target_compile_options(lrdp_base_session PRIVATE /utf-8)
endif()

if (WIN32 AND LRDP_BUILD_WIN_BASE)
    add_library(lrdp_engine_win STATIC
        engines/windows/win_dxgi_capture.cpp
        engines/windows/win_mf_encoder.cpp
        engines/windows/win_audio_loopback.cpp
        engines/windows/win_input_injector.cpp
        "${CMAKE_SOURCE_DIR}/client-windows/src/D3D11Renderer.cpp"
        "${CMAKE_SOURCE_DIR}/client-windows/src/H264Decoder.cpp"
        "${CMAKE_SOURCE_DIR}/client-windows/src/AudioPlayer.cpp"
    )
    target_include_directories(lrdp_engine_win PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/engines/windows"
        "${CMAKE_SOURCE_DIR}/client-windows/src"
    )
    target_compile_definitions(lrdp_engine_win PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_link_libraries(lrdp_engine_win PUBLIC
        lrdp_proto
        lrdp_pal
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
    if (MSVC)
        target_compile_options(lrdp_engine_win PRIVATE /utf-8)
    endif()

    add_library(local_rdp_base SHARED
        capi/src/lrdp_base_c.cpp
    )
    target_include_directories(local_rdp_base PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/capi/include")
    target_compile_definitions(local_rdp_base PRIVATE LRDP_BASE_EXPORTS WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_link_libraries(local_rdp_base PRIVATE lrdp_base_session lrdp_engine_win)
    target_link_libraries(local_rdp_base PUBLIC lrdp_proto)
    if (MSVC)
        target_compile_options(local_rdp_base PRIVATE /utf-8)
    endif()
endif()
