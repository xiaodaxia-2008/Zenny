set(ZENNY_ICON_PNG "${PROJECT_SOURCE_DIR}/resources/branding/cicada.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ZENNY_ICON_PNG}")
file(SIZE "${ZENNY_ICON_PNG}" ZENNY_ICON_PNG_SIZE)
file(READ "${ZENNY_ICON_PNG}" ZENNY_ICON_PNG_HEX HEX)
string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1, " ZENNY_ICON_PNG_BYTES "${ZENNY_ICON_PNG_HEX}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/app_icon_png.h"
"#pragma once
#include <array>
#include <cstdint>

namespace zenny::gui
{
inline constexpr std::array<uint8_t, ${ZENNY_ICON_PNG_SIZE}> kAppIconPng = {
    ${ZENNY_ICON_PNG_BYTES}
};
} // namespace zenny::gui
")

set(ZENNY_EMBEDDED_ASSETS
    "ui/main_window.xml|${PROJECT_SOURCE_DIR}/resources/ui/main_window.xml"
    "ui/chat_page.xml|${PROJECT_SOURCE_DIR}/resources/ui/chat_page.xml"
    "ui/history_page.xml|${PROJECT_SOURCE_DIR}/resources/ui/history_page.xml"
    "ui/log_page.xml|${PROJECT_SOURCE_DIR}/resources/ui/log_page.xml"
    "ui/settings_page.xml|${PROJECT_SOURCE_DIR}/resources/ui/settings_page.xml"
    "ui/tools_page.xml|${PROJECT_SOURCE_DIR}/resources/ui/tools_page.xml"
    "ui/recording_editor.xml|${PROJECT_SOURCE_DIR}/resources/ui/recording_editor.xml"
    "ui/settings/llm.xml|${PROJECT_SOURCE_DIR}/resources/ui/settings/llm.xml"
    "ui/settings/mcp.xml|${PROJECT_SOURCE_DIR}/resources/ui/settings/mcp.xml"
    "ui/settings/speech.xml|${PROJECT_SOURCE_DIR}/resources/ui/settings/speech.xml"
    "ui/settings/desktop_input.xml|${PROJECT_SOURCE_DIR}/resources/ui/settings/desktop_input.xml"
    "ui/settings/general.xml|${PROJECT_SOURCE_DIR}/resources/ui/settings/general.xml"
    "ui/settings/about.xml|${PROJECT_SOURCE_DIR}/resources/ui/settings/about.xml"
    "ui/onboarding.xml|${PROJECT_SOURCE_DIR}/resources/ui/onboarding.xml"
    "branding/paulownia.png|${PROJECT_SOURCE_DIR}/resources/branding/paulownia.png"
    "branding/cicada.png|${ZENNY_ICON_PNG}"
    "i18n/strings.csv|${PROJECT_SOURCE_DIR}/resources/i18n/strings.csv"
    "misc/config.json|${PROJECT_SOURCE_DIR}/resources/misc/config.json"
)
set(ZENNY_EMBEDDED_DECLS "")
set(ZENNY_EMBEDDED_ENTRIES "")
set(ZENNY_ASSET_IDX 0)
foreach(ASSET_SPEC IN LISTS ZENNY_EMBEDDED_ASSETS)
    string(REPLACE "|" ";" ASSET_PARTS "${ASSET_SPEC}")
    list(GET ASSET_PARTS 0 ASSET_VPATH)
    list(GET ASSET_PARTS 1 ASSET_FSPATH)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ASSET_FSPATH}")
    file(READ "${ASSET_FSPATH}" ASSET_HEX HEX)
    string(LENGTH "${ASSET_HEX}" ASSET_HEX_LEN)
    math(EXPR ASSET_BYTE_LEN "${ASSET_HEX_LEN} / 2")
    string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1, " ASSET_BYTES "${ASSET_HEX}")
    string(APPEND ZENNY_EMBEDDED_DECLS
        "inline constexpr std::array<uint8_t, ${ASSET_BYTE_LEN}> kEmbeddedAsset${ZENNY_ASSET_IDX} = {\n    ${ASSET_BYTES}\n};\n")
    string(APPEND ZENNY_EMBEDDED_ENTRIES
        "    {\"${ASSET_VPATH}\", kEmbeddedAsset${ZENNY_ASSET_IDX}.data(), kEmbeddedAsset${ZENNY_ASSET_IDX}.size()},\n")
    math(EXPR ZENNY_ASSET_IDX "${ZENNY_ASSET_IDX} + 1")
