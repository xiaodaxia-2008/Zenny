cmake_minimum_required(VERSION 3.21)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

project(ZenVox VERSION 1.13.0 DESCRIPTION "Desktop AI Agent & Voice Studio")

option(ZENNY_BUILD_TESTS "Build tests" OFF)

include(GNUInstallDirs)

find_package(LibArchive REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Clipper2 CONFIG REQUIRED)

include(cmake/SherpaOnnxRelease.cmake)
include(cmake/OnnxRuntimeHeaders.cmake)
include(cmake/GitInfo.cmake)
include(cmake/Raven.cmake)

if(MSVC)
    add_compile_options(/utf-8)
endif()

add_subdirectory(src)
if(ZENNY_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    add_subdirectory(examples)
endif()

include(InstallRequiredSystemLibraries)

if(UNIX AND NOT APPLE)
    configure_file(resources/linux/ZenVox.1.in
        "${CMAKE_BINARY_DIR}/ZenVox.1" @ONLY)
    configure_file(resources/linux/changelog.in
        "${CMAKE_BINARY_DIR}/changelog" @ONLY)
    execute_process(COMMAND gzip -9 -n -c "${CMAKE_BINARY_DIR}/ZenVox.1"
        OUTPUT_FILE "${CMAKE_BINARY_DIR}/ZenVox.1.gz"
        COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND gzip -9 -n -c "${CMAKE_BINARY_DIR}/changelog"
        OUTPUT_FILE "${CMAKE_BINARY_DIR}/changelog.gz"
        COMMAND_ERROR_IS_FATAL ANY)
    install(FILES "${CMAKE_BINARY_DIR}/ZenVox.1.gz"
        DESTINATION ${CMAKE_INSTALL_MANDIR}/man1 COMPONENT Runtime)
    install(FILES "${CMAKE_BINARY_DIR}/changelog.gz"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/zenvox COMPONENT Runtime)
    install(FILES resources/linux/copyright
        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/zenvox
        RENAME copyright COMPONENT Runtime)
    install(FILES resources/linux/zenvox.lintian-overrides
        DESTINATION ${CMAKE_INSTALL_DATADIR}/lintian/overrides
        RENAME zenvox COMPONENT Runtime)

    set(CPACK_GENERATOR "DEB;TGZ")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_DEBIAN_PACKAGE_NAME "zenvox")
    set(CPACK_DEBIAN_PACKAGE_CONFLICTS "zenny")
    set(CPACK_DEBIAN_PACKAGE_REPLACES "zenny")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "xiaodaxia <xiaozisheng2008@hotmail.com>")
    set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_DESCRIPTION
        "Desktop AI Agent & Voice Studio
 ZenVox combines an AI agent workspace, bidirectional voice conversation,
 offline speech recognition, global voice-input shortcuts, OCR, and
 text-to-speech with an OpenAI-compatible local HTTP service.")
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE
        "https://github.com/xiaodaxia-2008/ZenVox")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "ffmpeg, libarchive13, libxtst6, at-spi2-core, wl-clipboard, ydotool")
    set(CPACK_DEBIAN_PACKAGE_RECOMMENDS
        "xdg-desktop-portal, libwayland-client0, libxkbcommon0")
    set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
        "${PROJECT_SOURCE_DIR}/resources/linux/postinst")
    set(CPACK_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
        OWNER_READ OWNER_WRITE OWNER_EXECUTE
        GROUP_READ GROUP_EXECUTE
        WORLD_READ WORLD_EXECUTE)
else()
    set(CPACK_GENERATOR "NSIS")
endif()
set(CPACK_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_PACKAGE_VENDOR "ZenVox")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_STRIP_FILES TRUE)

set(CPACK_NSIS_LANGUAGE "SimpChinese")
set(CPACK_NSIS_DISPLAY_NAME "ZenVox (禅声)")
set(CPACK_NSIS_PACKAGE_NAME "ZenVox")
set(CPACK_NSIS_CONTACT "support@zenvox.local")
set(CPACK_NSIS_MODIFY_PATH ON)

set(CPACK_NSIS_MENU_LINKS
    "bin/ZenVox.exe" "ZenVox"
)

set(CPACK_NSIS_CREATE_ICONS_EXTRA
    "CreateShortCut '$DESKTOP\\\\ZenVox.lnk' '$INSTDIR\\\\bin\\\\ZenVox.exe'"
)
set(CPACK_NSIS_DELETE_ICONS_EXTRA
    "Delete '$DESKTOP\\\\ZenVox.lnk'"
)

set(CPACK_COMPONENTS_ALL Runtime)
set(CPACK_INSTALL_CMAKE_PROJECTS
    "${CMAKE_BINARY_DIR};${PROJECT_NAME};Runtime;/")
include(CPack)
