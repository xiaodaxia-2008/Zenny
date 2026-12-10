qt_standard_project_setup(I18N_TRANSLATED_LANGUAGES zh)

include(${PROJECT_SOURCE_DIR}/cmake/ZennyCore.cmake)


add_executable(Zenny WIN32
    ${PROJECT_SOURCE_DIR}/resources/resources.qrc
    gui/main.cpp
    gui/api_recognition_bridge.cpp
    gui/single_instance.cpp
    gui/single_instance.h
    gui/main_window.cpp
    gui/main_window.h
    gui/main_window.ui
    gui/voice_hotkey.cpp
    gui/voice_hotkey.h
    gui/hotkey_edit.cpp
    gui/hotkey_edit.h
    gui/hotkey_keys.cpp
    gui/hotkey_keys.h
    gui/single_key_hotkey.h
    gui/voice_pipeline_controller.cpp
    gui/voice_pipeline_controller.h
    gui/voice_overlay.cpp
    gui/voice_overlay.h
    gui/app_config.cpp
    gui/app_config.h
    gui/application_service.cpp
    gui/application_service.h
    gui/ai_chat_widget.cpp
    gui/ai_chat_widget.h
    gui/json_utils.cpp
    gui/json_utils.h
    gui/archive_utils.cpp
    gui/archive_utils.h
    gui/audio_utils.cpp
    gui/audio_utils.h
    gui/model_download.cpp
    gui/model_download.h
    gui/theme.cpp
    gui/theme.h
    gui/stt_settings_widget.cpp
    gui/stt_settings_widget.h
    gui/stt_settings_widget.ui
    gui/ocr_settings_widget.cpp
    gui/ocr_settings_widget.h
    gui/ocr_settings_widget.ui
    gui/llm_settings_widget.cpp
    gui/llm_settings_widget.h
    gui/llm_settings_widget.ui
    gui/tts_settings_widget.cpp
    gui/tts_settings_widget.h
    gui/tts_settings_widget.ui
    gui/api_server_settings_widget.cpp
    gui/api_server_settings_widget.h
    gui/api_server_settings_widget.ui
    gui/shortcut_settings_widget.cpp
    gui/shortcut_settings_widget.h
    gui/shortcut_settings_widget.ui
    gui/appearance_settings_widget.cpp
    gui/appearance_settings_widget.h
    gui/appearance_settings_widget.ui
    gui/general_settings_widget.cpp
    gui/general_settings_widget.h
    gui/general_settings_widget.ui
    gui/history_widget.cpp
    gui/history_widget.h
    gui/history_widget.ui
    gui/history_edit_dialog.ui
    gui/llm_post_processor.cpp
    gui/llm_post_processor.h
    gui/clean_text.cpp
    gui/clean_text.h
    gui/ocr_recognizer.cpp
    gui/ocr_recognizer.h
    gui/speech_recognizer.h
    gui/speech_recognizer.cpp
    gui/core_offline_speech_recognizer.cpp
    gui/core_offline_speech_recognizer.h
    gui/core_streaming_speech_recognizer.cpp
    gui/core_streaming_speech_recognizer.h
    gui/local_ai_api_server.h
    gui/local_ai_api_server.cpp
    gui/tts_engine.h
    gui/tts/edge_tts_engine.cpp
    gui/tts/edge_tts_engine.h
    gui/tts/melo_tts_engine.cpp
    gui/tts/melo_tts_engine.h
    gui/tts/tts_audio.cpp
    gui/tts/tts_audio.h
    gui/log_panel.cpp
    gui/log_panel.h
    gui/log_panel.ui
    gui/logging.cpp
    gui/logging.h
    gui/recognition_history.cpp
    gui/recognition_history.h
    gui/speaker_recognizer.cpp
    gui/speaker_recognizer.h
    gui/platform_utils.h
    gui/scroll_text_display.h
    gui/scroll_text_display.cpp
    gui/utils.h
    gui/utils.cpp
)

qt_add_translations(Zenny
    LUPDATE_OPTIONS -no-obsolete
)

if(WIN32)
    target_sources(Zenny PRIVATE
        ${PROJECT_SOURCE_DIR}/resources/misc/app.rc
    )
endif()

target_link_libraries(Zenny
    PRIVATE
    zenny_core
    Qt6::Widgets
    Qt6::Core
    Qt6::Gui
    Qt6::Multimedia
    Qt6::Network
    Qt6::Concurrent
    Qt6::Svg
    Qt6::WebSockets
    sherpa-onnx-c-api
    QHotkey::QHotkey
    QCoro6::Core
    QCoro6::Network
    spdlog::spdlog_header_only
    fmt::fmt-header-only
    nlohmann_json::nlohmann_json
)

qcoro_enable_coroutines(Zenny)

