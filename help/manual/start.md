# How a TAS is made

A TAS is a run you build piece by piece, with the computer's help. You drive or write a run, tell ForeverTAS what "better" means for one part of it, and let a search try thousands of small changes to that part. You keep what works and move on to the next part.

## The loop {#loop}

Every part of a TAS goes round the same loop:

1. **Base**: the inputs you start from. Drive them, paste them, or keep an earlier result.
2. **Target**: what makes a run better here: more speed at a moment, an earlier time into a box, a closer pass by a point.
3. **Passes**: what each attempt may change, and where (its time window).
4. **Search**: press **Start**. ForeverTAS changes the inputs, simulates every attempt exactly, and remembers the best attempt so far.
5. **Keep**: when a result is good, **Keep** makes it the new base. Then the next part.

[[diagram:core-loop]]

The search is fast but blind: it doesn't know what a corner is, only which attempt scored higher. You are the one who knows what the run should do. The better the base, the target and the window, the faster it finds something good.

## A good base matters most {#base}

The search changes the inputs a little at a time. It finds runs near the one you gave it far more easily than runs that are different. A run that already takes the right line, even slowly, is worth more than any setting: drive it yourself, slowed down if you need to, and let the search improve it.

## Small steps {#steps}

A search climbs by small improvements: each new best only has to be a little better than the last. Targets that reward every small step (a bit faster, a bit closer) climb well. Targets that only reward success (the run reaches the box or it doesn't) give the search nothing to climb until one attempt succeeds outright.

[[diagram:improvement-steps]]

When the base doesn't reach what you want yet, aim for something it can get closer to first (a **Point**, or **Closer to a checkpoint**), then switch to the target you really want.

## Many tries {#tries}

A search follows the first improvements it finds and can end up stuck on a run that is only good locally. Several searches from the same base often end in different places: see [Restarts](searching#restarts).
