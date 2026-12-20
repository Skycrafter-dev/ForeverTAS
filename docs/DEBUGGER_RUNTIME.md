# Debugger Runtime

The reference debugger discovers LLDB (and, on Linux and macOS, a terminal
bridge) on the machine running ForeverTAS. It does not use build-machine executable paths.

Precedence: `FOREVERTAS_DEBUG_LLDB` / `FOREVERTAS_DEBUG_TERMINAL` (not used on Windows), the paths in
**Debugger tools**, bundled `debugger/`, adjacent executables, bundled `bin/`,
then `PATH`. A nonempty explicit path that is invalid is an error, not a request
to silently choose another tool. Empty paths select automatic discovery.

- Linux: LLVM LLDB with Python support and the util-linux `script` executable.
- macOS: LLDB with Python support and the BSD `script` executable.
- Windows: LLVM LLDB with Python support; no terminal bridge. LLDB runs on
  pipes: a small Python loop inside LLDB reads each command, runs it
  synchronously and writes its output and the next `(lldb) ` prompt at once
  (LLDB's own console output on a pipe is buffered and out of order). The
  worker's `.pdb` ships beside it; LLDB reads it at each start (about 45 s for
  the whole engine) before the first stop.

The matching `forevertas-simulation-debug-worker` must remain in the application
directory or its `bin/` directory. A background, time-limited capability probe
checks that LLDB can execute Python (through the terminal bridge on Linux and macOS). **Recheck**
refreshes runtime availability without discarding edited source or breakpoints.
Actual startup also has a prompt timeout and reports terminal failures.

On Linux and macOS the bridge carries Ctrl-C to interrupt a running engine; on
Windows the app breaks into the debugged process (`DebugBreakProcess`), as
LLDB's own Ctrl-C does there. Package/OS permissions can still prevent an
inferior process from launching even after a successful capability probe.

## Watches

The Watches tab pins up to 32 variable paths with stable IDs across app sessions.
Examples: `controls.steering`, `this->member`, and `array[0].value`.
Calls, assignments, arithmetic, and arbitrary C++ expressions are rejected.
LLDB's `frame variable` command reads debug information and memory directly,
with dynamic target execution and custom formatting disabled. Watches do not
use the expression/JIT path used for intentional source edits.

Values are refreshed in a stopped source frame and cleared on resume, step,
and stop. Out-of-scope or unreadable paths remain pinned, without displaying an
old value as current. Runtime values are not persisted.

References: [LLDB command-line options](https://lldb.llvm.org/man/lldb.html),
[LLDB Python API](https://lldb.llvm.org/python_api.html).
