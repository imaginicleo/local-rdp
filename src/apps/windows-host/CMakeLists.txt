add_executable(local_rdp_win_host main.cpp)
target_link_libraries(local_rdp_win_host PRIVATE local_rdp_base)
if (MSVC)
    target_compile_options(local_rdp_win_host PRIVATE /utf-8)
endif()

# Copy local_rdp_base.dll right next to local_rdp_win_host.exe
add_custom_command(TARGET local_rdp_win_host POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:local_rdp_base>
        $<TARGET_FILE_DIR:local_rdp_win_host>
)
