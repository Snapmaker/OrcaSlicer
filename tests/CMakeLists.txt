# TODO Add individual tests as executables in separate directories
# add_subirectory(<testcase>)

set(TEST_DATA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/data)
file(TO_NATIVE_PATH "${TEST_DATA_DIR}" TEST_DATA_DIR)
set(TEST_RESOURCES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../resources)
file(TO_NATIVE_PATH "${TEST_RESOURCES_DIR}" TEST_RESOURCES_DIR)

# Catch2 v3 via FetchContent (cmake/catch2.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/catch2.cmake)

set(CATCH_EXTRA_ARGS "" CACHE STRING "Extra arguments for catch2 test suites.")

add_library(test_common INTERFACE)
target_compile_definitions(test_common INTERFACE TEST_DATA_DIR=R"\(${TEST_DATA_DIR}\)" TEST_RESOURCES_DIR=R"\(${TEST_RESOURCES_DIR}\)" CATCH_CONFIG_FAST_COMPILE)
target_include_directories(test_common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(test_common INTERFACE Catch2::Catch2WithMain)
if (MSVC)
    # No embedded quotes: ninja passes them literally to cl.exe, which then fails
    # C1083 looking for a file name that includes the quote characters.
    target_compile_options(test_common INTERFACE /FI${CMAKE_CURRENT_SOURCE_DIR}/catch_main.hpp)
else()
    target_compile_options(test_common INTERFACE -include "${CMAKE_CURRENT_SOURCE_DIR}/catch_main.hpp")
endif()

if (APPLE)
    target_link_libraries(test_common INTERFACE "-liconv -framework IOKit" "-framework CoreFoundation" -lc++)
endif()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Headless test builds (-DSLIC3R_GUI=OFF) exclude the GUI translation unit that
# compiles the nanoSVG C implementation (src/slic3r/GUI/BitmapCache.cpp). Since
# libslic3r references nsvgParseFromFile / nsvgParse / nsvgDelete, provide that
# implementation here at the test-link level so every test executable links.
# This keeps production sources untouched. See tests/nanosvg_impl.cpp.
# Use an OBJECT library (not STATIC): a STATIC archive's objects are only
# pulled into a link when they resolve a symbol that is undefined *at the
# point the archive is scanned*. Under -flto (RelWithDebInfo / sanitizer
# builds) and CMake's link-order resolution, nanosvg_impl.o was never selected,
# leaving nsvgParseFromFile/nsvgParse/nsvgDelete undefined. An OBJECT library's
# .o is added to every target that links it unconditionally, regardless of
# order or symbol state — exactly what is needed here.
add_library(test_nanosvg_impl OBJECT nanosvg_impl.cpp)
# Link libslic3r PRIVATE so nanosvg_impl.cpp is compiled with the SAME nanoSVG
# headers that libslic3r itself uses (avoids ODR/ABI drift between forks) and
# so the include path resolves identically to src/libslic3r/Format/svg.cpp.
target_link_libraries(test_nanosvg_impl PRIVATE libslic3r)

# Common link libraries for all tests that depend on libslic3r.
# libslic3r is a STATIC library. CMake propagates its private archives to the final
# executable link line, but tests repeat OCCT/freetype to control static archive order.
if (ORCA_USE_OCCT_LINK_GROUP AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(OCCT_TEST_LINK_LIBRARIES
        "-Wl,--start-group"
        ${OCCT_LIBS}
        ${FREETYPE_LIBRARIES}
        "-Wl,--end-group"
    )
else()
    set(OCCT_TEST_LINK_LIBRARIES ${OCCT_LIBS} ${FREETYPE_LIBRARIES})
endif()
set(TEST_LINK_LIBS
    test_common
    libslic3r
    boost_libs
    Boost::log
    TBB::tbb
    TBB::tbbmalloc
    OpenSSL::Crypto
    clipper
    qhull
    mcut
    glu-libtess
    JPEG::JPEG
    PNG::PNG
    ZLIB::ZLIB
    noise::noise
    qoi
    semver
    libslic3r_cgal
    ${EXPAT_LIBRARIES}
    ${OCCT_TEST_LINK_LIBRARIES}
    test_nanosvg_impl
)

# CGAL's GMP/MPFR DLL import libraries do not reach the test executables through
# the CGAL target on Windows, link them explicitly (names per the deps layout).
if(WIN32)
    find_library(GMP_IMPORT_LIB NAMES libgmp-10 gmp-10)
    find_library(MPFR_IMPORT_LIB NAMES libmpfr-4 mpfr-4)
    if(NOT GMP_IMPORT_LIB OR NOT MPFR_IMPORT_LIB)
        message(FATAL_ERROR "GMP/MPFR import libraries not found; point CMAKE_PREFIX_PATH at the deps prefix")
    endif()
    list(APPEND TEST_LINK_LIBS ${GMP_IMPORT_LIB} ${MPFR_IMPORT_LIB})
endif()

# --- end common link libs ---


add_subdirectory(libnest2d)
add_subdirectory(libslic3r)
add_subdirectory(slic3rutils)
add_subdirectory(fff_print)
add_subdirectory(sla_print)
add_subdirectory(cpp17 EXCLUDE_FROM_ALL)    # does not have to be built all the time
# add_subdirectory(example)
