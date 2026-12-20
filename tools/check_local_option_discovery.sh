#!/usr/bin/env bash
# Standalone compile/test; never rebuilds or launches ForeverTAS itself.
set -euo pipefail
if [ "$#" -ne 4 ]; then
    echo "Usage: $0 PINNED_APP_BUILD QT_ROOT VALIDATOR_SOURCE SCRATCH_OUTPUT" >&2
    exit 2
fi
model_root="$(cd "$(dirname "$0")/.." && pwd)"
app_build="$(cd "$1" && pwd)"
qt="$(cd "$2" && pwd)"
val="$(cd "$3" && pwd)"
umask 077
mkdir -p "$4"
out="$(cd "$4" && pwd)"
if [ "$out" = "$app_build" ] || [ "$out" = "$model_root" ]; then
    echo "Use a separate scratch output directory." >&2
    exit 2
fi
cpu="${OPTION_TEST_CPU:-2}"
cxx() { taskset -c "$cpu" nice -n 18 "${CXX:-c++}" "$@"; }
qtinc=(-I"$qt/include" -I"$qt/include/QtCore" -I"$qt/include/QtGui" -I"$qt/include/QtQml" -I"$qt/include/QtQuick")
flags=(-std=c++17 -O2 -Wall -Wextra -DQT_CORE_LIB -DQT_NO_DEBUG -I"$model_root/src" -I"$val/include" "${qtinc[@]}")
cxx "${flags[@]}" -c "$model_root/src/app/local_option_discovery_tab.cpp" -o "$out/local_option_discovery_tab.o"
taskset -c "$cpu" nice -n 18 "$qt/libexec/moc" -I"$model_root/src" "$model_root/src/app/setup_store.h" -o "$out/moc_setup_store.cpp"
cxx "${flags[@]}" "$model_root/src/app/local_option_discovery.cpp" "$model_root/tests/local_option_discovery_tests.cpp" \
    "$model_root/src/app/search_configuration_model.cpp" "$model_root/src/app/setup_store.cpp" "$out/moc_setup_store.cpp" \
    "$app_build/libforevertas_core.a" \
    "$app_build/_deps/forevervalidator-build/libforevervalidator_native.a" \
    "$app_build/_deps/forevervalidator-build/libforevervalidator_core.a" \
    -L"$qt/lib" -Wl,-rpath,"$qt/lib" -lQt6Core -lcrypto -lz -pthread -o "$out/local_option_discovery_tests"
taskset -c "$cpu" nice -n 18 "$out/local_option_discovery_tests"
