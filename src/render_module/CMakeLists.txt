# ForeverTAS's In-game render mode: a shared library with a C interface
# (src/viewer/render_module_api.h) beside the executable, so a crash in the
# renderer stays out of the app's own code. It draws with ForeverViewer's
# public render API (include/foreverviewer/render.h, render_race.h) and links
# ForeverViewer's race library, built here from ForeverViewer's source at the
# commit ForeverTAS pins (FOREVERVIEWER_SOURCE_DIR).
#
# A project of its own: ForeverViewer carries its own copy of ForeverValidator,
# whose targets have the same names as the app's. ForeverTAS's build runs it
# through build-module.sh (cmake/RenderModule.cmake), and so do releases.
cmake_minimum_required(VERSION 3.21)
project(ForeverTASRenderModule LANGUAGES C CXX)

set(FOREVERVIEWER_SOURCE_DIR "" CACHE PATH "ForeverViewer's source, at ForeverTAS's pinned commit")
if(NOT EXISTS "${FOREVERVIEWER_SOURCE_DIR}/include/foreverviewer/render_race.h")
    message(FATAL_ERROR "FOREVERVIEWER_SOURCE_DIR (${FOREVERVIEWER_SOURCE_DIR}) is not ForeverViewer's source")
endif()
get_filename_component(FTRM_HOST_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
# Plain (non-release) builds also find the shader compiler beside the module
# once installed.
option(FTRM_RUNPATH_ORIGIN "Let the installed module find its libraries beside it" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ForeverViewer: its race library only (no app, window, examples or tests).
set(FOREVERVIEWER_BUILD_APP OFF CACHE BOOL "" FORCE)
set(FOREVERVIEWER_WITH_WINDOW OFF CACHE BOOL "" FORCE)
set(FOREVERVIEWER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FOREVERVIEWER_INSTALL OFF CACHE BOOL "" FORCE)
set(FOREVERVALIDATOR_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(FOREVERVALIDATOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FOREVERVALIDATOR_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(FOREVERVALIDATOR_ENABLE_CUDA OFF CACHE BOOL "" FORCE)
add_subdirectory("${FOREVERVIEWER_SOURCE_DIR}" foreverviewer EXCLUDE_FROM_ALL)

add_library(forevertas-render-module SHARED render_module.cpp video_writer.cpp)
set_target_properties(forevertas-render-module PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(forevertas-render-module PRIVATE
    "${FTRM_HOST_SOURCE_DIR}/viewer")
target_link_libraries(forevertas-render-module PRIVATE foreverviewer_race)
# A source build installs it beside its shader compiler: only that folder,
# no path of the build tree
if(FTRM_RUNPATH_ORIGIN AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_target_properties(forevertas-render-module PROPERTIES
        BUILD_WITH_INSTALL_RPATH ON
        INSTALL_RPATH "\$ORIGIN")
endif()
# Video export: SVT-AV1 encodes AV1 (static, BSD; the module writes its MP4),
# OpenH264 encodes H.264 (static, BSD), minimp4 muxes it (public domain).
find_path(FTRM_SVTAV1_INCLUDE_DIR EbSvtAv1Enc.h PATH_SUFFIXES svt-av1 REQUIRED)
find_library(FTRM_SVTAV1_LIBRARY NAMES libSvtAv1Enc.a SvtAv1Enc REQUIRED)
find_path(FTRM_OPENH264_INCLUDE_DIR wels/codec_api.h REQUIRED)
find_path(FTRM_MINIMP4_INCLUDE_DIR minimp4.h REQUIRED)
find_library(FTRM_OPENH264_LIBRARY NAMES libopenh264.a openh264 REQUIRED)
find_package(Threads REQUIRED)
target_include_directories(forevertas-render-module PRIVATE
    "${FTRM_SVTAV1_INCLUDE_DIR}" "${FTRM_OPENH264_INCLUDE_DIR}" "${FTRM_MINIMP4_INCLUDE_DIR}")
target_link_libraries(forevertas-render-module PRIVATE
    "${FTRM_SVTAV1_LIBRARY}" "${FTRM_OPENH264_LIBRARY}" Threads::Threads)
if(NOT WIN32)
    target_link_libraries(forevertas-render-module PRIVATE m)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The host links its own copy of the simulation code: keep this
    # library's symbols to itself, and bind its calls to its own code.
    target_link_options(forevertas-render-module PRIVATE
        -Wl,--exclude-libs,ALL -Wl,-Bsymbolic -Wl,--no-undefined
        -Wl,--as-needed)
elseif(MINGW)
    # No MinGW runtime DLLs next to an MSVC-built host.
    target_link_options(forevertas-render-module PRIVATE
        -static -static-libgcc -static-libstdc++)
endif()
forevervalidator_configure_target(forevertas-render-module)

# The video writer alone, on synthetic frames (no GPU): checks the encoders
# on a platform. Never shipped.
add_executable(forevertas-video-writer-check video_writer_check.cpp video_writer.cpp)
target_include_directories(forevertas-video-writer-check PRIVATE
    "${FTRM_SVTAV1_INCLUDE_DIR}" "${FTRM_OPENH264_INCLUDE_DIR}" "${FTRM_MINIMP4_INCLUDE_DIR}")
target_link_libraries(forevertas-video-writer-check PRIVATE
    "${FTRM_SVTAV1_LIBRARY}" "${FTRM_OPENH264_LIBRARY}" Threads::Threads)
if(NOT WIN32)
    target_link_libraries(forevertas-video-writer-check PRIVATE m)
endif()
if(MINGW)
    target_link_options(forevertas-video-writer-check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Loads the module through its C interface: draws frames into a headless
# OpenGL host (Linux, EGL), or exports a video.
add_executable(forevertas-render-module-probe render_module_probe.cpp)
target_include_directories(forevertas-render-module-probe PRIVATE
    "${FTRM_HOST_SOURCE_DIR}/viewer")
target_link_libraries(forevertas-render-module-probe PRIVATE ${CMAKE_DL_LIBS})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_library(FTRM_EGL_LIBRARY EGL REQUIRED)
    target_link_libraries(forevertas-render-module-probe PRIVATE "${FTRM_EGL_LIBRARY}")
endif()
if(MINGW)
    target_link_options(forevertas-render-module-probe PRIVATE
        -static -static-libgcc -static-libstdc++)
endif()
forevervalidator_configure_target(forevertas-render-module-probe)
