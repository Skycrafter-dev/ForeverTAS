# Results

The Results panel shows the search of the tab you're looking at: Start and Stop, attempts and speed, and the current best with its inputs. **Keep** makes the best the TAS's base inputs.

In the result table, drag a column heading to change the order. Right-click a heading (or use **⋯** at the left) to choose which columns to show or reset the layout. Order and visibility are saved. If the columns don't fit, scroll them using the bar below; **Copy inputs** stays at the left.

## History {#history}

History lists the searches on this map, this TAS's first (**All TASes** shows every TAS's): one row per search, with when it ran, its target, its best result, how many restarts it made and how many of them gained on their base. A running search shows a green dot and its live best. Sort by best to compare searches, or type words in **Filter** to find one.

Click a search to see its restarts: a search without autorestart makes one, saved when it stops. Each has its result, its gain on the base it searched from, the race time of its result (**At**), the base revision it searched from, and when it ran. Click a restart to see its run in the race view; **Keep** makes it the base, **New TAS** starts a TAS from it. **Gains only** shows only the restarts that gained. **← Searches** (or Backspace) goes back to the list.

The restart list remembers its own column order and visibility. Drag a heading to reorder and right-click it to show, hide or reset columns. On a narrow panel, the visible scrollbar reaches the remaining columns without moving the selected restart's **Copy** button.

History reads nothing until it's shown, and then only what it shows: the list of searches, then the restarts of the search you open.

To take a search up again, a restart's details and its right-click menu have two menus:

- **Setup it searched with:** **Use in this tab** puts that search's whole setup into this tab (passes, target and its place, conditions, search, search end and autorestart, with that restart's pass seeds). **Save as a setup** adds it to your setups, **Copy settings code** copies it as a code.
- **Base it searched from:** the base inputs that restart started from. **Show in the race view**, **Copy inputs**, or **Make it the base** of this tab's TAS.

Older searches didn't keep their setup; their base is still there as long as their TAS is.

## Files {#files}

Searches are saved under `Documents/ForeverTAS/Scripts/Autorestarts`, or the folder chosen in Edit > Preferences > Results, for every tab: one folder per map, and in it one folder per search (each Start), with each restart's inputs as a text file and, in `bases`, each base the search started from. The map's folder also holds its TASes. **File name** names each restart's file: `{map}`, `{restart}`, `{date}`, `{time}` and `{result}` are filled in.

Choosing another folder moves nothing: the old folder keeps what it has. The TASes open in tabs are saved in the new folder too, and History and the TASes panel show what the new folder holds.
