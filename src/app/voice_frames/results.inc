// Frames of the results family (owner: cc-cover). Format: README.md.

LEX("inputs", R"(inputs|input|input file|input script|tas inputs|input list|input data|button sequence|controls)")
LEX("clipboard", R"(clipboard|the clipboard|my clipboard|on the clipboard|to the clipboard|onto the clipboard|clipboard it|on my clipboard|to my clipboard)")
LEX("grab", R"(grab|get|take|fetch|paste|copy over)")
LEX("code", R"(run code|run share code|run sharing code|code for this run|race code|run link|this run code|run identifier|identifier)")
LEX("share", R"(share|sharing|send|give out)")
LEX("video", R"(video|videos|movie|clip|recording|mp4|video file|video export)")
LEX("render", R"(render|rendering|export|exporting|make|create|produce|save|record)")
LEX("folder", R"(folder|folders|directory|directories|location|path|place|on disk|disk|where on disk|results path|results location)")
LEX("make", R"(has|holds|contains|keeps)")
LEX("where", R"(whereabouts|point me to|point me there|where|where is|where are|where do|where does|which folder|what folder|which directory|what directory|in which folder|in what folder|can i find|find)")
LEX("go_to", R"(go|goes|end up|get saved|are saved|is saved|get stored|are stored|is stored|stored|saved|kept|written|written to)")
LEX("export", R"(export|exports|exporting|exported|write out|save out|to a file)")
LEX("as_name", R"(with the name|under the name|by the name)")

FRAME("results.copy_best", "copy the best inputs", "best|run_best inputs copy|clipboard|grab", "copy clipboard grab move set result give use current", "", "")
LEX("copy", R"(copied|copy over|copy out)")
FRAME("results.copy_run_code", "copy the run code", "code copy|clipboard|grab|show|give|share", "result current clipboard copy set move use", "", "")
FRAME("results.copy_run_code", "copy the run code", "share result|start", "current clipboard", "", "")
FRAME("results.video_export", "export a video", "video render|export|open|start|show|save|use|add|set", "result replay current add from playback start run_current", "", "")
FRAME("results.video_export", "export a video", "video", "result current playback start run_current", "", "")
FRAME("results.folder", "where are results saved", "where_save", "show folder where", "", "")
FRAME("results.folder", "where are results saved", "result folder show|where|where_save", "folder where where_save show go_to search save all current start understand use make", "", "")
FRAME("results.folder", "where are results saved", "result where|where_save", "folder where where_save show go_to search save all current start understand use make", "", "")
FRAME("results.undo_export", "undo the last export", "undo|cancel|stop export|render", "last inputs current set result edit stop cancel", "", "")
FRAME("results.undo_export", "undo the last export", "undo render", "last inputs current set result edit stop cancel", "", "")

// Export the best inputs under a label (never a path).
FRAME("results.export", "export the best inputs as {name}", "best|run_best NAME export|render|save", "inputs result as_name current", "",
      R"((?:\bas|\bnamed|\bcalled|\bname|under the name|with the name|by the name|\bunder) (?<name>(?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|file|folder)\b)[a-z][a-z0-9]*(?: (?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|file|folder)\b)[a-z][a-z0-9]*){0,4})(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
