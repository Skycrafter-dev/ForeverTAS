# A build without FOREVERTAS_VOICE_TEST_BUILD (every release) must not contain
# the voice test hooks: the RC recordings folder, its variable, or the
# developer model-folder variable. Their absence from the binary proves the
# app cannot read them.
if(NOT DEFINED FOREVERTAS_BINARY OR NOT EXISTS "${FOREVERTAS_BINARY}")
    message(FATAL_ERROR "FOREVERTAS_BINARY is required")
endif()
foreach(hook "voice-recordings" "FOREVERTAS_VOICE_RECORDINGS_DIR" "FOREVERTAS_SPEECH_MODEL")
    file(STRINGS "${FOREVERTAS_BINARY}" found REGEX "${hook}" LIMIT_COUNT 1)
    if(found)
        message(FATAL_ERROR "Release build contains the voice test hook ${hook}")
    endif()
endforeach()
message(STATUS "no voice test hooks in ${FOREVERTAS_BINARY}")
