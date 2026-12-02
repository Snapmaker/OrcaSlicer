@REM ============================================================
@REM  gitlab_build_win.bat -- GitLab Internal Build Script (Windows)
@REM
@REM  All source code comes from GitLab. No GitHub dependency at build time.
@REM
@REM  GitLab repos:
@REM    1. snapmaker_orca/orca (main)             -- this repo
@REM    2. snapmaker_orca/snapmaker_orca_vendor   -- deps build system + DL_CACHE
@REM    3. snapmaker_orca/Orca-deps-wxWidgets     -- wxWidgets fork
@REM    4. snapmaker_orca/sentry-native           -- Sentry SDK (crashpad backend)
@REM
@REM  Directory layout (after script runs):
@REM    %ORCA_ROOT%/
@REM    |-- gitlab_build_win.bat
@REM    |-- gitlab_vendor/                -- cloned vendor repo
@REM    |   `-- gitlab_deps/
@REM    |       `-- build/                -- deps build output
@REM    |-- Orca-deps-wxWidgets/          -- cloned wxWidgets (source)
@REM    |-- sentry-native/                -- cloned sentry (source + crashpad)
@REM    |-- gitlab_build/                 -- slicer build output
@REM    |-- gitlab_deps_src/              -- xcopy from vendor/gitlab_deps_src
@REM    `-- deps_src/                     -- original repo version (untouched)
@REM
@REM  Usage:
@REM    gitlab_build_win.bat              -- build deps + slicer
@REM    gitlab_build_win.bat deps         -- build deps only
@REM    gitlab_build_win.bat slicer       -- build slicer only
@REM    gitlab_build_win.bat debug        -- debug build
@REM    gitlab_build_win.bat debuginfo    -- RelWithDebInfo build
@REM    gitlab_build_win.bat clean true   -- delete compiled deps and slicer build dirs first
@REM    gitlab_build_win.bat clean false  -- do not clean (same as omitting it)
@REM    CLEAN_BUILD=true|false            -- optional, default off
@REM
@REM  Environment variables (optional):
@REM    GITLAB_BASE_URL  -- GitLab host (default: gitlab.s.com)
@REM    GITLAB_GROUP     -- GitLab group (default: snapmaker_orca)
@REM ============================================================
@echo off
setlocal ENABLEDELAYEDEXPANSION

REM Ensure Windows-native Strawberry Perl is before msys Perl (required for OpenSSL)
if exist "C:\Strawberry\perl\bin\perl.exe" set "PATH=C:\Strawberry\perl\bin;%PATH%"

REM ============================================================
REM  1. Configure GitLab repository URLs
REM ============================================================
if not defined GITLAB_BASE_URL  set "GITLAB_BASE_URL=gitlab.s.com"
if not defined GITLAB_GROUP     set "GITLAB_GROUP=snapmaker_orca"

set "GITLAB_VENDOR=http://%GITLAB_BASE_URL%/%GITLAB_GROUP%/snapmaker_orca_vendor.git"
set "GITLAB_WXWIDGETS=git@%GITLAB_BASE_URL%:%GITLAB_GROUP%/Orca-deps-wxWidgets.git"
set "GITLAB_SENTRY=http://%GITLAB_BASE_URL%/%GITLAB_GROUP%/sentry-native.git"

REM Script location = orca main repo root
set "ORCA_ROOT=%CD%"

REM All GitLab repos are cloned into ORCA_ROOT
set "VENDOR_DIR=%ORCA_ROOT%\gitlab_vendor"
set "WXWIDGETS_DIR=%ORCA_ROOT%\Orca-deps-wxWidgets"
set "SENTRY_DIR=%ORCA_ROOT%\sentry-native"

REM Build directories
set "DEPS_DIR=%VENDOR_DIR%\gitlab_deps"

echo.
echo ============================================================
echo   GitLab Internal Build -- Snapmaker Orca
echo ============================================================
echo   ORCA_ROOT    : %ORCA_ROOT%
echo   VENDOR       : %VENDOR_DIR%
echo   WXWIDGETS    : %WXWIDGETS_DIR%
echo   SENTRY       : %SENTRY_DIR%
echo   DEPS DIR     : %DEPS_DIR%
echo ============================================================
echo.

REM ============================================================
REM  2. Clone / pull all GitLab sub-repositories
REM ============================================================
echo [1/6] Syncing sub-repositories...

REM --- gitlab_vendor ---
REM gitlab_vendor.ref is key=value. No file, or an empty commitid,
REM uses the tip of vendor main. branch=main with a commitid checks
REM out that commit on main. Unknown keys are ignored.
set "ORCA_ROOT_ENV=%ORCA_ROOT%"
del /q "%TEMP%\orca_vendor_pin.txt" 2>nul
powershell -NoProfile -Command "$b='main'; $c=''; $p=Join-Path $env:ORCA_ROOT_ENV 'gitlab_vendor.ref'; if (Test-Path -LiteralPath $p) { foreach ($raw in Get-Content -LiteralPath $p) { $line=$raw; $i=$line.IndexOf('#'); if ($i -ge 0) { $line=$line.Substring(0,$i) }; $line=$line.Trim(); if ($line -eq '') { continue }; $e=$line.IndexOf('='); if ($e -lt 1) { exit 4 }; $k=$line.Substring(0,$e).Trim(); $v=$line.Substring($e+1).Trim(); switch ($k) { 'branch' { $b=$v } 'commitid' { $c=$v } } } }; if ($b -notmatch '^[A-Za-z0-9._][A-Za-z0-9._/-]*$' -or $b.Contains('..') -or $b.Contains('//') -or $b.StartsWith('-') -or $b.StartsWith('.') -or $b.EndsWith('/')) { exit 2 }; if ($c -ne '' -and $c -notmatch '^[0-9a-fA-F]{7,40}$') { exit 3 }; $text='branch='+$b+[char]13+[char]10+'commitid='+$c+[char]13+[char]10; [System.IO.File]::WriteAllText((Join-Path $env:TEMP 'orca_vendor_pin.txt'), $text)"
if errorlevel 1 (
    echo   [ERROR] Invalid gitlab_vendor.ref. branch must be a branch name, commitid must be empty or a 7-40 hex hash.
    goto :restore_exit
)
set "VENDOR_REF=main"
set "VENDOR_COMMIT="
for /f "usebackq tokens=1,* delims==" %%A in ("%TEMP%\orca_vendor_pin.txt") do (
    if /I "%%A"=="branch" set "VENDOR_REF=%%B"
    if /I "%%A"=="commitid" set "VENDOR_COMMIT=%%B"
)
echo   vendor branch: !VENDOR_REF!
if "!VENDOR_COMMIT!"=="" (
    echo   vendor commitid: main tip
) else (
    echo   vendor commitid: !VENDOR_COMMIT!
)
if not exist "%VENDOR_DIR%\.git" (
    if exist "%VENDOR_DIR%\" rmdir /s /q "%VENDOR_DIR%"
    echo   vendor: cloning %GITLAB_VENDOR% ^(!VENDOR_REF!^) ...
    git clone -b "!VENDOR_REF!" "%GITLAB_VENDOR%" "%VENDOR_DIR%"
    if errorlevel 1 (
        echo   [ERROR] Failed to clone vendor repo
        goto :restore_exit
    )
)
call :pin_vendor_repo
if errorlevel 1 goto :restore_exit
if errorlevel 1 (
    echo   [ERROR] Failed to sync vendor repo
    goto :restore_exit
)

REM --- Orca-deps-wxWidgets ---
if exist "%WXWIDGETS_DIR%\.git" (
    echo   wxWidgets: pulling latest...
    pushd "%WXWIDGETS_DIR%"
    git pull --ff-only
    popd
) else (
    if exist "%WXWIDGETS_DIR%\" rmdir /s /q "%WXWIDGETS_DIR%"
    echo   wxWidgets: cloning %GITLAB_WXWIDGETS% ...
    git clone "%GITLAB_WXWIDGETS%" "%WXWIDGETS_DIR%"
)
if errorlevel 1 (
    echo   [ERROR] Failed to sync wxWidgets repo
    goto :restore_exit
)

REM --- sentry-native ---
if exist "%SENTRY_DIR%\.git" (
    echo   sentry: pulling latest...
    pushd "%SENTRY_DIR%"
    git pull --ff-only
    popd
) else (
    if exist "%SENTRY_DIR%\" rmdir /s /q "%SENTRY_DIR%"
    echo   sentry: cloning %GITLAB_SENTRY% ...
    git clone "%GITLAB_SENTRY%" "%SENTRY_DIR%"
)
if errorlevel 1 (
    echo   [ERROR] Failed to sync sentry repo
    goto :restore_exit
)

REM --- sentry-native submodule (crashpad) ---
echo   sentry: initializing submodule (crashpad)...
pushd "%SENTRY_DIR%"
git submodule update --init --recursive
if not errorlevel 1 goto :submodule_ok
echo   [ERROR] Sentry crashpad submodule init failed.
echo   The sentry-native mirror on GitLab must include all submodules.
echo   Run this on the GitLab mirror:
echo     git submodule update --init --recursive
echo   Then re-mirror to GitLab.
popd
goto :restore_exit
:submodule_ok
popd

echo   All repos synced successfully.
echo.

REM ============================================================
REM  3. Patch vendor cmake files to use local source dirs
REM     Instead of letting ExternalProject git-clone from GitHub,
REM     we point it to the already-cloned local repos.
REM ============================================================
echo [2/6] Patching cmake files for local sources...

REM Convert Windows paths to cmake-friendly forward slashes
set "WX_SOURCE_DIR=%WXWIDGETS_DIR:\=/%"
set "SENTRY_SOURCE_DIR=%SENTRY_DIR:\=/%"

REM Patch wxWidgets.cmake and Sentry.cmake via gitlab_patch_cmake.ps1
REM Replaces GIT_REPOSITORY (GitHub) -> SOURCE_DIR (local clone from GitLab)
powershell -NoProfile -ExecutionPolicy Bypass -File "%ORCA_ROOT%\gitlab_patch_cmake.ps1" "%DEPS_DIR%" "%WX_SOURCE_DIR%" "%SENTRY_SOURCE_DIR%"
if errorlevel 1 (
    echo   [ERROR] Failed to patch cmake files
    goto :restore_exit
)
echo.

REM ============================================================
REM  4. Prepare gitlab_deps_src from vendor
REM     The slicer build uses deps_src/ via add_subdirectory().
REM     We copy the vendor's version to gitlab_deps_src/ and
REM     pass -DDEPS_SRC_DIR=gitlab_deps_src to CMake.
REM     The original deps_src/ is NOT touched -- no swap, no restore.
REM ============================================================
echo [3/6] Preparing vendored library sources...

if exist "%VENDOR_DIR%\gitlab_deps_src\" (
    REM Remove stale copy from previous run
    if exist "%ORCA_ROOT%\gitlab_deps_src\" (
        echo   Removing stale gitlab_deps_src/...
        rmdir /s /q "%ORCA_ROOT%\gitlab_deps_src"
    )

    REM Copy vendor version to root as gitlab_deps_src/ (name matches vendor)
    echo   Copying vendor/gitlab_deps_src/ to gitlab_deps_src/...
    xcopy /E /I /Q "%VENDOR_DIR%\gitlab_deps_src" "%ORCA_ROOT%\gitlab_deps_src"
    if errorlevel 1 (
        echo   [ERROR] Failed to copy gitlab_deps_src from vendor
        goto :restore_exit
    )
) else (
    echo   [WARNING] Vendor repo has no gitlab_deps_src/, using original deps_src/
)

echo   deps_src ready.
echo.

REM ============================================================
REM  5. Verify local repos are usable
REM ============================================================
echo [4/6] Verifying local repos...

if exist "%WXWIDGETS_DIR%\CMakeLists.txt" (
    echo   wxWidgets: CMakeLists.txt found - OK
) else (
    echo   [ERROR] wxWidgets: CMakeLists.txt NOT found at %WXWIDGETS_DIR%
    goto :restore_exit
)

if exist "%SENTRY_DIR%\CMakeLists.txt" (
    echo   Sentry:   CMakeLists.txt found - OK
) else (
    echo   [ERROR] Sentry: CMakeLists.txt NOT found at %SENTRY_DIR%
    goto :restore_exit
)

if exist "%DEPS_DIR%\CMakeLists.txt" (
    echo   Deps:     CMakeLists.txt found - OK
) else (
    echo   [ERROR] Deps: CMakeLists.txt NOT found at %DEPS_DIR%
    goto :restore_exit
)

echo   All repos verified.
echo.

REM ============================================================
REM  6. Build
REM ============================================================
echo [5/6] Starting build...
echo.

REM Optional. Unset / false / 0 / no: do not clean. true / 1 / yes: clean.
REM A bare "clean" with no value does not clean.
set "DO_CLEAN=0"
call :set_clean_from_value "%CLEAN_BUILD%"
call :set_clean_from_pair "%~1" "%~2"
call :set_clean_from_pair "%~2" "%~3"
call :set_clean_from_pair "%~3" "%~4"
call :set_clean_from_token "%~1"
call :set_clean_from_token "%~2"
call :set_clean_from_token "%~3"
call :set_clean_from_token "%~4"
echo   CLEAN_BUILD  : %DO_CLEAN%
echo.

set "debug=OFF"
set "debuginfo=OFF"
if "%1"=="debug"      set "debug=ON"
if "%2"=="debug"      set "debug=ON"
if "%1"=="debuginfo"  set "debuginfo=ON"
if "%2"=="debuginfo"  set "debuginfo=ON"

if "%debug%"=="ON" (
    set "build_type=Debug"
    set "deps_build_dir=build-dbg"
    set "slicer_build_dir=gitlab_build-dbg"
) else (
    if "%debuginfo%"=="ON" (
        set "build_type=RelWithDebInfo"
        set "deps_build_dir=build-dbginfo"
        set "slicer_build_dir=gitlab_build-dbginfo"
    ) else (
        set "build_type=Release"
        set "deps_build_dir=build"
        set "slicer_build_dir=gitlab_build"
    )
)

echo   Build type: %build_type%
echo.

REM Signing (optional)
set "SIG_FLAG="
if defined ORCA_UPDATER_SIG_KEY set "SIG_FLAG=-DORCA_UPDATER_SIG_KEY=%ORCA_UPDATER_SIG_KEY%"

REM ============================================================
REM  Build dependencies (deps)
REM
REM  Runs cmake from:  %DEPS_DIR%/%deps_build_dir%/
REM  Reads cmake from: %DEPS_DIR%/CMakeLists.txt
REM
REM  wxWidgets and Sentry use SOURCE_DIR (patched above) so
REM  ExternalProject skips git-clone and builds from local repos.
REM
REM  Other 24 deps (Boost, OpenCV, etc.) use DL_CACHE for offline build.
REM  All deps install to: %DEPS% -> usr/local/
REM ============================================================
if "%1"=="slicer" goto :slicer

if "%DO_CLEAN%"=="1" (
    echo Cleaning compiled deps: %DEPS_DIR%\build*
    if exist "%DEPS_DIR%\build" rmdir /s /q "%DEPS_DIR%\build"
    if exist "%DEPS_DIR%\build-dbg" rmdir /s /q "%DEPS_DIR%\build-dbg"
    if exist "%DEPS_DIR%\build-dbginfo" rmdir /s /q "%DEPS_DIR%\build-dbginfo"
    echo.
)

echo [deps] Building dependencies...
echo   Source:  %DEPS_DIR%
echo   Build:   %DEPS_DIR%\%deps_build_dir%
echo.

pushd "%DEPS_DIR%"
if not exist "%deps_build_dir%" mkdir "%deps_build_dir%"
pushd "%deps_build_dir%"
set "DEPS=%CD%/OrcaSlicer_dep"

cmake ../ -G "Visual Studio 17 2022" -A x64 ^
    -DDESTDIR="%DEPS%" ^
    -DCMAKE_BUILD_TYPE=%build_type% ^
    -DDEP_DEBUG=%debug% ^
    -DORCA_INCLUDE_DEBUG_INFO=%debuginfo%

if errorlevel 1 (
    echo   [ERROR] CMake configure failed for deps
    popd & popd
    goto :restore_exit
)

cmake --build . --config %build_type% --target deps -- -m
if errorlevel 1 (
    echo   [ERROR] Deps build failed
    popd & popd
    goto :restore_exit
)
popd
popd

echo   Deps build complete.
echo.

if "%1"=="deps" goto :done

REM ============================================================
REM  Build slicer
REM
REM  Main CMakeLists.txt uses find_package() / find_library() to
REM  locate wxWidgets, Sentry, and all other deps via:
REM    CMAKE_PREFIX_PATH = %DEPS%/usr/local
REM
REM  gitlab_deps_src/ is used via -DDEPS_SRC_DIR=gitlab_deps_src
REM  (copied from vendor in step [3/6], original deps_src/ untouched).
REM ============================================================
:slicer
if "%DO_CLEAN%"=="1" (
    echo Cleaning slicer build: %ORCA_ROOT%\gitlab_build*
    if exist "%ORCA_ROOT%\gitlab_build" rmdir /s /q "%ORCA_ROOT%\gitlab_build"
    if exist "%ORCA_ROOT%\gitlab_build-dbg" rmdir /s /q "%ORCA_ROOT%\gitlab_build-dbg"
    if exist "%ORCA_ROOT%\gitlab_build-dbginfo" rmdir /s /q "%ORCA_ROOT%\gitlab_build-dbginfo"
    echo.
)

echo [slicer] Building Snapmaker Orca...
echo   Build:   %ORCA_ROOT%\%slicer_build_dir%
echo.

if "%1"=="slicer" (
    REM slicer-only mode: DEPS from prior deps build
    if not defined DEPS set "DEPS=%DEPS_DIR%\%deps_build_dir%\OrcaSlicer_dep"
)

REM Same Windows SDK contract as build_release_vs2022.bat:
REM   -DWIN10SDK_PATH="%WindowsSdkDir%Include\%WindowsSDKVersion%"
REM That script is launched from a VS developer prompt, so WindowsSdkDir and
REM WindowsSDKVersion are already set. This one starts from plain cmd. Load
REM vcvars, then pass a path that really contains the Printing3D header.
REM A trailing backslash would escape the closing quote and CMake would drop
REM HAS_WIN10SDK, which removes model repair from the package.
call :ensure_win10_sdk
if errorlevel 1 goto :restore_exit

pushd "%ORCA_ROOT%"
if not exist "%slicer_build_dir%" mkdir "%slicer_build_dir%"
pushd "%slicer_build_dir%"

echo Staging snapmaker_connect...
python "%ORCA_ROOT%\scripts\packaging\stage_connect_bundle.py" --lock "%ORCA_ROOT%\.github\connect-bundle.lock.json" --platform windows-x64 --resources-dir "%ORCA_ROOT%\resources"
if errorlevel 1 (
    echo   [ERROR] Failed to stage snapmaker_connect bundle
    popd & popd
    goto :restore_exit
)

cmake .. -G "Visual Studio 17 2022" -A x64 ^
    -DBBL_RELEASE_TO_PUBLIC=1 ^
    -DORCA_TOOLS=ON ^
    %SIG_FLAG% ^
    -DDEPS_SRC_DIR=gitlab_deps_src ^
    -DCMAKE_PREFIX_PATH="%DEPS%/usr/local" ^
    -DOPENSSL_ROOT_DIR="%DEPS%/usr/local" ^
    -DCMAKE_INSTALL_PREFIX="./Snapmaker_Orca" ^
    -DCMAKE_BUILD_TYPE=%build_type% ^
    -DWIN10SDK_PATH="%WIN10SDK_INCLUDE%"

if errorlevel 1 (
    echo   [ERROR] CMake configure failed for slicer
    popd & popd
    goto :restore_exit
)

cmake --build . --config %build_type% --target ALL_BUILD -- -m
if errorlevel 1 (
    echo   [ERROR] Slicer build failed
    popd & popd
    goto :restore_exit
)

popd
call scripts\run_gettext.bat
pushd "%slicer_build_dir%"
cmake --build . --target install --config %build_type%
popd
popd

echo   Slicer build complete.

REM ============================================================
REM  Done
REM ============================================================
:done
echo.
echo ============================================================
echo   Build completed successfully!
echo.
echo   Type:     %build_type%
echo   Deps:     %DEPS_DIR%\%deps_build_dir%
echo   Slicer:   %ORCA_ROOT%\%slicer_build_dir%
echo   Install:  %ORCA_ROOT%\%slicer_build_dir%\Snapmaker_Orca\
echo ============================================================
set "EC=0"
goto :restore_exit

REM ============================================================
REM  Restore and exit
REM
REM  Restore vendor cmake files so vendor repo stays clean.
REM  No need to restore deps_src -- the original was never touched.
REM ============================================================
:restore_exit
if not defined EC set "EC=1"

REM Restore vendor cmake files (undo SOURCE_DIR patches)
if exist "%VENDOR_DIR%\.git" (
    pushd "%VENDOR_DIR%"
    git checkout -- gitlab_deps/wxWidgets/wxWidgets.cmake 2>nul
    git checkout -- gitlab_deps/Sentry/Sentry.cmake 2>nul
    git checkout -- gitlab_deps/OpenVDB/OpenVDB.cmake 2>nul
    popd
)

exit /b %EC%

:ensure_win10_sdk
call :load_vcvars_for_sdk
if errorlevel 1 exit /b 1
set "WIN10SDK_INCLUDE="
if defined WindowsSdkDir if defined WindowsSDKVersion (
    call :accept_sdk_include "%WindowsSdkDir%Include\%WindowsSDKVersion%"
)
if defined WIN10SDK_INCLUDE goto :ensure_win10_sdk_ok

REM Windows 11 images often select a newer SDK that no longer has this header.
REM Use the newest installed SDK that still ships Printing3D, same feature the
REM GitHub Windows package compiles in.
set "SDK_INCLUDE_ROOT="
if defined WindowsSdkDir set "SDK_INCLUDE_ROOT=%WindowsSdkDir%Include"
if not exist "%SDK_INCLUDE_ROOT%\." set "SDK_INCLUDE_ROOT=%ProgramFiles(x86)%\Windows Kits\10\Include"
echo   Active SDK has no Printing3D header. Searching %SDK_INCLUDE_ROOT%
for /f "delims=" %%D in ('dir /b /ad /o:n "%SDK_INCLUDE_ROOT%" 2^>nul') do (
    if exist "%SDK_INCLUDE_ROOT%\%%D\winrt\windows.graphics.printing3d.h" set "WIN10SDK_INCLUDE=%SDK_INCLUDE_ROOT%\%%D"
)
if not defined WIN10SDK_INCLUDE (
    echo   [ERROR] winrt\windows.graphics.printing3d.h was not found under "%SDK_INCLUDE_ROOT%".
    echo   [ERROR] Refusing to configure without HAS_WIN10SDK. Model repair would be dropped.
    exit /b 1
)

:ensure_win10_sdk_ok
echo   WIN10SDK_PATH: [%WIN10SDK_INCLUDE%]
exit /b 0

:accept_sdk_include
set "CAND=%~1"
set "CAND_MARK=!CAND!."
if "!CAND_MARK:~-2!"=="\." set "CAND=!CAND:~0,-1!"
if exist "!CAND!\winrt\windows.graphics.printing3d.h" set "WIN10SDK_INCLUDE=!CAND!"
exit /b 0

:load_vcvars_for_sdk
if defined WindowsSdkDir if defined WindowsSDKVersion exit /b 0
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (
    echo   [WARN] vcvars64.bat was not found. Searching the default Windows SDK.
    exit /b 0
)
echo   Loading Visual Studio environment: !VCVARS!
REM vcvars breaks when delayed expansion is on. Keep its PATH inside this
REM setlocal so the Strawberry Perl entry at the front of PATH stays put.
setlocal DisableDelayedExpansion
call "%VCVARS%"
if errorlevel 1 (
    endlocal
    echo   [ERROR] vcvars64.bat failed
    exit /b 1
)
REM A trailing backslash would escape the closing quote. Park a dot, then drop it.
endlocal & set "WindowsSdkDir=%WindowsSdkDir%." & set "WindowsSDKVersion=%WindowsSDKVersion%."
set "WindowsSdkDir=%WindowsSdkDir:~0,-1%"
set "WindowsSDKVersion=%WindowsSDKVersion:~0,-1%"
exit /b 0

:pin_vendor_repo
pushd "%VENDOR_DIR%"
git fetch origin "!VENDOR_REF!"
if errorlevel 1 (
    popd
    echo   [ERROR] Failed to fetch vendor branch !VENDOR_REF!
    exit /b 1
)
for /f %%T in ('git rev-parse FETCH_HEAD') do set "VENDOR_TIP=%%T"

if "!VENDOR_COMMIT!"=="" goto :pin_checkout_tip

git cat-file -e "!VENDOR_COMMIT!" 2>nul
if errorlevel 1 goto :pin_try_deepen
git merge-base --is-ancestor "!VENDOR_COMMIT!" "!VENDOR_TIP!"
if not errorlevel 1 goto :pin_checkout_commit

:pin_try_deepen
REM A shallow clone can only verify ancestry inside its fetched window.
if not exist ".git\shallow" goto :pin_commit_missing
echo   vendor: deepening the shallow clone to verify !VENDOR_COMMIT!
git fetch --unshallow origin "!VENDOR_REF!"
if errorlevel 1 (
    popd
    echo   [ERROR] Failed to unshallow vendor repo
    exit /b 1
)
git cat-file -e "!VENDOR_COMMIT!" 2>nul
if errorlevel 1 goto :pin_commit_missing
git merge-base --is-ancestor "!VENDOR_COMMIT!" "!VENDOR_TIP!"
if errorlevel 1 goto :pin_commit_missing

:pin_checkout_commit
git checkout -f --detach "!VENDOR_COMMIT!"
if errorlevel 1 (
    popd
    echo   [ERROR] Failed to check out vendor commitid !VENDOR_COMMIT!
    exit /b 1
)
for /f %%H in ('git rev-parse HEAD') do set "VENDOR_COMMIT=%%H"
echo   vendor commitid on !VENDOR_REF!: !VENDOR_COMMIT!
set "PIN_ERR=0"
popd
exit /b !PIN_ERR!

:pin_checkout_tip
git checkout -f --detach "!VENDOR_TIP!"
set "PIN_ERR=!ERRORLEVEL!"
if !PIN_ERR! neq 0 (
    echo   [ERROR] Failed to check out vendor branch tip !VENDOR_REF!
)
popd
exit /b !PIN_ERR!

:pin_commit_missing
popd
echo   [ERROR] Vendor commitid !VENDOR_COMMIT! is not on branch !VENDOR_REF!
exit /b 1

:set_clean_from_value
if /I "%~1"=="1" set "DO_CLEAN=1"
if /I "%~1"=="true" set "DO_CLEAN=1"
if /I "%~1"=="yes" set "DO_CLEAN=1"
if /I "%~1"=="0" set "DO_CLEAN=0"
if /I "%~1"=="false" set "DO_CLEAN=0"
if /I "%~1"=="no" set "DO_CLEAN=0"
goto :eof

:set_clean_from_pair
if /I not "%~1"=="clean" goto :eof
call :set_clean_from_value "%~2"
goto :eof

:set_clean_from_token
set "TOK=%~1"
if /I "!TOK:~0,6!"=="clean=" call :set_clean_from_value "!TOK:~6!"
goto :eof
