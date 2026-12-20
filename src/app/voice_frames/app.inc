// Frames of the app family (owner: cc-cover). Format: README.md.

LEX("app", R"(this editor|the editor|editor|this thing|forever tas|forevertas|the app|app|application|the program|program|the tool|overall|in general|things|where things stand|overview)")
LEX("app", R"(where things stand|editor is running|application status|app status)")
LEX("app_status_q", R"(overview|running)")
LEX("app_status_q", R"(how are things|how is everything|what is happening|how is forevertas|is everything ok|is everything okay|is everything fine|is everything alright|is all ok|are we good)")
LEX("check", R"(check|checkup|check up|health check)")
LEX("help", R"(help guide|help information|help info|help page|help|how do i|how can i|how would i|assistance|manual|instructions|user guide|how to use|help me out|bit of help)")
LEX("commands", R"(commands|command|voice commands|command list|list of commands|what can i say|phrases|what to say|what words|spoken commands)")
LEX("voice", R"(voice|by voice|with my voice|with voice|using voice|speaking|speech|spoken|talking)")
LEX("understand", R"(understand|know|recognize|recognise|accept|support|supports|supported)")
LEX("actions", R"(actions|action|what can i do|what i can do|what is possible|possible|my options|options i have|things to do|what to do)")
// Where the question applies: the current view.
LEX("here", R"(can i take|are available here|is available here|in this view|on this screen|on this page|in this part|in this window|in this tab|on this tab|in this view|this view|this screen|at this stage|use here|do here|available here|work here|works here|possible here|ask here|say here|use in here|available right now)")
LEX("examples", R"(can i ask about|ask about|can i say about|say about|some pass commands|pass command examples|some search commands|search command examples|examples|example|some examples|sample commands|sample phrases|ideas)")
LEX("control", R"(control|controls|manage|handle|operate|work with|do with|drive)")

LEX("open", R"(pop open|pop up)")
LEX("panel", R"(panel|pane|sidebar|side panel|dock|docked panel|window)")
LEX("panels", R"(panels|panes|sidebars|side panels|docks|docked panels|all the panels|all panels|every panel|every pane|each panel|windows)")
LEX("panel", R"(history panel|search panel|telemetry panel|passes panel|playback panel|inputs panel|results panel|camera panel|drawings panel|attempts panel)")
LEX("away", R"(away|off my screen|off the screen|off screen|out of the way|out of sight|out of view|from view|from the screen|from my screen)")
LEX("hidden", R"(hidden|invisible|gone|closed)")
LEX("visible", R"(visible|shown|on screen|back on screen)")
LEX("layout", R"(layout|layouts|window layout|panel layout|arrangement|arrangement of panels|panel arrangement|interface|user interface|ui|workspace|docking layout)")
LEX("layout", R"(reset the layout|nuke the layout|restore the layout)")
LEX("original", R"(original|initial|standard|factory|how it was|normal)")

LEX("voice_edit", R"(voice edit|voice change|voice command|voice action|thing you did|thing i said|what you did|what you just did|what i said|your last change|your change|your last edit|your edit)")
LEX("undone", R"(undone|undid|you undid|i undid|you just undid|i just undid|reverted|you reverted)")
LEX("undo", R"(take (?:that|it|this)(?: last)?(?: voice)?(?: edit| change| command)? back|scratch that)")
LEX("redo", R"(put (?:that|it|this)(?: last)?(?: voice)?(?: edit| change| command)? back|bring (?:that|it) back|do that again|repeat that|repeat the change|apply (?:that|it) again|redo (?:it|the last change)|restore the edit)")

// Read.
LEX("status_word", R"(status check|status report|app status|quick status|overall status|general status|your status)")
FRAME("app.status", "status", "status|status_word|app_status_q", "show app check current all", "", "")
FRAME("app.status", "status", "status app", "show check current all", "", "")
FRAME("app.status", "status", "app_status_q", "show app check current all status", "", "")
FRAME("app.status", "status", "app check", "show current all", "", "")
FRAME("app.help", "help", "help", "show make want app voice commands use open fresh", "", "")
FRAME("app.help", "help", "commands", "show all understand voice use app list", "", "")
FRAME("app.available", "what can i do here", "actions", "show available here current use all app list", "", "")
LEX("available_word", R"(available|are available|is available)")
FRAME("app.available", "what can i do here", "commands here|current|available_word", "show available use all app list understand", "", "")

// Explaining a feature: closed list of feature names (a free topic is the help search, typed).
LEX("describe", R"(clarify)")
LEX("show", R"(tell us|show us|give us)")
FRAME("app.explain", "explain {name}", "NAME describe|meaning|understand", "settings search strategy meaning use do show", "",
      R"((?<name>adaptive escalation|eco mode|eco|build on best|build on each new best|tree search|basic search|random search|basic brute force|eco mode|attempt preview|seed randomization|automatic restarts|search end|search horizon|optimized cpu simulation|improvement sound|guided cursor|still highlights|whiteboard|comparison car|input modification window|modification window|pass window|velocity target|pose target|distance target|checkpoint time target|finish time target|stunt points target|car pose))")
