# Voice frames

Spoken requests become catalog commands through `app/local_frames.cpp`:

1. **Normalize**: lower case, spoken numbers to digits (`twelve point five` -> `12.5`, `half a second` -> `0.5 seconds`),
   contractions expanded (`what's` -> `what is`, `don't` -> `do not`), punctuation dropped (a decimal point stays).
2. **Slots**: arguments become typed slots, in spoken order: `T` a time with its unit (`5 seconds`, `500 ms`,
   `2 minutes`), `K` ticks (`3 ticks`), `X` a speed factor (`0.5x`), `O` an ordinal (`2nd`; `second pass` is read as
   `2nd`), `N` any other number.
3. **Concepts**: phrases are tagged with concepts from every `LEX` (longest phrase wins). Words in a `NEUTRAL` list are
   dropped. Any other word is unknown.
4. **Frames**: a `FRAME` matches when every `need` group has one of its concepts, every concept of the request is in
   `need` or `opt`, there is no unknown word, and the slots fit `slots` in order. The most specific frames win (number
   of `need` groups + slots); if those name different commands, nothing runs and the user is asked.
5. The frame's template, with the slots filled in, is parsed by the authoritative grammar (`ParseLegacyIntent`).

## Format (C++ macros; a file is included three times)

```
NEUTRAL("words that mean nothing here")
LEX("concept", R"(phrase|other phrase|third)")      // regular expression alternation, whole words
FRAME("catalog.id", "template {1}", "need groups", "optional concepts", "slots", "name pattern")
```

- `need`: space-separated groups; `a|b` = either concept. Example: `"restart every"`.
- `opt`: concepts allowed but not required. Keep it tight: everything allowed widens what can run.
- `slots`: one letter per argument in spoken order: `N` number, `O` ordinal only (`2nd`), `I` whole number or ordinal (index, count),
  `T` time with unit, `S` seconds (time, or a bare number), `K` ticks (or a bare whole number), `X` speed factor.
- Template placeholders: `{1}` the first slot as spoken (a time keeps its unit: `5 minutes`), `{1:s}` seconds,
  `{1:ms}` milliseconds, `{1:min}` minutes, `{1:2f}` seconds with two decimals, `{1:u}` value and unit (`1 second`),
  `{1:t}` ticks (`1 tick`, `3 ticks`), `{name}` the name captured by the name pattern, `{=concept}` the words said for
  that concept (`set target to {=t_car_pose}` says `pose` or `car pose` as spoken).
- `need` may list alternative need sets separated by ` / ` (each is a frame of its own): `"undo pass / take pass back"`.
- Concepts starting with `+` (core `+on`) are allowed in every frame.
- Name pattern (optional, else `""`): a regular expression on the normalized text with a group `(?<name>...)`, for
  free text such as tab names (`rename (?:this )?tab to (?<name>.+)$`). The name becomes the concept `NAME` (put it in
  `need`). A name with hesitation (`um`, `wait`, `I forgot`, `I have to think`...) or over 5 words matches nothing.

## Rules

- Zero wrong actions comes first: an unsure request must match nothing or ask. Never put conditions (`if`, `unless`,
  `only when`, `after I ...`), negations, predictions (`would`, `will`, `guaranteed`) or open words in `NEUTRAL`/`opt`
  for a frame that does not handle them.
- One file per command family; the owner edits only its files (`core.inc`: cc-voice).
- Check: `~/cc-voice/devcheck.sh [--fail FAMILY]` on the workstation (DEV sets; prints failures of one family).
