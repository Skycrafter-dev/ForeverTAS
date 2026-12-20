# WebAssembly Micro Runtime (third_party/wamr, see third_party/wamr/README-ForeverTAS.md):
# the fast interpreter only, for the voice module host (src/app/voice_wasm_host.*).
enable_language(C)
find_package(Threads REQUIRED)
set(_wamr "${CMAKE_CURRENT_LIST_DIR}/../third_party/wamr/core")
set(_wamr_sources
    iwasm/common/wasm_application.c iwasm/common/wasm_blocking_op.c iwasm/common/wasm_c_api.c iwasm/common/wasm_exec_env.c
    iwasm/common/wasm_loader_common.c iwasm/common/wasm_memory.c iwasm/common/wasm_native.c
    iwasm/common/wasm_runtime_common.c iwasm/common/wasm_shared_memory.c iwasm/common/arch/invokeNative_general.c
    iwasm/interpreter/wasm_interp_fast.c iwasm/interpreter/wasm_loader.c iwasm/interpreter/wasm_runtime.c
    shared/mem-alloc/mem_alloc.c shared/mem-alloc/ems/ems_alloc.c shared/mem-alloc/ems/ems_gc.c
    shared/mem-alloc/ems/ems_hmu.c shared/mem-alloc/ems/ems_kfc.c
    shared/utils/bh_assert.c shared/utils/bh_bitmap.c shared/utils/bh_common.c shared/utils/bh_hashmap.c
    shared/utils/bh_leb128.c shared/utils/bh_list.c shared/utils/bh_log.c shared/utils/bh_queue.c
    shared/utils/bh_vector.c shared/utils/runtime_timer.c)
if(WIN32)
    set(_wamr_platform windows)
    list(APPEND _wamr_sources
        shared/platform/windows/platform_init.c shared/platform/windows/win_atomic.cpp
        shared/platform/common/memory/mremap.c
        shared/platform/windows/win_clock.c shared/platform/windows/win_malloc.c
        shared/platform/windows/win_memmap.c shared/platform/windows/win_socket.c
        shared/platform/windows/win_thread.c shared/platform/windows/win_time.c shared/platform/windows/win_util.c)
else()
    set(_wamr_platform linux)
    list(APPEND _wamr_sources
        shared/platform/linux/platform_init.c shared/platform/common/posix/posix_blocking_op.c
        shared/platform/common/posix/posix_malloc.c shared/platform/common/posix/posix_memmap.c
        shared/platform/common/posix/posix_sleep.c shared/platform/common/posix/posix_thread.c
        shared/platform/common/posix/posix_time.c)
endif()
list(TRANSFORM _wamr_sources PREPEND "${_wamr}/")
# forevertas_fuel.c: reads the fuel left after a call (FOREVERTAS-PATCH.diff).
add_library(forevertas_wamr STATIC ${_wamr_sources} "${_wamr}/../forevertas_fuel.c")
target_include_directories(forevertas_wamr
    PUBLIC "${_wamr}/iwasm/include"
    PRIVATE "${_wamr}" "${_wamr}/iwasm/common" "${_wamr}/iwasm/interpreter" "${_wamr}/shared/mem-alloc"
            "${_wamr}/shared/utils" "${_wamr}/shared/utils/uncommon"
            "${_wamr}/shared/platform/${_wamr_platform}" "${_wamr}/shared/platform/include")
# Same configuration on every platform, so a module costs the same fuel everywhere:
# fast interpreter with computed-goto dispatch, no AOT/JIT/WASI/libc/threads/SIMD/reference types,
# software bounds checks (no guard pages, no signal or exception handlers), per-call instruction limit.
# Linked statically: no dllimport/dllexport (Windows) and no exported symbols (Linux).
target_compile_definitions(forevertas_wamr PUBLIC WASM_RUNTIME_API_EXTERN= PRIVATE WASM_API_EXTERN=)
target_compile_definitions(forevertas_wamr PRIVATE
    BUILD_TARGET_X86_64 BH_MALLOC=wasm_runtime_malloc BH_FREE=wasm_runtime_free
    WASM_ENABLE_INTERP=1 WASM_ENABLE_FAST_INTERP=1 WASM_ENABLE_LABELS_AS_VALUES=1 WASM_ENABLE_AOT=0 WASM_ENABLE_JIT=0
    WASM_ENABLE_FAST_JIT=0 WASM_ENABLE_LIBC_BUILTIN=0 WASM_ENABLE_LIBC_WASI=0 WASM_ENABLE_MULTI_MODULE=0
    WASM_ENABLE_SHARED_MEMORY=0 WASM_ENABLE_THREAD_MGR=0 WASM_ENABLE_LIB_PTHREAD=0 WASM_ENABLE_SIMD=0
    WASM_ENABLE_REF_TYPES=0 WASM_ENABLE_GC=0 WASM_ENABLE_EXCE_HANDLING=0 WASM_ENABLE_BULK_MEMORY=1
    WASM_ENABLE_EXTENDED_CONST_EXPR=0 WASM_ENABLE_MINI_LOADER=0 WASM_ENABLE_QUICK_AOT_ENTRY=0
    WASM_ENABLE_AOT_INTRINSICS=0 WASM_ENABLE_SHRUNK_MEMORY=1 WASM_ENABLE_INSTRUCTION_METERING=1
    WASM_DISABLE_HW_BOUND_CHECK=1 WASM_DISABLE_STACK_HW_BOUND_CHECK=1 WASM_DISABLE_WRITE_GS_BASE=1
    WASM_DISABLE_WAKEUP_BLOCKING_OP=0 WASM_GLOBAL_HEAP_SIZE=0)
if(WIN32)
    target_compile_definitions(forevertas_wamr PRIVATE BH_PLATFORM_WINDOWS HAVE_STRUCT_TIMESPEC
        _WINSOCK_DEPRECATED_NO_WARNINGS _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(forevertas_wamr PUBLIC ws2_32)
else()
    target_compile_definitions(forevertas_wamr PRIVATE BH_PLATFORM_LINUX _GNU_SOURCE WASM_HAVE_MREMAP=1)
    target_link_libraries(forevertas_wamr PUBLIC m Threads::Threads)
endif()
# Module float results must be bit-identical on every CPU: no FMA contraction, no fast math.
if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(forevertas_wamr PRIVATE /fp:precise -Xclang -ffp-contract=off -w)
else()
    target_compile_options(forevertas_wamr PRIVATE -ffp-contract=off -fno-fast-math -w)
endif()
set_target_properties(forevertas_wamr PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99 C_EXTENSIONS ON)
