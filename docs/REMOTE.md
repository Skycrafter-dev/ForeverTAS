# Remote searching

A search can run on other computers as well as this one: your own machines
(a Google Colab or Kaggle notebook, a rented GPU, another computer of yours),
and machines other people lend through groups and the public pool
(ForeverTAS@home). The window stays where it is; only the attempts run
elsewhere. Remote searches support every target, condition, pass and
search algorithm, and promotion.

Car-to-trigger distance, Stunts expressions
and conditions that read the last improvement's car require a worker with
the same build compatibility ID and the named feature. Groups (including the public pool) must
advertise the corresponding broker protocol before a client submits such a
job. Older workers still lend to ordinary jobs.

Last-improvement car fields use one ordered coordinator for all selected
devices, including compatible broker reservations, with every search
strategy. The coordinator hands out one attempt at a time, so several devices
are not faster than one here. If a broker or its workers cannot meet the requirements,
the search tells you which capability is missing instead of sending a
different search. Use a compatible room or local devices until the broker
or workers have updated.

Everything is in **Edit > Preferences > Remote**.

## This computer

The tab lists the graphics cards ForeverTAS can search on (a green dot: ready)
and the processor with its thread count. **What it lends to groups** sets
what the computer lends: its graphics card, and how many CPU threads.

## Your own machines

Turn on **Let machines join with a code**: ForeverTAS opens a room on the
relay and shows its pairing code, with the command to run on the other
machine. Each machine that joins is listed with what it lends (each GPU, its
CPU threads); every ticked part searches for every search started here,
beside this computer's devices. With several tabs (see [TABS.md](TABS.md)),
the machines search for one tab at a time: the tab shown when its search
starts, until that search stops; a tab that starts searching meanwhile
searches on this computer alone.

- **Google Colab:** **Open in Colab** opens the notebook of this version.
  It asks for the code (`CODES`) and the Packs folder in your Google Drive
  (`PACKS`), then fetches the worker kit, ForeverTAS and the GPU module for
  the card it gets.
- **Kaggle:** `worker/kaggle.ipynb`, with the Packs in a private dataset.
- **Docker** (a rented GPU, a server): `worker/Dockerfile`, with the Packs
  mounted at `/packs`:

  ```sh
  docker build -t forevertas-worker worker/
  docker run --rm --gpus all -v /path/to/TmForever/Packs:/packs:ro forevertas-worker CODES
  ```

- **Any computer with ForeverTAS:**
  `ForeverTAS --worker CODES --packs DIR [--name NAME] [--lend gpu,cpu] [--cpu-threads N]`.

`CODES` is everything the machine searches for, separated by commas: a room's
code, groups' invites, `public`. A machine lends its GPUs and CPU threads by
default (all threads but two for each GPU it feeds; a machine with no GPU
lends its CPU).

A machine in your room is a device of the search like a local GPU: it takes
its candidates from the search's one sequence and adopts the search's shared
best when promoting. A search on a remote CPU alone gives the result of the
same search here, on Linux and Windows alike, except with a custom target:
each device, and each thread of another machine, ranks its own attempts and
the search keeps the best of their bests, so a custom target whose runs can
each be better at something can end on a different one of them from run to
run. On this computer's CPU alone, every attempt is ranked in order and the
result is always the same.

## Groups and the public pool

People lend their computers to a **group**; a member's search uses the
group's machines as one more device. A community route can go to the
**public pool** (anyone lends, anyone searches); a competitive one stays in a
group of its own.

- **Members, no accounts.** Each ForeverTAS makes itself a member id and a
  secret once (kept in its settings), and has a name you pick (**Your name in
  groups**): the one groups show for your credit.
- **Groups.** **New group** makes one and shows its invite, one string to
  share (`GROUPID-KEY`). Whoever has it joins with **Join a group**. The owner
  can make a **New invite**, which retires the old one. The public pool is the
  group `public`: everyone can join it.
