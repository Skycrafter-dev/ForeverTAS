// Frames of the replay family (owner: cc-cover). Format: README.md.

LEX("replay", R"(replay|replays|replay file|replay files|gbx|gbx file|race replay|ghost file)")
LEX("map", R"(map|the map|track|the track|maps|tracks|map file|challenge|challenge file)")
LEX("picker", R"(picker|chooser|dialog|dialogue|open dialog|file dialog|file picker|file chooser|file browser|file selection|selection dialog|replay chooser|map chooser|browser|browse|browse for|browse to|explorer|selector|menu)")
LEX("fresh", R"(different|other|some)")
LEX("comparison", R"(comparison car|comparison|comparison ghost|comparison replay|ghost|the ghost|reference car|reference ghost|reference replay|car i am comparing against)")
LEX("compare", R"(compare|compared|comparing|against|versus|to compare|compare against|compare with|compare to|as comparison|for comparison|as a comparison|as reference|as a reference)")
LEX("replay_open", R"(pop open the replay chooser mate)")
LEX("replay_remove", R"(get the comparison motor off)")
LEX("replay_side_by_side", R"(side by side)")

LEX("or", R"(or)")
FRAME("replay.open_picker", "open a map or replay", "replay|map open|use|picker / replay_open", "picker fresh add move or show playback and", "", "")
FRAME("replay.compare_picker", "compare with a replay", "replay|picker|comparison compare", "open use show add picker fresh make start playback replay_side_by_side", "", "")
FRAME("replay.compare_picker", "compare with a replay", "comparison add|open|use|picker", "replay fresh picker playback replay_side_by_side", "", "")
FRAME("replay.compare_picker", "compare with a replay", "replay compare|comparison use|comparison picker", "fresh open show replay_side_by_side", "", "")
FRAME("replay.remove_comparison", "remove the comparison car", "comparison remove|close|clear|disable|stop|cancel / replay_remove", "replay playback take away without", "", "")
