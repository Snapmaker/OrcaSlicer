# Mirror Orca-owned presets into the kernel's independent resource directory.
# Usage: cmake -P cmake/SyncU1CPresets.cmake
# Override SOURCE and DESTINATION to sync a different resource tree.
cmake_minimum_required(VERSION 3.13)

if(NOT DEFINED SOURCE)
    set(SOURCE "${CMAKE_CURRENT_LIST_DIR}/../resources/profiles/Snapmaker")
endif()
if(NOT DEFINED DESTINATION)
    set(DESTINATION "${CMAKE_CURRENT_LIST_DIR}/../resources/u1c/presets/snapmaker")
endif()

foreach(_argument SOURCE DESTINATION)
    if("${${_argument}}" STREQUAL "")
        message(FATAL_ERROR "SyncU1CPresets.cmake requires ${_argument}")
    endif()
endforeach()

get_filename_component(SOURCE "${SOURCE}" REALPATH)
get_filename_component(DESTINATION "${DESTINATION}" REALPATH)
file(RELATIVE_PATH _relative "${SOURCE}" "${DESTINATION}")
file(RELATIVE_PATH _reverse "${DESTINATION}" "${SOURCE}")
if(NOT (_relative MATCHES "^\\.\\.(/|$)" OR IS_ABSOLUTE "${_relative}") OR
   NOT (_reverse MATCHES "^\\.\\.(/|$)" OR IS_ABSOLUTE "${_reverse}"))
    message(FATAL_ERROR "Orca presets and the kernel snapshot must be separate directories")
endif()

# Validate every source category before changing the snapshot.
set(_expected)
foreach(_category machine process filament)
    file(GLOB_RECURSE _files LIST_DIRECTORIES false RELATIVE "${SOURCE}"
        "${SOURCE}/${_category}/*.json")
    if(NOT _files)
        message(FATAL_ERROR "Missing Orca presets in ${SOURCE}/${_category}; provide the Orca preset resources first")
    endif()
    list(APPEND _expected ${_files})
endforeach()

file(MAKE_DIRECTORY "${DESTINATION}")
file(LOCK "${DESTINATION}/.sync.lock" GUARD PROCESS TIMEOUT 60)
foreach(_file IN LISTS _expected)
    # COPYONLY retains timestamps when the content is unchanged.
    configure_file("${SOURCE}/${_file}" "${DESTINATION}/${_file}" COPYONLY)
endforeach()

# Only generated JSON files in the three managed categories may be removed.
foreach(_category machine process filament)
    file(GLOB_RECURSE _files LIST_DIRECTORIES false RELATIVE "${DESTINATION}"
        "${DESTINATION}/${_category}/*.json")
    foreach(_file IN LISTS _files)
        if(NOT _file IN_LIST _expected)
            file(REMOVE "${DESTINATION}/${_file}")
        endif()
    endforeach()
endforeach()

# Signal completion to an Orca instance using the bundled presets.
file(TOUCH "${DESTINATION}/.preset-revision")
