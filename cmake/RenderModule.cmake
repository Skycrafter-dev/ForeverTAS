# The In-game render mode: src/render_module, a library beside the app that
# draws with ForeverViewer's renderer. It is built from ForeverViewer's public
# source at the commit pinned below (FetchContent, as ForeverValidator), by
# the same script releases use (src/render_module/build-module.sh), and
# installed beside the app with the licenses of what it includes.
# packaging/release/release.py reads this pin too: releases ship the module
# of this commit.
#
# The module builds with GCC or Clang (on Windows: MSYS2's MinGW-w64, found in
# FOREVERTAS_MSYS2_ROOT, C:/msys64 by default) and needs, besides the app's:
# Vulkan headers, libjpeg, OpenSSL, zlib, GLM, EGL, Python 3, nasm, bison,
# flex, make and curl. It downloads and builds its video encoders (OpenH264,
# SVT-AV1, minimp4) and a Bink-only FFmpeg on the first build.
option(FOREVERTAS_BUILD_RENDER_MODULE
    "Build the In-game render mode (fetches ForeverViewer at its pinned commit)" ON)
if(NOT FOREVERTAS_BUILD_RENDER_MODULE)
    return()
endif()

set(FOREVERTAS_VIEWER_REPOSITORY "https://github.com/Skycrafter-dev/ForeverViewer.git"
    CACHE STRING "Where ForeverViewer's pinned commit is fetched from")
include(FetchContent)
FetchContent_Declare(
    ForeverViewer
    GIT_REPOSITORY ${FOREVERTAS_VIEWER_REPOSITORY}
    GIT_TAG 185d16a73bcee7437487478f286ceb9a46acca45
    GIT_SHALLOW FALSE
    # its source only: src/render_module builds what the module needs of it
    SOURCE_SUBDIR no-project-here)
FetchContent_MakeAvailable(ForeverViewer)

if(WIN32)
    # MSYS2's bash and MinGW-w64 compilers (not the system's WSL bash)
    set(FOREVERTAS_MSYS2_ROOT "C:/msys64" CACHE PATH "MSYS2, for the In-game render module's MinGW-w64 build")
    find_program(FOREVERTAS_BASH bash PATHS "${FOREVERTAS_MSYS2_ROOT}/usr/bin" NO_DEFAULT_PATH)
    find_program(FOREVERTAS_MINGW_CXX NAMES x86_64-w64-mingw32-g++ g++
        PATHS "${FOREVERTAS_MSYS2_ROOT}/mingw64/bin" NO_DEFAULT_PATH)
    if(NOT FOREVERTAS_BASH OR NOT FOREVERTAS_MINGW_CXX)
        message(FATAL_ERROR "The In-game render module builds with MSYS2's MinGW-w64 toolchain, not found "
            "in ${FOREVERTAS_MSYS2_ROOT}. Either install MSYS2 (https://www.msys2.org) and in its shell run "
            "'pacman -S --needed make nasm python perl patch diffutils bison flex "
            "mingw-w64-x86_64-toolchain mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja "
            "mingw-w64-x86_64-vulkan-headers' (another MSYS2 folder: "
            "-DFOREVERTAS_MSYS2_ROOT=...), or build without the In-game mode: "
            "-DFOREVERTAS_BUILD_RENDER_MODULE=OFF")
    endif()
    # a login shell of MSYS2's MinGW-w64 environment, in the build folder
    set(forevertas_render_shell ${CMAKE_COMMAND} -E env MSYSTEM=MINGW64 CHERE_INVOKING=1
        "${FOREVERTAS_BASH}" -l)
else()
    find_program(FOREVERTAS_BASH bash)
    if(NOT FOREVERTAS_BASH)
        message(FATAL_ERROR "The In-game render module builds with bash; install it, or build without "
            "the In-game mode: -DFOREVERTAS_BUILD_RENDER_MODULE=OFF")
    endif()
    set(forevertas_render_shell "${FOREVERTAS_BASH}")
endif()
if(WIN32)
    set(forevertas_render_target windows)
    set(forevertas_render_options "")
    set(forevertas_render_file forevertas-render-module.dll)
    set(forevertas_render_destination "${forevertas_runtime_destination}")
else()
    set(forevertas_render_target linux)
    # the libraries of this system, not bundled as a release does
    set(forevertas_render_options --system-libraries)
    set(forevertas_render_file forevertas-render-module.so)
    # the app looks for it beside itself, then in ../lib
    set(forevertas_render_destination lib)
endif()
set(forevertas_render_work "${CMAKE_BINARY_DIR}/render-module")
set(forevertas_render_out "${forevertas_render_work}/out/${forevertas_render_target}")
if(DEFINED ENV{CMAKE_BUILD_PARALLEL_LEVEL})
    set(forevertas_render_jobs "$ENV{CMAKE_BUILD_PARALLEL_LEVEL}")
else()
    include(ProcessorCount)
    ProcessorCount(forevertas_render_jobs)
endif()

include(ExternalProject)
ExternalProject_Add(forevertas_render_module
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/render_module"
    BINARY_DIR "${forevertas_render_work}"
    DOWNLOAD_COMMAND ""
    CONFIGURE_COMMAND ""
    BUILD_COMMAND ${CMAKE_COMMAND} -E env
        "FOREVERVIEWER_SOURCE_DIR=${foreverviewer_SOURCE_DIR}"
        "FVM_WORK=${forevertas_render_work}" "OUT=${forevertas_render_work}/out"
        "JOBS=${forevertas_render_jobs}" "FVM_LAUNCHER=${CMAKE_CXX_COMPILER_LAUNCHER}"
        ${forevertas_render_shell} "<SOURCE_DIR>/build-module.sh"
        ${forevertas_render_target} ${forevertas_render_options}
    # the script builds what changed only
    BUILD_ALWAYS ON
    BUILD_BYPRODUCTS "${forevertas_render_out}/${forevertas_render_file}"
    INSTALL_COMMAND ""
    USES_TERMINAL_BUILD ON)
# beside the app in the build tree too, where it looks for it
ExternalProject_Add_Step(forevertas_render_module beside_app
    COMMAND ${CMAKE_COMMAND} "-DFROM=${forevertas_render_out}" "-DTO=${CMAKE_CURRENT_BINARY_DIR}/bin"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CopyRenderModule.cmake"
    DEPENDEES build
    ALWAYS ON)

install(DIRECTORY "${forevertas_render_out}/"
    DESTINATION "${forevertas_render_destination}"
    USE_SOURCE_PERMISSIONS
    PATTERN licenses EXCLUDE)
install(DIRECTORY "${forevertas_render_out}/licenses/"
    DESTINATION "${forevertas_license_destination}/render-module")

# The app finds and loads the module it was built with (no graphics card needed)
if(BUILD_TESTING)
    add_test(NAME forevertas-render-module-loads
        COMMAND ${CMAKE_COMMAND} -E env --unset=FOREVERTAS_RENDER_MODULE
            "$<TARGET_FILE:forevertas>" --check-render-module)
    set_tests_properties(forevertas-render-module-loads PROPERTIES
        PASS_REGULAR_EXPRESSION "render module: In-game, API [0-9]+, video export")
endif()
