# Examples — standalone demos (not unit tests)

add_executable(ZennyPpOcrV6Example
    ppocrv6_ocr_example.cpp
)
target_link_libraries(ZennyPpOcrV6Example PRIVATE zenny_core)
target_include_directories(ZennyPpOcrV6Example PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(ZennyPpOcrV6Example PRIVATE
    ZENNY_PPOCRV6_MODEL_DIR="${PROJECT_SOURCE_DIR}/models/ppocrv6_small"
)
