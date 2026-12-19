# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
project(tst_x10_relay_check LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Directory holding the pinned X10.17 + padfix reference headers:
#   graph.hpp  compress.hpp  bitmap.hpp  x10_cycle_search.hpp
set(X10_REFERENCE_DIR "" CACHE PATH "Pinned X10.17 + padfix reference headers")
foreach(_header graph.hpp compress.hpp bitmap.hpp x10_cycle_search.hpp)
    if(NOT EXISTS "${X10_REFERENCE_DIR}/${_header}")
        message(FATAL_ERROR "Missing ${_header} in X10_REFERENCE_DIR=${X10_REFERENCE_DIR}")
    endif()
endforeach()

find_package(Threads REQUIRED)

foreach(_target x10_relay_check x10_host_compat_check)
    if(_target STREQUAL "x10_relay_check")
        set(_source check_relay.cpp)
    else()
        set(_source check_host_compat.cpp)
    endif()
    add_executable(${_target} ${_source})
    target_include_directories(${_target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${X10_REFERENCE_DIR}")
    target_link_libraries(${_target} PRIVATE Threads::Threads)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${_target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()