- **Lending.** **Lend this computer** on a group. ForeverTAS runs one worker
  process for every group it lends to, with the groups' addresses in its
  environment (never on its command line), in a sandbox: on Linux bubblewrap
  when it is installed (the system read-only, an empty home folder but for
  the Packs, the GPU modules and the app); on Windows an AppContainer (it
  reads the Packs, the app and its GPU modules, writes only its own folder,
  and reaches the internet). A GPU that does not work inside the sandbox is
  not lent; the CPU still is. Lending waits while this computer runs a search
  of its own on its GPU.
- **Searching with a group.** **Search with it** on a group: the group is one
  device of every search started here, whose machines come and go while it
  runs. A search never waits for a group: until a machine is given, it runs
  on its other devices (or waits, if it has none).
- **One machine, several places.** A machine searches for one place at a
  time, in this order: its own room, then its groups (in the order given),
  the public pool last. While it searches for one, the later ones are told it
  is busy; a search of an earlier one stops a later one's (its count and best
  handed in) and takes the machine.
- **Connections.** Lent machines and windows connect again after a drop (the
  network, a relay restart), and a running search carries on.
- **Credit.** **Who lent most**: the relay counts, per member, the attempts
  their machines reported and the hours they searched.

### What lending shares

A search's job carries its replay or challenge, its inputs and settings to the
machines that run it: the group members' machines, or anyone's in the public
pool. The window says so where the public pool is joined.

### What is checked

A best from another machine counts (and goes to the other machines) only
once it re-simulates here with its score: a dishonest machine can never make a
wrong best the search's result.
A build that still had approximate search may ask for it: the machine runs
that search on exact physics and says so in its log.
Attempt counts and credit are the machines' own word.

### Worth knowing

- Google Colab and Kaggle are meant for interactive use, and their terms
  limit some long, unattended or distributed uses. Lending one to the public
  pool for hours may put its account at risk: read their terms first.
- A machine searches only for the same ForeverTAS version as the window.
  Each release splits the public pool until lenders update; the window and
  the worker kit update themselves.

## TAS together

People TASing the same map can do it together, live, in a **session** on the
relay. Everyone owns their TASes: nobody edits someone else's (an edit
upstream wrecks the work downstream), but you can branch someone's TAS into
one of your own.

Everything is in the **TAS together** panel (View > TAS together; it opens as a tab
beside Base, Target, Passes, Search and Code, clear of the race view).

- **Your name:** the others see you by the name at the top of the panel
  (kept with your settings, the name your ForeverTAS@home groups see too).
  Starting and joining need one; in a session the **...** menu changes it,
  for everyone at once.
- **Starting:** **Start** makes a session on the shown tab's map (a name is
  optional; with ForeverTAS@home groups, **Show to** a group lists it for its
  members). The panel shows its invite, the group it is shown to (or "invite
  only"): **Copy invite** puts it on the clipboard (a notice says so).
- **Joining:** paste an invite and **Join**, or **Join** one of your groups'
  sessions (listed in the panel; **Refresh** lists them again). The session's
  map is rebuilt from its run code and checked (as a pasted run code is; one
  of more than 16,384 blocks only after **Build the map**, as that takes up to
  a minute and gigabytes of memory).
  When a tab already shows one of your TASes of that map, that tab is shown
  and nothing new is made; otherwise ForeverTAS asks where it opens: one of
  your TASes of that map as it is (the newest one is chosen first), or a new
  TAS from the start of the map; in a new tab or this one.
  **Open the session's map** asks again. A session that ends while this is
  asked closes the question.
- **What the others see of you:** every TAS of yours on the session's map
  (those in tabs and the others), each with its best (the latest best of a
  search in one of its tabs, else its base inputs), whether its tabs search
  and their attempts, its setup as a settings code (from a tab on it), your
  History rows on the map as they are saved, and where you are (the TAS the
  shown tab is on, its time on the timeline and your camera).
- **What you see of each person:** their TASes with their live bests and
  searches (rest the pointer on one for its card: its run seen from above,
  its best, its attempts, what its settings code holds), where they are, and
  everyone's History rows, newest first (result, gain on the TAS's row before,
  person, TAS, tab and restart, the base revision it searched from, when).
  Each person's **...** menu: **Go where NAME is** (your timeline and camera
  where theirs are), **Follow NAME** (keeps doing it; "Following NAME" shows
  over the race view with **Stop**), **Lend my computer to NAME**. Each TAS's
  **...** menu: **Branch into a TAS of yours**, **Use these settings in this
  tab** (its settings code read as a pasted one: the settings code window shows
  what changes and applies it once confirmed), **Copy settings code**.
