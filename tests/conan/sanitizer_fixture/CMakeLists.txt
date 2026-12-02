cmake_minimum_required(VERSION 3.21)
project(sanitizer_fixture LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${XRPL_ROOT}/cmake")
add_library(common INTERFACE)
target_include_directories(common INTERFACE "${CMAKE_CURRENT_BINARY_DIR}")
include(XrplSanitizers)

add_library(report SHARED report.c)
target_link_libraries(report PRIVATE common)
add_executable(probe main.cpp)
target_link_libraries(probe PRIVATE common report)
