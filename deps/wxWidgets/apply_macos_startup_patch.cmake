# Backport wxWidgets 2f89cd2; accept source trees that already contain the fix.
# WX_SOURCE_DIR is supplied by ExternalProject, including local source overrides.
if (NOT IS_DIRECTORY "${WX_SOURCE_DIR}/src/osx/cocoa")
    message(FATAL_ERROR "Invalid wxWidgets source directory: ${WX_SOURCE_DIR}")
endif ()

if (NOT GIT_EXECUTABLE)
    find_package(Git REQUIRED)
endif ()

# Disable repository discovery so extracted sources nested in OrcaSlicer work too.
set(_git "${GIT_EXECUTABLE}" "--git-dir=${WX_SOURCE_DIR}/.git-disabled-marker" -C "${WX_SOURCE_DIR}")
set(_patch "${CMAKE_CURRENT_LIST_DIR}/0001-macos-startup-wakeup.patch")

execute_process(
    COMMAND ${_git} apply --check --ignore-space-change "${_patch}"
    RESULT_VARIABLE _forward_result
    OUTPUT_VARIABLE _forward_out
    ERROR_VARIABLE _forward_err
)

if ("${_forward_result}" STREQUAL "0")
    execute_process(
        COMMAND ${_git} apply --ignore-space-change "${_patch}"
        RESULT_VARIABLE _apply_result
        OUTPUT_VARIABLE _apply_out
        ERROR_VARIABLE _apply_err
    )
    if (NOT "${_apply_result}" STREQUAL "0")
        message(FATAL_ERROR "Failed to apply wxWidgets startup patch:\n${_apply_out}\n${_apply_err}")
    endif ()
    message(STATUS "Applied wxWidgets macOS startup wakeup patch")
else ()
    execute_process(
        COMMAND ${_git} apply --check --reverse --ignore-space-change "${_patch}"
        RESULT_VARIABLE _reverse_result
        OUTPUT_VARIABLE _reverse_out
        ERROR_VARIABLE _reverse_err
    )
    if ("${_reverse_result}" STREQUAL "0")
        message(STATUS "wxWidgets macOS startup wakeup patch already applied")
    else ()
        message(FATAL_ERROR
            "wxWidgets startup patch does not match source.\n"
            "Forward check:\n${_forward_out}\n${_forward_err}\n"
            "Reverse check:\n${_reverse_out}\n${_reverse_err}"
        )
    endif ()
endif ()
