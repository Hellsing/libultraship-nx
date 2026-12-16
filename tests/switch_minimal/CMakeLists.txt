cmake_minimum_required(VERSION 3.24)
project(lus_switch_minimal LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(LUS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUS_ENABLE_RENDER_DIAGNOSTICS OFF CACHE BOOL "" FORCE)

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../.. libultraship)

add_executable(lus_switch_minimal main.cpp)
target_compile_options(lus_switch_minimal PRIVATE -Wall)
target_link_libraries(lus_switch_minimal PRIVATE libultraship)
