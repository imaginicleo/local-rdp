# C Layer: 100% platform-independent common libraries + thin PAL

add_library(lrdp_proto INTERFACE)
target_include_directories(lrdp_proto INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/proto")

add_library(lrdp_utils INTERFACE)
target_include_directories(lrdp_utils INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/utils")

add_library(lrdp_pal STATIC
    pal/pal_socket.cpp
)
target_include_directories(lrdp_pal PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/pal")
target_compile_features(lrdp_pal PUBLIC cxx_std_23)
if (WIN32)
    target_link_libraries(lrdp_pal PUBLIC ws2_32)
endif()
if (MSVC)
    target_compile_options(lrdp_pal PRIVATE /utf-8)
endif()
