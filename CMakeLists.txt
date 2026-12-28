cmake_minimum_required(VERSION 3.20)
project(raft_kv_store VERSION 0.1.0 LANGUAGES CXX)

option(RAFTKV_ENABLE_TSAN "Build with ThreadSanitizer" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(raft_core
    src/cluster/raft_cluster.cpp
    src/raft/raft_node.cpp
    src/raft/persistence.cpp
    src/network/tcp_transport.cpp
    src/network/http_server.cpp
    src/storage/in_memory_storage.cpp
    src/storage/state_machine.cpp
    src/server/kv_service.cpp
    src/server/transaction.cpp
    src/client/client.cpp
    src/client/http_client.cpp
    src/serialization/json.cpp
)
target_include_directories(raft_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(raft_core PRIVATE -Wall -Wextra -Wpedantic
    -Wno-missing-field-initializers -Wno-misleading-indentation
    -Wno-range-loop-construct)
target_link_libraries(raft_core PUBLIC Threads::Threads)
if(RAFTKV_ENABLE_TSAN)
    target_compile_options(raft_core PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
    target_link_options(raft_core PUBLIC -fsanitize=thread)
endif()

add_executable(raft_node
    src/server/main.cpp
)
target_link_libraries(raft_node PRIVATE raft_core)
target_compile_options(raft_node PRIVATE -Wall -Wextra -Wpedantic
    -Wno-missing-field-initializers -Wno-misleading-indentation
    -Wno-range-loop-construct)

add_executable(raftkv_client
    src/client/main.cpp
)
target_link_libraries(raftkv_client PRIVATE raft_core)
target_compile_options(raftkv_client PRIVATE -Wall -Wextra -Wpedantic
    -Wno-missing-field-initializers -Wno-misleading-indentation
    -Wno-range-loop-construct)

add_executable(dashboard_backend
    src/dashboard/main.cpp
    src/dashboard/scenario_lab.cpp
)
target_link_libraries(dashboard_backend PRIVATE raft_core)
target_compile_options(dashboard_backend PRIVATE -Wall -Wextra -Wpedantic
    -Wno-missing-field-initializers -Wno-misleading-indentation
    -Wno-range-loop-construct)

enable_testing()
find_package(GTest REQUIRED)

add_executable(raft_unit_tests
    tests/unit/types_test.cpp
    tests/unit/storage_test.cpp
    tests/unit/raft_node_test.cpp
    tests/unit/transport_test.cpp
    tests/unit/kv_service_test.cpp
    tests/unit/client_test.cpp
    tests/unit/transaction_test.cpp
    tests/unit/persistence_test.cpp
    tests/unit/http_server_test.cpp
    tests/unit/http_client_test.cpp
)
target_link_libraries(raft_unit_tests PRIVATE raft_core GTest::gtest_main)

add_executable(raft_cluster_tests
    tests/cluster/leader_election_test.cpp
    tests/cluster/concurrent_stress_test.cpp
)
target_link_libraries(raft_cluster_tests PRIVATE raft_core GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(raft_unit_tests)
gtest_discover_tests(raft_cluster_tests)
