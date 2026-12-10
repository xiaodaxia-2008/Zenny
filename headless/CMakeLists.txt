cmake_minimum_required(VERSION 3.21)
project(ZennyHeadless VERSION 0.17.0 LANGUAGES CXX)

if(MSVC)
    add_compile_options(/utf-8)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
find_package(Boost REQUIRED COMPONENTS system)
find_package(Clipper2 CONFIG REQUIRED)
find_package(Leptonica CONFIG REQUIRED)
find_package(cpr CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_path(MINIAUDIO_INCLUDE_DIRS "miniaudio.h" REQUIRED)

include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/SherpaOnnxRelease.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/OnnxRuntimeHeaders.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/ZennyCore.cmake)

add_executable(ZennyHeadless ../src/cli/main.cpp)
if(WIN32)
    target_link_libraries(ZennyHeadless PRIVATE user32)
endif()
target_link_libraries(ZennyHeadless PRIVATE zenny_core Boost::system CLI11::CLI11
    sherpa-onnx-c-api)
target_include_directories(ZennyHeadless PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../third_parties/sherpa-onnx/include"
    "${ZENNY_ONNXRUNTIME_HEADERS_DIR}")
target_compile_definitions(ZennyHeadless PRIVATE
    ZENNY_HEADLESS_VERSION="${PROJECT_VERSION}")
install(TARGETS ZennyHeadless RUNTIME DESTINATION bin)
install(FILES ../resources/misc/config.json
    DESTINATION share/zenny/resources/misc)
install(DIRECTORY ../models/ppocrv6_small/
    DESTINATION share/zenny/models/ppocrv6_small)
install(DIRECTORY ../models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17/
    DESTINATION share/zenny/models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17
    PATTERN "test_wavs" EXCLUDE)
foreach(OPTIONAL_MODEL IN ITEMS
        sherpa-onnx-campplus-zh-cn-16k-common
        sherpa-onnx-silero-vad)
    install(DIRECTORY "../models/${OPTIONAL_MODEL}/"
        DESTINATION "share/zenny/models/${OPTIONAL_MODEL}"
        OPTIONAL PATTERN "test_wavs" EXCLUDE)
endforeach()

