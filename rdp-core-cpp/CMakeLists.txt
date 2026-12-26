cmake_minimum_required(VERSION 3.20)
project(LocalRDPCoreCpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(rdp_core_cpp STATIC
    src/rdp_crypto.cpp
    src/rdp_nla.cpp
    src/rdp_protocol.cpp
    src/rdp_session.cpp
    src/rdp_server_c.cpp
)

target_include_directories(rdp_core_cpp PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

add_executable(test_rdp_protocol
    tests/test_rdp_protocol.cpp
)

target_link_libraries(test_rdp_protocol PRIVATE rdp_core_cpp)
