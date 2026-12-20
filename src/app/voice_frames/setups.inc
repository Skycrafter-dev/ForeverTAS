// Frames of the setups family (owner: cc-cover). Format: README.md.

LEX("setups", R"(setups|presets|saved setups|my setups|setup list|list of setups|setup presets|saved presets)")
LEX("as_name", R"(with the name|under the name|by the name)")
LEX("settings_code", R"(settings code|setup code|settings share code|setup share code|search settings code|my settings code)")

FRAME("setups.list", "list setups", "setups show|available|list", "all save current use", "", "")
FRAME("setups.list", "list setups", "setups", "all save", "", "")
FRAME("setups.copy_code", "copy the settings code", "settings_code copy|clipboard|grab|show|give|share", "clipboard copy search current", "", "")
FRAME("setups.copy_code", "copy the settings code", "share settings|setup", "search current clipboard", "", "")

// Named setups. The name is a short label after the verb or before "setup".
FRAME("setups.use", "use the {name} setup", "setup NAME use|start|set|turn", "current", "",
      R"((?:want|need|use|apply|load|stick on|put on|switch over to|swap to|move to|go to|switch to|change to|go with|pick|choose|select|activate|run with|run) (?:the |my |our |saved )?(?<name>(?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|current|selected|highlighted|same|other|setup|setups|preset|history|result|of|from|saved|last|previous|new|default|old|which|what|some|any|one|your|another|right|wrong|usual|normal|good|best)\b)[a-z][a-z0-9]*(?: (?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|current|selected|highlighted|same|other|setup|setups|preset|history|result|of|from|saved|last|previous|new|default|old|which|what|some|any|one|your|another|right|wrong|usual|normal|good|best)\b)[a-z][a-z0-9]*){0,4}) (?:setup|preset)(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
FRAME("setups.use", "use the {name} setup", "setup NAME use|start|set|turn", "as_name current", "",
      R"((?:setup|preset) (?:called|named|with the name) (?<name>(?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|current|selected|highlighted|same|other|setup|setups|preset|history|result|of|from|saved|last|previous|new|default|old|which|what|some|any|one|your|another|right|wrong|usual|normal|good|best)\b)[a-z][a-z0-9]*(?: (?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|current|selected|highlighted|same|other|setup|setups|preset|history|result|of|from|saved|last|previous|new|default|old|which|what|some|any|one|your|another|right|wrong|usual|normal|good|best)\b)[a-z][a-z0-9]*){0,4})(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
FRAME("setups.save", "save this setup as {name}", "setup|settings NAME save", "as_name current until", "",
      R"((?:\bas|\bnamed|\bcalled|with the name|under the name|by the name|\bunder) (?<name>(?!(?:the|a|an|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|named|called|file|folder)\b)[a-z][a-z0-9]*(?: (?!(?:the|a|an|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er|named|called|file|folder)\b)[a-z][a-z0-9]*){0,4})(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
FRAME("setups.save", "save this setup as {name}", "setup|settings NAME rename", "as_name current save", "",
      R"((?:call|name) (?:this|the|my) (?:saved |current )?(?:setup|settings|preset) (?<name>(?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er)\b)[a-z][a-z0-9]*(?: (?!(?:the|a|an|my|this|that|to|as|and|then|also|but|or|if|unless|when|please|thanks|cheers|mate|uh|um|er)\b)[a-z][a-z0-9]*){0,4})(?: please| thanks| thank you| cheers| mate| uh| um| for me| for this run| for this search)*$)")