- **Away:** someone whose connection dropped shows as away: grey, "Away:
  connection lost", where they were last seen, their TASes as last heard
  (searches no longer counted on), and nothing that needs them live (going
  where they are, following them) offered. Your own connection lost shows in
  full under the session's name while it connects again.
- **Branch:** on someone's TAS (their best) or on one of their History rows
  (its inputs are asked of them then): their inputs on the session's map, as
  a new TAS of yours or as the new base of one of yours (the same choice as
  opening a replay); their seed comes along. A new TAS is named for where it
  comes from: Alice's TAS "Nosebug" becomes your "Nosebug from Alice".
- **Their cars:** Graphics > Runs > **Show the others in TAS together as
  cars** (on by default) shows each person's run in the race view, simulated
  here: the best of the TAS they look at.
- **Lending:** **Lend my computer to NAME**, per person (in their **...**
  menu): your computer becomes one of their machines for their searches on the
  session's map (see below) until you turn it off or leave. Nobody lends
  without turning it on, and what a lent computer gets is what the session
  shares: the borrower's searches on other maps never reach it. The panel
  says what lending does now, on both sides, from the machines actually in
  the borrower's room: the lender sees "waiting for NAME's window to open a
  room", "your computer is joining NAME's room", "connected" with whether
  NAME's running search uses it, "waits" with why (this computer searching on
  its GPU, nothing set to lend, no Packs folder) or that NAME is away; the
  borrower sees how many of NAME's machines are connected and whether the
  running search uses them. A search uses the machines there when it starts:
  one already running keeps the machines it started with (stop and start it
  to use a machine lent since).
- **People.** Up to 16 in a session. Someone whose connection drops shows as
  away and connects again by itself (after 1, 2, 4 and 8 s, then every 15 s)
  as the same person; not back within a minute, they have left. A window the
  relay closes for sending too much connects again 15 s later. The person
  who started the session can end it for everyone (**...** > **End for
  everyone**, asked first: it can't be undone); otherwise it goes on while
  anyone is in, and ends two minutes after the last person goes (ten minutes
  if nobody ever joins). The same member joining from another window takes
  over from the first (which says so). **...** > **Leave** leaves; the panel
  then offers **Rejoin** while the session may go on, as the same person (the
  one who started it too). Ending says why: its host ended it, or everyone
  had left.
- **Invites:** `SESSIONID-KEY`, 8 and 16 letters, the last one a check of the
  others (about 74 random bits, never guessed). A mistyped invite (a letter
  wrong, missing or two swapped) is told at once, apart from one whose
  session has ended. A group's session shows its name, map, who is in and its
  invite to the group's members only (not in the public pool).
- **Nothing is kept.** The relay passes on what people send as it comes and
  keeps none of it: a newcomer gets each person's state from that person's
  window. While a session lives the relay holds only its invite's hash, the
  map's run code, who is who (a hash of each member's id and secret, and
  their number) and who dropped out when; a session shown to a group is also
  listed in the group with its invite (what the group's members join with)
  until it ends. When it ends, all of it is deleted.
- **Nobody acts for someone else.** What a person sends reaches the others
  as theirs, never as the relay's word (nobody can end the session, rename,
  add or remove people); a window bounds what it takes from the others (see
  Limits) and answers what they ask of it within a budget of its own, so
  nobody can make it send more than the relay takes.

