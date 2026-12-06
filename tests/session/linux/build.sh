#!/bin/sh
# Builds desk_input into OUT_DIR (needs wayland-scanner, wayland-client and xkbcommon).
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: build.sh OUT_DIR}
mkdir -p "$out"
for protocol in virtual-keyboard-unstable-v1 wlr-virtual-pointer-unstable-v1 fake-input; do
    wayland-scanner client-header "$here/$protocol.xml" "$out/$protocol-client-protocol.h"
    wayland-scanner private-code "$here/$protocol.xml" "$out/$protocol-protocol.c"
done
cc -O2 -Wall -o "$out/desk_input" -I"$out" "$here/desk_input.c" "$out/virtual-keyboard-unstable-v1-protocol.c" \
    "$out/wlr-virtual-pointer-unstable-v1-protocol.c" "$out/fake-input-protocol.c" $(pkg-config --cflags --libs wayland-client xkbcommon)
