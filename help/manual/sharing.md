# Sharing

## Run codes and settings codes {#codes}

A **run code** is a map and inputs as one line of text: paste it anywhere (a chat, a message), and anyone with ForeverTAS opens the run, even without the map file. They still need ForeverTAS set up with their game's Packs folder, since the map's blocks come from it. **Share run** (Results, History, the TASes panel, the Edit and tab menus) copies one.

A **settings code** is a tab's passes, target, conditions and search: pasting one shows what it changes before applying it. A settings code made on another map carries that map's places and times (a box, a point, the windows): check them before searching. A code's box, shape or pose never changes the map's own: when the map has a different one of the same name, the code's comes in beside it as "Box 1 2".

Copy them from the Edit menu, a tab's menu, Results or History; paste with Ctrl+V or drop them on the window.

## Other computers {#remote}

A search can run on other computers as well as this one. Only the attempts run elsewhere: the window, the TASes and the History stay here, and every result is simulated again here before it counts (see [Every result is exact](physics#checked)). Everything is in **Edit > Preferences > Remote**.

- **Room**: a link between this computer and machines of yours.
- **Group**: people who lend their computers to each other, joined with an **invite**.
- **Public pool**: the group anyone can join.
- **Credit**: how much each member has lent (speed × time); groups list who lent most.

### Your own machines

Turn on **Let machines join with a code**: this opens a room, with a code and a command. Run the command on another computer with ForeverTAS, or use **Open in Colab** for a Google Colab notebook (it asks for your Packs folder in your Drive, and the code). Machines in your room search for every search started here, beside this computer.

The code, the command and your groups' invites show as dots until you click the eye beside them (handy when you stream); ForeverTAS keeps your choice, and **Copy** and **Copy code** copy them either way.

### Groups

**Create** a group and give its invite to the people you want in it, or paste an invite and **Join**. You can lend this computer to your groups (its CPU threads, its graphics card) and search with the computers the members lend. Lending pauses while this computer searches on its own graphics card.

What others see: a search on a group's computers sends its map, inputs and settings to them; in the public pool, that means strangers. Keep competitive routes in a group of your own. Lending runs a separate ForeverTAS process that only simulates attempts, sandboxed where the system allows it (bubblewrap on Linux, an AppContainer on Windows), with the Packs folder read-only.

### Lending in TAS together

In a TAS together session, **Lend my computer** (on a person) lends this computer to that one person's searches on the session's map, for as long as the session lasts or until you turn it off. It doesn't need a group: see [TAS together](together).
