cmake_minimum_required(VERSION 3.16)
project(MiniDB LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(minidb STATIC
    src/common/serialization.cpp
    src/storage/disk_manager.cpp
)
target_include_directories(minidb PUBLIC include)
target_compile_options(minidb PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(minidb PRIVATE _FILE_OFFSET_BITS=64)

enable_testing()
foreach(test_name IN ITEMS serialization_test disk_manager_test)
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE minidb)
    target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
