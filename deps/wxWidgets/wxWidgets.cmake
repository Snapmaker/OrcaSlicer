set(_wx_toolkit "")
set(_wx_private_font "-DwxUSE_PRIVATE_FONTS=1")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_gtk_ver 2)

    if (DEP_WX_GTK3)
        set(_gtk_ver 3)
    endif ()

    set(_wx_toolkit "-DwxBUILD_TOOLKIT=gtk${_gtk_ver}")
endif()

if (MSVC)
    set(_wx_edge "-DwxUSE_WEBVIEW_EDGE=ON")
else ()
    set(_wx_edge "-DwxUSE_WEBVIEW_EDGE=OFF")
endif ()

# Note: The flatpak build builds wxwidgets separately due to CI size constraints.
# ANY CHANGES MADE IN HERE MUST ALSO BE REFLECTED IN `scripts/flatpak/io.github.Snapmaker.Snapmaker_Orca.yml`.
# ** THIS INCLUDES BUILD ARGS. **
# ...if you can find a way around this size limitation, be my guest.

set(DEP_WXWIDGETS_SOURCE_DIR "" CACHE PATH "Optional local wxWidgets source directory (skips GitHub git clone when set)")
if (DEP_WXWIDGETS_SOURCE_DIR)
    set(_wx_source_args SOURCE_DIR "${DEP_WXWIDGETS_SOURCE_DIR}")
else ()
    set(_wx_source_args
        GIT_REPOSITORY "https://github.com/SoftFever/Orca-deps-wxWidgets"
        GIT_SHALLOW ON
    )
endif ()

set(_wx_patch_args "")
if (APPLE)
    set(_wx_patch_args
        PATCH_COMMAND ${CMAKE_COMMAND}
            "-DWX_SOURCE_DIR:PATH=<SOURCE_DIR>"
            "-DGIT_EXECUTABLE:FILEPATH=${GIT_EXECUTABLE}"
            -P "${CMAKE_CURRENT_LIST_DIR}/apply_macos_startup_patch.cmake"
    )
endif ()

Snapmaker_Orca_add_cmake_project(
    wxWidgets
    ${_wx_source_args}
    ${_wx_patch_args}
    DEPENDS ${PNG_PKG} ${ZLIB_PKG} ${EXPAT_PKG} ${JPEG_PKG}
    CMAKE_ARGS
        -DwxBUILD_PRECOMP=ON
        ${_wx_toolkit}
        "-DCMAKE_DEBUG_POSTFIX:STRING="
        -DwxBUILD_DEBUG_LEVEL=0
        -DwxBUILD_SAMPLES=OFF
        -DwxBUILD_SHARED=OFF
        -DwxUSE_MEDIACTRL=ON
        -DwxUSE_DETECT_SM=OFF
        -DwxUSE_UNICODE=ON
        ${_wx_private_font}
        -DwxUSE_OPENGL=ON
        # GLX, not EGL. wxGLCanvasEGL takes the first eglChooseConfig() match without checking it against
        # the X visual of its GTK window; NVIDIA's EGL then refuses the window surface (EGL_BAD_CONFIG)
        # and the 3D canvas stays blank without any error. Keep deps/GLEW on GLX too.
        -DwxUSE_GLCANVAS_EGL=OFF
        -DwxUSE_WEBREQUEST=ON
        -DwxUSE_WEBVIEW=ON
        ${_wx_edge}
        -DwxUSE_WEBVIEW_IE=OFF
        -DwxUSE_REGEX=builtin
        -DwxUSE_LIBXPM=builtin
        -DwxUSE_LIBSDL=OFF
        -DwxUSE_XTEST=OFF
        -DwxUSE_STC=OFF
        -DwxUSE_AUI=ON
        -DwxUSE_LIBPNG=sys
        -DwxUSE_ZLIB=sys
        -DwxUSE_LIBJPEG=sys
        -DwxUSE_LIBTIFF=OFF
        -DwxUSE_NANOSVG=OFF
        -DwxUSE_EXPAT=sys
)

if (APPLE)
    ExternalProject_Add_StepDependencies(dep_wxWidgets patch
        "${CMAKE_CURRENT_LIST_DIR}/apply_macos_startup_patch.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/0001-macos-startup-wakeup.patch"
    )
endif ()

if (MSVC)
    add_debug_dep(dep_wxWidgets)
endif ()