endforeach()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_resources.h"
"#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace zenny::gui
{
struct EmbeddedResource
{
    const char *virtualPath;
    const uint8_t *data;
    size_t size;
};

${ZENNY_EMBEDDED_DECLS}
inline constexpr std::array<EmbeddedResource, ${ZENNY_ASSET_IDX}> kEmbeddedResources = {{
${ZENNY_EMBEDDED_ENTRIES}}};
} // namespace zenny::gui
")

add_executable(ZenVox
    main.cpp
    clipboard.cpp
    chat_page.cpp
    history_page.cpp
    log_capture.cpp
    log_page.cpp
    settings_page.cpp
    tools_page.cpp
    tray_controller.cpp
    theme_manager.cpp
    onboarding_dialog.cpp
    single_instance.cpp
    window_appearance.cpp
    screenshot_overlay.cpp
    recording_overlay.cpp
    recording_editor.cpp
    audio_preview.cpp
    voice_call_overlay.cpp
    voice_player.cpp
    voice_overlay.cpp
    ../core/video_preview_renderer_vk.cpp
)
find_path(MINIAUDIO_INCLUDE_DIRS "miniaudio.h" REQUIRED)
find_path(ZENNY_VULKAN_INCLUDE_DIR vulkan/vulkan.hpp
    HINTS "${CMAKE_BINARY_DIR}/_deps/raven_vulkan_headers-src/include" "$ENV{VULKAN_SDK}/Include"
    PATH_SUFFIXES include)
if(NOT ZENNY_VULKAN_INCLUDE_DIR)
    message(FATAL_ERROR "Vulkan headers (vulkan.hpp) were not found")
endif()
target_include_directories(ZenVox PRIVATE "${ZENNY_VULKAN_INCLUDE_DIR}" "${MINIAUDIO_INCLUDE_DIRS}")
if(WIN32)
    target_sources(ZenVox PRIVATE windows/clipboard.cpp windows/window_appearance.cpp windows/session_alive.cpp windows/window_activation.cpp)
elseif(APPLE)
    target_sources(ZenVox PRIVATE macos/clipboard.cpp macos/window_appearance.cpp macos/session_alive.cpp macos/window_activation.cpp)
elseif(UNIX)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(WaylandClient REQUIRED IMPORTED_TARGET wayland-client)
    target_sources(ZenVox PRIVATE
        linux/clipboard.cpp
        linux/window_appearance.cpp
        linux/session_alive.cpp
        linux/window_activation.cpp
        linux/xdg-activation-v1-protocol.c
    )
    target_link_libraries(ZenVox PRIVATE PkgConfig::WaylandClient)
endif()
if(WIN32)
    target_link_libraries(ZenVox PRIVATE dwmapi)
    set_target_properties(ZenVox PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
        target_link_options(ZenVox PRIVATE /ENTRY:mainCRTStartup)
    endif()
    configure_file(zenvox_gui.rc.in "${CMAKE_CURRENT_BINARY_DIR}/zenvox_gui.rc" @ONLY)
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/zenvox_gui.rc" PROPERTIES
        OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/src/gui/icon.ico")
    target_sources(ZenVox PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/zenvox_gui.rc")
endif()
target_include_directories(ZenVox PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(ZenVox PRIVATE zenny_core raven::raven ${CMAKE_DL_LIBS})
target_compile_definitions(ZenVox PRIVATE
    ZENNY_GUI_VERSION="${PROJECT_VERSION}")
install(TARGETS ZenVox
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Runtime)
if(UNIX AND NOT APPLE)
    install(FILES "${PROJECT_SOURCE_DIR}/resources/linux/zenvox.desktop"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
        RENAME com.myshawn.zenvox.desktop COMPONENT Runtime)
    install(FILES "${ZENNY_ICON_PNG}"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps
        RENAME com.myshawn.zenvox.png COMPONENT Runtime)
endif()
