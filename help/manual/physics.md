# Physics

## Every search is exact {#exact}

Every attempt runs the game's physics exactly, on the processor and on graphics cards. What a search finds is what the game does.

Versions before 0.5.2 could also search on a faster, approximate copy of the physics. Tabs, setups and searches saved for that open as before and search on exact physics; ForeverTAS says so once.

## Every result is checked {#checked}

Every best saved in History has been simulated on this computer, on its CPU: results from a graphics card and from other computers are all simulated again here.

## The physics code {#debugger}

The Code panel steps through the **Reference** engine (the Reference backend: a readable version of the game's physics) on the selected run, tick by tick or line by line, with watched variables and live edits. It is for understanding how the game computes something. Edits only change the Code panel's own run; searches and the race view never use them.
