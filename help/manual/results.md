# Results

The Results panel shows the search of the tab you're looking at: Start and Stop, attempts and speed, and the current best with its inputs. **Keep** makes the best the TAS's base inputs.

## History {#history}

Every search makes one row per restart: a search without autorestart makes one row, added when it stops, and a running search shows a live row. Each row has its result, its gain on the base it searched from, the race time of its result (**At**), its TAS, tab, search and restart, and when it ran. Click a row to see its run in the race view; **Keep** makes it the base, **New TAS** starts a TAS from it.

Sort by result to compare restarts, filter by words, or show only the restarts that gained. **Only this search** (in the chosen row's details, or its right-click menu) shows only the restarts of that row's search.

## Files {#files}

Searches are saved under `Documents/ForeverTAS/Scripts/Autorestarts`, or the folder chosen in Edit > Preferences > Results, for every tab: one folder per map, and in it one folder per search (each Start), with each restart's inputs as a text file. The map's folder also holds its TASes. **File name** names each restart's file: `{map}`, `{restart}`, `{date}`, `{time}` and `{result}` are filled in.

Choosing another folder moves nothing: the old folder keeps what it has. The TASes open in tabs are saved in the new folder too, and History and the TASes panel show what the new folder holds.