## How it works

### Pieces

- **Worker:** `ForeverTAS --worker`, the app without its window
  (`src/app/remote/remote_worker.*`). It runs the search devices it is sent
  on its own GPUs and CPU, with its own copy of the Packs.
- **Hub:** the window's side (`src/app/remote/remote_hub.*`): the workers
  that joined, and a search device run on one of them or on a group.
  `RemoteSearch` (`remote_search.*`) is what the Remote tab drives.
- **Together:** `TogetherSession` (`src/app/remote/together_session.*`), a
  window's side of a TAS together session: it sends what the window shares
  and keeps what the others share as list models (people, their TASes, their
  history). `TogetherLink` (`src/app/together_link.*`) ties it to the tabs
  and TASes; the TAS together panel (`qml/LiveTasPanel.qml`) shows it.
- **Relay** (`relay/`, a Cloudflare Worker at `forevertas.tmtas.exchange`;
  `FOREVERTAS_RELAY` names another): both sides connect out to it, since
  notebooks and home computers accept no incoming connections. Rooms pass
  messages between a window and its machines; groups schedule lent machines.

No game file travels. A job names the environment packs of the window by
content hash; a machine whose packs differ refuses it, and the relay gives a
group's search only to machines whose packs agree. A machine runs only the
window's ForeverTAS version: a search must run the same everywhere.

### Rooms

`POST /rooms` gives a pairing code and a secret; the window connects to
`/rooms/CODE/client` with the secret, its machines to `/rooms/CODE/worker`.
The room passes a machine's messages to the window as `{from, message}` and
the window's `{to, message}` to that machine. It ends when its window leaves;
a room never joined by its window is forgotten after ten minutes.

| From | Message | What |
| --- | --- | --- |
| worker | `hello` | version, GPUs, CPU (name, threads), machine name, environment pack hashes |
| window | `job` | the search request, the replay or challenge, the device's share (limit, offset, stride) |
| worker | `claim` | the next block of candidate ids, asked a block ahead |
| window | `claimed` | the first id of that block |
| window | `baseline` | a better shared best to start from, pushed |
| worker | `live`, `statistics`, `progress` | the device's best (inputs, score, iteration), its counts, its stages |
| window | `stop`, `cancel` | the search ends |
| worker | `result` | the device's final best and counts |
| worker | `error` | why the job failed or was cancelled |

Over the internet a round trip is 20 to 200 ms while a GPU batch is about
10 ms, so the worker asks for claims a block ahead and keeps the last
baseline it was pushed: the GPU never waits for the network. A best carries
no car state, physics snapshot or timeline: the window rebuilds them by
simulating the inputs.

### Groups

The relay's groups (`relay/src/group.ts`) are built so that neither the
window's load nor the relay's traffic grows with the number of machines.

- **The coordinator** (one Durable Object per group) keeps the members and
  invites, each search's job and overall best, which machine searches for
  which search, and credit. A searching window connects to it.
- **Shards** (Durable Objects of up to 200 machines each) hold the machines'
  connections. A machine connects to the shard the coordinator places it in;
  a shard fetches a search's job once for all its machines and passes their
  messages up in one request every 100 ms.

A search, step by step:

1. **Start.** The window sends the job once. The coordinator gives the search
   machines (a free machine goes to the search with the fewest; a new search
   takes machines from the one with the most until the shares are even: a
   machine moved hands in its count and takes the other job; the machines an
   ordered search holds stay with it until it ends).
2. **Candidates.** Each part a machine lends (each GPU, its CPU threads) gets
   its own range of candidate numbers (`GroupSearch`,
   `src/app/remote/group_search.*`) and searches on its own, as a ForeverTAS
   started there would. Nothing is claimed while it runs.
3. **Silence.** A machine reports its speed once it has warmed up (and again
   when it doubles or halves), then sends nothing until it has a best worth
   sending. The window's attempt counter is the machines' speed times their
   time, corrected by the counts they hand in.
