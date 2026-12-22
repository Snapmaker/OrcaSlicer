# Initialize the U1C kernel at the revision recorded by the superproject.
cmake_minimum_required(VERSION 3.13)

get_filename_component(_repository "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_sub_path "src/projectcore/3mf_engine")
set(_kernel "${_repository}/${_sub_path}")

# Serialize submodule updates from concurrent configurations of the same source tree.
if(WIN32)
    set(_lock_root "$ENV{TEMP}")
else()
    set(_lock_root "$ENV{TMPDIR}")
endif()
if(NOT _lock_root)
    set(_lock_root "/tmp")
endif()
string(SHA256 _lock_key "${_kernel}")
file(LOCK "${_lock_root}/snapmaker-u1c-source-${_lock_key}.lock" GUARD PROCESS TIMEOUT 300)

find_package(Git REQUIRED)
function(u1c_git operation output)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_repository}" ${ARGN}
        OUTPUT_VARIABLE _stdout ERROR_VARIABLE _stderr RESULT_VARIABLE _result
        OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 300)
    if(NOT _result STREQUAL "0")
        message(FATAL_ERROR "U1C ${operation} failed (${_result}).\n${_stdout}\n${_stderr}")
    endif()
    set(${output} "${_stdout}" PARENT_SCOPE)
endfunction()

# Follow the recorded gitlink, not the configured remote branch tip; never force local changes.
u1c_git(sync _git_output submodule sync --recursive -- "${_sub_path}")
u1c_git(update _git_output submodule update --init --checkout --recursive -- "${_sub_path}")

if(NOT EXISTS "${_kernel}/CMakeLists.txt")
    message(FATAL_ERROR "Missing ${_kernel}/CMakeLists.txt after U1C submodule initialization")
endif()

u1c_git(revision _sha -C "${_kernel}" rev-parse HEAD)
message(STATUS "U1C kernel: submodule revision ${_sha}")
