cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version} LANGUAGES CXX)

option(BUILD_PLUGIN "Build the OBS plugin module" ON)
option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
option(ENABLE_QT "Use Qt functionality" OFF)
option(ENABLE_TESTS "Build unit tests" ON)
set(OBS_AUTO_FRAMING_TEST_TIMEOUT_SCALE 1 CACHE STRING "Integer multiplier for the worker thread pool test timeout")
option(ENABLE_BENCHMARK_TOOLS "Build deterministic Phase 15 benchmark tools" OFF)
set(ONNXRUNTIME_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime"
    CACHE PATH "Path to the extracted ONNX Runtime win-x64 package")
set(DEFAULT_YOLOX_MODEL_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/data/models"
    CACHE PATH "Directory containing bundled YOLOX ONNX models")
option(AUTO_FRAMING_DEVELOPMENT_MODEL_FALLBACK
       "Development only: also load models from DEFAULT_YOLOX_MODEL_DIR, which stores that path in the plugin" OFF)
set(OBS_DEV_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/obs"
    CACHE PATH "Project-local OBS development files with include/ and lib/ folders")

include(compilerconfig)
include(defaults)
include(helpers)

add_library(obs-auto-framing-core STATIC)
target_sources(
    obs-auto-framing-core
    PRIVATE
        src/crop_controller.cpp
        src/iou_tracker.cpp
        src/mock_detector.cpp
        src/onnx_tensor_contract.cpp
        src/runtime_observation.cpp
        src/tracker/assignment.cpp
        src/tracker/bytetrack_tracker.cpp
        src/windows_path.cpp
        src/yolo_postprocess.cpp
        src/yolo_pose_postprocess.cpp
        src/yolox_postprocess.cpp
    PUBLIC
        FILE_SET HEADERS
        BASE_DIRS src
        FILES
            src/callback_exception_containment.hpp
            src/crop_controller.hpp
            src/framing_control.hpp
            src/detector.hpp
            src/frame_pipeline.hpp
            src/geometry.hpp
            src/directml_device_selection.hpp
            src/directml_fallback.hpp
            src/inference_provider.hpp
            src/letterbox.hpp
            src/detector_preprocess.hpp
            src/onnx_tensor_contract.hpp
            src/presenter_state.hpp
            src/pose.hpp
            src/pose_scheduling.hpp
            src/pose_stabilizer.hpp
            src/pose_timing.hpp
            src/processing_presentation.hpp
            src/process_wide_resource.hpp
            src/runtime_observation.hpp
            src/runtime_status.hpp
            src/settings.hpp
            src/subject_lock.hpp
            src/source_frame_layout.hpp
            src/yuv_rgba_rows.hpp
            src/tracker/assignment.hpp
            src/tracker/bytetrack_tracker.hpp
            src/tracker.hpp
            src/worker_cancellation.hpp
            src/worker_thread_pool.hpp
            src/worker_fault_containment.hpp
            src/windows_path.hpp
            src/yolo_postprocess.hpp
            src/yolo_pose_postprocess.hpp
            src/yolox_postprocess.hpp
            src/yuv.hpp)
target_compile_features(obs-auto-framing-core PUBLIC cxx_std_17)