4. **Bests.** A machine sends a best only if it beats the search's overall
   best it knows, at most once per waiting period: at the end of a period it
   sends its latest best, if that still beats the overall one (improvements
   in between are superseded, not lost). The period is the search's machine
   count divided by a budget of 20 bests a second, at least one second, with
   a random offset per machine.
5. **Overall best.** The window checks one best at a time, always the best
   waiting, on its own thread with the map kept loaded. A new overall best
   goes down to every machine of the search (at most once a period, longer
   as the search has more machines): with promotion on, a machine adopts it
   as its baseline when it beats its own; either way it sends nothing that
   does not beat it.
6. **End.** Stop goes down to every machine; each hands in its count, and its
   best if it still beats the overall one. Credit is the counts handed in
   (speed times time for a machine that vanished).

A machine that dies is noticed when its connection closes. A search whose
window is gone stops after 60 s, unless the window comes back and carries
on; machines that never answer a stop are freed after 30 s. Idle connections
are kept by `ping` / `pong`, which Cloudflare answers without waking the
relay. The other way round, windows and machines (groups and rooms) ask every
30 s and give a connection up when two pings in a row brought nothing back.

Limits: in the public pool, two searches per member and 2000 machines per
search; per address, 20 new rooms, groups or memberships and 600 connections a
minute; messages up to 256 KB, jobs up to 1.9 MB.

Unlike rooms, a group's results are not reproducible run to run (machines
come and go), and a custom target is ranked per machine: each sends only its
improvements.

### The relay's group API

| Request | What |
| --- | --- |
| `POST /groups` `{name, member, secret, memberName}` | a new group: `{id, invite}` |
| `POST /groups/ID/join` `{invite, member, secret, memberName}` | membership (`public`: no invite) |
| `POST /groups/ID/invite` `{member, secret}` | the owner's new invite |
| `POST /groups/ID/leave` `{member, secret}` | membership ends |
| `GET /groups/ID/status?member&secret` | name, machines, searches, shards, credits |
| `WS /groups/ID/worker?member&secret` | a lent machine (placed in a shard) |
| `WS /groups/ID/client?member&secret` | a searching window (the coordinator) |

A window sends `{type: "search", id, job}` (`{type: "search", id, resume:
true}` when it connects again), `{type: "best", sample}` (a best it checked,
sent down to the machines) and `{type: "stop", search?}` (one that names another search is ignored). It gets `searching`,
`machines {count, perSecond, search}` (at most once a second), `batch {bests, finals,
failed, left}` (one message a batch), `resumed`, `gone` (the search ended
while it was away), `ended` and `error`.

A machine sends `hello`, `speed {search, perSecond}`, `best {search, live}`,
`final {search, iterations, seconds, live?}`, `error`, and `busy` / `free`
(searching for an earlier place). It gets `job {search, slot, cooldownMs,
best, job}`, `overall {search, best}`, `cooldown {search, cooldownMs}` and
`stop {search, moved?}`.

### TAS together sessions

A session is a Durable Object of its own (`relay/src/together.ts`). The
window's side is `TogetherSession` (`src/app/remote/together_session.*`: the
protocol, throttling, list models of the others' people, TASes and History
rows) under `TogetherLink` (`src/app/together_link.*`: the session tied to
the tabs and TASes, see [TABS.md](TABS.md)).

| Request | What |
| --- | --- |
| `POST /together` `{member, secret, memberName, name, map: {uid, name}, runCode, group?}` | a new session: `{id, invite, name}` (shown to `group` if the member is one of it) |
| `WS /together/ID?key&member&secret&name[&known=1]` | joining (`known`: the window has the map, which is not sent again) |
| `GET /groups/ID/sessions?member&secret` | the sessions a group shows: `[{id, invite, name, map, since, people: [{name, host?, away?}]}]` |

The map is a run code of the starting tab's map with no inputs (the map, its
seed, the state a second in, which the joining window checks), and `map.uid`
the map's key as TASes have it (the hash of everything the race reads from it).

