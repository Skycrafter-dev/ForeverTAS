# Race view

The race view shows the map and every run on it: the base inputs, the search's best, History rows you show, runs you drive, other tabs as ghosts and a comparison replay. The selected run (**Run shown**, above the race view) is the one the timeline, the camera and playback follow.

## Timeline {#timeline}

The Inputs panel shows the selected run's inputs, one row per tick, time running down (or across). The green column in the middle is acceleration, with the brake in red on both sides of it; steering grows out of the middle as blue bars, left for left and right for right, longer for more. The yellow line is the time shown in the race view.

Click or drag to move through the race (drag the yellow line to move it finely); the wheel steps a tenth of a second, Ctrl+wheel or a right-drag zooms.

The thin strip beside it is the whole run at once, the stretch the timeline shows framed on it. Hover it to see the time a click goes to, then click to jump there: each pixel is a whole number of ticks, so round times land exactly (14.50 s on a 30 s run, for example). Hold the button and move away from the strip to go finer, down to single ticks: every 40 px further halves the step.

## Camera {#camera}

Free, orbital, and the game's three car cameras (keys 1, 2, 3). **Target** frames the chosen box, point or pose.

**View > Speedometer** and **View > Gear and revs** open two panels (closed at first) with the shown run's speed in big figures (km/h), and its gear (R in reverse) with its revs (a bar up to the engine's top, and in rpm). They open in the race view's lower right; move them anywhere like any panel.

The free camera (key 7) moves with W A S D or the arrows, E and C straight up and down, and Page Up and Page Down up and down as it looks (as the game's free camera). The mouse wheel changes its field of view, 70° at first as in the game; it's remembered.

## Playback {#playback}

Play, step, rewind and change the speed (1/100 to 50 times). **Go to** (Ctrl+G) takes a time, a jump from here in seconds (`+2`, `-0.5`), a checkpoint, a share of the race or a tick.

## Driving {#live}

The race view is a live race. Play the inputs with Space; press a driving key while they play and you take over from that tick. Steering and the pedals are taken over separately: steer, and the recorded acceleration and brake keep playing until you press accelerate or brake.

Default keys (Edit > Preferences changes them, and sets up a gamepad):

- Arrow keys: accelerate, brake, steer. Enter or Backspace: respawn. Delete: restart.
- Space: play or pause. R: rewind. D and F: a tick back or forward. Q (A on AZERTY) and E: slower, faster.
- F1 to F4: load a savestate; Shift+F1 to Shift+F4: save one (Preferences sets how many slots).

Every race you drive from a takeover is kept in the **Driven runs** panel; **Keep** makes one the base inputs. Driving a part yourself, slowed down if needed, and keeping it is the quickest way to a good base.

## Add and align a comparison car {#comparison}

**File > Compare with a replay** loads another replay on the same map.
For a script instead, choose **File > Compare with inputs…** and paste it, or
use **Use current Base**. Right-click a saved restart in **History** or a TAS
in **TASes** and choose **Use as comparison car** to use its inputs directly.
The script plays on this tab’s map without changing your Base.

In **Graphics > Runs**, change **Comparison offset (s)** while watching your
own run. The offset is in seconds and can have decimals, typed with a point
or a comma. Enter −2 to see the comparison at its 3-second pose while your
playhead is at 1 second, or −0.35 to move it ahead by about a third of a
second. A positive offset delays the ghost. The reset button restores 0. The comparison's own playback, splits and finish time
always use the recorded clock.

## Splits {#splits}

**Splits** adds checkpoints, the finish and crossings into saved trigger boxes or shapes as the playhead passes them. Trigger rows have an icon and the trigger's name. They are derived from the run's positions between physics ticks; starting inside a trigger doesn't create an entry, and the replay's clock is unchanged.

With a comparison run, **Δ** is this run's time minus the comparison's time. A trigger's first entry is compared with the same trigger's first entry, its second with the second, and so on. No matching entry means no delta.

## Telemetry {#telemetry}

Lines of text with live values of the selected run at the time shown. A value in braces is written in the same language as the Conditions: `{kmh(car.speed):1}` is the speed in km/h with one decimal. The camera (`camera.x`...), the run's name (`{run.name}`) and the target's readout (`{target.readout}`) can be shown too; the Properties and functions list beside the editor shows every name.

## Video {#video}

File > Export to MP4 records the selected run from its start to its end as the game shows a replay, from one of the game's car cameras, without sound. It needs the In-game render (see [Graphics](graphics#render)). Its **Format** is AV1, the sharpest for the file size, or H.264, which plays on every device (phones and older PCs that cannot play AV1).
