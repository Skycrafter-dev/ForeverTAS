# Physics

## Exact and approximate {#approximate}

**Exact** runs the game's physics exactly in every attempt. **Approximate** runs attempts on a faster, approximate copy of the physics: more attempts per second, slightly different numbers.

[[diagram:approximate]]

Each time the approximate physics finds a new best, ForeverTAS simulates that run again on exact physics, and that is the result you get (see [Every result is exact](physics#checked)). The Results show what the approximate physics expected, what exact physics gave, and the **drift**: how far apart, in millimetres, the two runs ended up. Drift near zero means the approximate physics follows the real run closely on this part of the map; when it grows large, the approximate bests don't hold up, and Exact is the better choice there.

Before it searches, an approximate search scores your base run on both physics. If the two scores are further apart than **Tolerance** (1% unless you change it), the approximate physics can't follow your run and the search stops with a message instead of finding "bests" that don't hold up. Raise Tolerance when small differences don't matter for your target; **Off** never stops.

## Every result is exact {#checked}

Every best saved in History has been simulated on this computer, on its CPU, with exact physics: results from a graphics card, from the approximate physics and from other computers are all simulated again here. While a search on other computers runs with approximate physics, its best shows what they reported until it is checked at the end.

## The physics code {#debugger}

The Code panel steps through the **Reference** engine (the Reference backend: a readable version of the game's physics) on the selected run, tick by tick or line by line, with watched variables and live edits. It is for understanding how the game computes something. Edits only change the Code panel's own run; searches and the race view never use them.