| From | Message | What |
| --- | --- | --- |
| relay | `welcome` | your person (`p1`, `p2`...), whether you started it, the session (id, invite, name, map, its run code unless `known`), the people in and away |
| relay | `joined`, `away`, `left`, `renamed` | someone came in (`back`: again), dropped out, left (or did not come back in time), goes by a new name |
| relay | `closed`, `refused`, `error` | the session ended (`reason`: `host`, `empty`); a connection refused (`reason`: `ended`, `key`: not its invite, `member`, `full`); a message refused (too large, too many, unknown) |
| window | `update` | what changed, everything due in one: `tases` (the list: id, name), `bests` `[{tas, result, inputs, seed}]`, `settings` `[{tas, code}]`, `searches` `[{tas, searching, attempts, perSecond}]`, `history` (rows: `{id, tas, result, gain, source, at, rev}`), `position` `{tas, time, camera}` |
| window | `state` | everything: to a newcomer (`to`), or to everyone on connecting (again) |
| window | `ask`, `inputs` | `{to, row}`: a History row's inputs asked of its owner; `{to, row, inputs, seed}` or `{to, row, error}`: the answer |
| window | `lend`, `room`, `lent` | `{to, on}`: lending to someone starts or stops; `{to, code, secret}`: the answer, the room for its lenders (passed on as `{code}` only if `secret` is that room's); `{to, machines, used}`: the borrower telling a lender how many of their machines are in its room and whether a search uses them (when that changes) |
| window | `name`, `leave`, `close` | `{name}`: the name you go by from now on; leaving; ending the session for everyone (who started it) |

A window's message goes to everyone else in the session, or with `to` to that
person alone, marked with `from` (the relay's word, not the sender's) and
without any `event` it held: a message with `from` is a person's, one with
`event` the relay's. When someone joins (or comes back), every window answers
with its `state` to them.

A best carries its inputs only (zlib then base64 of the input script, about
1 KB for a typical run), never the map: the map is the session's, and `seed`
is the validation seed the run starts from (a TAS made from a replay has the
replay's). A History row carries no inputs: whoever branches it asks its
owner, who answers from its History folder. Branching rebuilds nothing: the
inputs open on the session's map file (rebuilt when joining, or by the
starting window from its own run code).

**Cost.** Cloudflare bills a Durable Object for the messages it receives
(20 are one request; 1 M requests a month are included, then $0.15 a
million), not for those it sends, and, with hibernation, for its time only
while it handles a message. So a window sends only what changed, at most 3
updates a second whatever changes: its position at most 3 times a second
while it changes (the last one always), a TAS's best every 2 s at most (the
latest), its settings every second, the TAS list every half second, History
rows every 2 s, a search's state when it starts or stops, when its speed
changes by a quarter, and every 30 s otherwise (the others count on at its
speed in between). Asks and their answers are one message each, only when
someone branches a row; however much the others ask, a window answers at most
one a second after a burst of 16. The relay keeps no timers (only alarms for those away
and for an empty session): it passes each message on at once and sleeps in
between. Measured (`forevertas-together-tests throttle`, a window as the app
drives it): scrubbing the timeline sends 3.0 messages a second, sitting
still none, two TASes searching and improving every 20 ms 0.5, typing a
TAS's name 2; the busiest realistic window (scrubbing with the camera moving
while two TASes search and improve) 3.0, and with a History row every 100 ms
and someone asking it for a row's inputs every 2 s as well, 3.3 (measured
again with the limits above: the same). For 100
people 4 hours a day, a month at 3.0 all the time is 131 M messages, 6.5 M
requests: $0.83 over the included million; at 3.3 all the time, 145 M
messages, 7.3 M requests: $0.94 ($1.09 if rooms and groups used the included
million up); half scrubbing and half searching, $0.43. The time billed
(5 ms a message at 128 MB) is under 0.1 M GB-s, within the 0.4 M included.

