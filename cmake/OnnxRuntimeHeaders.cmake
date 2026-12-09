# The sherpa-onnx v1.13.3 static packages use ONNX Runtime 1.24.4.
set(ZENNY_ONNXRUNTIME_HEADERS_DIR
    "${CMAKE_BINARY_DIR}/third_parties/onnxruntime-1.24.4/include"
    CACHE PATH "Headers matching the ONNX Runtime linked by sherpa-onnx")
file(MAKE_DIRECTORY "${ZENNY_ONNXRUNTIME_HEADERS_DIR}")
find_program(ZENNY_ARIA2C_EXECUTABLE NAMES aria2c)
set(_zenny_ort_files
    onnxruntime_c_api.h onnxruntime_cxx_api.h onnxruntime_cxx_inline.h
    onnxruntime_float16.h onnxruntime_ep_c_api.h)
set(_zenny_ort_hashes
    9ed0d7054a4e74249467365b25b415d36f51a44a6349e2a994a1812e4723d1e2
    5eb8809db561261210ffcafcf9823873f0603fd799542797b6b728bb3f75e5f6
    022f4559009a35b157bc05a1aae9a59a2603a17e535d9410a49d0f9187f18039
    88b242845d25981633a0bbd1c148e273cf8bfb016ea3f57c4af41a06530f72b0
    e94ac3490697bdb107844fa9d403952ee7136134132a057eae5c1207b57ce352)
foreach(_index RANGE 0 4)
    list(GET _zenny_ort_files ${_index} _name)
    list(GET _zenny_ort_hashes ${_index} _hash)
    set(_path "${ZENNY_ONNXRUNTIME_HEADERS_DIR}/${_name}")
    if(EXISTS "${_path}")
        file(SHA256 "${_path}" _actual_hash)
    else()
        set(_actual_hash "")
    endif()
    if(NOT _actual_hash STREQUAL _hash)
        set(_url "https://raw.githubusercontent.com/microsoft/onnxruntime/v1.24.4/include/onnxruntime/core/session/${_name}")
        if(ZENNY_ARIA2C_EXECUTABLE)
            # aria2 does not support SOCKS proxies in ALL_PROXY. Prefer the
            # configured HTTP(S) proxy and remove the incompatible variable.
            set(_aria_proxy_args)
            if(DEFINED ENV{HTTPS_PROXY} AND NOT "$ENV{HTTPS_PROXY}" STREQUAL "")
                list(APPEND _aria_proxy_args "--all-proxy=$ENV{HTTPS_PROXY}")
            elseif(DEFINED ENV{https_proxy} AND NOT "$ENV{https_proxy}" STREQUAL "")
                list(APPEND _aria_proxy_args "--all-proxy=$ENV{https_proxy}")
            endif()
            execute_process(COMMAND "${CMAKE_COMMAND}" -E env
                --unset=ALL_PROXY --unset=all_proxy "${ZENNY_ARIA2C_EXECUTABLE}"
                --max-connection-per-server=8 --split=8 --min-split-size=1M
                --allow-overwrite=true --auto-file-renaming=false
                --dir "${ZENNY_ONNXRUNTIME_HEADERS_DIR}" --out "${_name}"
                ${_aria_proxy_args} "${_url}" RESULT_VARIABLE _download_result)
            if(NOT _download_result EQUAL 0)
                message(FATAL_ERROR "Failed to download ${_name} with aria2c")
            endif()
            file(SHA256 "${_path}" _actual_hash)
            if(NOT _actual_hash STREQUAL _hash)
                message(FATAL_ERROR "Hash mismatch for ${_path}")
            endif()
        else()
            file(DOWNLOAD "${_url}" "${_path}"
                EXPECTED_HASH "SHA256=${_hash}" TLS_VERIFY ON)
        endif()
    endif()
endforeach()
