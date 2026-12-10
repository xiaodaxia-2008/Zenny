find_package(CLI11 CONFIG REQUIRED)
find_package(Boost REQUIRED COMPONENTS system)

add_executable(ZennyCLI main.cpp)
if(WIN32)
    set_target_properties(ZennyCLI PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
        target_link_options(ZennyCLI PRIVATE /ENTRY:mainCRTStartup)
    endif()
    configure_file(zenny_cli.rc.in "${CMAKE_CURRENT_BINARY_DIR}/zenny_cli.rc" @ONLY)
    target_sources(ZennyCLI PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/zenny_cli.rc")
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
