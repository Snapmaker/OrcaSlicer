include(CheckCXXSourceCompiles)
include(CheckFunctionExists)
include(CMakePushCheckState)

# GLEW's public headers and library name are the same for both Linux backends.
# Link against the selected target, including its per-configuration library path.
function(orca_configure_linux_gl_backend target)
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_QUIET TRUE)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
    set(CMAKE_REQUIRED_LIBRARIES GLEW::GLEW OpenGL::GL OpenGL::EGL)
    set(required_backends "")
    set(configs ${CMAKE_CONFIGURATION_TYPES})
    if (NOT configs)
        set(configs "${CMAKE_BUILD_TYPE}")
    endif ()

    foreach(config IN LISTS configs)
        set(CMAKE_TRY_COMPILE_CONFIGURATION "${config}")
        # The selected libraries can change between configurations or CMake runs.
        unset(ORCA_GLEW_HAS_GLX CACHE)
        unset(ORCA_GLEW_HAS_EGL CACHE)
        check_function_exists(glxewInit ORCA_GLEW_HAS_GLX)
        check_function_exists(eglewInit ORCA_GLEW_HAS_EGL)
        if (ORCA_GLEW_HAS_GLX AND NOT ORCA_GLEW_HAS_EGL)
            set(backend GLX)
        elseif (ORCA_GLEW_HAS_EGL AND NOT ORCA_GLEW_HAS_GLX)
            set(backend EGL)
        else ()
            message(FATAL_ERROR "Cannot identify the ${config} GLEW::GLEW backend. "
                "Check the GLEW library paths and OpenGL link dependencies, or rebuild with ./build_linux.sh -d.")
        endif ()
        list(APPEND required_backends ${backend})
        target_compile_definitions(${target} PRIVATE "$<$<CONFIG:${config}>:ORCA_GLEW_USE_${backend}=1>")
        message(STATUS "Linux GLEW backend (${config}): ${backend}")
    endforeach ()

    # UsewxWidgets already added wx-config's C++ flags. Compile against the selected
    # setup.h without opening a display or requiring wxWidgets to link here.
    cmake_reset_check_state()
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(CMAKE_REQUIRED_INCLUDES ${wxWidgets_INCLUDE_DIRS})
    foreach(definition IN LISTS wxWidgets_DEFINITIONS)
        list(APPEND CMAKE_REQUIRED_DEFINITIONS "-D${definition}")
    endforeach ()
    list(REMOVE_DUPLICATES required_backends)
    foreach(backend IN LISTS required_backends)
        unset(ORCA_WX_SUPPORTS_${backend} CACHE)
        check_cxx_source_compiles("
            #include <wx/defs.h>
            #if !wxUSE_GLCANVAS
                #error wxGLCanvas is disabled
            #endif
            #if !defined(wxHAS_GLX) && !defined(wxHAS_EGL) && !wxCHECK_VERSION(3, 3, 2)
                #if defined(wxUSE_GLCANVAS_EGL) && wxUSE_GLCANVAS_EGL
                    #define wxHAS_EGL 1
                #else
                    #define wxHAS_GLX 1
                #endif
            #endif
            #ifndef wxHAS_${backend}
                #error Requested OpenGL backend unavailable
            #endif
            int main() { return 0; }
        " ORCA_WX_SUPPORTS_${backend})
        if (NOT ORCA_WX_SUPPORTS_${backend})
            message(FATAL_ERROR "wxGTK (${wxWidgets_CONFIG_EXECUTABLE}) cannot use the selected ${backend} GLEW. "
                "Rebuild wxWidgets with -DwxUSE_GLCANVAS_EGL=OFF and GLEW with -DGLEW_USE_EGL=OFF for GLX, "
                "or select matching EGL builds of both libraries. Check wxWidgets_CONFIG_EXECUTABLE and GLEW_ROOT.")
        endif ()
    endforeach ()
    cmake_pop_check_state()
endfunction()
