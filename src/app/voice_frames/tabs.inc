// Frames of the tabs family (owner: cc-cover). Format: README.md.

LEX("tab", R"(tab|browser tab|run tab|tas tab|tab bar)")
LEX("tabs", R"(tab lineup|tabs|tab list|list of tabs|open tabs)")
LEX("copy", R"(as_copy|copy|duplicate|clone|dup)")
LEX("copy", R"(copy of|matching tab|make a copy|same workspace)")
LEX("copy", R"(copy|duplicate|clone)")
LEX("copy", R"(copy of this tab|copy of the current tab|copy this tab|copy this one)")
LEX("close", R"(close|shut|chuck away|get rid of|gone)")
LEX("close", R"(done with|finished with|closed|remove)")
LEX("close", R"(chuck|close it|tab closed|workspace closed)")
LEX("tabs", R"(workspaces|workspace)")
LEX("rightward", R"(forward|along|right)")
LEX("previous", R"(previous|prior|back)")
// A count of tabs is not a tab's position ("two tabs", "1 tab over").
LEX("tab_count", R"(#\d+ tabs)")
LEX("fresh", R"(fresh|blank|another|extra|additional|brand new)")
LEX("named", R"(labelled|labeled|with the name|by the name)")
LEX("rename", R"(label|give .* label)")
LEX("show", R"(overview|tell me|read out|show me)")
LEX("next", R"(next one|cycle forward)")
LEX("next", R"(next|immediately after|right before)")
LEX("previous", R"(immediately before|right before|back a tab)")
LEX("add", R"(pop open|make me|make another|opening|open up)")
LEX("add", R"(open|opening|create|start|make|add)")
LEX("show", R"(list|show|tell me|read out|display)")
LEX("next", R"(next|forward|after this one|move me along)")
LEX("previous", R"(back|prior|previous|before this one|right before)")
LEX("close", R"(get rid of|throw away|chuck|remove|close)")
LEX("rename", R"(rename|label|call|name)")
LEX("show", R"(what workspaces)")
LEX("rightward", R"(to the right|rightwards|rightward)")
LEX("leftward", R"(to the left|leftwards|leftward)")
LEX("_", R"(hop over to|hop to|pop over to|pop across to|flip to|flip over to|move along to|go along to|i am done with|done with|finished with|to the front|in front|to the foreground|into view|i am in|i am on|i am using|i am looking at|i have open|i have got|have i got|do i have|i have|currently open|that are open|that is open|move over to|switch over to|go over to|head over to|jump over to|move on to|over to)")

// Read.
FRAME("tabs.list", "list tabs", "tabs show|available", "current all open reaches names", "", "")
FRAME("tabs.list", "list tabs", "tabs", "", "", "")
FRAME("tabs.list", "list tabs", "show|overview tabs", "all open current", "", "")
FRAME("tabs.next", "next tab", "next", "", "", "")
FRAME("tabs.previous", "previous tab", "previous", "", "", "")

// Create, copy, close.
FRAME("tabs.new", "open a new tab", "tab add|fresh", "open show make turn use give start fresh add", "", "")
FRAME("tabs.duplicate", "duplicate this tab", "tab duplicate|copy", "open make turn set current add give as_copy", "", "")
FRAME("tabs.duplicate", "duplicate this tab", "copy tab", "same current workspace matching", "", "")
FRAME("tabs.close", "close this tab", "tab close|remove|stop", "current", "", "")
FRAME("tabs.close", "close this tab", "tab close", "current", "", "")

// Rename: the name is free text after the verb; never a second request inside it.
FRAME("tabs.rename", "rename this tab to {name}", "tab NAME", "rename current set turn until named", "",
      R"((?:rename|call|name|retitle|relabel|title|label|named|called|titled|name to|name as)(?: it| this tab| the tab| my tab| this| the current tab| the active tab| current tab| active tab)?(?: to| as| into)? (?<name>(?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|tab|tabs|it)\b)[a-z][a-z0-9]*(?: (?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|tab|tabs|it)\b)[a-z][a-z0-9]*){0,4})(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
FRAME("tabs.focus", "switch to tab {1}", "tab", "use start until move show open turn set seek take", "I", "")
FRAME("tabs.next", "next tab", "tab next|after|later|rightward", "use start until move turn set over current show seek take", "", "")
FRAME("tabs.next", "next tab", "tab NAME later|over|rightward", "use start until move turn set over seek take show", "",
      R"(\b(?<name>1) tab (?:over|forward|ahead|along|to the right)$)")
FRAME("tabs.next", "next tab", "tab NAME later|over", "use start until move turn set over seek take show", "",
      R"(\b(?:forward|ahead|over|along) (?:by )?(?<name>1) tab$)")
FRAME("tabs.previous", "previous tab", "tab previous|earlier|before|leftward|rewind", "use start until move turn set over current show rewind seek take", "", "")
FRAME("tabs.previous", "previous tab", "tab NAME earlier|leftward|previous|rewind", "use start until move turn set over rewind seek take show", "",
      R"((?:\b(?<name>1) tab (?:back|backward|backwards|to the left)$))")
FRAME("tabs.previous", "previous tab", "tab NAME earlier|leftward|rewind", "use start until move turn set over rewind seek take show", "",
      R"((?:\b(?:back|backward|backwards|left) (?:by )?(?<name>1) tab$))")

// Focus by name.
FRAME("tabs.focus_name", "switch to the {name} tab", "tab NAME", "named use start until move show open turn set seek take", "",
      R"((?<!this )(?<!current )(?<!active )(?:tab|one) (?:called|named|titled|labelled|labeled) (?<name>(?!(?:a|an|the|of|this|that|my|it|copy|duplicate|new|fresh|blank|another|next|previous|last|first|second|third|fourth|fifth|other|current|active|following|preceding|and|then|also|but|or|if|unless|when|tab|tabs|close|open|rename|delete|remove|list|show|switch|go|move|all|every|each|please|to|named|called|one|uh|um|er)\b)[a-z][a-z0-9]*(?: (?!(?:a|an|the|of|this|that|my|it|copy|duplicate|new|fresh|blank|another|next|previous|last|first|second|third|fourth|fifth|other|current|active|following|preceding|and|then|also|but|or|if|unless|when|tab|tabs|close|open|rename|delete|remove|list|show|switch|go|move|all|every|each|please|to|named|called|one|uh|um|er)\b)[a-z][a-z0-9]*){0,4})(?: tab)?(?: to the front| in front| into view)?(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
FRAME("tabs.focus_name", "switch to the {name} tab", "tab NAME", "use start until move show open turn set seek take", "",
      R"((?:switch to|go to|move to|jump to|open|show|select|focus|focus on|bring up|take me to|want|need) (?:the |my )?(?<name>(?!(?:a|an|the|of|this|that|my|it|copy|duplicate|new|fresh|blank|another|next|previous|last|first|second|third|fourth|fifth|other|current|active|following|preceding|and|then|also|but|or|if|unless|when|tab|tabs|close|open|rename|delete|remove|list|show|switch|go|move|all|every|each|please|to|named|called|one|uh|um|er)\b)[a-z][a-z0-9]*(?: (?!(?:a|an|the|of|this|that|my|it|copy|duplicate|new|fresh|blank|another|next|previous|last|first|second|third|fourth|fifth|other|current|active|following|preceding|and|then|also|but|or|if|unless|when|tab|tabs|close|open|rename|delete|remove|list|show|switch|go|move|all|every|each|please|to|named|called|one|uh|um|er)\b)[a-z][a-z0-9]*){0,4}) tab(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
