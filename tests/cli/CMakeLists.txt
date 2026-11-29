# End-to-end CLI checks that run the built snapmaker-orca binary.
find_package(Python3 COMPONENTS Interpreter)
if (NOT Python3_Interpreter_FOUND OR NOT UNIX)
    return()
endif ()

add_test(NAME cli_retarget_plate_grid
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_cli_retarget_plate_grid.sh $<TARGET_FILE:Snapmaker_Orca> ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/resources/profiles)
set_tests_properties(cli_retarget_plate_grid PROPERTIES
    LABELS "CLI;RequiresApp"
    SKIP_RETURN_CODE 77
    TIMEOUT 900)
