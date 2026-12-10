find_package(nlohmann_json CONFIG REQUIRED)
find_package(utf8proc CONFIG REQUIRED)
find_package(cpr CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Boost REQUIRED COMPONENTS system)
find_package(Leptonica CONFIG REQUIRED)
find_package(LibArchive REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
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

set(ZENNY_CORE_SRC_DIR "${CMAKE_CURRENT_LIST_DIR}/../src")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${ZENNY_CORE_SRC_DIR}/../resources/misc/config.json")
file(READ "${ZENNY_CORE_SRC_DIR}/../resources/misc/config.json" ZENNY_DEFAULT_CONFIG_JSON)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/default_config_json.h"
"#pragma once
#include <string_view>

namespace zenny::core
{
inline constexpr std::string_view kDefaultConfigJson = R\"zenny_cfg(${ZENNY_DEFAULT_CONFIG_JSON})zenny_cfg\";
} // namespace zenny::core
")
add_library(zenny_core STATIC
    "${ZENNY_CORE_SRC_DIR}/core/application_api.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/multipart.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/archive.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/download.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/model_installer.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/desktop_hotkey.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/config_api.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/config_store.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/text_filter.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/ocr_artifact.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/ocr_stopwords.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/recognition_history.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/recording_service.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/http_client.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/http_request_parser.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/service_runtime.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/llm_service.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/ffmpeg_decode.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/asr_service.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/asr_session.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/audio_decode.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/asr_config.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/asr_incremental.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/audio_segmentation.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/wav_encoder.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/wav_decoder.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/edge_tts.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/edge_gec.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/ocr_service.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/ocr_geometry.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/tts_service.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/speaker_embedding.cpp"
    "${ZENNY_CORE_SRC_DIR}/core/miniaudio_capture.cpp")
set_target_properties(zenny_core PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
set_source_files_properties("${ZENNY_CORE_SRC_DIR}/core/llm_service.cpp"
    PROPERTIES COMPILE_DEFINITIONS NOMINMAX)

target_include_directories(zenny_core PUBLIC "${ZENNY_CORE_SRC_DIR}")
target_include_directories(zenny_core PRIVATE "${MINIAUDIO_INCLUDE_DIRS}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${ZENNY_ONNXRUNTIME_HEADERS_DIR}"
    "${agent_sdk_cpp_SOURCE_DIR}"
    "${CMAKE_BINARY_DIR}/third_parties/agent-sdk-cpp/include")
target_link_libraries(zenny_core PUBLIC nlohmann_json::nlohmann_json cpr::cpr
    OpenSSL::SSL OpenSSL::Crypto Boost::system sherpa-onnx-c-api leptonica
    Clipper2::Clipper2 unofficial::sqlite3::sqlite3 LibArchive::LibArchive
    utf8proc::utf8proc)

if(WIN32)
    set(ZENNY_CORE_PLATFORM windows)
    target_link_libraries(zenny_core PUBLIC user32 gdi32 crypt32 imm32 ole32)
elseif(APPLE)
    set(ZENNY_CORE_PLATFORM macos)
elseif(UNIX)
    set(ZENNY_CORE_PLATFORM linux)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb)
    target_link_libraries(zenny_core PUBLIC PkgConfig::XCB)
    find_package(X11 QUIET)
    find_library(ZENNY_XTST_LIBRARY NAMES Xtst libXtst.so.6)
    if(X11_FOUND AND X11_X11_LIB AND ZENNY_XTST_LIBRARY)
        target_sources(zenny_core PRIVATE "${ZENNY_CORE_SRC_DIR}/linux/desktop_paste_x11.cpp")
        target_include_directories(zenny_core PRIVATE ${X11_X11_INCLUDE_PATH})
        target_link_libraries(zenny_core PUBLIC ${X11_X11_LIB} ${ZENNY_XTST_LIBRARY})
    else()
        target_sources(zenny_core PRIVATE "${ZENNY_CORE_SRC_DIR}/linux/desktop_paste_unavailable.cpp")
    endif()
endif()

if(ZENNY_CORE_PLATFORM)
    target_sources(zenny_core PRIVATE
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/core_file_replace.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/executable_path.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/audio_process.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/desktop_text_input.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/selection_revision.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/headless_hotkey.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/voice_overlay.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/screen_capture.cpp"
        "${ZENNY_CORE_SRC_DIR}/${ZENNY_CORE_PLATFORM}/tls_roots.cpp")
endif()
