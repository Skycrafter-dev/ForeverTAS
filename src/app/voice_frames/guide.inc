// Frames of the guide family (owner: cc-cover). Format: README.md.

LEX("first_run", R"(guided #\d+ run(?: guide| tutorial)?|#\d+ run guide|#\d+ run tutorial|forevertas open|guided first run|first run guide|first run tutorial|guided tutorial|guided tour|guided introduction|onboarding tutorial|built in tutorial|tutorial)")
LEX("guided", R"(guided|built in|builtin|interactive)")
LEX("new_user", R"(i am new|new user|new here|first time|beginner|newbie)")

FRAME("guide.open_first", "open the guided first run", "first_run", "open start use do take make guided new_user move app until show attempts", "", "")
