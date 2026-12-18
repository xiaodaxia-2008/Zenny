# The sherpa-onnx v1.13.3 static packages use ONNX Runtime 1.24.4.
set(ZENNY_ONNXRUNTIME_HEADERS_DIR
    "${CMAKE_CURRENT_LIST_DIR}/../third_parties/onnxruntime-1.24.4/include")

set(_zenny_ort_headers
    onnxruntime_c_api.h onnxruntime_cxx_api.h onnxruntime_cxx_inline.h
    onnxruntime_float16.h onnxruntime_ep_c_api.h)
foreach(_name IN LISTS _zenny_ort_headers)
    if(NOT EXISTS "${ZENNY_ONNXRUNTIME_HEADERS_DIR}/${_name}")
        message(FATAL_ERROR
            "Missing ONNX Runtime header: ${ZENNY_ONNXRUNTIME_HEADERS_DIR}/${_name}")
    endif()
endforeach()
