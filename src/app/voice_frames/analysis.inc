// Frames of the analysis family (owner: cc-cover). Format: README.md.

LEX("preview", R"(preview|previews|previewing|live preview|watch attempts|see attempts|show attempts|showing attempts|preview for each attempt)")
LEX("preview_named", R"(look at the current attempt preview|look at current attempt preview|current attempt preview|the current attempt preview|attempt preview|attempt previews|preview of attempts|preview of search attempts|preview of the attempts|previews of attempts|attempt preview details|preview details|attempts preview|attempt viewer|their preview|attempts)")
LEX("debug", R"(debug|debugging|debugger|debug mode|debug session|debugging session|simulation debugger|the debugger|debug view|open the simulation debugger and start debugging|open simulation debugger and start debugging)")
LEX("splits", R"(how every split|splits|split|split times|split differences|split difference|checkpoint|checkpoint time|checkpoint times|checkpoint differences|checkpoint splits|sector times|sectors|times at each checkpoint|times at every checkpoint|my line|my racing line|where am i losing time)")
LEX("comparison", R"(comparison car|comparison vehicle|comparison|comparison ghost|comparison replay|ghost|the ghost|reference car|reference ghost|reference replay|reference run|car i am comparing against|car i am comparing with|car i compare against|car i compare with)")
LEX("compare", R"(line up|lined up|measured against|compare|compared|compares|comparing|comparison of|against|versus|vs|stack up|stacks up|differ|difference|differences|gap|gaps|delta|deltas|losing time|lose time|gaining time|gain time|how do|how does)")
LEX("stop", R"(i am done|we are done|i am finished|exit|leave|close out|get out of|turn it off)")
LEX("while_searching", R"(while searching|while the search runs|while it searches|during the search|during searching|as the search runs|as it searches)")
LEX("analysis_stream_context", R"(for the stream)")
LEX("analysis_polite", R"(if you please|if you please do)")
LEX("analysis_begin", R"(begin|starts|enable|turn on|open)")
LEX("analysis_disable", R"(disable|turn off|stop|switch off)")
LEX("analysis_review", R"(while i review the runs|while reviewing the runs)")

// Attempt preview (view toggle) and its read-out.
FRAME("analysis.preview_attempts", "turn on attempt preview", "preview|preview_named enable|+on|start|use|move", "turn attempts search while_searching show set make run_current analysis_stream_context", "", "")
FRAME("analysis.preview_attempts", "turn on attempt preview", "preview enable|start|use", "analysis_review every each", "", "")
FRAME("analysis.preview_attempts", "turn on attempt preview", "preview|preview_named while_searching", "show", "", "")
FRAME("analysis.preview_attempts", "turn on attempt preview", "preview|preview_named attempts while_searching", "show use", "", "")
FRAME("analysis.preview_attempts", "turn off attempt preview", "preview|preview_named disable|off|stop|mute", "turn attempts search while_searching set no", "", "")
FRAME("analysis.preview_attempts", "turn off attempt preview", "preview analysis_disable", "", "", "")
FRAME("analysis.attempt_preview", "show attempt preview", "preview_named show|read / preview attempts|current|result show|read", "attempts current result", "", "")
FRAME("analysis.attempt_preview", "show attempt preview", "preview_named", "attempts current run_current read show", "", "")

// Simulation debugger.
FRAME("analysis.debug_start", "start debugging", "debug start|begin|open|enable|use", "simulation current turn make status analysis_polite", "", "")
FRAME("analysis.debug_start", "start debugging", "debug analysis_begin", "analysis_polite", "", "")
FRAME("analysis.debug_start", "start debugging", "debug", "simulation current make status", "", "")
FRAME("analysis.debug_stop", "stop debugging", "debug stop|close|disable", "simulation current turn here", "", "")

// Every split vs the comparison car.
FRAME("analysis.compare_lines", "compare all splits with the comparison car", "splits comparison", "compare show all every each", "", "")
FRAME("analysis.compare_lines", "compare all splits with the comparison car", "compare comparison splits all|every|each", "show", "", "")
