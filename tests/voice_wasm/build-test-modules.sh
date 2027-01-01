#!/bin/sh
# Rebuilds the voice host test modules (tests/data/voice_wasm/*.wasm) from test_module.c.
# Needs clang with the wasm32 target and wasm-ld (e.g. clang 21). The .wasm files are committed,
# so the app build and the tests do not need this toolchain.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out="$here/../data/voice_wasm"
mkdir -p "$out"
CC=${CC:-clang-21}
build() {  # name, extra flags...
    name=$1; shift
    "$CC" --target=wasm32 -O2 -nostdlib -fno-builtin -ffp-contract=off -Wall -Werror \
        -Wl,--no-entry -Wl,-z,stack-size=65536 "$@" "$here/test_module.c" -o "$out/$name.wasm"
}
MAX=-Wl,--max-memory=33554432
build good $MAX
build interface2 $MAX -DVARIANT_INTERFACE2
build init_refuses $MAX -DVARIANT_INIT_REFUSES
build initialize $MAX -DVARIANT_INITIALIZE
build stateful $MAX -DVARIANT_STATEFUL
build selftest_fails $MAX -DVARIANT_SELFTEST_FAILS
build selftest_optional $MAX -DVARIANT_SELFTEST_OPTIONAL
build selftest_invalid $MAX -DVARIANT_SELFTEST_INVALID
build requires_missing $MAX -DVARIANT_REQUIRES_MISSING
build import $MAX -DVARIANT_IMPORT -Wl,--allow-undefined
build bad_signature $MAX -DVARIANT_BAD_SIGNATURE
build no_selftest $MAX -DVARIANT_NO_SELFTEST
build traps_on_start $MAX -DVARIANT_TRAPS_ON_START
build app_good $MAX -DVARIANT_APP
build app_invalid $MAX -DVARIANT_APP_INVALID
build many_steps $MAX -DVARIANT_MANY_STEPS
build app_many_steps $MAX -DVARIANT_APP -DVARIANT_MANY_STEPS
build no_max
build big_max -Wl,--max-memory=67108864