**Limits.** 16 people a session; per person a burst of 60 messages, then 10
a second, whatever they are (more are dropped and the window told; after 300
dropped the connection is closed, 4008; only leaving, and closing by its
host, are never dropped); an update at most 512 KB, a state 1 MB, an answer
with a row's inputs 512 KB, the map's run code 512 KB; per address, 20 new
sessions a minute (as groups) and the connections' limit; 50 sessions shown
by a group.

A window keeps within the relay's limit whatever the others do. It sends at
most 50 messages at once, then 8 a second, its updates first; what answers
the others (a state to someone who joined, a row's inputs, its room's code,
lending said again) waits in a queue and goes at most 16 at once, then one a
second (the same answer to the same person waits once; a person's asks wait
4 at most, more are dropped). It sends a best's inputs only up to 250 KB
packed, 2 MB unpacked and 32 times their packed size (64 KB at least): above,
the best goes with its result only; a camera over 1.5 KB not at all. What it
takes from the others is bounded the same way: inputs unpack to no more than
that (the rest of a stream is never unpacked) and to 4 M characters for all
of a person's TASes together (a best beyond goes without its inputs); 64
TASes a person, 100 History rows a message (500 kept a person); ids (TASes,
rows) of more than 64 characters are dropped, names cut to 100 characters,
results and gains to 40, sources and errors to 200, settings codes over 16 K
characters dropped.

**Lending in a session** goes through rooms. When Ann lends to Bob, her
window says so to his; his window opens a room for the people lending to him
(a room of its own, not the one of **Let machines join with a code**) if it
is not open and sends its code to Ann's window alone, with the room's secret:
the relay checks that the room is his and passes the code on without it, so
nobody can point Ann's computer at a room that is not theirs. Ann's computer
lends to that room as it lends to groups (the same worker process,
sandboxed, waiting while Ann searches on her own GPU), before her groups; its
machines say whose they are (Ann's person in the session, in their `hello`),
so that Bob's window counts each lender's machines and tells them. In
Bob's room it is one of his machines for his searches on the session's map
alone (the searches of the TASes the session shares: their map, inputs and
settings), its bests checked as his own machines' are; his searches on other
maps never use it. When anyone stops lending to Bob (or leaves), his room
closes, its machines leave it, and while others still lend a new room opens
(at most every 5 s) whose code goes to them: a code someone knew stops
working when they stop. The room closes once nobody lends to him. Lending
carries on by itself:

- Bob's room ends (its connection to the relay drops): his window opens a new
  one (at most every 5 s while it fails) and sends its code; Ann's computer
  lends to it.
- Ann's computer stops lending to Bob's room (its connection to it dropped,
  the room ended): her window asks Bob's for its room again (at most every
  15 s), and lends to the code it is given, the same one too.

### The worker kit

`worker/forevertas_worker.py` (standard library only) fetches a release of
ForeverTAS (`--version`, default the latest) and the GPU module for the card
it finds, unpacks the AppImage (notebooks and containers have no FUSE) and
runs `ForeverTAS --worker`. The notebooks and the Dockerfile run it.
`release.py publish` uploads the script and both notebooks with each
release, and the release notes link the Colab notebook of that version.

For developers, `--release FOLDER` runs a build's files from a folder (the
AppImage, `updates.json` and the modules, as `release.py build` writes them)
instead of a published release, and `--app` runs a given ForeverTAS.

### Checks

