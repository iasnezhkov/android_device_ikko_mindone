# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(mindone_open_camera LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MINDONE_ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)
option(MINDONE_COMPILE_SHADERS "Compile GLSL compute shaders to SPIR-V if glslc is available" ON)
option(MINDONE_CAMERA_OPEN_BUILD_TESTS "Build host unit and integration tests" ON)
option(MINDONE_ENABLE_MNN "Enable Alibaba MNN 3.6+ AI photo runtime (PMRID, IA-3DLUT, C5, SCI, Selfie)" OFF)
set(MINDONE_MNN_INCLUDE_DIR "" CACHE PATH "Path to parent directory containing MNN/Interpreter.hpp")
set(MINDONE_MNN_LIB_DIR "" CACHE PATH "Path to directory containing libMNN.so or MNN.framework")

set(MINDONE_WARN_FLAGS -Wall -Wextra -Werror -fno-exceptions -fno-math-errno)
if(MINDONE_ENABLE_SANITIZERS)
    list(APPEND MINDONE_WARN_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

add_library(mindone_isp_core STATIC
    core/src/TileWorkerPool.cpp
    core/src/SensorProfile.cpp
    core/src/Imx766Profile.cpp
    core/src/Imx766Eeprom.cpp
    core/src/RawUnpacker.cpp
    core/src/IspPipeline.cpp
    core/src/LookPreset.cpp
    core/src/ThreeAEngine.cpp
    core/src/BurstAlignMerge.cpp
    core/src/WronskiMfsr.cpp
    core/src/PortraitBokeh.cpp
    core/src/UltraHdrGainmap.cpp
    core/src/YuvEncoder.cpp
    core/src/JpegEncoder.cpp
    core/src/VideoEisPipeline.cpp
    core/src/MrawContainer.cpp
    core/src/AiPhotoEngine.cpp
)
target_include_directories(mindone_isp_core PUBLIC core/include)
target_link_libraries(mindone_isp_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(mindone_isp_core PRIVATE ${MINDONE_WARN_FLAGS})
if(MINDONE_ENABLE_MNN)
    target_compile_definitions(mindone_isp_core PUBLIC MINDONE_ENABLE_MNN=1)
    if(MINDONE_MNN_INCLUDE_DIR)
        target_include_directories(mindone_isp_core SYSTEM PUBLIC "${MINDONE_MNN_INCLUDE_DIR}")
    endif()
    if(APPLE AND EXISTS "${MINDONE_MNN_LIB_DIR}/MNN.framework")
        target_link_libraries(mindone_isp_core PUBLIC "-F${MINDONE_MNN_LIB_DIR}" "-framework MNN")
        set(CMAKE_BUILD_RPATH "${MINDONE_MNN_LIB_DIR}")
    elseif(MINDONE_MNN_LIB_DIR)
        target_link_directories(mindone_isp_core PUBLIC "${MINDONE_MNN_LIB_DIR}")
        target_link_libraries(mindone_isp_core PUBLIC MNN)
    endif()
endif()

add_library(mindone_isp_gpu STATIC
    gpu/src/VulkanIspPipeline.cpp
)
target_include_directories(mindone_isp_gpu PUBLIC gpu/include)
target_link_libraries(mindone_isp_gpu PUBLIC mindone_isp_core ${CMAKE_DL_LIBS})
target_compile_options(mindone_isp_gpu PRIVATE ${MINDONE_WARN_FLAGS})

add_library(mindone_open_camera_hal STATIC
    hal/src/V4l2CaptureBackend.cpp
    hal/src/MtkIsp6sLegacyBackend.cpp
    hal/src/StaticMetadataBuilder.cpp
    hal/src/OisController.cpp
    hal/src/HfImuPoller.cpp
    hal/src/HallFlipMonitor.cpp
    hal/src/CameraSessionCore.cpp
    hal/src/CameraProviderAidl.cpp
)
target_include_directories(mindone_open_camera_hal PUBLIC hal/include)
target_link_libraries(mindone_open_camera_hal PUBLIC mindone_isp_core mindone_isp_gpu)
target_compile_options(mindone_open_camera_hal PRIVATE ${MINDONE_WARN_FLAGS})

add_executable(mindone_open_camera_provider hal/src/main.cpp)
target_link_libraries(mindone_open_camera_provider PRIVATE mindone_open_camera_hal)
target_compile_options(mindone_open_camera_provider PRIVATE ${MINDONE_WARN_FLAGS})

add_executable(mindone_sim tools/mindone_sim.cpp)
target_link_libraries(mindone_sim PRIVATE mindone_isp_core)
target_compile_options(mindone_sim PRIVATE ${MINDONE_WARN_FLAGS})

add_executable(mindone-cam-cli tools/mindone_cam_cli.cpp)
target_link_libraries(mindone-cam-cli PRIVATE mindone_open_camera_hal mindone_isp_gpu mindone_isp_core)
target_compile_options(mindone-cam-cli PRIVATE ${MINDONE_WARN_FLAGS})
if(ANDROID)
    target_link_libraries(mindone-cam-cli PRIVATE android)
endif()

if(MINDONE_COMPILE_SHADERS)
    file(GLOB NDK_SHADER_DIRS
        "$ENV{ANDROID_NDK_HOME}/shader-tools/*"
        "$ENV{HOME}/Library/Android/sdk/ndk/*/shader-tools/*"
    )
    find_program(GLSLC_EXECUTABLE NAMES glslc HINTS ${NDK_SHADER_DIRS} NO_CMAKE_FIND_ROOT_PATH)
    find_program(SPIRV_VAL_EXECUTABLE NAMES spirv-val HINTS ${NDK_SHADER_DIRS} /opt/homebrew/bin /usr/local/bin NO_CMAKE_FIND_ROOT_PATH)
    if(GLSLC_EXECUTABLE)
        set(SHADER_OUT_DIR "${CMAKE_BINARY_DIR}/shaders")
        file(MAKE_DIRECTORY "${SHADER_OUT_DIR}")
        set(MINDONE_SHADERS
            black_lsc
            demosaic_ahd
            ltm_blur
            ccm_tonemap
            rl_deconv
            hdr_align_merge
            video_isp_eis
            nv12_scale_convert
            portrait_bokeh
        )
        set(SPV_OUTPUTS "")
        foreach(SH ${MINDONE_SHADERS})
            set(SRC_SH "${CMAKE_SOURCE_DIR}/gpu/shaders/${SH}.comp")
            set(OUT_SPV "${SHADER_OUT_DIR}/${SH}.spv")
            if(SPIRV_VAL_EXECUTABLE)
                add_custom_command(
                    OUTPUT "${OUT_SPV}"
                    COMMAND "${GLSLC_EXECUTABLE}" --target-env=vulkan1.1 -O "${SRC_SH}" -o "${OUT_SPV}"
                    COMMAND "${SPIRV_VAL_EXECUTABLE}" --target-env vulkan1.1 "${OUT_SPV}"
                    COMMAND "${SPIRV_VAL_EXECUTABLE}" --target-env vulkan1.3 "${OUT_SPV}"
                    DEPENDS "${SRC_SH}"
                    COMMENT "Compiling and validating Vulkan 1.1/1.3 shader ${SH}.comp"
                )
            else()
                add_custom_command(
                    OUTPUT "${OUT_SPV}"
                    COMMAND "${GLSLC_EXECUTABLE}" --target-env=vulkan1.1 -O "${SRC_SH}" -o "${OUT_SPV}"
                    DEPENDS "${SRC_SH}"
                    COMMENT "Compiling Vulkan 1.1 shader ${SH}.comp"
                )
            endif()
            list(APPEND SPV_OUTPUTS "${OUT_SPV}")
        endforeach()
        add_custom_target(mindone_shaders ALL DEPENDS ${SPV_OUTPUTS})
    endif()
endif()

if(MINDONE_CAMERA_OPEN_BUILD_TESTS)
    enable_testing()

    add_library(mindone_test_mnn_bridge SHARED tests/mock_mnn_bridge.cpp)
    target_include_directories(mindone_test_mnn_bridge PRIVATE core/include)
    target_compile_options(mindone_test_mnn_bridge PRIVATE ${MINDONE_WARN_FLAGS})

    add_executable(test_isp_core tests/test_isp_core.cpp)
    target_link_libraries(test_isp_core PRIVATE mindone_isp_core)
    target_compile_options(test_isp_core PRIVATE ${MINDONE_WARN_FLAGS})
    add_test(NAME test_isp_core COMMAND test_isp_core)

    add_executable(test_hal_and_3a tests/test_hal_and_3a.cpp)
    target_link_libraries(test_hal_and_3a PRIVATE mindone_open_camera_hal)
    target_compile_options(test_hal_and_3a PRIVATE ${MINDONE_WARN_FLAGS})
    target_compile_definitions(test_hal_and_3a PRIVATE
        MINDONE_TEST_MNN_BRIDGE_PATH="$<TARGET_FILE:mindone_test_mnn_bridge>"
    )
    add_dependencies(test_hal_and_3a mindone_test_mnn_bridge)
    add_test(NAME test_hal_and_3a COMMAND test_hal_and_3a)

    add_executable(test_comp_photo tests/test_comp_photo.cpp)
    target_link_libraries(test_comp_photo PRIVATE mindone_open_camera_hal mindone_isp_gpu mindone_isp_core)
    target_compile_options(test_comp_photo PRIVATE ${MINDONE_WARN_FLAGS})
    target_compile_definitions(test_comp_photo PRIVATE
        MINDONE_SHADER_BUILD_DIR="${CMAKE_BINARY_DIR}/shaders"
        MINDONE_PROFILES_DIR="${CMAKE_SOURCE_DIR}/profiles"
    )
    add_test(NAME test_comp_photo COMMAND test_comp_photo)

    add_executable(test_its_cts_contract tests/test_its_cts_contract.cpp)
    target_link_libraries(test_its_cts_contract PRIVATE mindone_open_camera_hal mindone_isp_gpu mindone_isp_core)
    target_compile_options(test_its_cts_contract PRIVATE ${MINDONE_WARN_FLAGS})
    add_test(NAME test_its_cts_contract COMMAND test_its_cts_contract)

    add_executable(test_v4l2_and_provider tests/test_v4l2_and_provider.cpp)
    target_link_libraries(test_v4l2_and_provider PRIVATE mindone_open_camera_hal mindone_isp_gpu mindone_isp_core)
    target_compile_options(test_v4l2_and_provider PRIVATE ${MINDONE_WARN_FLAGS})
    target_compile_definitions(test_v4l2_and_provider PRIVATE
        MINDONE_TEST_SHADER_DIR="${CMAKE_BINARY_DIR}/shaders"
    )
    add_test(NAME test_v4l2_and_provider COMMAND test_v4l2_and_provider)

    add_executable(test_ai_engine tests/test_ai_engine.cpp)
    target_link_libraries(test_ai_engine PRIVATE mindone_open_camera_hal mindone_isp_gpu mindone_isp_core)
    target_compile_options(test_ai_engine PRIVATE ${MINDONE_WARN_FLAGS})
    target_compile_definitions(test_ai_engine PRIVATE
        MINDONE_TEST_MNN_BRIDGE_PATH="$<TARGET_FILE:mindone_test_mnn_bridge>"
    )
    add_dependencies(test_ai_engine mindone_test_mnn_bridge)
    add_test(NAME test_ai_engine COMMAND test_ai_engine)

    add_test(NAME test_provider_self_check COMMAND mindone_open_camera_provider)
    add_test(NAME test_cli_probe COMMAND mindone-cam-cli probe --json --shader-dir "${CMAKE_BINARY_DIR}/shaders")
endif()
