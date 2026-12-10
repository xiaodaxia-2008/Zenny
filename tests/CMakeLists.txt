include(CTest)

if(ZENNY_BUILD_GUI)
set(CMAKE_AUTOMOC ON)
find_package(Catch2 3 QUIET)
include(Catch)

if(BUILD_TESTING AND EXISTS "${ZENNY_PPOCRV6_DET_MODEL}" AND
   EXISTS "${ZENNY_PPOCRV6_REC_MODEL}" AND EXISTS "${ZENNY_PPOCRV6_KEYS}")
    add_test(NAME ZennyPpOcrRealModel COMMAND $<TARGET_FILE:ZennyPpOcrV6Example>
        "${PROJECT_SOURCE_DIR}/docs/imgs/zenny_history_en.png"
        "${PROJECT_SOURCE_DIR}/models/ppocrv6_small")
    set_tests_properties(ZennyPpOcrRealModel PROPERTIES PASS_REGULAR_EXPRESSION "History")
endif()

add_executable(ZennySpeakerEmbeddingTest speaker_embedding_test.cpp)
target_link_libraries(ZennySpeakerEmbeddingTest PRIVATE zenny_core)
add_test(NAME ZennySpeakerEmbedding COMMAND ZennySpeakerEmbeddingTest ${PROJECT_SOURCE_DIR})
set_tests_properties(ZennySpeakerEmbedding PROPERTIES SKIP_RETURN_CODE 77)

add_executable(ZennyQtAsrAdapterTest qt_asr_adapter_test.cpp
    ${PROJECT_SOURCE_DIR}/src/gui/core_offline_speech_recognizer.cpp
    ${PROJECT_SOURCE_DIR}/src/gui/core_streaming_speech_recognizer.cpp
    ${PROJECT_SOURCE_DIR}/src/gui/speech_recognizer.h)
target_link_libraries(ZennyQtAsrAdapterTest PRIVATE zenny_core Qt6::Core
    spdlog::spdlog_header_only)
