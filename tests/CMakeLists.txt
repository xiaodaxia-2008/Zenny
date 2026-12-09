find_package(Catch2 3 QUIET)

include(CTest)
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
