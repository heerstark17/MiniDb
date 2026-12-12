
cmake_minimum_required(VERSION 3.16)

project(MiniDB LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Core database library
add_library(minidb STATIC
    src/catalog/catalog.cpp
    src/catalog/catalog_table.cpp
    src/catalog/schema.cpp
    src/common/serialization.cpp
    src/recovery/transaction_pages.cpp
    src/recovery/wal.cpp
    src/sql/executor.cpp
    src/sql/parser.cpp
    src/sql/session.cpp
    src/storage/b_plus_tree.cpp
    src/storage/buffer_pool_manager.cpp
    src/storage/disk_manager.cpp
    src/storage/rid.cpp
    src/storage/slotted_page.cpp
    src/storage/table_heap.cpp
    src/storage/tuple.cpp
)

target_include_directories(minidb PUBLIC include)

target_compile_options(minidb PRIVATE
    -Wall -Wextra -Wpedantic
)

target_compile_definitions(minidb PRIVATE
    _FILE_OFFSET_BITS=64
)

add_executable(minidb_cli src/sql/main.cpp)
target_link_libraries(minidb_cli PRIVATE minidb)

add_executable(minidb_web web/engine.cpp)
target_link_libraries(minidb_web PRIVATE minidb)
target_compile_options(minidb_web PRIVATE -Wall -Wextra -Wpedantic)

add_executable(sql_benchmark experiments/sql_benchmark.cpp)
target_link_libraries(sql_benchmark PRIVATE minidb)

# Enable testing
enable_testing()

foreach(test_name IN ITEMS
    b_plus_tree_test
    buffer_pool_manager_test
    catalog_test
    serialization_test
    disk_manager_test
    page_mutation_test
    rid_test
    schema_test
    slotted_page_test
    sql_executor_test
    sql_parser_test
    sql_session_test
    table_heap_test
    transaction_pages_test
    tuple_test
    wal_test
)
    add_executable(${test_name}
        tests/${test_name}.cpp
    )

    target_link_libraries(${test_name}
        PRIVATE minidb
    )

    add_test(
        NAME ${test_name}
        COMMAND ${test_name}
    )
endforeach()

add_test(NAME sql_cli_test
    COMMAND ${CMAKE_COMMAND} -Dcli=$<TARGET_FILE:minidb_cli>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/sql_cli_test.cmake
)
