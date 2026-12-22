get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)

add_executable(${_TEST_NAME}_tests 
	${_TEST_NAME}_tests.cpp
	test_3mf.cpp
	test_assembly_transform.cpp
	test_aabbindirect.cpp
	test_clipper_offset.cpp
	test_clipper_utils.cpp
	test_config.cpp
	test_support_filament_rules.cpp
	test_preset_collection.cpp
    slicing/test_cpu_preparation.cpp
    slicing/test_local_z_clipper.cpp
    slicing/test_local_z_clip_replay.cpp
    slicing/test_painted_outline_cache.cpp
    slicing/test_painted_projection.cpp
	test_custom_gcode.cpp
	test_gcode_layer_count.cpp
	test_gcode_string.cpp
	test_elephant_foot_compensation.cpp
	test_extrusion_entity.cpp
	test_overlap_carving.cpp
	test_geometry.cpp
	test_icns.cpp
	test_mixed_filament.cpp
    test_mixed_filament_serialization.cpp
    test_mixed_filament_recommendations.cpp
	test_full_spectrum_ks_pair_residual.cpp
    test_product_port.cpp
	test_mixed_filament_color_golden.cpp
	test_triangle_selector.cpp
	test_local_z_order_optimizer.cpp
    test_local_z_plan.cpp
	test_lightning.cpp
	test_placeholder_parser.cpp
	test_polygon.cpp
	test_multipoint_length.cpp
	test_region_expansion.cpp
	test_profile_load_util.cpp
	test_mutable_polygon.cpp
	test_mutable_priority_queue.cpp
	test_stl.cpp
	test_fill_spacing_zero.cpp
	test_meshboolean.cpp
	test_marchingsquares.cpp
	test_timeutils.cpp
	test_tree_support_wall.cpp
	test_wipe_tower_toolchange.cpp
	test_voronoi.cpp
    test_optimizers.cpp
    test_png_io.cpp
	test_sswcp_protocol.cpp
    test_indexed_triangle_set.cpp
	TestMD5.cpp
	test_flush_vol_calc.cpp
	test_triangulation.cpp
	test_tesselate.cpp
	test_arc_fitter.cpp
	test_wipe_tower2.cpp
	test_calib.cpp
	test_variable_width.cpp
	test_arachne.cpp
	test_line_split.cpp
	test_svg.cpp
	test_split_painting.cpp
    test_assimp_texture_import.cpp
    ../libnest2d/printer_parts.cpp
    )

# MarchingSquares benchmarks use Catch2's BENCHMARK_ADVANCED.
target_compile_definitions(${_TEST_NAME}_tests PRIVATE CATCH_CONFIG_ENABLE_BENCHMARKING)

if (TARGET OpenVDB::openvdb)
    target_sources(${_TEST_NAME}_tests PRIVATE test_hollowing.cpp)
    # libslic3r links OpenVDB PRIVATE, so its symbols don't propagate to test
    # executables. test_hollowing.cpp references OpenVDB directly and must link
    # it explicitly here.
    target_link_libraries(${_TEST_NAME}_tests PRIVATE OpenVDB::openvdb)
endif()
    
find_package(JPEG REQUIRED)
find_package(PNG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(libnoise REQUIRED)
find_package(Qhull 7.2 QUIET)
if(UNIX AND NOT APPLE)
    target_link_options(${_TEST_NAME}_tests PRIVATE "-Wl,--no-as-needed")
endif()
target_link_libraries(${_TEST_NAME}_tests PRIVATE ${TEST_LINK_LIBS})
if (SLIC3R_GUI)
    target_include_directories(${_TEST_NAME}_tests PRIVATE "${CMAKE_SOURCE_DIR}/src/projectcore/3mf_engine/include")
endif()
if (WIN32)
    target_link_libraries(${_TEST_NAME}_tests PRIVATE bcrypt.lib crypt32.lib)
endif()
set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")

# Standalone STEP import benchmark (console app, no Catch2 main). Build explicitly:
#   cmake --build <build-dir> --config Release --target step_bench
add_executable(step_bench step_bench.cpp)
set_target_properties(step_bench PROPERTIES WIN32_EXECUTABLE FALSE FOLDER "tests")
set(_step_bench_link_libs ${TEST_LINK_LIBS})
list(REMOVE_ITEM _step_bench_link_libs test_common)
target_link_libraries(step_bench PRIVATE ${_step_bench_link_libs})
if (WIN32)
    target_link_libraries(step_bench PRIVATE bcrypt.lib crypt32.lib)
endif()

if (WIN32)
	if ("${CMAKE_BUILD_TYPE}" STREQUAL "Debug")
	Snapmaker_Orca_copy_dlls(COPY_DLLS "Debug" "d" output_dlls_Debug)
	elseif("${CMAKE_BUILD_TYPE}" STREQUAL "RelWithDebInfo")
	Snapmaker_Orca_copy_dlls(COPY_DLLS "RelWithDebInfo" "" output_dlls_Release)
	else()
	Snapmaker_Orca_copy_dlls(COPY_DLLS "Release" "" output_dlls_Release)
	endif()
endif()

catch_discover_tests(${_TEST_NAME}_tests TEST_PREFIX "${_TEST_NAME}: " EXTRA_ARGS ${CATCH_EXTRA_ARGS})
# add_test(${_TEST_NAME}_tests ${_TEST_NAME}_tests ${CATCH_EXTRA_ARGS})
