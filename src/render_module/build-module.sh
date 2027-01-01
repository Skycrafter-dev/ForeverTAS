#!/usr/bin/env bash
# Builds ForeverTAS's In-game render module (this folder) against
# ForeverViewer's source at ForeverTAS's pinned commit, and stages it with the
# libraries it needs that a plain system does not have.
#
#   src/render_module/build-module.sh linux    -> $OUT/linux/forevertas-render-module.so + its libraries
#   src/render_module/build-module.sh windows  -> $OUT/windows/*.dll (MinGW-w64 cross build)
#
# Each also writes $OUT/<target>/licenses: the licenses of everything the
# module and its libraries include. A release (packaging/release/release.py)
# ships the files beside its executable and the licenses with its own; so does
# ForeverTAS's own build (cmake/RenderModule.cmake), which passes
# --system-libraries: the module then links the libraries of the system it is
# built on, instead of bundling them as a release does.
# Releases build Linux on the same system as the app (Ubuntu 22.04), so the
# module asks no newer system libraries than ForeverTAS itself.
#
# FFmpeg only decodes the stadium screens' Bink videos: both platforms build a
# Bink-only FFmpeg (LGPL) instead of taking the system's.
#
# Environment: FOREVERVIEWER_SOURCE_DIR (ForeverViewer's source, at the pinned
# commit), FVM_WORK (downloads, dependency prefixes, build trees; default
# ~/fvw-deps), OUT (default $FVM_WORK/out), JOBS, and a compiler launcher in
# FVM_LAUNCHER (ccache) if wanted.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
VIEWER=${FOREVERVIEWER_SOURCE_DIR:?set FOREVERVIEWER_SOURCE_DIR to the source of ForeverViewer}
TARGET=${1:?usage: build-module.sh linux|windows [--system-libraries]}
SYSTEM_LIBRARIES=OFF
[[ ${2:-} == --system-libraries ]] && SYSTEM_LIBRARIES=ON
WORK=${FVM_WORK:-$HOME/fvw-deps}
OUT=${OUT:-$WORK/out}
JOBS=${JOBS:-$(nproc)}
DOWNLOADS=$WORK/downloads
SOURCES=$WORK/sources-$TARGET
PREFIX=$WORK/prefix-$TARGET
BUILD=$WORK/build-$TARGET
TRIPLE=x86_64-w64-mingw32
LAUNCHER=()
if [[ -n ${FVM_LAUNCHER:-} ]]; then
    LAUNCHER=(-DCMAKE_C_COMPILER_LAUNCHER="$FVM_LAUNCHER"
              -DCMAKE_CXX_COMPILER_LAUNCHER="$FVM_LAUNCHER")
fi

say() { printf '\n== %s\n' "$*"; }
# What the dependencies and the module are built with: this script (their
# versions, options and patches) and the compiler. When that changes, the
# dependencies, their licenses and the module build start again, so nothing
# of an older build ends up in the module.
if [[ $TARGET == windows ]]; then compiler=$TRIPLE-gcc; else compiler=${CC:-cc}; fi
RECIPE=$({ cat "${BASH_SOURCE[0]}"; echo "$SYSTEM_LIBRARIES"; "$compiler" --version 2>&1 || true; } |
         sha256sum | cut -d' ' -f1)
if [[ $(cat "$PREFIX/.recipe" 2>/dev/null) != "$RECIPE" ]]; then
    rm -rf "${PREFIX:?}" "${SOURCES:?}" "${BUILD:?}"
    mkdir -p "$PREFIX"
    echo "$RECIPE" >"$PREFIX/.recipe"
fi
mkdir -p "$DOWNLOADS" "$SOURCES" "$PREFIX/.stamps"

