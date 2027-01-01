# Passes

A pass is one kind of change the search makes to the inputs. Each attempt applies every pass in the list, in order: the first changes the base inputs, the next changes what the first made, and so on. Then the attempt is simulated and scored.

[[diagram:passes-chain]]

Each attempt draws new random changes: two attempts are almost never alike.

## Time window {#window}

Each pass only changes inputs inside its time window. Everything before and after stays exactly as it is.

The window is the most important setting you have. A change in the inputs has consequences that grow with time: a tiny steering change two seconds before a jump can wreck the jump, while the same change close to it only nudges it. Changes long before the moment the target looks at have big, mostly harmful effects later, so the search rarely finds a better run with them; changes just before it make small adjustments, which are often improvements.

[[diagram:butterfly]]

So start the window early enough to change what sets the moment up (the entry of a corner, the approach of a jump), but no earlier: every extra second gives the search more to try and less chance of finding what matters. Several passes can each have their own window; **chained** windows (the link button) move together. A pass's window is set like the target's: see [Setting a window](targets#window).

## Seeds {#seeds}

Each pass's random choices start from its seed. Start picks new seeds each time unless **Randomize pass seeds on Start** is off.

With the same seeds and settings, a search makes the same attempts again when every attempt starts from the base (**Build on each new best** off), or when it runs on one thread (Reference or CPU Optimized). With **Build on each new best** on and several threads or a graphics card, which best later attempts start from depends on timing, so the attempts differ from one search to the next.

## Added inputs {#insertion}

Adds new inputs at random times in the window: a steering value, or a flip of acceleration or brake. Each lasts a random time up to its longest hold, then goes back to what the run had at the end of the hold.

For steering, raise **Held at least** to keep each new input in place for a minimum
time. The pass only picks starts with enough time left. Leave it at zero for the
old behavior, including insertions that last until the next steering input.

[[diagram:pass-insertion]]

It finds inputs the run doesn't have: a small steer at the right tick, a short release, a brake tap. Few insertions per attempt make small steps that are easy to build on; many make big jumps that rarely all help at once.

## Input changes {#perturbation}

Takes inputs the run already has in the window and changes them: moves them earlier or later and gives them a new value. Acceleration and brake inputs, when allowed, are flipped: a press becomes a release, and the other way round.

[[diagram:pass-perturbation]]

Small shifts and changes refine what the run does. With large shifts and changes, the run can end up on a different line entirely: only its rough shape remains.

## Removed inputs {#deletion}

Removes random inputs in the window. Removing a steering input keeps the steering from before it; removing a release keeps the key pressed until the next input. So one deleted line can change the run a lot.

[[diagram:pass-deletion]]

Inputs that do nothing or cost time go, and without them the car may take a different line.

## Smooth steering {#smooth}

Adds smooth bumps to the steering: each bump turns the steering by some amount at a random moment and fades out to nothing at its radius on both sides, in a smooth curve.

[[diagram:pass-smooth]]

Use it where the steering should change gradually, as a driver's hands would: long sweeping corners, or tricks that need a steady hand. It writes one steering input on every tick of a bump, so a kept result has many steering lines, and the other passes then work on those many small inputs.

## Random steering {#random}

Gives every steering input already in the window a new random value. It ignores what the run did there: a way to explore when you don't know what the steering should be. It only changes steering inputs that exist: where the run has few, add some first (Input insertion or Smooth steering). Usually followed by passes that refine.

[[diagram:pass-random]]