FRAME("app.explain", "explain {name}", "NAME show", "settings search strategy meaning use do", "",
      R"((?<name>adaptive escalation|build on best|build on each new best|tree search|basic search|random search|basic brute force|seed randomization|automatic restarts|search end|search horizon|optimized cpu simulation|input modification window|modification window|pass window|velocity target|pose target|distance target|checkpoint time target|finish time target|stunt points target|car pose))")

LEX("meaning", R"(mean|means|meaning|work|works|working|used for|good for|is for|are for|does it do|purpose|the point of|point of|explained|explanation)")

// What can I say about a topic: closed list of topics, as the catalog names them.
LEX("inputs", R"(inputs|input|input file|input script|tas inputs|input list)")
LEX("viewer", R"(viewer|the viewer|playback|replay viewer|race view)")
LEX("map", R"(map|the map|track|the track|maps|tracks)")
FRAME("app.examples_about", "what can i say about passes", "pass commands|examples|control", "show use voice give understand all available meaning", "", "")
FRAME("app.examples_about", "what can i say about inputs", "inputs commands|examples|control", "show use voice give understand all available meaning", "", "")
FRAME("app.examples_about", "what can i say about tabs", "tab|tabs commands|examples|control", "show use voice give understand all available meaning", "", "")
FRAME("app.examples_about", "what can i say about search", "search commands|examples|control", "show use voice give understand all available meaning", "", "")
FRAME("app.examples_about", "what can i say about viewer", "viewer commands|examples|control", "show use voice give understand all available meaning", "", "")
FRAME("app.examples_about", "what can i say about map", "map commands|examples|control", "show use voice give understand all available meaning", "", "")
FRAME("app.examples_about", "what can i say about settings", "settings commands|examples|control", "show use voice give understand all available meaning", "", "")
FRAME("app.examples_about", "what can i say about results", "result commands|examples|control", "show use voice give understand all available meaning", "", "")

// Panels by their closed list of names.
FRAME("app.show_panel", "show the {name} panel", "panel NAME show|open|visible", "move turn enable", "",
      R"((?<name>history|passes|target|search|results|inputs|base|playback|telemetry|splits|help|camera|drawings|whiteboard|attempts|triggers|code|graphics)(?= panel| pane| sidebar| side panel| dock))")
FRAME("app.show_panel", "show the {name} panel", "panel NAME show|open|visible", "move turn enable", "",
      R"((?:panel|pane|sidebar|side panel|dock) (?:for|of|with|called|named) (?<name>history|passes|target|search|results|inputs|base|playback|telemetry|splits|help|camera|drawings|whiteboard|attempts|triggers|code|graphics)\b)")
FRAME("app.hide_panel", "close the {name} panel", "panel NAME close|away|hidden|remove|disable", "move turn make set", "",
      R"((?<name>history|passes|target|search|results|inputs|base|playback|telemetry|splits|help|camera|drawings|whiteboard|attempts|triggers|code|graphics)(?= panel| pane| sidebar| side panel| dock))")
FRAME("app.hide_panel", "close the {name} panel", "panel NAME close|away|hidden|remove|disable", "move turn make set", "",
      R"((?:panel|pane|sidebar|side panel|dock) (?:for|of|with|called|named) (?<name>history|passes|target|search|results|inputs|base|playback|telemetry|splits|help|camera|drawings|whiteboard|attempts|triggers|code|graphics)\b)")
FRAME("app.hide_all_panels", "hide all panels", "panels close|away|hidden|clear|remove", "all every move turn make set", "", "")
FRAME("app.hide_all_panels", "show all panels", "panels show|open|visible", "all every move turn make set", "", "")
FRAME("app.reset_layout", "reset the layout", "layout reset|clear|default|original", "move turn set make start earlier panels all use default original over redo", "", "")
FRAME("app.reset_layout", "reset the layout", "panels reset|default|original", "move turn set make start earlier all use", "", "")

// Undo / redo of the last voice edit.
FRAME("app.undo_voice_edit", "undo that", "undo", "voice_edit last voice current", "", "")
FRAME("app.redo_voice_edit", "redo that", "redo", "voice_edit last voice current undone again", "", "")
FRAME("app.redo_voice_edit", "redo that", "undone", "voice_edit last voice current again over use start commands do", "", "")

// Courtesy tails (no meaning anywhere).
LEX("open", R"(opening|opening up)")
LEX("close", R"(closing)")
LEX("reset", R"(resetting)")
LEX("show", R"(bringing up)")
LEX("use", R"(selecting|choosing|picking)")
LEX("stop", R"(knock off|wrap up)")
LEX("_", R"(whoops|oops|yep|yeah|yes please|do us a favour and|do me a favour and|do us a favor and|do me a favor and|immediately|separately|with the team|with my team|with someone|with my friends|the one i am on|the one im on|mind(?= \w+ing\b)|you mind|ta|cheers mate|can i have|can i get|could i have|could i get|can we have|can we get|may i have|may i get|belonging to|associated with|attached to|that goes with|if you would|if you please|if you do not mind|if you would not mind|would you mind|would you be so kind as to|be so kind as to|cheers|mate|thanks a lot|thank you very much|thanks|yeah|for a bit|for a moment|for now)")