target_sources(Zenny PRIVATE gui/ppocrv6_ocr_recognizer.cpp gui/ppocrv6_ocr_recognizer.h)
target_compile_definitions(Zenny PRIVATE ZENNY_HAS_PPOCRV6)

if(WIN32)
    target_link_libraries(Zenny PRIVATE windowsapp ole32 uiautomationcore imm32 user32)
    target_sources(Zenny PRIVATE
        gui/windows/platform_utils.cpp
        gui/capture_context.cpp
        gui/windows/single_key_hotkey.cpp
        gui/windows/native_key_event.cpp
    )
elseif(APPLE)
    target_sources(Zenny PRIVATE
        gui/macos/platform_utils.cpp
        gui/capture_context.cpp
        gui/macos/single_key_hotkey.cpp
    )
elseif(UNIX)
    target_sources(Zenny PRIVATE
        gui/linux/platform_utils.cpp
        gui/capture_context.cpp
        gui/linux/single_key_hotkey.cpp
    )
endif()

target_include_directories(Zenny PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/third_parties/KDToolBox
)

target_compile_definitions(Zenny PRIVATE
    PROJECT_VERSION_STR="${PROJECT_VERSION}"
    GIT_COMMIT_ID="${GIT_COMMIT_ID}"
    GIT_COMMIT_DATE="${GIT_COMMIT_DATE}"
    SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_TRACE
)

qt_deploy(TARGET Zenny COMPONENT Runtime)

install(TARGETS Zenny
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Runtime
    BUNDLE DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Runtime
)

if(UNIX AND NOT APPLE)
    set_target_properties(Zenny PROPERTIES
        INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")

    install(FILES
        "${PROJECT_SOURCE_DIR}/resources/zenny.desktop"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
        COMPONENT Runtime
    )
    install(FILES
        "${PROJECT_SOURCE_DIR}/resources/icons/icon.png"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/1024x1024/apps
        RENAME zenny.png
        COMPONENT Runtime
    )

endif()

# ── Development symlinks ─────────────────────────────────────────
# Create a directory symlink in the binary output so models are
# available at runtime without manual copying.
add_custom_command(TARGET Zenny POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rm -f "$<TARGET_FILE_DIR:Zenny>/models"
    COMMAND ${CMAKE_COMMAND} -E create_symlink
        "${PROJECT_SOURCE_DIR}/models"
        "$<TARGET_FILE_DIR:Zenny>/models"
    COMMENT "Creating symlink for models"
)

# ── Install assets ───────────────────────────────────────────────
install(DIRECTORY ${ZENNY_SENSEVOICE_MODEL_DIR}/
    DESTINATION ${CMAKE_INSTALL_BINDIR}/models/${ZENNY_SENSEVOICE_MODEL_NAME}
    COMPONENT Runtime
)

install(FILES
    ${ZENNY_PPOCRV6_DET_MODEL}
    ${ZENNY_PPOCRV6_REC_MODEL}
    ${ZENNY_PPOCRV6_KEYS}
    DESTINATION ${CMAKE_INSTALL_BINDIR}/models/ppocrv6_small
    COMPONENT Runtime
)
if(EXISTS "${ZENNY_PPOCRV6_CLS_MODEL}")
    install(FILES ${ZENNY_PPOCRV6_CLS_MODEL}
        DESTINATION ${CMAKE_INSTALL_BINDIR}/models/ppocrv6_small
        COMPONENT Runtime
    )
endif()

install(FILES ${ZENNY_SILERO_VAD_MODEL_FILE}
    DESTINATION ${CMAKE_INSTALL_BINDIR}/models/${ZENNY_SILERO_VAD_MODEL_NAME}
    COMPONENT Runtime
)

install(FILES ${ZENNY_CAMPLUS_MODEL_FILE}
    DESTINATION ${CMAKE_INSTALL_BINDIR}/models/${ZENNY_CAMPLUS_MODEL_NAME}
    COMPONENT Runtime
)

if(WIN32)
    add_custom_command(TARGET Zenny
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:Zenny>
        $<TARGET_FILE_DIR:Zenny>
        COMMAND_EXPAND_LISTS
    )
endif()

find_package(CLI11 CONFIG QUIET)
if(CLI11_FOUND)
    add_executable(ZennyCLI cli/main.cpp)
    if(WIN32)
        target_link_libraries(ZennyCLI PRIVATE user32)
    endif()
    target_link_libraries(ZennyCLI PRIVATE zenny_core Boost::system
        CLI11::CLI11 sherpa-onnx-c-api)
    target_include_directories(ZennyCLI PRIVATE
        "${PROJECT_SOURCE_DIR}/third_parties/sherpa-onnx/include"
        "${ZENNY_ONNXRUNTIME_HEADERS_DIR}")
    target_compile_definitions(ZennyCLI PRIVATE
        ZENNY_CLI_VERSION="${PROJECT_VERSION}")
    install(TARGETS ZennyCLI
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Runtime)
endif()
