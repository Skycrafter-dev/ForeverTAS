// Frames of the settings family (owner: cc-cover). Format: README.md.

// Past tense is a story, not a request ("I used to have 4 workers").
LEX("past_tense", R"(used to|i had|we had|i was using|we were using|was using|had been|i used|we used)")
LEX("workers", R"(workers|worker|cpu workers|cpu worker|worker threads|worker count|number of workers|threads|thread|cpu threads|processor threads|cores|cpu cores|processor cores|core count|thread count)")
LEX("packs", R"(packs|packs folder|packs directory|game packs|game packs folder|the packs|pack folder|packs location)")
LEX("folder", R"(folder|folders|directory|directories|location|path|place|on disk|disk)")
LEX("picker", R"(picker|chooser|dialog|dialogue|open dialog|file dialog|file picker|folder picker|file chooser|browser|browse|browse for|browse to|explorer|selector)")
LEX("where_save", R"(where to save|where results are saved|where results get saved|where results go|where to put|where they go|save location|saving location|save folder|saving|for saving|to save)")
LEX("sound", R"(sound|sounds|beep|beeps|beeping|chime|chimes|ding|dings|noise|audio|audible alert|audible|sound effect|tone|bell)")
LEX("improve", R"(improves|improve|improvement|improvements|new best|new record|gets better|better result|every new best|each new best)")
LEX("first_imp", R"(#\d+ improvement|#\d+ new best|#\d+ improvement only)")
LEX("mute", R"(mute|silence|quiet|be quiet|no more)")
LEX("cue", R"(cues|cue|command cues|visual cues|visual guidance|guidance|highlights|highlighting|highlight)")
LEX("still", R"(still|static|stationary|non moving|not moving|fixed|still highlights|static highlights)")
LEX("cursor", R"(cursor guide|guided cursor|cursor|moving cursor|animated cursor|pointer|guided pointer)")
LEX("time_unit", R"(times|time|time values|time unit|time units|time format|timestamps|timings)")
LEX("u_seconds", R"(in seconds|as seconds|seconds|secs)")
LEX("u_ms", R"(in milliseconds|as milliseconds|milliseconds|millis|ms|in ms)")
LEX("u_clock", R"(as a clock|clock|clock format|minutes and seconds|mm ss)")
LEX("eco", R"(eco mode|eco|economy mode|power saving|power saving mode|battery saver|low power mode|eco setting)")
LEX("cp_numbers", R"(checkpoint numbers|cp numbers|checkpoint labels|numbers on checkpoints)")
LEX("ghost_cars", R"(ghost cars|other tabs cars|other tab cars|other tabs' cars)")
LEX("race_view", R"(race view|the race view|race window)")
LEX("mode", R"(mode)")

// Workers: a whole number.
FRAME("settings.cpu_workers", "use {1} cpu workers", "workers", "use set cpu give make search run start until playback", "I", "")
// Folders.
FRAME("settings.packs_picker", "set the packs folder", "packs", "set use open picker folder show where_save change move", "", "")
FRAME("settings.results_picker", "choose the results folder", "result folder|where_save|picker use|set|open|picker", "folder picker search where_save", "", "")
FRAME("settings.results_picker", "choose the results folder", "where_save use|set|picker|open", "folder result search picker", "", "")
// Improvement sound.
FRAME("settings.improvement_sound", "play a sound on every improvement", "sound improve|improvement", "start every enable +on use make give add search when all playback set render play only time_unit", "", "")
FRAME("settings.improvement_sound", "play a sound on the first improvement", "sound first_imp", "start only enable +on use make search when play", "", "")
FRAME("settings.improvement_sound", "turn off the improvement sound", "sound improve|improvement|search disable|off|mute|stop", "turn every", "", "")
// Cues.
LEX("use", R"(prefer|would rather|rather|go for)")
FRAME("settings.cue_mode", "use still highlights", "still", "cue use set turn make cursor without instead settings control", "", "")
FRAME("settings.cue_mode", "use the guided cursor", "cursor", "use enable +on redo cue turn set move earlier", "", "")
FRAME("settings.cue_mode", "turn off cues", "cue disable|off|stop|mute", "turn all set", "", "")
// Time display.
FRAME("settings.time_unit", "show times in seconds", "time_unit|use|set|show u_seconds", "show set use display time_unit", "", "")
FRAME("settings.time_unit", "show times in milliseconds", "time_unit|use|set|show u_ms", "show set use display time_unit", "", "")
FRAME("settings.time_unit", "show times as a clock", "time_unit|use|set|show u_clock", "show set use display time_unit", "", "")
// Display preferences.
FRAME("settings.toggle", "turn on eco mode", "eco enable|+on|use|start", "turn set make mode", "", "")
FRAME("settings.toggle", "turn off eco mode", "eco disable|off|stop", "turn set mode", "", "")
FRAME("settings.toggle", "show checkpoint numbers", "cp_numbers show|enable|+on", "turn", "", "")
FRAME("settings.toggle", "hide checkpoint numbers", "cp_numbers close|disable|off", "turn", "", "")
FRAME("settings.toggle", "show ghost cars", "ghost_cars show|enable|+on", "turn", "", "")
FRAME("settings.toggle", "hide ghost cars", "ghost_cars close|disable|off", "turn", "", "")
FRAME("settings.toggle", "show race view", "race_view show|enable|+on|open", "turn", "", "")
FRAME("settings.toggle", "hide race view", "race_view close|disable|off", "turn", "", "")
