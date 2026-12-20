// Frames of the notifications family (owner: cc-cover). Format: README.md.

LEX("alert", R"(ping|pings|alert|alerts|alarm|alarms|notify|notified|notification|notifications|reminder|reminders|heads up|let me know|tell me|signal|beep me|a ping|attempt alert|attempts alert|attempt notification|attempt reminder|attempt count alert|notification for my attempt count|alert for the attempt count|nudge)")
LEX("attempts", R"(attempts|tries|attempt count|attempt counts)")
LEX("reaches", R"(when we get to|when it gets to|when i reach|when we reach|when it reaches)")
LEX("remove", R"(bin)")
LEX("cancel", R"(no more)")

// "ping me at 5000 attempts": a whole number of attempts.
FRAME("notifications.existing_job", "ping me at {1} attempts", "alert attempts", "reaches when after search current set make give every show playback +on", "I", "")
FRAME("notifications.cancel_existing", "remove my attempt alert", "alert remove|cancel|clear|stop|disable|off", "attempts current set turn search cancel", "", "")
FRAME("notifications.existing_job", "ping me at {1} attempts", "set alert", "attempts", "I", "")