if(BUILD_PLUGIN)
    add_library(${CMAKE_PROJECT_NAME} MODULE)

    find_package(Git QUIET)
    set(_build_identity_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/build_identity")
    set(_build_identity_header "${_build_identity_dir}/plugin_build_identity.hpp")
    add_custom_target(
        plugin_build_identity
        COMMAND
            "${CMAKE_COMMAND}" "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}" "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
            "-DOUTPUT_HEADER=${_build_identity_header}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_identity.cmake"
        BYPRODUCTS "${_build_identity_header}"
        COMMENT "Updating plugin build identity"
        VERBATIM)
    add_dependencies(${CMAKE_PROJECT_NAME} plugin_build_identity)
    target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE "${_build_identity_dir}")

    set(ONNXRUNTIME_INCLUDE_DIR "${ONNXRUNTIME_ROOT}/include")
    set(ONNXRUNTIME_LIBRARY "${ONNXRUNTIME_ROOT}/lib/onnxruntime.lib")
    set(ONNXRUNTIME_DLL "${ONNXRUNTIME_ROOT}/lib/onnxruntime.dll")
    set(DIRECTML_DLL "${ONNXRUNTIME_ROOT}/lib/DirectML.dll")
    set(ONNXRUNTIME_PROVIDERS_SHARED_DLL "${ONNXRUNTIME_ROOT}/lib/onnxruntime_providers_shared.dll")

    if(NOT EXISTS "${ONNXRUNTIME_INCLUDE_DIR}/onnxruntime_cxx_api.h"
       OR NOT EXISTS "${ONNXRUNTIME_LIBRARY}"
       OR NOT EXISTS "${ONNXRUNTIME_DLL}")
        message(
            FATAL_ERROR
                "ONNX Runtime is required for the OBS plugin build. Run scripts/download_onnxruntime.ps1, "
                "or set ONNXRUNTIME_ROOT to an extracted onnxruntime-win-x64 package containing include/, lib/onnxruntime.lib, and lib/onnxruntime.dll.")
    endif()

    set(DEFAULT_YOLOX_TINY_MODEL "${DEFAULT_YOLOX_MODEL_DIR}/yolox_tiny.onnx")
    if(NOT EXISTS "${DEFAULT_YOLOX_TINY_MODEL}")
        message(
            FATAL_ERROR
                "YOLOX-Tiny model is missing. Run scripts/download_yolox_model.ps1 -Model tiny, "
                "or set DEFAULT_YOLOX_MODEL_DIR to a directory containing yolox_tiny.onnx.")
    endif()

    set(OBS_DEV_INCLUDE_ROOT "${OBS_DEV_ROOT}/include")
    set(OBS_DEV_LIBOBS_ROOT "${OBS_DEV_INCLUDE_ROOT}/libobs")
    set(OBS_DEV_LIBRARY "${OBS_DEV_ROOT}/lib/obs.lib")
    set(
        OBS_DEV_INCLUDE_DIRS
        "${OBS_DEV_INCLUDE_ROOT}"
        "${OBS_DEV_LIBOBS_ROOT}"
        "${OBS_DEV_LIBOBS_ROOT}/graphics"
        "${OBS_DEV_LIBOBS_ROOT}/media-io"
        "${OBS_DEV_LIBOBS_ROOT}/util")

    foreach(
        OBS_DEV_REQUIRED_PATH
        IN ITEMS
            "${OBS_DEV_LIBOBS_ROOT}/obs-module.h"
            "${OBS_DEV_LIBOBS_ROOT}/obs.h"
            "${OBS_DEV_LIBOBS_ROOT}/obs-config.h"
            "${OBS_DEV_LIBOBS_ROOT}/obsconfig.h"
            "${OBS_DEV_LIBOBS_ROOT}/graphics"
            "${OBS_DEV_LIBOBS_ROOT}/media-io"
            "${OBS_DEV_LIBOBS_ROOT}/util"
            "${OBS_DEV_LIBRARY}")
        if(NOT EXISTS "${OBS_DEV_REQUIRED_PATH}")
            message(
                FATAL_ERROR
                    "OBS development files are incomplete. Missing: ${OBS_DEV_REQUIRED_PATH}\n"
                    "Run scripts/import_obs_dev_files.ps1 -ObsRoot <OBS-source-tree> "
                    "-ObsBuildRoot <OBS-build_x64-directory>, or set OBS_DEV_ROOT to a directory with include/libobs and lib/obs.lib.")
        endif()
    endforeach()

    add_library(OBS::libobs UNKNOWN IMPORTED)
    set_target_properties(
        OBS::libobs
        PROPERTIES
            IMPORTED_LOCATION "${OBS_DEV_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${OBS_DEV_INCLUDE_DIRS}")
    target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE "${ONNXRUNTIME_INCLUDE_DIR}")
    target_link_libraries(
        ${CMAKE_PROJECT_NAME}
        PRIVATE OBS::libobs obs-auto-framing-core "${ONNXRUNTIME_LIBRARY}")
    target_compile_features(${CMAKE_PROJECT_NAME} PRIVATE cxx_std_17)
    target_compile_definitions(
        ${CMAKE_PROJECT_NAME}
        PRIVATE
            PLUGIN_NAME="${_name}"
            PLUGIN_VERSION="${PROJECT_VERSION}"
            PLUGIN_VERSION_SUFFIX="${_version_suffix}"
            PLUGIN_RELEASE_CHANNEL="${_release_channel}"
            PLUGIN_BUILD_LABEL="${_build_label}"
            PLUGIN_BUILD_PHASE="${_build_phase}"
            PLUGIN_BUILD_VISIBILITY="${_build_visibility}"
            HAVE_ONNXRUNTIME=1)
    if(AUTO_FRAMING_DEVELOPMENT_MODEL_FALLBACK)
        target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE DEFAULT_YOLOX_MODEL_DIR="${DEFAULT_YOLOX_MODEL_DIR}")
    endif()
    if(MSVC)
        # Record only the PDB file name in the plugin binary, not the build folder.
        target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "/PDBALTPATH:$<TARGET_PDB_FILE_NAME:${CMAKE_PROJECT_NAME}>")
    endif()

    if(ENABLE_FRONTEND_API)
        find_package(obs-frontend-api REQUIRED)
        target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
    endif()

    if(ENABLE_QT)
        find_package(Qt6 COMPONENTS Widgets Core REQUIRED)
        target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
        set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON)
    endif()

    target_sources(
        ${CMAKE_PROJECT_NAME}
        PRIVATE
            src/auto-framing-filter.cpp
            src/crop_renderer.cpp
            src/crop_renderer.hpp
            src/directml_device_query.hpp
            src/onnx_person_detector.cpp
            src/onnx_person_detector.hpp
            src/onnx_runtime_environment.cpp
            src/onnx_runtime_environment.hpp
            src/onnx_run_cancellation.hpp
            src/onnx_session_options.hpp
            src/obs_websocket_status.cpp
            src/obs_websocket_status.hpp
            src/onnx_pose_estimator.cpp
            src/onnx_pose_estimator.hpp
            src/plugin-main.cpp
            src/thread_qos.cpp)

    add_custom_command(
        TARGET ${CMAKE_PROJECT_NAME}
        POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${ONNXRUNTIME_DLL}" "$<TARGET_FILE_DIR:${CMAKE_PROJECT_NAME}>"
        COMMENT "Copying ONNX Runtime DLL beside ${CMAKE_PROJECT_NAME}")

    foreach(DIRECTML_RUNTIME_DLL IN ITEMS "${DIRECTML_DLL}" "${ONNXRUNTIME_PROVIDERS_SHARED_DLL}")
        if(EXISTS "${DIRECTML_RUNTIME_DLL}")
            add_custom_command(
                TARGET ${CMAKE_PROJECT_NAME}
                POST_BUILD
                COMMAND
                    "${CMAKE_COMMAND}" -E copy_if_different "${DIRECTML_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:${CMAKE_PROJECT_NAME}>"
                COMMENT "Copying optional DirectML runtime DLL beside ${CMAKE_PROJECT_NAME}")
            install(FILES "${DIRECTML_RUNTIME_DLL}" DESTINATION "obs-plugins/64bit")
        endif()
    endforeach()

    set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

    install(FILES "${ONNXRUNTIME_DLL}" DESTINATION "obs-plugins/64bit")
