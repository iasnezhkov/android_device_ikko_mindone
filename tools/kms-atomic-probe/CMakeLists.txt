# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.22)
project(kms_atomic_probe CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Werror)

add_library(kms_atomic_probe_core STATIC
    kms_atomic_probe.cpp
    kms_probe_device.cpp
)
target_include_directories(kms_atomic_probe_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(kms-atomic-probe main.cpp)
target_link_libraries(kms-atomic-probe PRIVATE kms_atomic_probe_core)

option(MINDONE_KMS_PROBE_BUILD_TESTS "Build the host unit test" ON)
if(MINDONE_KMS_PROBE_BUILD_TESTS)
    enable_testing()
    add_executable(kms_atomic_probe_test tests/kms_atomic_probe_test.cpp kms_atomic_probe.cpp)
    target_include_directories(kms_atomic_probe_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(kms_atomic_probe_test PRIVATE -UNDEBUG)
    add_test(NAME kms_atomic_probe_test COMMAND kms_atomic_probe_test)
endif()