- `forevertas-remote-tests PACKS REPLAY [APP]`: a search on a remote worker
  gives exactly the result of the same search here (score, inputs, winning
  iteration and count), GPU or CPU; searches on
  several devices run to their end; a worker with other packs refuses. Modes
  (environment): `FTAS_REMOTE_RELAY` (through a room on the relay),
  `FTAS_REMOTE_CPU`, `FTAS_REMOTE_AS_APP` (the device as the window makes
  it), `FTAS_REMOTE_EXTERNAL` (a worker started on another computer),
  `FTAS_REMOTE_GROUP` (lent machines on a new group:
  `FTAS_REMOTE_LEND`), `FTAS_REMOTE_GROUP_EXTERNAL`,
  `FTAS_REMOTE_LENDING` (the window's side, through a dropped connection),
  `FTAS_REMOTE_MULTI` (one machine in a group and the public pool) and, on
  Windows, `FTAS_REMOTE_SANDBOX_PROBE`.
- `forevertas-remote-fault-tests MODE [PACKS REPLAY]`: the window, a lender and
  a TAS together session against a relay played by the test, which goes
  silent, claims scores that are not true, repeats jobs, sends malformed
  messages or drops connections. Modes: `silent`, `room`, `lender`,
  `session`, `machine`, `group`, `ordered`, `link`, `lives`, `pool`.
  `FOREVERTAS_RELAY_PING_MS`: how often a connection is asked whether it still
  lives (30000).
- `forevertas-together-tests RELAY_DIR MODE [PACKS APP]`: windows in TAS
  together sessions on a relay started for the test (`wrangler dev` in
  `relay/`, with short waits) or on `FOREVERTAS_RELAY`. Modes: `fanout`
  (creating, joining by invite and from a group's list, what each shares
  reaching the others, renames, leaving, closing), `throttle` (the messages a
  window sends while it scrubs, sits still, searches, renames, and all at
  once with History rows and asks, and the monthly cost they come to),
  `reconnect` (a dropped connection, a second window of the same member),
  `limits` (bad invites, a full session, sizes, a flood, a window the relay
  closed for too many messages coming back, an empty session ending), `rows`
  (a best's inputs and seed, a History row's inputs asked of its owner),
  `lending` (the room for lenders, separate from the window's own; its
  machines on the session's map only; a new code when someone stops; a room
  that is not the borrower's refused) and `resume` (lending carrying on after
  the borrower's room ends and after the lender's connection drops; with
  PACKS and APP the lent machine joins the room), `untrusted` (someone in the
  session passing messages off as the relay's, sending inputs that unpack to
  128 MB and texts and lists without end, flooding someone with asks from two
  windows). `FTAS_TOGETHER_LOG`: the log on the console.
- `forevertas-together-tests RELAY_DIR link PACKS REPLAY`: the window's side
  with its tabs, on the game: one window starts a session on its tab's map
  and searches; another ForeverTAS (the same program, its own settings and
  results) joins by invite, gets the map rebuilt and opens it as a TAS, sees
  the first window's TAS and live best, branches the best and a History row
  into TASes of its own (the row's inputs checked against the first window's
  file), sees its car, lends it its computer and leaves.
- `relay/together_check.mjs [BASE] [--short]`: TAS together on the relay
  itself, events forged in a person's message, rooms' codes checked, floods
  of closing and of binary messages included (`--short`: `wrangler dev` run with `--var TOGETHER_AWAY_MS:1500
  --var TOGETHER_EMPTY_MS:2500 --var TOGETHER_MAX_PEOPLE:4`).
- `relay/check.mjs` (rooms) and `relay/group_check.mjs [BASE]` (groups:
  membership and invites, a search's events, moved machines, a window back
  within its grace, the public pool's caps, credit), on the live relay or on
  `npx wrangler dev` (`http://127.0.0.1:8787`).
- `relay/lifecycle_check.mjs`: the coordinator, shards and sessions on a
  pretended Cloudflare, no relay needed (`npm run check:lifecycle`): events
  that arrive while a shard is being asked, a window's old connection ending
  late, counts out of bounds, what is left in storage.
- `relay/load_test.mjs BASE MACHINES SECONDS`: simulated machines improving
  about 100 times a second at first, sharing as the app's do. With 200, 1000
  and 3000 machines on `wrangler dev` (and 500 on the live relay), the relay
  received 20 to 28 bests a second (budget 20), the window 8 to 25 messages
  a second whatever the count, and the window's best was the best any
  machine found.
