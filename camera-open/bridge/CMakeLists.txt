# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(mindone_mnn_bridge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(MINDONE_MNN_SOURCE_DIR "" CACHE PATH "Path to Alibaba MNN source tree")
set(MINDONE_MNN_INCLUDE_DIR "" CACHE PATH "Path to prebuilt MNN include dir containing MNN/Interpreter.hpp")
set(MINDONE_MNN_LIB_DIR "" CACHE PATH "Path to prebuilt MNN library dir")

add_library(mindone_mnn_bridge SHARED
    mindone_mnn_bridge.cpp
)
target_include_directories(mindone_mnn_bridge PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../core/include"
)
target_compile_options(mindone_mnn_bridge PRIVATE
    -Wall
    -Wextra
    -Werror
    -O3
    -fno-exceptions
    -fvisibility=hidden
    -fvisibility-inlines-hidden
)
set_target_properties(mindone_mnn_bridge PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(MINDONE_MNN_SOURCE_DIR)
    set(MNN_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(MNN_SEP_BUILD OFF CACHE BOOL "" FORCE)
    set(MNN_OPENCL ON CACHE BOOL "" FORCE)
    set(MNN_ARM82 ON CACHE BOOL "" FORCE)
    set(MNN_LOW_MEMORY ON CACHE BOOL "" FORCE)
    set(MNN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_CONVERTER OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_DEMO OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_TEST OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_QUANTOOLS OFF CACHE BOOL "" FORCE)
    set(MNN_BUILD_MINI OFF CACHE BOOL "" FORCE)
    set(MNN_PORTABLE_BUILD ON CACHE BOOL "" FORCE)
    add_subdirectory("${MINDONE_MNN_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/mnn" EXCLUDE_FROM_ALL)
    target_include_directories(mindone_mnn_bridge SYSTEM PRIVATE "${MINDONE_MNN_SOURCE_DIR}/include")
    if(ANDROID OR (UNIX AND NOT APPLE))
        target_link_libraries(mindone_mnn_bridge PRIVATE -Wl,--whole-archive MNN -Wl,--no-whole-archive)
    else()
        target_link_libraries(mindone_mnn_bridge PRIVATE MNN)
    endif()
elseif(MINDONE_MNN_INCLUDE_DIR AND MINDONE_MNN_LIB_DIR)
    target_include_directories(mindone_mnn_bridge SYSTEM PRIVATE "${MINDONE_MNN_INCLUDE_DIR}")
    target_link_directories(mindone_mnn_bridge PRIVATE "${MINDONE_MNN_LIB_DIR}")
    target_link_libraries(mindone_mnn_bridge PRIVATE MNN)
else()
    message(FATAL_ERROR "Set MINDONE_MNN_SOURCE_DIR or both MINDONE_MNN_INCLUDE_DIR and MINDONE_MNN_LIB_DIR")
endif()

if(ANDROID)
    target_link_libraries(mindone_mnn_bridge PRIVATE log dl m)
    target_link_options(mindone_mnn_bridge PRIVATE
        -Wl,-z,max-page-size=16384
        -Wl,--as-needed
        -Wl,--exclude-libs,ALL
    )
elseif(UNIX AND NOT APPLE)
    target_link_libraries(mindone_mnn_bridge PRIVATE dl m pthread)
    target_link_options(mindone_mnn_bridge PRIVATE
        -Wl,--exclude-libs,ALL
    )
endif()
