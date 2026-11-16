cmake_minimum_required(VERSION 3.20)
project(raft_kv_store VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(raft_core
    src/raft/raft_node.cpp
    src/storage/in_memory_storage.cpp
)
target_include_directories(raft_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(raft_core PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
find_package(GTest REQUIRED)

add_executable(raft_unit_tests
    tests/unit/types_test.cpp
    tests/unit/storage_test.cpp
    tests/unit/raft_node_test.cpp
)
target_link_libraries(raft_unit_tests PRIVATE raft_core GTest::gtest_main)

add_executable(raft_cluster_tests
    tests/cluster/leader_election_test.cpp
)
target_link_libraries(raft_cluster_tests PRIVATE raft_core GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(raft_unit_tests)
gtest_discover_tests(raft_cluster_tests)
