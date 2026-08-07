cmake_minimum_required(VERSION 3.16)
project(LockFreeMemoryPool VERSION 1.0 LANGUAGES CXX)

enable_testing()
find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(test_main test_main.cpp)
add_test(NAME unit_tests COMMAND test_main)
set_tests_properties(unit_tests PROPERTIES TIMEOUT 120)
target_link_libraries(test_main PRIVATE Threads::Threads)
target_compile_options(test_main PRIVATE -Wall -Wextra -Wshadow)

add_executable(benchmark benchmark.cpp)
target_link_libraries(benchmark PRIVATE Threads::Threads)
target_compile_options(benchmark PRIVATE -O2)