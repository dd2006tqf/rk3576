cmake_minimum_required(VERSION 3.22)
project(IndustrialVision LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CMakeDependentOption)
# Only the OK3576-C toolchain provides the HDMI workstation UI.
cmake_dependent_option(IV_BUILD_STATION "Build the OK3576-C Qt station" ON
    "CMAKE_CROSSCOMPILING;CMAKE_SYSTEM_PROCESSOR STREQUAL aarch64;IV_OK3576_SDK" OFF)
option(IV_ENABLE_PIXEL_BENCH "Build the dedicated non-production nut workstation" OFF)
if(IV_ENABLE_PIXEL_BENCH)
    add_compile_definitions(IV_ENABLE_PIXEL_BENCH=1)
endif()
option(IV_WITH_ORT "Enable ONNX Runtime inference" OFF)
option(IV_WITH_RKNN "Enable RKNN inference" OFF)
option(IV_WITH_RGA "Enable the optional YUYV DMA-BUF converter" OFF)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# Only portable headers may be shared between the host and the ARM64 build.
set(IV_PORTABLE_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/portable")
find_path(IV_JSON_INCLUDE_DIR nlohmann/json.hpp NO_CMAKE_FIND_ROOT_PATH REQUIRED)
file(COPY "${IV_JSON_INCLUDE_DIR}/nlohmann" DESTINATION "${IV_PORTABLE_INCLUDE}")

if(CMAKE_CROSSCOMPILING)
    include(cmake/ok3576-libraries.cmake)
else()
    set(IV_QT Qt6)
    find_package(Qt6 REQUIRED COMPONENTS Core)
    find_package(SQLite3 REQUIRED)
    find_package(OpenCV 4 REQUIRED COMPONENTS core imgproc imgcodecs videoio calib3d)
endif()

add_library(iv_core STATIC
    src/common/config.cpp
    src/common/device_snapshot.cpp
    src/common/files.cpp
    src/common/green_permit.cpp
    src/camera/calibration/maps.cpp
    src/camera/capture/rga_yuyv.cpp
    src/camera/capture/v4l2.cpp
    src/camera/capture/v4l2_controls.cpp
    src/camera/capture/v4l2_device.cpp
    src/camera/capture/v4l2_frame.cpp
    src/camera/exposure/face_exposure.cpp
    src/camera/exposure/lighting.cpp
    src/camera/preview/preview.cpp
    src/camera/replay/frame_log.cpp
    src/camera/replay/replay.cpp
    src/camera/samples/sample_export.cpp
    src/camera/samples/sample_manifest.cpp
    src/camera/samples/samples.cpp
    src/camera/source.cpp
    src/vision/background/desk_profiles.cpp
    src/vision/background/desk_sample.cpp
    src/vision/detection/alignment.cpp
    src/vision/detection/config.cpp
    src/vision/detection/frame.cpp
    src/vision/detection/geometry.cpp
    src/vision/detection/notch.cpp
    src/vision/detection/pose.cpp
    src/vision/detection/quality.cpp
    src/vision/detection/segmentation.cpp
    src/vision/recipe.cpp
    src/vision/rules/rules.cpp
    src/vision/rules/rules_edges.cpp
    src/vision/rules/rules_package.cpp
    src/vision/vision.cpp
    src/inference/bank/bank.cpp
    src/inference/bank/build.cpp
    src/inference/bank/recipe.cpp
    src/inference/bank/sampling.cpp
    src/inference/bank/scoring.cpp
    src/inference/features/features.cpp
    src/inference/features/reference.cpp
    src/inference/features/tiles.cpp
    src/inspection/engine/engine.cpp
    src/inspection/cycle/cycle.cpp
    src/inspection/cycle/guidance.cpp)
target_include_directories(iv_core PUBLIC src)
target_include_directories(iv_core SYSTEM PUBLIC "${IV_PORTABLE_INCLUDE}")
target_link_libraries(iv_core PUBLIC
    opencv_imgcodecs opencv_imgproc opencv_core Threads::Threads
    PRIVATE ${IV_QT}::Core)
if(NOT CMAKE_CROSSCOMPILING OR TARGET opencv_videoio)
    target_compile_definitions(iv_core PRIVATE IV_VIDEO)
    target_link_libraries(iv_core PRIVATE opencv_videoio)
endif()

function(iv_inference_backend backend header library)
    set(${backend}_ROOT "$ENV{${backend}_ROOT}" CACHE PATH "${backend} SDK prefix")
    set(search_options)
    if(CMAKE_CROSSCOMPILING)
        # Allow explicit SDKs outside the toolchain root, excluding host libraries.
        set(search_options NO_CMAKE_FIND_ROOT_PATH NO_DEFAULT_PATH)
    endif()
    find_path(${backend}_INCLUDE_DIR NAMES "${header}"
        HINTS "${${backend}_ROOT}" "${IV_OK3576_SDK}"
        PATH_SUFFIXES include include/onnxruntime/core/session include/rga
        ${search_options} REQUIRED)
    target_include_directories(iv_core SYSTEM PRIVATE "${${backend}_INCLUDE_DIR}")
    target_compile_definitions(iv_core PRIVATE IV_WITH_${backend})
    if(NOT backend STREQUAL "RKNN" AND NOT backend STREQUAL "RGA")
        find_library(${backend}_LIBRARY NAMES "${library}"
            HINTS "${${backend}_ROOT}" "${IV_OK3576_SDK}"
            PATH_SUFFIXES lib lib64 aarch64 lib/aarch64-linux-gnu
            ${search_options} REQUIRED)
        target_link_libraries(iv_core PRIVATE "${${backend}_LIBRARY}")
    endif()
endfunction()

if(IV_WITH_ORT)
    iv_inference_backend(ORT onnxruntime_cxx_api.h onnxruntime)
endif()
if(IV_WITH_RKNN)
    iv_inference_backend(RKNN rknn_api.h rknnrt)
endif()
if(IV_WITH_RGA)
    iv_inference_backend(RGA im2d.h rga)
endif()

function(iv_tool target source)
    add_executable(${target} tools/${source}.cpp)
    target_include_directories(${target} PRIVATE tools/common)
    target_link_libraries(${target} PRIVATE iv_core)
    install(TARGETS ${target} RUNTIME DESTINATION bin)
endfunction()

iv_tool(iv_light analysis/light)
iv_tool(iv_replay analysis/replay)
iv_tool(iv_eval evaluation/eval)
target_sources(iv_eval PRIVATE
    tools/evaluation/coverage.cpp
    tools/evaluation/neighbor.cpp
    tools/evaluation/public_batch.cpp
    tools/evaluation/registration.cpp)

if(NOT CMAKE_CROSSCOMPILING)
    iv_tool(iv_prepare calibration/prepare)
    target_link_libraries(iv_prepare PRIVATE opencv_calib3d)
    iv_tool(iv_calibrate calibration/calibrate)
    target_link_libraries(iv_calibrate PRIVATE opencv_calib3d)
endif()

if(TARGET SQLite::SQLite3)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        db/01-create.sql db/02-devices.sql db/03-timing.sql)
    file(READ db/01-create.sql SCHEMA_V1)
    file(READ db/02-devices.sql SCHEMA_V2)
    file(READ db/03-timing.sql SCHEMA_V3)
    configure_file(cmake/schema.hpp.in generated/schema.hpp @ONLY)

    add_library(iv_storage STATIC
        src/storage/store.cpp
        src/storage/journal.cpp
        src/storage/history.cpp
        src/storage/export_csv.cpp
        src/storage/archive.cpp)
    target_include_directories(iv_storage PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(iv_storage PUBLIC iv_core PRIVATE ${IV_QT}::Core SQLite::SQLite3)
    iv_tool(iv_reinspect analysis/reinspect)
    target_link_libraries(iv_reinspect PRIVATE iv_storage)
endif()

if(IV_BUILD_STATION)
    add_library(iv_devices STATIC
        src/devices/board_inventory.cpp
        src/devices/can/can.cpp
        src/devices/can/can_transport.cpp
        src/devices/config.cpp
        src/devices/devices.cpp
        src/devices/modbus/gateway.cpp
        src/devices/light/light.cpp
        src/devices/light/light_protocol.cpp
        src/devices/traffic.cpp)
    target_include_directories(iv_devices SYSTEM PRIVATE "${IV_MODBUS_INCLUDE_DIR}")
    target_link_libraries(iv_devices PUBLIC iv_core PRIVATE "${IV_MODBUS_LIBRARY}" Threads::Threads)

    add_library(iv_distribution STATIC src/release/distribution.cpp)
    target_link_libraries(iv_distribution PUBLIC iv_core ${IV_QT}::Core)

    add_executable(iv_station
        src/app/installed.cpp
        src/app/main.cpp
        src/app/preflight.cpp
        src/inspection/station.cpp
        src/inspection/runtime/capture/background.cpp
        src/inspection/runtime/capture/camera.cpp
        src/inspection/runtime/capture/capture_session.cpp
        src/inspection/runtime/capture/exposure.cpp
        src/inspection/runtime/capture/frames.cpp
        src/inspection/runtime/capture/replay.cpp
        src/inspection/runtime/capture/requests.cpp
        src/inspection/runtime/control/alarm.cpp
        src/inspection/runtime/control/cycle.cpp
        src/inspection/runtime/control/inspect.cpp
        src/inspection/runtime/diagnostics/health.cpp
        src/inspection/runtime/diagnostics/status.cpp
        src/inspection/runtime/diagnostics/telemetry.cpp
        src/inspection/runtime/diagnostics/timeline.cpp
        src/inspection/runtime/exports.cpp
        src/inspection/runtime/history.cpp
        src/inspection/runtime/interface.cpp
        src/inspection/runtime/recovery/backend.cpp
        src/inspection/runtime/recovery/recipe.cpp
        src/inspection/runtime/recovery/recovery.cpp
        src/ui/dialogs/lighting_dialog.cpp
        src/ui/dialogs/lighting_steps.cpp
        src/ui/dialogs/roi_dialog.cpp
        src/ui/dialogs/sample_dialog.cpp
        src/ui/dialogs/sample_library.cpp
        src/ui/format.cpp
        src/ui/history/evidence.cpp
        src/ui/history/release_history.cpp
        src/ui/pages/config_page.cpp
        src/ui/pages/device_page.cpp
        src/ui/pages/history_page.cpp
        src/ui/pages/live_page.cpp
        src/ui/pages/stats_page.cpp
        src/ui/panels/background_panel.cpp
        src/ui/panels/device_panel.cpp
        src/ui/panels/system_info.cpp
        src/ui/widgets/picture.cpp
        src/ui/widgets/plot.cpp
        src/ui/widgets/range.cpp
        src/ui/widgets/runtime_charts.cpp
        src/ui/widgets/theme.cpp
        src/ui/widgets/widgets.cpp
        src/ui/window.cpp)
    target_link_libraries(iv_station PRIVATE iv_distribution iv_devices iv_storage ${IV_QT}::Widgets)
    install(TARGETS iv_station RUNTIME DESTINATION bin)
    install(DIRECTORY deploy/ DESTINATION share/industrialvision/deploy USE_SOURCE_PERMISSIONS)
endif()

install(DIRECTORY config db DESTINATION . FILES_MATCHING PATTERN "*.json" PATTERN "*.sql")

# 离线单元测试 / golden replay（仅本机 host 构建启用）
include(CTest)
if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(iv_test_cycle tests/test_cycle.cpp)
    target_link_libraries(iv_test_cycle PRIVATE iv_core)
    add_test(NAME cycle_and_signature COMMAND iv_test_cycle)

    if(TARGET SQLite::SQLite3)
        add_executable(iv_test_storage_schema tests/test_storage_schema.cpp)
        target_include_directories(iv_test_storage_schema PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
        target_link_libraries(iv_test_storage_schema PRIVATE SQLite::SQLite3)
        add_test(NAME storage_schema_triggers COMMAND iv_test_storage_schema)
    endif()

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME evaluation_scripts
            COMMAND ${Python3_EXECUTABLE} -m unittest discover -s tests -v
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/evaluation")
    endif()

    if(IV_ENABLE_PIXEL_BENCH AND TARGET iv_eval)
        add_test(NAME golden_desk_replay
            COMMAND ${CMAKE_COMMAND}
                "-DIV_EVAL=$<TARGET_FILE:iv_eval>"
                "-DIV_WORKDIR=${CMAKE_SOURCE_DIR}/evaluation"
                "-DIV_OUT=${CMAKE_CURRENT_BINARY_DIR}/test-output/golden-desk"
                -P "${CMAKE_SOURCE_DIR}/tests/golden_replay.cmake")
    endif()
endif()
