find_package(nlohmann_json CONFIG REQUIRED)
find_package(utf8proc CONFIG REQUIRED)
find_package(cpr CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Boost REQUIRED COMPONENTS process system)
find_package(Leptonica CONFIG REQUIRED)
find_package(LibArchive REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(FFMPEG REQUIRED)
find_path(MINIAUDIO_INCLUDE_DIRS "miniaudio.h" REQUIRED)

include(FetchContent)
FetchContent_Declare(agent_sdk_cpp
    GIT_REPOSITORY https://github.com/abdomody35/agent-sdk-cpp.git
    GIT_TAG aed37eabb1889599172a31c60cabeb0b88b51595
    GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(agent_sdk_cpp)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/third_parties/agent-sdk-cpp/include")
configure_file("${agent_sdk_cpp_SOURCE_DIR}/third_party/httplib.h"
    "${CMAKE_BINARY_DIR}/third_parties/agent-sdk-cpp/include/httplib.h" COPYONLY)

set(ZENNY_SRC_DIR "${PROJECT_SOURCE_DIR}/src")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/resources/misc/config.json")
file(READ "${PROJECT_SOURCE_DIR}/resources/misc/config.json" ZENNY_DEFAULT_CONFIG_JSON)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/default_config_json.h"
"#pragma once
#include <string_view>

namespace zenny::core
{
inline constexpr std::string_view kDefaultConfigJson = R\"zenny_cfg(${ZENNY_DEFAULT_CONFIG_JSON})zenny_cfg\";
} // namespace zenny::core
")

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/resources/misc/hanzi_ppinyin.txt")
file(STRINGS "${PROJECT_SOURCE_DIR}/resources/misc/hanzi_ppinyin.txt"
    ZENNY_HANZI_PPINYIN_LINES ENCODING UTF-8)
set(_hanzi_chunks "")
set(_hanzi_buf "")
set(_hanzi_count 0)
foreach(_line IN LISTS ZENNY_HANZI_PPINYIN_LINES)
    string(APPEND _hanzi_buf "${_line}\n")
    math(EXPR _hanzi_count "${_hanzi_count} + 1")
    if(_hanzi_count EQUAL 500)
        string(APPEND _hanzi_chunks "    R\"zenny_py(${_hanzi_buf})zenny_py\",\n")
        set(_hanzi_buf "")
        set(_hanzi_count 0)
    endif()
endforeach()
if(NOT _hanzi_buf STREQUAL "")
    string(APPEND _hanzi_chunks "    R\"zenny_py(${_hanzi_buf})zenny_py\",\n")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/hanzi_ppinyin_data.h"
"#pragma once
#include <array>
#include <string_view>

namespace zenny::core
{
inline constexpr std::string_view kHanziPinyinChunks[] = {
${_hanzi_chunks}};
} // namespace zenny::core
")

add_library(zenny_core STATIC
    application_api.cpp
    multipart.cpp
    archive.cpp
    download.cpp
    model_installer.cpp
    desktop_hotkey.cpp
    config_api.cpp
    config_store.cpp
    text_filter.cpp
    ocr_artifact.cpp
    ocr_stopwords.cpp
    recognition_history.cpp
    recording_service.cpp
    recording_encoder.cpp
    recording_options.cpp
    screen_recorder.cpp
    scroll_stitcher.cpp
    screenshot.cpp
    http_client.cpp
    http_request_parser.cpp
    service_runtime.cpp
    llm_service.cpp
    chat_session_store.cpp
    voice_activity_detector.cpp
    voice_chat_client.cpp
    ffmpeg_decode.cpp
    ffmpeg_hw.cpp
    video_pipeline.cpp
    frame_overlay.cpp
    asr_service.cpp
    asr_session.cpp
    speech_recognizer.cpp
    audio_decode.cpp
    asr_config.cpp
    asr_incremental.cpp
    audio_segmentation.cpp
    wav_encoder.cpp
    wav_decoder.cpp
    edge_tts.cpp
    edge_gec.cpp
    ocr_service.cpp
    ocr_geometry.cpp
    tts_service.cpp
    wake_word_service.cpp
    speaker_embedding.cpp
    miniaudio_capture.cpp
    executable_path.cpp)
set_source_files_properties(llm_service.cpp
    PROPERTIES COMPILE_DEFINITIONS NOMINMAX)

target_compile_definitions(zenny_core PRIVATE
    ZENNY_CORE_VERSION="${PROJECT_VERSION}")
target_include_directories(zenny_core PUBLIC "${ZENNY_SRC_DIR}")
target_include_directories(zenny_core PRIVATE "${MINIAUDIO_INCLUDE_DIRS}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${ZENNY_ONNXRUNTIME_HEADERS_DIR}"
    "${agent_sdk_cpp_SOURCE_DIR}"
    "${CMAKE_BINARY_DIR}/third_parties/agent-sdk-cpp/include"
    "${PROJECT_SOURCE_DIR}/third_parties/msf_gif"
    ${FFMPEG_INCLUDE_DIRS})
target_link_directories(zenny_core PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(zenny_core PUBLIC nlohmann_json::nlohmann_json cpr::cpr
    OpenSSL::SSL OpenSSL::Crypto Boost::system sherpa-onnx-c-api leptonica
    Clipper2::Clipper2 unofficial::sqlite3::sqlite3 LibArchive::LibArchive
    utf8proc::utf8proc spdlog::spdlog ${FFMPEG_LIBRARIES})

if(WIN32)
    set(ZENNY_CORE_PLATFORM windows)
    find_package(WebP CONFIG REQUIRED)
    find_package(JPEG REQUIRED)
    target_sources(zenny_core PRIVATE windows/clipboard_snapshot.cpp)
    target_link_libraries(zenny_core PUBLIC user32 gdi32 crypt32 imm32 ole32 oleaut32 shell32 d2d1 dwrite dwmapi mfplat mfreadwrite mf mfuuid WebP::webp JPEG::JPEG)
elseif(APPLE)
    set(ZENNY_CORE_PLATFORM macos)
elseif(UNIX)
    set(ZENNY_CORE_PLATFORM linux)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb)
    pkg_check_modules(PANGOCAIRO REQUIRED IMPORTED_TARGET pangocairo cairo-xcb)
    pkg_check_modules(XRANDR REQUIRED IMPORTED_TARGET xrandr)
    pkg_check_modules(XINPUT REQUIRED IMPORTED_TARGET xi)
    pkg_check_modules(XEXT REQUIRED IMPORTED_TARGET xext)
    pkg_check_modules(ATSPI REQUIRED IMPORTED_TARGET atspi-2 gio-2.0 gobject-2.0)
    target_link_libraries(zenny_core PUBLIC PkgConfig::XCB PkgConfig::PANGOCAIRO PkgConfig::XRANDR PkgConfig::XINPUT PkgConfig::XEXT PkgConfig::ATSPI)
    find_package(X11 QUIET)
    find_library(ZENNY_XTST_LIBRARY NAMES Xtst libXtst.so.6)
    if(X11_FOUND AND X11_X11_LIB AND ZENNY_XTST_LIBRARY)
        target_sources(zenny_core PRIVATE linux/desktop_paste_x11.cpp linux/desktop_text_input_x11.cpp linux/desktop_text_input.cpp linux/desktop_text_input_wayland.cpp)
        target_include_directories(zenny_core PRIVATE ${X11_X11_INCLUDE_PATH})
        target_link_libraries(zenny_core PUBLIC ${X11_X11_LIB} ${ZENNY_XTST_LIBRARY})
    else()
        target_sources(zenny_core PRIVATE linux/desktop_paste_unavailable.cpp linux/desktop_text_input.cpp linux/desktop_text_input_wayland.cpp linux/desktop_text_input_x11_unavailable.cpp)
    endif()
endif()

if(ZENNY_CORE_PLATFORM)
    target_sources(zenny_core PRIVATE
        ${ZENNY_CORE_PLATFORM}/app_data_dir.cpp
        ${ZENNY_CORE_PLATFORM}/core_file_replace.cpp
        ${ZENNY_CORE_PLATFORM}/socket_cloexec.cpp
        ${ZENNY_CORE_PLATFORM}/selection_revision.cpp
        ${ZENNY_CORE_PLATFORM}/shell_tool.cpp
        ${ZENNY_CORE_PLATFORM}/headless_hotkey.cpp
        ${ZENNY_CORE_PLATFORM}/system_tray.cpp
        ${ZENNY_CORE_PLATFORM}/voice_overlay.cpp
        ${ZENNY_CORE_PLATFORM}/screen_capture.cpp
        ${ZENNY_CORE_PLATFORM}/screenshot_platform.cpp
        ${ZENNY_CORE_PLATFORM}/recording_audio.cpp
        ${ZENNY_CORE_PLATFORM}/input_tracker.cpp
        ${ZENNY_CORE_PLATFORM}/subtitle_rasterizer.cpp
        ${ZENNY_CORE_PLATFORM}/screen_snap.cpp
        ${ZENNY_CORE_PLATFORM}/video_encoder.cpp
        ${ZENNY_CORE_PLATFORM}/tls_roots.cpp)
endif()

if(ZENNY_CORE_PLATFORM STREQUAL "linux")
    target_sources(zenny_core PRIVATE linux/accessibility_text.cpp linux/desktop_hotkey.cpp linux/kde_hotkey.cpp linux/portal_hotkey.cpp linux/gnome_shortcuts.cpp)
endif()

if(NOT ZENNY_CORE_PLATFORM STREQUAL "linux")
    target_sources(zenny_core PRIVATE ${ZENNY_CORE_PLATFORM}/desktop_text_input.cpp)
endif()
