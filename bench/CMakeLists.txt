add_executable(lob_bench bench.cpp baseline/order_book.cpp)
target_include_directories(lob_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(lob_bench PRIVATE
  LOB_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
  LOB_CXX_FLAGS="${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_RELEASE}")
target_link_libraries(lob_bench PRIVATE lob lob_warnings)
