if(NOT DEFINED FOREVERTAS_SOURCE_DIR)
    message(FATAL_ERROR "FOREVERTAS_SOURCE_DIR is required")
endif()

# The recorded replay duration (PhysicsSandboxStateView::durationMs,
# ReplayInputMetadata::durationMs) never bounds anything: the Simulation
# horizon does. No source reads a durationMs field, except these fields of
# ForeverTAS's own that hold the length of a simulated run in the race view.
# Each entry: a source relative to the source directory, then the exact
# expression allowed there.
set(allowed
    # GoToContext::durationMs: the shown run's length, its last frame
    "src/viewer/go_to.cpp|context\\.durationMs"
    # a synthetic GoToContext that only checks a voice seek's wording
    "src/app/local_intent.cpp|context\\.durationMs"
    "src/viewer/race_viewer_controller.cpp|context\\.durationMs = durationMs_"
    # FtrmVideoSettings::durationMs: the export stops where the shown run ends
    "src/viewer/video_export_process.cpp|settings\\.durationMs"
    # FtrmVideoSettings::durationMs: the module probe's test video, as long as its command line says
    "src/render_module/render_module_probe.cpp|settings\\.durationMs"
    # RaceViewerController::durationMs: the shown run's length (MCP race_view)
    "src/app/mcp_bridge.cpp|race\\.durationMs\\(\\)"
    # ReplayEventSnapshot/ReplayEventRun::durationMs: the shown run's length
    # (the viewer's last simulated frame), bounding local Voice seeks
    "src/viewer/race_viewer_controller.cpp|snapshot\\.durationMs = std::min<qint64>\\(durationMs_"
    "src/app/replay_event_reference.h|run\\.durationMs"
    "src/app/replay_event_reference.h|result\\.durationMs"
    "src/app/replay_event_reference.h|bound\\.durationMs"
    "src/app/local_pass_window.h|run\\.durationMs"
    "src/app/local_plan_ledger.cpp|origin\\.replay\\.durationMs"
    "src/app/local_plan_ledger.cpp|view\\.replay\\.durationMs"
    "src/app/local_plan_ledger.cpp|before\\.replay\\.durationMs"
    "src/app/local_plan_ledger.cpp|replay\\.durationMs"
    "src/app/local_control.cpp|snapshot\\.durationMs"
    # GoToContext::durationMs: the shown run's length bounding a spoken seek
    "src/app/local_control.cpp|context\\.durationMs = race\\.durationMs\\(\\)")

file(GLOB_RECURSE sources
    "${FOREVERTAS_SOURCE_DIR}/src/*.cpp"
    "${FOREVERTAS_SOURCE_DIR}/src/*.h")
set(forbidden
    "\\.durationMs"
    "replay duration")
foreach(source IN LISTS sources)
    file(READ "${source}" contents)
    file(RELATIVE_PATH relative "${FOREVERTAS_SOURCE_DIR}" "${source}")
    foreach(entry IN LISTS allowed)
        string(REPLACE "|" ";" entry "${entry}")
        list(GET entry 0 allowed_source)
        list(GET entry 1 allowed_expression)
        if(relative STREQUAL allowed_source)
            set(pattern "(^|[^A-Za-z0-9_])${allowed_expression}([^A-Za-z0-9_]|$)")
            if(NOT contents MATCHES "${pattern}")
                message(FATAL_ERROR
                    "${relative} no longer has ${allowed_expression}: "
                    "remove it from the allowed expressions")
            endif()
            string(REGEX REPLACE "${pattern}" "\\1<allowed>\\2" contents "${contents}")
        endif()
    endforeach()
    foreach(pattern IN LISTS forbidden)
        if(contents MATCHES "${pattern}")
            message(FATAL_ERROR
                "Recorded replay duration controls ForeverTAS in ${source}: ${pattern}")
        endif()
    endforeach()
endforeach()
foreach(entry IN LISTS allowed)
    string(REPLACE "|" ";" entry "${entry}")
    list(GET entry 0 allowed_source)
    if(NOT EXISTS "${FOREVERTAS_SOURCE_DIR}/${allowed_source}")
        message(FATAL_ERROR
            "${allowed_source} is gone: remove it from the allowed expressions")
    endif()
endforeach()
