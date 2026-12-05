set(_buildspec_path "${CMAKE_CURRENT_LIST_DIR}/../../buildspec.json")
if(NOT EXISTS "${_buildspec_path}")
    message(FATAL_ERROR "Missing build metadata: ${_buildspec_path}")
endif()

file(READ "${_buildspec_path}" _buildspec_json)

function(read_buildspec_string output_variable key default_value)
    string(JSON _value ERROR_VARIABLE _json_error GET "${_buildspec_json}" "${key}")
    if(_json_error)
        set(_value "${default_value}")
    endif()
    set("${output_variable}" "${_value}" PARENT_SCOPE)
endfunction()

read_buildspec_string(_name name "")
read_buildspec_string(_version version "")
read_buildspec_string(_version_suffix versionSuffix "")
read_buildspec_string(_release_channel releaseChannel "")
read_buildspec_string(_build_label buildLabel "")
read_buildspec_string(_build_phase buildPhase "")
read_buildspec_string(_build_visibility buildVisibility "public")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/.." "${CMAKE_CURRENT_LIST_DIR}")
