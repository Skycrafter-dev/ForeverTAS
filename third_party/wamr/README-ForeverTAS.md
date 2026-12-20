# WebAssembly Micro Runtime in ForeverTAS

WAMR 2.4.6 (tag WAMR-2.4.6, commit 0fa421193212b3fb45c7f59ec53662cc2851fcc7) from
https://github.com/bytecodealliance/wasm-micro-runtime, Apache License 2.0 with
LLVM exception (LICENSE, ATTRIBUTIONS.md).

Only what the voice module host needs is kept: the fast interpreter, the
loader, the runtime, the memory allocator and the Linux and Windows platform
layers (sources compiled by cmake/Wamr.cmake, plus the headers they include).
No AOT, JIT, WASI, libc, threads or SIMD.

Changes:
- core/iwasm/interpreter/wasm_interp_fast.c: when a call returns or traps, the
  instructions it had left are stored back into the execution environment, so
  the host can report the fuel a call used (FOREVERTAS-PATCH.diff).
- forevertas_fuel.c (new): reads that value.

To update: copy the same files from the new release, re-apply
FOREVERTAS-PATCH.diff, run the forevertas-voice-wasm-host test on Linux and
Windows, and update the pinned fuel in tests/voice_wasm_host_tests.cpp only if
the new interpreter counts differently (it is part of the host version string
in src/app/voice_wasm_host.cpp).