find_program(UV_EXECUTABLE uv)
set(ZENNY_ASR_TEST_MODELS_DIR "" CACHE PATH "Optional directory containing Paraformer and FunASR Nano models for integration tests")
set(ZENNY_TTS_TEST_MODELS_DIR "" CACHE PATH "Optional directory containing MeloTTS models for integration tests")
if(UV_EXECUTABLE)
    enable_testing()
    if(UNIX AND NOT APPLE)
        add_executable(ZennyLinuxScreenCaptureTest ../tests/linux_screen_capture_test.cpp)
        target_link_libraries(ZennyLinuxScreenCaptureTest PRIVATE zenny_core)
        add_test(NAME ZennyLinuxScreenCapture COMMAND ZennyLinuxScreenCaptureTest)
        set_tests_properties(ZennyLinuxScreenCapture PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyLinuxCoreHotkeyTest ../tests/linux_core_hotkey_test.cpp)
        target_link_libraries(ZennyLinuxCoreHotkeyTest PRIVATE zenny_core)
        add_test(NAME ZennyLinuxCoreHotkey COMMAND ZennyLinuxCoreHotkeyTest)
        set_tests_properties(ZennyLinuxCoreHotkey PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyLinuxDesktopPasteTest ../tests/linux_desktop_paste_test.cpp)
        target_link_libraries(ZennyLinuxDesktopPasteTest PRIVATE zenny_core)
        add_test(NAME ZennyLinuxDesktopPaste COMMAND ZennyLinuxDesktopPasteTest)
    endif()
    if(WIN32)
        add_executable(ZennyWindowsCoreHotkeyTest ../tests/windows_core_hotkey_test.cpp)
        target_link_libraries(ZennyWindowsCoreHotkeyTest PRIVATE zenny_core)
        add_test(NAME ZennyWindowsCoreHotkey COMMAND ZennyWindowsCoreHotkeyTest ${CMAKE_CURRENT_SOURCE_DIR}/..)
        set_tests_properties(ZennyWindowsCoreHotkey PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyWindowsTextInputTest ../tests/windows_text_input_test.cpp)
        target_link_libraries(ZennyWindowsTextInputTest PRIVATE zenny_core)
        add_test(NAME ZennyWindowsTextInput COMMAND ZennyWindowsTextInputTest)
        set_tests_properties(ZennyWindowsTextInput PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyWindowsSelectionRevisionTest
            ../tests/windows_selection_revision_test.cpp)
        target_link_libraries(ZennyWindowsSelectionRevisionTest PRIVATE zenny_core)
        add_test(NAME ZennyWindowsSelectionRevision
            COMMAND ZennyWindowsSelectionRevisionTest)
        set_tests_properties(ZennyWindowsSelectionRevision PROPERTIES
            SKIP_RETURN_CODE 77)
        add_test(NAME ZennyHeadlessDependencies COMMAND ${UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/headless_dependencies_test.py
            $<TARGET_FILE:ZennyHeadless>)
        set_tests_properties(ZennyHeadlessDependencies PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME ZennyBrowserUi COMMAND ${UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/browser_ui_test.py
            $<TARGET_FILE:ZennyHeadless> ${CMAKE_CURRENT_SOURCE_DIR}/..)
        set_tests_properties(ZennyBrowserUi PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME ZennyHttpProxy COMMAND ${UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/http_proxy_test.py
            $<TARGET_FILE:ZennyHeadless> ${CMAKE_CURRENT_SOURCE_DIR}/..)
        set_tests_properties(ZennyHttpProxy PROPERTIES TIMEOUT 120)
    endif()
    add_test(NAME ZennyCliOptions COMMAND ${UV_EXECUTABLE} run --script
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/cli_options_test.py
        $<TARGET_FILE:ZennyHeadless> ${CMAKE_CURRENT_SOURCE_DIR}/..)
    add_executable(ZennyAudioDecodeLimitTest ../tests/audio_decode_limit_test.cpp)
    target_link_libraries(ZennyAudioDecodeLimitTest PRIVATE zenny_core)
    add_test(NAME ZennyAudioDecodeLimit COMMAND ${UV_EXECUTABLE} run --script
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/audio_decode_limit_test.py
        $<TARGET_FILE:ZennyAudioDecodeLimitTest>)
    set_tests_properties(ZennyAudioDecodeLimit PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(ZennyRecordingTest ../tests/recording_test.cpp)
    target_link_libraries(ZennyRecordingTest PRIVATE zenny_core)
    add_test(NAME ZennyRecording COMMAND ZennyRecordingTest)
    add_executable(ZennyDownloadTest ../tests/download_test.cpp)
    target_link_libraries(ZennyDownloadTest PRIVATE zenny_core)
    add_test(NAME ZennyDownload COMMAND ${UV_EXECUTABLE} run --script
        ${CMAKE_CURRENT_SOURCE_DIR}/../tests/download_test.py
        $<TARGET_FILE:ZennyDownloadTest>)
    add_executable(ZennyEdgeGecTest ../tests/edge_gec_test.cpp ../src/core/edge_gec.cpp)
    target_include_directories(ZennyEdgeGecTest PRIVATE ../src)
    add_test(NAME ZennyEdgeGec COMMAND ZennyEdgeGecTest)
    add_executable(ZennyOcrGeometryTest ../tests/ocr_geometry_test.cpp)
    target_link_libraries(ZennyOcrGeometryTest PRIVATE zenny_core)
    add_test(NAME ZennyOcrGeometry COMMAND ZennyOcrGeometryTest)
    add_executable(ZennyAsrIncrementalTest ../tests/asr_incremental_test.cpp)
    target_link_libraries(ZennyAsrIncrementalTest PRIVATE zenny_core)
    add_test(NAME ZennyAsrIncremental
        COMMAND ${UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/asr_incremental_test.py
            $<TARGET_FILE:ZennyAsrIncrementalTest> ${CMAKE_CURRENT_SOURCE_DIR}/..)
    set_tests_properties(ZennyAsrIncremental PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME ZennyHeadlessApi
        COMMAND ${UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/headless_api_test.py
            $<TARGET_FILE:ZennyHeadless> ${CMAKE_CURRENT_SOURCE_DIR}/..)
    add_test(NAME ZennyHeadlessMicrophone
        COMMAND ${UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/../tests/headless_microphone_integration.py
            $<TARGET_FILE:ZennyHeadless> ${CMAKE_CURRENT_SOURCE_DIR}/..)
    set_tests_properties(ZennyHeadlessMicrophone PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(ZennyServiceRuntimeTest ../tests/service_runtime_test.cpp)
    target_link_libraries(ZennyServiceRuntimeTest PRIVATE zenny_core)
    add_test(NAME ZennyServiceRuntime COMMAND ZennyServiceRuntimeTest ${CMAKE_CURRENT_SOURCE_DIR}/..)
    if(ZENNY_TTS_TEST_MODELS_DIR)
        add_executable(ZennyTtsModelCacheTest ../tests/tts_model_cache_test.cpp)
        target_link_libraries(ZennyTtsModelCacheTest PRIVATE zenny_core)
        add_test(NAME ZennyTtsModelCache COMMAND ZennyTtsModelCacheTest ${ZENNY_TTS_TEST_MODELS_DIR})
        set_tests_properties(ZennyTtsModelCache PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME ZennyMeloTts
            COMMAND ${UV_EXECUTABLE} run --script
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/melo_model_integration.py
                $<TARGET_FILE:ZennyHeadless> ${CMAKE_CURRENT_SOURCE_DIR}/..
                ${ZENNY_TTS_TEST_MODELS_DIR})
    endif()
    if(ZENNY_ASR_TEST_MODELS_DIR)
        add_test(NAME ZennyAsrIncrementalFormats
            COMMAND ${UV_EXECUTABLE} run --script
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/asr_incremental_test.py
                $<TARGET_FILE:ZennyAsrIncrementalTest> ${CMAKE_CURRENT_SOURCE_DIR}/..
                ${ZENNY_ASR_TEST_MODELS_DIR})
        set_tests_properties(ZennyAsrIncrementalFormats PROPERTIES SKIP_RETURN_CODE 77)
        foreach(ASR_PRESET IN ITEMS streaming-paraformer-bilingual-zh-en-punct-int8 funasr-nano-int8-2025-12-30)
            add_test(NAME "ZennyAsr-${ASR_PRESET}"
                COMMAND ${UV_EXECUTABLE} run --script
                    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/asr_model_integration.py
                    $<TARGET_FILE:ZennyHeadless> ${CMAKE_CURRENT_SOURCE_DIR}/..
                    ${ZENNY_ASR_TEST_MODELS_DIR} ${ASR_PRESET})
        endforeach()
    endif()
endif()
