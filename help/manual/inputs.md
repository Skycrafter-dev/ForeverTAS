# Inputs

## The base input script {#scripts}

The base inputs are a text script, one input per line: a time, a command and a value.

```
0.00 press up
1.20 steer -30000
3.10-3.30 press down
5.00 rel up
```

- `steer VALUE`: the steering from then on, from `-65536` (full left) to `65536` (full right). It stays until the next `steer` line.
- `press up` / `rel up`: accelerate pressed, released (`release` works too). `up` and `down` are the arrow keys: accelerate and brake.
- `press left` / `press right`: steering with keys, as a keyboard player drives.
- `gas VALUE`: analog acceleration, from `-65536` to `65536`, as a gamepad's trigger gives.
- `press enter`: respawn at the last checkpoint.
- `START-END press up`: pressed from START, released at END (with `steer`, back to 0 at END).

Times are in seconds (`1.20`), minutes and seconds (`1:02.35`), or milliseconds as a whole number, as TMInterface writes them (`78130`), on the game's 10 ms tick: a time between two ticks is an error. Lines can be in any order; two lines for the same input at the same time keep the later line. `#` and `//` start a comment.

Searches never change the base script: they keep their attempts apart. **Keep** (Results, History, Driven runs) makes a result the new base; every change of the base is kept in the TAS's history, so you can always go back.

**Use shown run as base** takes the run selected in the race view, up to the time shown, as the base: drive a part by hand, stop where you want, and it becomes the start of the next search.

**File > Extract inputs to script** puts the loaded replay's own inputs back into the base script, replacing what is there (Ctrl+Z brings it back): a way to start again from the replay after editing the base.
