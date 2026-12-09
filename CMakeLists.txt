cmake_minimum_required(VERSION 3.16)
project(limit_order_book LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(LOB_BUILD_TESTS "Build the unit and randomized tests" ON)
option(LOB_BUILD_BENCH "Build the benchmark" ON)
option(LOB_BUILD_SIM "Build the order flow simulator" ON)
option(LOB_SANITIZE "Build everything with AddressSanitizer + UBSan" OFF)

if(LOB_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# Warnings are attached to our own targets only, so third-party code (e.g. GoogleTest later) is unaffected.
add_library(lob_warnings INTERFACE)
target_compile_options(lob_warnings INTERFACE -Wall -Wextra -Werror)

add_library(lob src/order_book.cpp)
target_include_directories(lob PUBLIC include)
target_link_libraries(lob PRIVATE lob_warnings)

add_executable(lob_demo src/demo.cpp)
target_link_libraries(lob_demo PRIVATE lob lob_warnings)

if(LOB_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(LOB_BUILD_BENCH)
  add_subdirectory(bench)
endif()

if(LOB_BUILD_SIM)
  add_subdirectory(sim)
endif()