target_include_directories(ZennyQtAsrAdapterTest PRIVATE ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/third_parties/KDToolBox)
add_test(NAME ZennyQtAsrAdapter COMMAND ZennyQtAsrAdapterTest ${PROJECT_SOURCE_DIR})
set_tests_properties(ZennyQtAsrAdapter PROPERTIES SKIP_RETURN_CODE 77)
set(ZENNY_QT_ASR_TEST_MODELS_DIR "" CACHE PATH "Optional directory containing Paraformer model for Qt adapter test")
if(ZENNY_QT_ASR_TEST_MODELS_DIR)
    add_test(NAME ZennyQtAsrStreamingAdapter COMMAND ZennyQtAsrAdapterTest
        ${PROJECT_SOURCE_DIR} ${ZENNY_QT_ASR_TEST_MODELS_DIR})
    set_tests_properties(ZennyQtAsrStreamingAdapter PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(ZennyTests
    audio_utils_test.cpp
    clean_text_test.cpp
    hotkey_keys_test.cpp
    config_api_test.cpp
    recognition_history_test.cpp
    wav_encoder_test.cpp
    asr_config_test.cpp
    archive_test.cpp
    ${PROJECT_SOURCE_DIR}/src/gui/audio_utils.cpp
    ${PROJECT_SOURCE_DIR}/src/gui/clean_text.cpp
    ${PROJECT_SOURCE_DIR}/src/gui/hotkey_keys.cpp
)

target_link_libraries(ZennyTests
    PRIVATE
    Catch2::Catch2WithMain
    zenny_core
    Qt6::Core
    Qt6::Multimedia
    spdlog::spdlog_header_only
)
target_compile_definitions(ZennyTests PRIVATE SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_TRACE)
target_include_directories(ZennyTests PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/third_parties/KDToolBox
)

if(WIN32)
    find_program(ZENNY_TEST_UV uv)
    if(ZENNY_TEST_UV)
        add_test(NAME ZennyGuiApiIntegration COMMAND ${ZENNY_TEST_UV} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/gui_api_integration.py
            $<TARGET_FILE:Zenny> ${PROJECT_SOURCE_DIR})
        set_tests_properties(ZennyGuiApiIntegration PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    endif()
    target_sources(ZennyTests PRIVATE
        windows_hotkey_test.cpp
        ${PROJECT_SOURCE_DIR}/src/gui/windows/native_key_event.cpp
    )
    target_link_libraries(ZennyTests PRIVATE Qt6::Gui)

    add_custom_command(TARGET ZennyTests
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:ZennyTests>
        $<TARGET_FILE_DIR:ZennyTests>
        COMMAND_EXPAND_LISTS
    )
endif()

catch_discover_tests(ZennyTests)
endif() # ZENNY_BUILD_GUI

find_program(ZENNY_UV_EXECUTABLE uv)
set(ZENNY_ASR_TEST_MODELS_DIR "" CACHE PATH "Optional directory containing Paraformer and FunASR Nano models for integration tests")
set(ZENNY_TTS_TEST_MODELS_DIR "" CACHE PATH "Optional directory containing MeloTTS models for integration tests")
if(ZENNY_UV_EXECUTABLE AND TARGET ZennyCLI)
    if(UNIX AND NOT APPLE)
        add_executable(ZennyLinuxScreenCaptureTest linux_screen_capture_test.cpp)
        target_link_libraries(ZennyLinuxScreenCaptureTest PRIVATE zenny_core)
        add_test(NAME ZennyLinuxScreenCapture COMMAND ZennyLinuxScreenCaptureTest)
        set_tests_properties(ZennyLinuxScreenCapture PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyLinuxCoreHotkeyTest linux_core_hotkey_test.cpp)
        target_link_libraries(ZennyLinuxCoreHotkeyTest PRIVATE zenny_core)
        add_test(NAME ZennyLinuxCoreHotkey COMMAND ZennyLinuxCoreHotkeyTest)
        set_tests_properties(ZennyLinuxCoreHotkey PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyLinuxDesktopPasteTest linux_desktop_paste_test.cpp)
        target_link_libraries(ZennyLinuxDesktopPasteTest PRIVATE zenny_core)
        add_test(NAME ZennyLinuxDesktopPaste COMMAND ZennyLinuxDesktopPasteTest)
    endif()
    if(WIN32)
        add_executable(ZennyWindowsCoreHotkeyTest windows_core_hotkey_test.cpp)
        target_link_libraries(ZennyWindowsCoreHotkeyTest PRIVATE zenny_core)
        add_test(NAME ZennyWindowsCoreHotkey COMMAND ZennyWindowsCoreHotkeyTest ${PROJECT_SOURCE_DIR})
        set_tests_properties(ZennyWindowsCoreHotkey PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyWindowsTextInputTest windows_text_input_test.cpp)
        target_link_libraries(ZennyWindowsTextInputTest PRIVATE zenny_core)
        add_test(NAME ZennyWindowsTextInput COMMAND ZennyWindowsTextInputTest)
        set_tests_properties(ZennyWindowsTextInput PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(ZennyWindowsVoiceOverlayTest windows_voice_overlay_test.cpp)
        target_link_libraries(ZennyWindowsVoiceOverlayTest PRIVATE zenny_core)
        add_test(NAME ZennyWindowsVoiceOverlay COMMAND ZennyWindowsVoiceOverlayTest)
        add_executable(ZennyWindowsSelectionRevisionTest windows_selection_revision_test.cpp)
        target_link_libraries(ZennyWindowsSelectionRevisionTest PRIVATE zenny_core)
        add_test(NAME ZennyWindowsSelectionRevision COMMAND ZennyWindowsSelectionRevisionTest)
        set_tests_properties(ZennyWindowsSelectionRevision PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME ZennyHeadlessDependencies COMMAND ${ZENNY_UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/headless_dependencies_test.py
            $<TARGET_FILE:ZennyCLI>)
        set_tests_properties(ZennyHeadlessDependencies PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME ZennyBrowserUi COMMAND ${ZENNY_UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/browser_ui_test.py
            $<TARGET_FILE:ZennyCLI> ${PROJECT_SOURCE_DIR})
        set_tests_properties(ZennyBrowserUi PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
        add_test(NAME ZennyHttpProxy COMMAND ${ZENNY_UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/http_proxy_test.py
            $<TARGET_FILE:ZennyCLI> ${PROJECT_SOURCE_DIR})
        set_tests_properties(ZennyHttpProxy PROPERTIES TIMEOUT 120)
    endif()
    add_test(NAME ZennyCliOptions COMMAND ${ZENNY_UV_EXECUTABLE} run --script
        ${CMAKE_CURRENT_SOURCE_DIR}/cli_options_test.py
        $<TARGET_FILE:ZennyCLI> ${PROJECT_SOURCE_DIR})
    add_executable(ZennyAudioDecodeLimitTest audio_decode_limit_test.cpp)
    target_link_libraries(ZennyAudioDecodeLimitTest PRIVATE zenny_core)
    add_test(NAME ZennyAudioDecodeLimit COMMAND ${ZENNY_UV_EXECUTABLE} run --script
        ${CMAKE_CURRENT_SOURCE_DIR}/audio_decode_limit_test.py
        $<TARGET_FILE:ZennyAudioDecodeLimitTest>)
    set_tests_properties(ZennyAudioDecodeLimit PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(ZennyRecordingTest recording_test.cpp)
    target_link_libraries(ZennyRecordingTest PRIVATE zenny_core)
    add_test(NAME ZennyRecording COMMAND ZennyRecordingTest)
    add_executable(ZennyDownloadTest download_test.cpp)
    target_link_libraries(ZennyDownloadTest PRIVATE zenny_core)
    add_test(NAME ZennyDownload COMMAND ${ZENNY_UV_EXECUTABLE} run --script
        ${CMAKE_CURRENT_SOURCE_DIR}/download_test.py
        $<TARGET_FILE:ZennyDownloadTest>)
    add_executable(ZennyEdgeGecTest edge_gec_test.cpp ${PROJECT_SOURCE_DIR}/src/core/edge_gec.cpp)
    target_include_directories(ZennyEdgeGecTest PRIVATE ${PROJECT_SOURCE_DIR}/src)
    add_test(NAME ZennyEdgeGec COMMAND ZennyEdgeGecTest)
    add_executable(ZennyOcrGeometryTest ocr_geometry_test.cpp)
    target_link_libraries(ZennyOcrGeometryTest PRIVATE zenny_core)
    add_test(NAME ZennyOcrGeometry COMMAND ZennyOcrGeometryTest)
    add_executable(ZennyAsrIncrementalTest asr_incremental_test.cpp)
    target_link_libraries(ZennyAsrIncrementalTest PRIVATE zenny_core)
    add_test(NAME ZennyAsrIncremental
        COMMAND ${ZENNY_UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/asr_incremental_test.py
            $<TARGET_FILE:ZennyAsrIncrementalTest> ${PROJECT_SOURCE_DIR})
    set_tests_properties(ZennyAsrIncremental PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME ZennyHeadlessApi
        COMMAND ${ZENNY_UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/headless_api_test.py
            $<TARGET_FILE:ZennyCLI> ${PROJECT_SOURCE_DIR})
    add_test(NAME ZennyHeadlessMicrophone
        COMMAND ${ZENNY_UV_EXECUTABLE} run --script
            ${CMAKE_CURRENT_SOURCE_DIR}/headless_microphone_integration.py
            $<TARGET_FILE:ZennyCLI> ${PROJECT_SOURCE_DIR})
    set_tests_properties(ZennyHeadlessMicrophone PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(ZennyServiceRuntimeTest service_runtime_test.cpp)
    target_link_libraries(ZennyServiceRuntimeTest PRIVATE zenny_core)
    add_test(NAME ZennyServiceRuntime COMMAND ZennyServiceRuntimeTest ${PROJECT_SOURCE_DIR})
    if(ZENNY_TTS_TEST_MODELS_DIR)
        add_executable(ZennyTtsModelCacheTest tts_model_cache_test.cpp)
        target_link_libraries(ZennyTtsModelCacheTest PRIVATE zenny_core)
        add_test(NAME ZennyTtsModelCache COMMAND ZennyTtsModelCacheTest ${ZENNY_TTS_TEST_MODELS_DIR})
        set_tests_properties(ZennyTtsModelCache PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME ZennyMeloTts
            COMMAND ${ZENNY_UV_EXECUTABLE} run --script
                ${CMAKE_CURRENT_SOURCE_DIR}/melo_model_integration.py
                $<TARGET_FILE:ZennyCLI> ${PROJECT_SOURCE_DIR}
                ${ZENNY_TTS_TEST_MODELS_DIR})
    endif()
    if(ZENNY_ASR_TEST_MODELS_DIR)
        add_test(NAME ZennyAsrIncrementalFormats
            COMMAND ${ZENNY_UV_EXECUTABLE} run --script
                ${CMAKE_CURRENT_SOURCE_DIR}/asr_incremental_test.py
                $<TARGET_FILE:ZennyAsrIncrementalTest> ${PROJECT_SOURCE_DIR}
                ${ZENNY_ASR_TEST_MODELS_DIR})
        set_tests_properties(ZennyAsrIncrementalFormats PROPERTIES SKIP_RETURN_CODE 77)
        foreach(ASR_PRESET IN ITEMS streaming-paraformer-bilingual-zh-en-punct-int8 funasr-nano-int8-2025-12-30)
            add_test(NAME "ZennyAsr-${ASR_PRESET}"
                COMMAND ${ZENNY_UV_EXECUTABLE} run --script
                    ${CMAKE_CURRENT_SOURCE_DIR}/asr_model_integration.py
                    $<TARGET_FILE:ZennyCLI> ${PROJECT_SOURCE_DIR}
                    ${ZENNY_ASR_TEST_MODELS_DIR} ${ASR_PRESET})
        endforeach()
    endif()
endif()
