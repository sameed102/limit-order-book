add_executable(lob_sim main.cpp)
target_include_directories(lob_sim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lob_sim PRIVATE lob lob_warnings)
