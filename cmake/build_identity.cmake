# Inputs: SOURCE_DIR, GIT_EXECUTABLE (optional), OUTPUT_HEADER.
set(_commit "unknown")
set(_dirty 0)

if(GIT_EXECUTABLE AND EXISTS "${GIT_EXECUTABLE}")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" rev-parse --short=7 HEAD
        RESULT_VARIABLE _commit_result
        OUTPUT_VARIABLE _git_commit
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" status --porcelain --untracked-files=no
        RESULT_VARIABLE _status_result
        OUTPUT_VARIABLE _git_status
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(_commit_result STREQUAL "0" AND _status_result STREQUAL "0" AND _git_commit MATCHES "^[0-9a-fA-F]+$")
        set(_commit "${_git_commit}")
        if(NOT _git_status STREQUAL "")
            set(_dirty 1)
        endif()
    endif()
endif()

set(_content "#pragma once\n\n#define PLUGIN_BUILD_COMMIT \"${_commit}\"\n#define PLUGIN_BUILD_DIRTY ${_dirty}\n")
if(EXISTS "${OUTPUT_HEADER}")
    file(READ "${OUTPUT_HEADER}" _existing)
    if(_existing STREQUAL _content)
        return()
    endif()
endif()

get_filename_component(_output_dir "${OUTPUT_HEADER}" DIRECTORY)
file(MAKE_DIRECTORY "${_output_dir}")
file(WRITE "${OUTPUT_HEADER}" "${_content}")
