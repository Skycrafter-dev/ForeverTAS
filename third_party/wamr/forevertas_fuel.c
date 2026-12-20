/* ForeverTAS: reads the fuel the interpreter left after a call (see FOREVERTAS-PATCH.diff).
   Compiled inside forevertas_wamr, so the struct layout matches the runtime's configuration. */
#include "wasm_exec_env.h"

int forevertas_wamr_fuel_left(struct WASMExecEnv *exec_env)
{
    return exec_env->instructions_to_execute;
}
