# Tabs and TASes

- A **map** is a track. It owns the History: every search on it, whatever its TAS.
- A **TAS** is a run you work on, on one map: its base inputs and every change of them. Each change of the base is a **revision**, numbered from 1, with where it came from (a replay, a kept result, an edit, a branch).
- A **tab** shows one TAS with a setup of its own: passes, target, conditions, search. Two tabs on the same TAS share its base, so you can try two setups on the same run side by side.

[[diagram:tabs-model]]

A TAS can also hold a setup of its own (**Save setup to TAS**): new tabs on it start from it.

**Duplicate** (a tab's menu) opens a copy in a new tab: a TAS of its own, branched from the tab's base, with the same setup. To show the same TAS in two tabs, open it from the TASes panel.

A tab keeps searching while another is shown. Rest the pointer on a tab to see its run and how its search goes. A new tab starts empty: open a map or replay in it, or paste a run code.

Opening a map or replay while the tab has something asks which TAS (a new one, or one of yours on that map) and which tab. **Remember my choice** opens them that way from then on without asking. **Preferences > Questions** changes what it does, or brings the question back with **Ask each time**; the same goes for **Don't ask again** on replacing the base inputs with a replay's and on closing a tab that is searching.

**Keep**, in any tab, makes the chosen inputs the TAS's base for every tab on it. A search already running goes on from the base it started with; its next restart uses the new one.

**Branch** (TASes panel) starts a new TAS from another's base inputs up to the time shown: try a different line from there without losing the first.

**Undo** (Ctrl+Z) takes back the changes made in the tab shown, since it was last shown. **Undo keep** brings back the base from before the last Keep; every older base stays in the TAS's history. In the TASes panel, the **Lineage** lists every base a TAS had: click one to see it in the race view, and **Make it the base** to go back to it (a new revision, the later ones kept).
