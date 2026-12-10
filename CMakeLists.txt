cmake_minimum_required(VERSION 3.21)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

project(Zenny VERSION 0.17.0 DESCRIPTION "Voice input method")

option(ZENNY_BUILD_GUI "Build Qt GUI application" OFF)
option(ZENNY_BUILD_TESTS "Build tests" OFF)

include(GNUInstallDirs)

if(ZENNY_BUILD_GUI)
    find_package(Qt6 CONFIG REQUIRED COMPONENTS Widgets Core Gui Multimedia Network Svg WebSockets Concurrent LinguistTools)
endif()
find_package(LibArchive REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
# Clipper2 is needed by PP-OCRv6 polygon post-processing.
find_package(Clipper2 CONFIG QUIET)

include(FetchContent)
if(ZENNY_BUILD_GUI)
    FetchContent_Declare(QHotkey
        URL https://github.com/Skycoder42/QHotkey/archive/refs/tags/1.5.0.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(QT_DEFAULT_MAJOR_VERSION 6 CACHE STRING "Qt version to use (6)" FORCE)
    set(QHOTKEY_INSTALL OFF CACHE BOOL "Disable install" FORCE)
    set(QHOTKEY_EXAMPLES OFF CACHE BOOL "Disable examples" FORCE)
    FetchContent_MakeAvailable(QHotkey)

    FetchContent_Declare(QCoro
        GIT_REPOSITORY https://github.com/qcoro/qcoro.git
        GIT_TAG v0.12.0
    )
    set(QCORO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(QCORO_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(QCORO_WITH_QTDBUS OFF CACHE BOOL "" FORCE)
    set(QCORO_WITH_QTWEBSOCKETS OFF CACHE BOOL "" FORCE)
    set(QCORO_WITH_QTNETWORK ON CACHE BOOL "" FORCE)
    set(QCORO_WITH_QTQUICK OFF CACHE BOOL "" FORCE)
    set(QCORO_WITH_QTQML OFF CACHE BOOL "" FORCE)
    set(QCORO_WITH_QML OFF CACHE BOOL "" FORCE)
    set(QCORO_WITH_QTTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(QCoro)
endif()

# Clipper2 is required by PP-OCRv6 polygon post-processing. Prefer a system
# package (vcpkg on Windows); otherwise fetch the upstream sources.
if(NOT TARGET Clipper2::Clipper2)
    FetchContent_Declare(Clipper2
        URL https://codeload.github.com/AngusJohnson/Clipper2/zip/refs/tags/Clipper2_1.5.4
        SOURCE_SUBDIR CPP
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(CLIPPER2_TESTS OFF CACHE BOOL "" FORCE)
    set(CLIPPER2_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CLIPPER2_UTILS OFF CACHE BOOL "" FORCE)
    set(CLIPPER2_USINGZ OFF CACHE STRING "" FORCE)
    FetchContent_MakeAvailable(Clipper2)
    if(TARGET Clipper2 AND NOT TARGET Clipper2::Clipper2)
        add_library(Clipper2::Clipper2 ALIAS Clipper2)
    endif()
endif()

if(ZENNY_BUILD_GUI)
    include(cmake/QtDeploy.cmake)
endif()
include(cmake/SherpaOnnxRelease.cmake)
include(cmake/OnnxRuntimeHeaders.cmake)
include(cmake/GitInfo.cmake)
if(ZENNY_BUILD_GUI)
    include(cmake/ModelDownload.cmake)
endif()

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
    set(CPACK_GENERATOR "DEB")
    set(CPACK_DEBIAN_PACKAGE_NAME "zenny")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "xiaodaxia <xiaozisheng2008@hotmail.com>")
    set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE
        "https://github.com/xiaodaxia-2008/Zenny")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "ffmpeg, libqt6multimedia6, libqt6svg6, libqt6sql6-sqlite, libqt6websockets6, libarchive13, libxtst6")
else()
    set(CPACK_GENERATOR "NSIS")
endif()
set(CPACK_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_PACKAGE_VENDOR "Zenny")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_STRIP_FILES TRUE)

set(CPACK_NSIS_LANGUAGE "SimpChinese")
set(CPACK_NSIS_DISPLAY_NAME "Zenny")
set(CPACK_NSIS_PACKAGE_NAME "Zenny")
set(CPACK_NSIS_CONTACT "support@zenny.local")
set(CPACK_NSIS_MODIFY_PATH ON)

set(CPACK_NSIS_MENU_LINKS
    "bin/Zenny.exe" "Zenny"
)

set(CPACK_NSIS_CREATE_ICONS_EXTRA
    "CreateShortCut '$DESKTOP\\\\Zenny.lnk' '$INSTDIR\\\\bin\\\\Zenny.exe'"
)
set(CPACK_NSIS_DELETE_ICONS_EXTRA
    "Delete '$DESKTOP\\\\Zenny.lnk'"
)

set(CPACK_COMPONENTS_ALL Runtime)
set(CPACK_INSTALL_CMAKE_PROJECTS
    "${CMAKE_BINARY_DIR};${PROJECT_NAME};Runtime;/")
include(CPack)
