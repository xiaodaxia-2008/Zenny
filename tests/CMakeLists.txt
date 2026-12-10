include(CTest)

add_executable(ZennySpeakerEmbeddingTest speaker_embedding_test.cpp)
target_link_libraries(ZennySpeakerEmbeddingTest PRIVATE zenny_core)
add_test(NAME ZennySpeakerEmbedding COMMAND ZennySpeakerEmbeddingTest ${PROJECT_SOURCE_DIR})
set_tests_properties(ZennySpeakerEmbedding PROPERTIES SKIP_RETURN_CODE 77)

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