endif()

if(ENABLE_BENCHMARK_TOOLS OR ENABLE_TESTS)
    add_executable(composition_replay tools/composition_replay/main.cpp)
    target_link_libraries(composition_replay PRIVATE obs-auto-framing-core)
    add_executable(identity_replay tools/identity_replay/main.cpp)
    target_link_libraries(identity_replay PRIVATE obs-auto-framing-core)
    add_executable(source_frame_capture_benchmark tools/source_frame_capture_benchmark/main.cpp)
    target_link_libraries(source_frame_capture_benchmark PRIVATE obs-auto-framing-core)
    add_executable(detector_preprocess_benchmark tools/detector_preprocess_benchmark/main.cpp)
    target_link_libraries(detector_preprocess_benchmark PRIVATE obs-auto-framing-core)
    target_include_directories(detector_preprocess_benchmark PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    add_executable(detector_preprocess_tests tests/detector_preprocess_tests.cpp)
    target_link_libraries(detector_preprocess_tests PRIVATE obs-auto-framing-core)
    if(ENABLE_TESTS)
        enable_testing()
        add_test(NAME detector_preprocess_tests COMMAND detector_preprocess_tests)
    endif()
    add_library(framing-benchmark-core STATIC tools/framing_benchmark/benchmark.cpp)
    target_include_directories(framing-benchmark-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tools/framing_benchmark")
    target_link_libraries(framing-benchmark-core PUBLIC obs-auto-framing-core)
    target_compile_features(framing-benchmark-core PUBLIC cxx_std_17)

    add_executable(framing_benchmark tools/framing_benchmark/main.cpp)
    target_link_libraries(framing_benchmark PRIVATE framing-benchmark-core)
    target_compile_features(framing_benchmark PRIVATE cxx_std_17)
endif()

if(ENABLE_TESTS)
    enable_testing()
    add_executable(composition_replay_tests tests/composition_replay_tests.cpp)
    target_include_directories(composition_replay_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tools/composition_replay")
    target_link_libraries(composition_replay_tests PRIVATE obs-auto-framing-core)
    add_test(NAME composition_replay_tests COMMAND composition_replay_tests)

    add_executable(identity_replay_tests tests/identity_replay_tests.cpp)
    target_include_directories(identity_replay_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tools/identity_replay")
    target_link_libraries(identity_replay_tests PRIVATE obs-auto-framing-core)
    add_test(NAME identity_replay_tests COMMAND identity_replay_tests)

    add_executable(malformed_input_tests tests/malformed_input_tests.cpp)
    target_link_libraries(malformed_input_tests PRIVATE obs-auto-framing-core)
    add_test(NAME malformed_input_tests COMMAND malformed_input_tests)

    add_executable(crop_controller_tests tests/crop_controller_tests.cpp)
    target_link_libraries(crop_controller_tests PRIVATE obs-auto-framing-core)
    add_test(NAME crop_controller_tests COMMAND crop_controller_tests)

    add_executable(framing_control_tests tests/framing_control_tests.cpp)
    target_link_libraries(framing_control_tests PRIVATE obs-auto-framing-core)
    target_compile_definitions(framing_control_tests PRIVATE
        FRAMING_LOCALE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/data/locale/en-US.ini")
    add_test(NAME framing_control_tests COMMAND framing_control_tests)

    add_executable(subject_lock_tests tests/subject_lock_tests.cpp)
    target_link_libraries(subject_lock_tests PRIVATE obs-auto-framing-core)
    add_test(NAME subject_lock_tests COMMAND subject_lock_tests)

    add_executable(presenter_state_tests tests/presenter_state_tests.cpp)
    target_link_libraries(presenter_state_tests PRIVATE obs-auto-framing-core)
    add_test(NAME presenter_state_tests COMMAND presenter_state_tests)

    add_executable(bytetrack_tracker_tests tests/bytetrack_tracker_tests.cpp)
    target_link_libraries(bytetrack_tracker_tests PRIVATE obs-auto-framing-core)
    add_test(NAME bytetrack_tracker_tests COMMAND bytetrack_tracker_tests)

    add_executable(yolox_postprocess_tests tests/yolox_postprocess_tests.cpp)
    target_link_libraries(yolox_postprocess_tests PRIVATE obs-auto-framing-core)
    add_test(NAME yolox_postprocess_tests COMMAND yolox_postprocess_tests)

    add_executable(yolo_postprocess_tests tests/yolo_postprocess_tests.cpp)
    target_link_libraries(yolo_postprocess_tests PRIVATE obs-auto-framing-core)
    add_test(NAME yolo_postprocess_tests COMMAND yolo_postprocess_tests)

    add_executable(yolo_pose_postprocess_tests tests/yolo_pose_postprocess_tests.cpp)
    target_link_libraries(yolo_pose_postprocess_tests PRIVATE obs-auto-framing-core)
    add_test(NAME yolo_pose_postprocess_tests COMMAND yolo_pose_postprocess_tests)

    add_executable(onnx_session_threading_tests tests/onnx_session_threading_tests.cpp)
    target_link_libraries(onnx_session_threading_tests PRIVATE obs-auto-framing-core)
    add_test(NAME onnx_session_threading_tests COMMAND onnx_session_threading_tests)

    add_executable(inference_provider_tests tests/inference_provider_tests.cpp)
    target_link_libraries(inference_provider_tests PRIVATE obs-auto-framing-core)
    add_test(NAME inference_provider_tests COMMAND inference_provider_tests)

    add_executable(directml_device_selection_tests tests/directml_device_selection_tests.cpp)
    target_link_libraries(directml_device_selection_tests PRIVATE obs-auto-framing-core)
    add_test(NAME directml_device_selection_tests COMMAND directml_device_selection_tests)

    add_executable(directml_fallback_tests tests/directml_fallback_tests.cpp)
    target_link_libraries(directml_fallback_tests PRIVATE obs-auto-framing-core)
    add_test(NAME directml_fallback_tests COMMAND directml_fallback_tests)

    add_executable(thread_qos_tests tests/thread_qos_tests.cpp src/thread_qos.cpp)
    target_include_directories(thread_qos_tests PRIVATE src)
    target_compile_features(thread_qos_tests PRIVATE cxx_std_17)
    add_test(NAME thread_qos_tests COMMAND thread_qos_tests)

    add_executable(onnx_tensor_contract_tests tests/onnx_tensor_contract_tests.cpp)
    target_link_libraries(onnx_tensor_contract_tests PRIVATE obs-auto-framing-core)
    add_test(NAME onnx_tensor_contract_tests COMMAND onnx_tensor_contract_tests)

    add_executable(pose_tests tests/pose_tests.cpp)
    target_link_libraries(pose_tests PRIVATE obs-auto-framing-core)
    add_test(NAME pose_tests COMMAND pose_tests)

    add_executable(yuv_tests tests/yuv_tests.cpp)
    target_link_libraries(yuv_tests PRIVATE obs-auto-framing-core)
    add_test(NAME yuv_tests COMMAND yuv_tests)

    add_executable(settings_tests tests/settings_tests.cpp)
    target_link_libraries(settings_tests PRIVATE obs-auto-framing-core)
    add_test(NAME settings_tests COMMAND settings_tests)

    add_executable(runtime_status_tests tests/runtime_status_tests.cpp)
    target_link_libraries(runtime_status_tests PRIVATE obs-auto-framing-core)
    add_test(NAME runtime_status_tests COMMAND runtime_status_tests)

    add_executable(processing_presentation_tests tests/processing_presentation_tests.cpp)
    target_link_libraries(processing_presentation_tests PRIVATE obs-auto-framing-core)
    add_test(NAME processing_presentation_tests COMMAND processing_presentation_tests)

    add_executable(frame_pipeline_tests tests/frame_pipeline_tests.cpp)
    target_link_libraries(frame_pipeline_tests PRIVATE obs-auto-framing-core)
    add_test(NAME frame_pipeline_tests COMMAND frame_pipeline_tests)

    add_executable(source_frame_conversion_tests tests/source_frame_conversion_tests.cpp)
    target_link_libraries(source_frame_conversion_tests PRIVATE obs-auto-framing-core)
    add_test(NAME source_frame_conversion_tests COMMAND source_frame_conversion_tests)

    add_executable(worker_fault_containment_tests tests/worker_fault_containment_tests.cpp)
    target_link_libraries(worker_fault_containment_tests PRIVATE obs-auto-framing-core)
    add_test(NAME worker_fault_containment_tests COMMAND worker_fault_containment_tests)

    add_executable(callback_exception_containment_tests tests/callback_exception_containment_tests.cpp)
    target_link_libraries(callback_exception_containment_tests PRIVATE obs-auto-framing-core)
    add_test(NAME callback_exception_containment_tests COMMAND callback_exception_containment_tests)

    add_executable(worker_session_ownership_tests tests/worker_session_ownership_tests.cpp)
    target_link_libraries(worker_session_ownership_tests PRIVATE obs-auto-framing-core)
    add_test(NAME worker_session_ownership_tests COMMAND worker_session_ownership_tests)

    add_executable(worker_thread_pool_tests tests/worker_thread_pool_tests.cpp)
    target_link_libraries(worker_thread_pool_tests PRIVATE obs-auto-framing-core)
    add_test(NAME worker_thread_pool_tests COMMAND worker_thread_pool_tests)
    math(EXPR worker_thread_pool_timeout "15 * ${OBS_AUTO_FRAMING_TEST_TIMEOUT_SCALE}")
    set_tests_properties(worker_thread_pool_tests PROPERTIES TIMEOUT ${worker_thread_pool_timeout})

    add_executable(process_wide_resource_tests tests/process_wide_resource_tests.cpp)
    target_link_libraries(process_wide_resource_tests PRIVATE obs-auto-framing-core)
    add_test(NAME process_wide_resource_tests COMMAND process_wide_resource_tests)
    math(EXPR process_wide_resource_timeout "15 * ${OBS_AUTO_FRAMING_TEST_TIMEOUT_SCALE}")
    set_tests_properties(process_wide_resource_tests PROPERTIES TIMEOUT ${process_wide_resource_timeout})

    add_executable(worker_cancellation_tests tests/worker_cancellation_tests.cpp)
    target_link_libraries(worker_cancellation_tests PRIVATE obs-auto-framing-core)
    add_test(NAME worker_cancellation_tests COMMAND worker_cancellation_tests)

    if(WIN32)
        add_executable(windows_path_tests tests/windows_path_tests.cpp)
        target_link_libraries(windows_path_tests PRIVATE obs-auto-framing-core)
        add_test(NAME windows_path_tests COMMAND windows_path_tests)
    endif()

    add_executable(runtime_observation_tests tests/runtime_observation_tests.cpp)
    target_link_libraries(runtime_observation_tests PRIVATE obs-auto-framing-core)
    target_compile_definitions(
        runtime_observation_tests
        PRIVATE
            RUNTIME_OBSERVATION_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/examples/runtime_observation.example.csv"
            RUNTIME_OBSERVATION_COMPLETION_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/examples/runtime_observation.example.complete")
    add_test(NAME runtime_observation_tests COMMAND runtime_observation_tests)

    add_executable(framing_benchmark_tests tests/framing_benchmark_tests.cpp)
    target_link_libraries(framing_benchmark_tests PRIVATE framing-benchmark-core)
    add_test(NAME framing_benchmark_tests COMMAND framing_benchmark_tests)

    add_test(
        NAME framing_benchmark_fixture
        COMMAND
            framing_benchmark
            --scenario-id stable_single_presenter
            --ground-truth "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/scenarios/synthetic/stable_single_presenter.ground_truth.csv"
            --detections "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/scenarios/synthetic/stable_single_presenter.detections.csv"
            --width 1920
            --height 1080
            --fps 30
            --duration-ms 1000
            --target-id presenter
            --preset presenter_smooth
            --lock-ranges 0-1000
            --stationary-ranges 0-1000
            --output-dir "${CMAKE_CURRENT_BINARY_DIR}/benchmark-fixture-output")
endif()