fetch() {
    local file=$DOWNLOADS/$1
    if [[ ! -f $file ]] || ! echo "$3  $file" | sha256sum -c --quiet - 2>/dev/null; then
        curl -fL --retry 3 -o "$file.part" "$2"
        echo "$3  $file.part" | sha256sum -c --quiet -
        mv "$file.part" "$file"
    fi
}
unpack() {
    rm -rf "${SOURCES:?}/$2"
    case $1 in
        *.zip) python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' \
                   "$DOWNLOADS/$1" "$SOURCES" ;;
        # (--force-local: MSYS2 paths start with a drive letter, not a host)
        *) tar --force-local -xf "$DOWNLOADS/$1" -C "$SOURCES" ;;
    esac
}
built() { [[ -f $PREFIX/.stamps/$1 ]]; }
stamp() { touch "$PREFIX/.stamps/$1"; }
license() { install -Dm644 "$2" "$PREFIX/licenses/$1.txt"; }
# The licenses of what the module includes beyond the dependencies built here:
# the shader compiler's (vkd3d, SPIRV-Cross, SPIR-V headers, MojoShader), the
# Vulkan layer's (glslang, Vulkan Memory Allocator, Vulkan headers),
# meshoptimizer, code taken from DXVK and the debug overlay's DejaVu font.
module_licenses() {
    local licenses=$1/licenses compiler
    # (ForeverViewer's build is a subfolder of this one)
    mapfile -t compiler < <(find "$BUILD" -path "*/native-shader-compiler/*/source/COPYING" -type f)
    if [[ ${#compiler[@]} -ne 1 || ! -f ${compiler[0]} ]]; then
        echo "expected one vkd3d source in $BUILD, found ${#compiler[@]}" >&2
        exit 1
    fi
    mkdir -p "$licenses"
    cp "$PREFIX"/licenses/*.txt "$licenses/"
    install -m644 "$VIEWER/LICENSE" "$licenses/ForeverViewer.txt"
    install -m644 "$VIEWER/LICENSES/DXVK.txt" "$licenses/DXVK.txt"
    install -m644 "${compiler[0]}" "$licenses/vkd3d.txt"
    install -m644 "$BUILD/_deps/fv_spirv_cross-src/LICENSE" "$licenses/SPIRV-Cross.txt"
    install -m644 "$BUILD/_deps/fv_spirv_headers-src/LICENSE" "$licenses/SPIRV-Headers.txt"
    install -m644 "$BUILD/_deps/fv_mojoshader-src/LICENSE.txt" "$licenses/MojoShader.txt"
    install -m644 "$BUILD/_deps/fv_mojoshader_assembler-src/LICENSE.txt" \
        "$licenses/MojoShader-assembler.txt"
    install -m644 "$BUILD/_deps/fv_glslang-src/LICENSE.txt" "$licenses/glslang.txt"
    install -m644 "$BUILD/_deps/fv_vma-src/LICENSE.txt" "$licenses/VulkanMemoryAllocator.txt"
    cat "$BUILD/_deps/fv_vulkan_headers-src/LICENSE.md" \
        "$BUILD/_deps/fv_vulkan_headers-src/LICENSES/MIT.txt" >"$licenses/Vulkan-Headers.txt"
    install -m644 "$BUILD/_deps/fv_meshoptimizer-src/LICENSE.md" "$licenses/meshoptimizer.txt"
    install -m644 "$VIEWER/LICENSES/DejaVu.txt" "$licenses/DejaVu.txt"
}

FFMPEG_ARCHIVE=ffmpeg-7.1.2.tar.xz
FFMPEG_SHA=089bc60fb59d6aecc5d994ff530fd0dcb3ee39aa55867849a2bbc4e555f9c304
FFMPEG_BINK=(--disable-programs --disable-doc --disable-everything
             --disable-autodetect --disable-network --disable-x86asm
             --disable-avdevice --disable-avfilter --disable-swresample
             --enable-swscale --enable-demuxer=bink --enable-decoder=bink
             --enable-protocol=file)

# Video export: the SVT-AV1 encoder (BSD, built static; AV1 files, muxed by
# the module itself), the OpenH264 encoder (BSD, built static; H.264 files)
# and the minimp4 muxer (public domain, one header) instead of a
# video-capable FFmpeg.
SVTAV1_ARCHIVE=SVT-AV1-v3.1.2.tar.gz
SVTAV1_SHA=d0d73bfea42fdcc1222272bf2b0e2319e9df5574721298090c3d28315586ecb1
SVTAV1_OPTIONS=(-DBUILD_APPS=OFF -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=OFF
                -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON)
# $1: a command that configures, builds and installs a CMake source (its
# folder, then the options)
svt_av1_dependency() {
    if ! built svt-av1-3.1.2; then
        say "SVT-AV1 (encoder, static)"
        fetch $SVTAV1_ARCHIVE \
            https://gitlab.com/AOMediaCodec/SVT-AV1/-/archive/v3.1.2/$SVTAV1_ARCHIVE \
            $SVTAV1_SHA
        unpack $SVTAV1_ARCHIVE SVT-AV1-v3.1.2
        "$1" SVT-AV1-v3.1.2 "${SVTAV1_OPTIONS[@]}"
        license SVT-AV1 "$SOURCES/SVT-AV1-v3.1.2/LICENSE.md"
        license SVT-AV1-patents "$SOURCES/SVT-AV1-v3.1.2/PATENTS.md"
        stamp svt-av1-3.1.2
    fi
}
OPENH264_ARCHIVE=openh264-2.7.0.tar.gz
OPENH264_SHA=5178775c8b440073e70920e97d195efff721c0e56d0a78cc82c919e95d54924d
MINIMP4_COMMIT=2a3014a7753cfcba4442adeb469431967238fe6a
MINIMP4_SHA=9d122076cc23e5f4a7560ce4056c7d84484a8b8bf094d27c8f652f11fc725ce7
video_dependencies() {
    if ! built openh264-2.7.0; then
        say "OpenH264 (encoder, static)"
        fetch $OPENH264_ARCHIVE \
            https://github.com/cisco/openh264/archive/refs/tags/v2.7.0.tar.gz \
            $OPENH264_SHA
        unpack $OPENH264_ARCHIVE openh264-2.7.0
        make -C "$SOURCES/openh264-2.7.0" -j"$JOBS" PREFIX="$PREFIX" "$@" \
            install-static
        license OpenH264 "$SOURCES/openh264-2.7.0/LICENSE"
        stamp openh264-2.7.0
    fi
    if ! built minimp4-${MINIMP4_COMMIT:0:7}; then
        fetch minimp4-${MINIMP4_COMMIT:0:7}.h \
            https://raw.githubusercontent.com/lieff/minimp4/$MINIMP4_COMMIT/minimp4.h \
            $MINIMP4_SHA
        install -Dm644 "$DOWNLOADS/minimp4-${MINIMP4_COMMIT:0:7}.h" \
            "$PREFIX/include/minimp4.h"
        stamp minimp4-${MINIMP4_COMMIT:0:7}
    fi
}

linux_cmake_dependency() {
    local source=$1; shift
    cmake -S "$SOURCES/$source" -B "$SOURCES/$source/build-linux" -G Ninja \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib "${LAUNCHER[@]}" "$@"
    cmake --build "$SOURCES/$source/build-linux" --parallel "$JOBS"
    cmake --install "$SOURCES/$source/build-linux"
}

if [[ $TARGET == linux ]]; then
    video_dependencies OS=linux ARCH=x86_64 CFLAGS_OPT="-O3 -fPIC"
    svt_av1_dependency linux_cmake_dependency
    if ! built ffmpeg-7.1.2-bink-static; then
        say "FFmpeg (Bink only, static)"
        fetch $FFMPEG_ARCHIVE https://ffmpeg.org/releases/$FFMPEG_ARCHIVE $FFMPEG_SHA
        unpack $FFMPEG_ARCHIVE ffmpeg-7.1.2
        (cd "$SOURCES/ffmpeg-7.1.2" &&
            ./configure --prefix="$PREFIX" --enable-static --disable-shared \
                --enable-pic "${FFMPEG_BINK[@]}" &&
            make -j"$JOBS" && make install)
        license FFmpeg "$SOURCES/ffmpeg-7.1.2/COPYING.LGPLv2.1"
        stamp ffmpeg-7.1.2-bink-static
    fi
    say "Module"
    PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH} \
    cmake -S "$HERE" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DFOREVERVIEWER_SOURCE_DIR="$VIEWER" -DFTRM_RUNPATH_ORIGIN=$SYSTEM_LIBRARIES \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_PREFIX_PATH="$PREFIX" \
        "${LAUNCHER[@]}"
    cmake --build "$BUILD" --parallel "$JOBS" --target forevertas-render-module forevertas-render-module-probe forevertas-video-writer-check
    # (the probe beside the outputs, for checks; never shipped)
    mkdir -p "${FVM_WORK:-$BUILD}/probe/linux"
    cp "$BUILD/forevertas-render-module-probe" "$BUILD/forevertas-video-writer-check" \
        "${FVM_WORK:-$BUILD}/probe/linux/"
    rm -rf "$OUT/linux"
    mkdir -p "$OUT/linux"
    strip -o "$OUT/linux/forevertas-render-module.so" \
        "$BUILD/forevertas-render-module.so"
    # its shader compiler (vkd3d-shader, built by AuthoredShaders.cmake), which it loads by its soname
    vkd3d=($(find "$BUILD" -path "*native-shader-compiler*" -name "libvkd3d-shader.so.1" -type f -o \
              -path "*native-shader-compiler*" -name "libvkd3d-shader.so.1" -type l))
    if [[ ${#vkd3d[@]} -ne 1 ]]; then
        echo "expected one libvkd3d-shader.so.1 in $BUILD, found ${#vkd3d[@]}" >&2
        exit 1
    fi
    strip -o "$OUT/linux/libvkd3d-shader.so.1" "$(readlink -f "${vkd3d[0]}")"
    if readelf -d "$OUT/linux/forevertas-render-module.so" | grep -q 'libav'; then
        echo "the module still links the system FFmpeg" >&2
        exit 1
    fi
    # The system libraries it links that ForeverTAS's AppImage does not bring
    # (this system's, as the AppImage bundles its own); anything else it links
    # must be part of every system (the Vulkan loader comes with the driver)
    # or of the AppImage. The module has no window and no OpenGL of its own.
    module=$OUT/linux/forevertas-render-module.so
    if [[ $SYSTEM_LIBRARIES == ON ]]; then
        module_licenses "$OUT/linux"
        exit 0
    fi
    bundled=(libjpeg.so.8:libjpeg-turbo8)
    known=(libc.so.6 libm.so.6 libstdc++.so.6 libgcc_s.so.1 ld-linux-x86-64.so.2
           libvulkan.so.1 libcrypto.so.3 libz.so.1 libvkd3d-shader.so.1)
    for entry in "${bundled[@]}"; do
        library=${entry%%:*} package=${entry#*:}
        known+=("$library")
        path=$(ldd "$module" | awk -v name="$library" '$1 == name { print $3 }')
        if [[ ! -f $path ]]; then
            echo "the module does not find $library" >&2
            exit 1
        fi
        strip -o "$OUT/linux/$library" "$(readlink -f "$path")"
        license "$package" "/usr/share/doc/$package/copyright"
    done
    for needed in $(readelf -d "$module" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
        if [[ " ${known[*]} " != *" $needed "* ]]; then
            echo "the module links $needed, which the release does not bring: bundle it here" >&2
            exit 1
        fi
    done
    module_licenses "$OUT/linux"
    ls -la "$OUT/linux" "$OUT/linux/licenses"
    exit 0
fi

[[ $TARGET == windows ]] || { echo "unknown target: $TARGET" >&2; exit 2; }

# Debian and Ubuntu default MinGW to the win32 thread model, which has no
# std::thread; put the posix compilers first under the plain names.
if command -v $TRIPLE-g++-posix >/dev/null; then
    mkdir -p "$WORK/bin"
    ln -sf "$(command -v $TRIPLE-gcc-posix)" "$WORK/bin/$TRIPLE-gcc"
    ln -sf "$(command -v $TRIPLE-g++-posix)" "$WORK/bin/$TRIPLE-g++"
    export PATH=$WORK/bin:$PATH
fi
# MSYS2's MinGW-w64 (a build from source on Windows) names its compilers
# with the triple but its binutils without it
if [[ $(uname -o) == Msys ]]; then
    mkdir -p "$WORK/bin"
    for tool in ar ranlib windres strip nm objcopy objdump dlltool; do
        command -v $TRIPLE-$tool >/dev/null ||
            cp "$(command -v $tool)" "$WORK/bin/$TRIPLE-$tool.exe"
    done
    PATH=$(cygpath -u "$WORK")/bin:$PATH
    export PATH
fi
TOOLCHAIN=$WORK/mingw-w64-x86_64.cmake
cat >"$TOOLCHAIN" <<EOF
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER $TRIPLE-gcc)
set(CMAKE_CXX_COMPILER $TRIPLE-g++)
set(CMAKE_RC_COMPILER $TRIPLE-windres)
set(CMAKE_AR $TRIPLE-ar)
set(CMAKE_RANLIB $TRIPLE-ranlib)
set(CMAKE_FIND_ROOT_PATH "$PREFIX" "/usr/$TRIPLE")
set(CMAKE_PREFIX_PATH "$PREFIX")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(ENV{PKG_CONFIG_LIBDIR} "$PREFIX/lib/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
EOF
cmake_dependency() {
    local source=$1; shift
    cmake -S "$SOURCES/$source" -B "$SOURCES/$source/build-windows" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
        -DBUILD_SHARED_LIBS=OFF "$@"
    cmake --build "$SOURCES/$source/build-windows" --parallel "$JOBS"
    cmake --install "$SOURCES/$source/build-windows"
}

if ! built zlib-1.3.1; then
    say "zlib"
    fetch zlib-1.3.1.tar.gz \
        https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz \
        9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
    unpack zlib-1.3.1.tar.gz zlib-1.3.1
    make -C "$SOURCES/zlib-1.3.1" -f win32/Makefile.gcc -j"$JOBS" \
        PREFIX=$TRIPLE- libz.a
    install -Dm644 "$SOURCES/zlib-1.3.1/libz.a" "$PREFIX/lib/libz.a"
    install -Dm644 -t "$PREFIX/include" \
        "$SOURCES/zlib-1.3.1/zlib.h" "$SOURCES/zlib-1.3.1/zconf.h"
    license zlib "$SOURCES/zlib-1.3.1/LICENSE"
    stamp zlib-1.3.1
fi
if ! built openssl-3.5.4; then
    say "OpenSSL (libcrypto)"
    fetch openssl-3.5.4.tar.gz \
        https://github.com/openssl/openssl/releases/download/openssl-3.5.4/openssl-3.5.4.tar.gz \
        967311f84955316969bdb1d8d4b983718ef42338639c621ec4c34fddef355e99
    unpack openssl-3.5.4.tar.gz openssl-3.5.4
    (cd "$SOURCES/openssl-3.5.4" &&
        ./Configure mingw64 no-shared no-tests no-apps no-docs no-module \
            --cross-compile-prefix=$TRIPLE- --prefix="$PREFIX" --libdir=lib &&
        make -j"$JOBS" build_libs &&
        make install_dev)
    license OpenSSL "$SOURCES/openssl-3.5.4/LICENSE.txt"
    stamp openssl-3.5.4
fi
if ! built libjpeg-turbo-3.1.2; then
    say "libjpeg-turbo"
    fetch libjpeg-turbo-3.1.2.tar.gz \
        https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.1.2/libjpeg-turbo-3.1.2.tar.gz \
        8f0012234b464ce50890c490f18194f913a7b1f4e6a03d6644179fa0f867d0cf
    unpack libjpeg-turbo-3.1.2.tar.gz libjpeg-turbo-3.1.2
    cmake_dependency libjpeg-turbo-3.1.2 -DENABLE_SHARED=OFF \
        -DENABLE_STATIC=ON -DWITH_SIMD=OFF -DWITH_TURBOJPEG=OFF -DWITH_TOOLS=OFF
    license libjpeg-turbo "$SOURCES/libjpeg-turbo-3.1.2/LICENSE.md"
    stamp libjpeg-turbo-3.1.2
fi
if ! built glm-1.0.1; then
    say "GLM"
    fetch glm-1.0.1.tar.gz \
        https://github.com/g-truc/glm/archive/refs/tags/1.0.1.tar.gz \
        9f3174561fd26904b23f0db5e560971cbf9b3cbda0b280f04d5c379d03bf234c
    unpack glm-1.0.1.tar.gz glm-1.0.1
    rm -rf "$PREFIX/include/glm"
    cp -r "$SOURCES/glm-1.0.1/glm" "$PREFIX/include/glm"
    license GLM "$SOURCES/glm-1.0.1/copying.txt"
    stamp glm-1.0.1
fi
if ! built ffmpeg-7.1.2-bink-dlls; then
    # LGPL: it ships as DLLs beside the module, as it would be shared.
    say "FFmpeg (Bink only, DLLs)"
    fetch $FFMPEG_ARCHIVE https://ffmpeg.org/releases/$FFMPEG_ARCHIVE $FFMPEG_SHA
    unpack $FFMPEG_ARCHIVE ffmpeg-7.1.2
    (cd "$SOURCES/ffmpeg-7.1.2" &&
        ./configure --prefix="$PREFIX" --target-os=mingw32 --arch=x86_64 \
            --cross-prefix=$TRIPLE- --enable-cross-compile \
            --disable-static --enable-shared \
            --extra-ldflags=-static-libgcc \
            --extra-libs='-Wl,-Bstatic -lwinpthread -Wl,-Bdynamic' \
            --disable-pthreads --enable-w32threads "${FFMPEG_BINK[@]}" &&
        make -j"$JOBS" && make install)
    license FFmpeg "$SOURCES/ffmpeg-7.1.2/COPYING.LGPLv2.1"
    stamp ffmpeg-7.1.2-bink-dlls
fi

video_dependencies OS=mingw_nt ARCH=x86_64 CC=$TRIPLE-gcc CXX=$TRIPLE-g++ \
    AR=$TRIPLE-ar
svt_av1_dependency cmake_dependency

# ForeverViewer's shader compiler (vkd3d-shader). MSYS2's native CMake cannot
# run its Autotools configure, so on MSYS2 it is built here, from the sources,
# patch and options ForeverViewer's cmake/AuthoredShaders.cmake names, and
# handed to ForeverViewer as FOREVERVIEWER_VKD3D_PREBUILT.
VIEWER_OPTIONS=()
if [[ $(uname -o) == Msys ]]; then
    # (POSIX paths: make takes a drive letter's colon for a separator)
    VKD3D=$(cygpath -u "$BUILD")/native-shader-compiler/msys2
    if [[ ! -f $VKD3D/build/.libs/libvkd3d-shader-1.dll ]]; then
        say "vkd3d-shader (ForeverViewer's shader compiler)"
        # $1: the FetchContent or ExternalProject name -> "url sha256"
        viewer_archive() {
            python3 - "$VIEWER/cmake/AuthoredShaders.cmake" "$1" <<'PY'
import re, sys
text = open(sys.argv[1]).read()
found = re.search(r"\(" + re.escape(sys.argv[2]) + r"\s.*?\bURL\s+(\S+)\s+URL_HASH\s+SHA256=([0-9a-f]{64})",
                  text, re.S)
if not found:
    sys.exit("no URL for " + sys.argv[2] + " in " + sys.argv[1])
print(found.group(1), found.group(2))
PY
        }
        rm -rf "$VKD3D"
        for name in fv_spirv_headers fv_vulkan_headers fv_perl_json foreverviewer_vkd3d_build; do
            read -r url sha < <(viewer_archive $name)
            sha=${sha%$'\r'}  # (a Windows Python ends its lines with CR LF)
            fetch "$name-${sha:0:12}.tar" "$url" "$sha"
            mkdir -p "$VKD3D/$name"
            tar --force-local -xf "$DOWNLOADS/$name-${sha:0:12}.tar" -C "$VKD3D/$name" --strip-components=1
        done
        mv "$VKD3D/foreverviewer_vkd3d_build" "$VKD3D/source"
        (cd "$VKD3D/source" &&
            patch -p1 --batch --forward -i "$VIEWER/third_party/vkd3d/foreverviewer.patch")
        mkdir -p "$VKD3D/build"
        (cd "$VKD3D/build" &&
            CC=$TRIPLE-gcc CFLAGS="-O2 -g0 -fno-lto" LDFLAGS=-static-libgcc \
            SONAME_LIBVULKAN=vulkan-1.dll \
            CPPFLAGS="-I$VKD3D/fv_spirv_headers/include -I$VKD3D/fv_vulkan_headers/include" \
            PERL=perl PERL5LIB="$VKD3D/fv_perl_json/lib" WIDL=no CROSSCC32=no CROSSCC64=no \
            "$VKD3D/source/configure" --host="$($TRIPLE-gcc -dumpmachine)" --disable-demos \
                --disable-tests --disable-static --without-opengl --without-xcb --without-ncurses &&
            PERL5LIB="$VKD3D/fv_perl_json/lib" make -j1 include/private/vkd3d_version.h libvkd3d-shader.la)
    fi
    VIEWER_OPTIONS+=(-DFOREVERVIEWER_VKD3D_PREBUILT="$(cygpath -m "$VKD3D")"
        # MSYS2's GCC (14 or later) makes int-conversion an error; MojoShader's
        # Windows path passes NULL as a DWORD (the release image's GCC 13 warns)
        -DCMAKE_C_FLAGS=-Wno-error=int-conversion)
    # (a root of its own: the toolchain finds libraries under its roots only)
    echo "list(APPEND CMAKE_FIND_ROOT_PATH \"$(cygpath -m "$VKD3D")\")" >>"$TOOLCHAIN"
fi

say "Module"
cmake -S "$HERE" -B "$BUILD" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
    -DCMAKE_BUILD_TYPE=Release -DOPENSSL_USE_STATIC_LIBS=ON \
    -DFOREVERVIEWER_SOURCE_DIR="$VIEWER" "${VIEWER_OPTIONS[@]}" \
    "${LAUNCHER[@]}"
cmake --build "$BUILD" --parallel "$JOBS" --target forevertas-render-module forevertas-render-module-probe forevertas-video-writer-check
# (the probe beside the outputs, for checks; never shipped)
mkdir -p "${FVM_WORK:-$BUILD}/probe/windows"
cp "$BUILD/forevertas-render-module-probe.exe" "$BUILD/forevertas-video-writer-check.exe" \
    "${FVM_WORK:-$BUILD}/probe/windows/"
rm -rf "$OUT/windows"
mkdir -p "$OUT/windows"
$TRIPLE-strip -o "$OUT/windows/forevertas-render-module.dll" \
    "$BUILD/forevertas-render-module.dll"
for dll in $(find "$BUILD" -name '*.dll' ! -name 'forevertas-render-module.dll') \
        "$PREFIX"/bin/av*.dll "$PREFIX"/bin/sw*.dll; do
    $TRIPLE-strip -o "$OUT/windows/$(basename "$dll")" "$dll"
done
module_licenses "$OUT/windows"
ls -la "$OUT/windows" "$OUT/windows/licenses"
