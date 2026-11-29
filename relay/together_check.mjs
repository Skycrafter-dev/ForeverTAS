// TAS together sessions on a relay (node together_check.mjs [BASE] [--short]; `wrangler dev` gives
// http://127.0.0.1:8787). Creating a session (its map's run code, shown to a group), joining by invite, presence,
// what people send passed on to the others (or to one: a newcomer's state, lending, a row's inputs), never as the
// relay's own events, a room's code passed on only from its own window, the limits (size, speed, a full session,
// floods of anything, closing included), a connection replaced, someone dropping out and coming back, leaving, the
// host closing it, an empty session ending, and a group's members seeing its sessions. --short: the relay runs with short waits and a small session:
//   npx wrangler dev --var TOGETHER_AWAY_MS:1500 --var TOGETHER_EMPTY_MS:2500 --var TOGETHER_MAX_PEOPLE:4
import WebSocket from "ws";

const base = new URL(process.argv.slice(2).find((arg) => !arg.startsWith("--")) ?? "https://forevertas.tmtas.exchange");
const short = process.argv.includes("--short");
const http = (path) => new URL(path, base).toString();
const ws = (path) => { const url = new URL(path, base); url.protocol = base.protocol === "http:" ? "ws:" : "wss:"; return url.toString(); };
const post = async (path, body) => { const r = await fetch(http(path), { method: "POST", body: JSON.stringify(body) }); return { status: r.status, body: await r.json() }; };
const secret = () => crypto.randomUUID().replaceAll("-", "");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let failures = 0;
const expect = (what, ok) => { console.log(`${ok ? "ok  " : "FAIL"} ${what}`); if (!ok) ++failures; };
const started = Date.now();

// a socket whose messages queue up, read in order (next: the next one; until: the next one that matches)
function open(path) {
  // (wrangler dev: each connection its own address; Cloudflare refuses the header from outside)
  const socket = new WebSocket(ws(path), base.protocol === "http:"
    ? { headers: { "CF-Connecting-IP": `10.1.${Math.floor(Math.random() * 250)}.${Math.floor(Math.random() * 250)}` } } : {});
  const queue = [], waiting = [];
  socket.on("message", (data) => { const text = data.toString(); if (text === "pong") return; const value = JSON.parse(text);
    waiting.length ? waiting.shift()(value) : queue.push(value); });
  socket.closed = new Promise((resolve) => socket.on("close", (code, reason) => resolve({ code, reason: reason.toString() })));
  socket.on("error", () => {});
  socket.next = (ms = 5000) => queue.length ? Promise.resolve(queue.shift())
    : new Promise((resolve) => {
      waiting.push(resolve);
      setTimeout(() => { const at = waiting.indexOf(resolve); if (at >= 0) { waiting.splice(at, 1); resolve(null); } }, ms);
    });
  socket.until = async (test, ms = 5000) => {
    const end = Date.now() + ms;
    for (;;) { const left = end - Date.now(); if (left <= 0) return null; const m = await socket.next(left); if (!m || test(m)) return m; }
  };
  socket.quiet = async (ms = 700) => (await socket.next(ms)) === null;
  socket.drain = () => queue.splice(0);
  socket.ready = new Promise((resolve, reject) => { socket.on("open", resolve); socket.on("error", reject); });
  socket.json = (value) => socket.send(JSON.stringify(value));
  return socket;
}

const person = (name) => ({ member: secret(), secret: secret(), memberName: name });
const q = (m) => `member=${m.member}&secret=${m.secret}&name=${encodeURIComponent(m.memberName)}`;
const join = async (invite, who, extra = "") => {
  const [id, key] = invite.split("-");
  const socket = open(`/together/${id}?key=${key}&${q(who)}${extra}`);
  await socket.ready;
  socket.welcome = await socket.next();
  return socket;
};

const alice = person("Alice"), bob = person("Bob"), carol = person("Carol"), dave = person("Dave");
const runCode = "FT" + "測".repeat(3000); // (a run code: map and inputs as text)
const map = { uid: "kTfHUsjBzLEYhYAeyHjPxvTCNM3", name: "A01-Race" };

expect("a session needs its map's run code", (await post("/together", { ...alice, map })).status === 400);
const group = await post("/groups", { name: "Route 43", ...alice });
await post(`/groups/${group.body.id}/join`, { invite: group.body.invite, ...bob });
expect("a session shown to a group needs a member of it",
  (await post("/together", { ...carol, map, runCode, group: group.body.id })).status === 403);
const created = await post("/together", { ...alice, map, runCode, group: group.body.id });
const invite = created.body.invite;
expect(`a session is created (${created.status}, ${invite})`, created.status === 200 && /^[A-Z2-9]{8}-[A-Z2-9]{16}$/.test(invite ?? ""));
{
  // the invite's last letter checks the rest (a mistyped invite is told apart from an ended session's)
  const alphabet = "ABCDEFGHJKMNPQRSTUVWXYZ23456789", text = (invite ?? "").replace("-", "").slice(0, -1);
  let sum = 0;
  for (let index = 0; index < text.length; ++index) sum += (index + 1) * alphabet.indexOf(text[index]);
  expect("the invite's last letter checks the rest", alphabet[sum % 31] === (invite ?? "").slice(-1));
}

const a = await join(invite, alice);
expect("Alice is welcomed with the map, as p1 and its host",
  a.welcome?.event === "welcome" && a.welcome.you === "p1" && a.welcome.session.runCode === runCode &&
  a.welcome.session.map.uid === map.uid && a.welcome.people.length === 0);
const wrong = open(`/together/${invite.split("-")[0]}?key=AAAAAAAAAAAAAAAA&${q(dave)}`);
expect("a wrong key is refused, saying so", (await wrong.next())?.reason === "key" && (await wrong.closed).code === 4004);

const b = await join(invite, bob);
expect("Bob is p2 and sees Alice", b.welcome?.you === "p2" && b.welcome.people[0]?.name === "Alice" && b.welcome.people[0]?.host === true);
expect("Alice hears Bob join", (await a.next())?.event === "joined" && true);
b.json({ type: "name", name: "  Bobby  " });
const renamed = await a.next();
expect("a new name reaches everyone", renamed?.event === "renamed" && renamed.person.id === "p2" && renamed.person.name === "Bobby");
await b.until((m) => m.event === "renamed");
b.json({ type: "name", name: "Bob" });
await a.until((m) => m.event === "renamed");
await b.until((m) => m.event === "renamed");
b.json({ type: "lent" });
expect("telling a lender needs whom", (await b.until((m) => m.event === "error"))?.message?.includes("to whom"));

const listed = await (await fetch(http(`/groups/${group.body.id}/sessions?member=${bob.member}&secret=${bob.secret}`))).json();
expect(`the group's members see the session, who is in, its invite (${JSON.stringify(listed.sessions?.[0]?.people)})`,
  listed.sessions?.length === 1 && listed.sessions[0].invite === invite && listed.sessions[0].people.length === 2 &&
  listed.sessions[0].map.name === map.name);
expect("a stranger does not", (await fetch(http(`/groups/${group.body.id}/sessions?member=${carol.member}&secret=${carol.secret}`))).status === 403);

// what someone sends goes to everyone else, marked as theirs
a.json({ type: "update", tases: [{ id: "t1", name: "Nosebug line" }], position: { tas: "t1", time: 4200, camera: { slot: 2 } } });
const update = await b.next();
expect("Alice's update reaches Bob, from p1", update?.type === "update" && update.from === "p1" && update.tases[0].name === "Nosebug line");
expect("and not Alice herself", await a.quiet(400));
b.json({ type: "update", bests: [{ tas: "t9", result: "12.34", inputs: "eJzL" }], from: "p1" });
expect("nobody speaks for someone else", (await a.next())?.from === "p2");
// nor for the relay: an event in a person's message (closed, joined, left, welcome...) is not passed on
b.json({ type: "update", event: "closed", message: "forged", person: { id: "p1", name: "Mallory", host: true } });
const forged = await a.next();
expect("nobody speaks for the relay: a person's message reaches the others without its event",
  forged?.type === "update" && forged.from === "p2" && !("event" in forged));
b.json({ type: "state", to: "p1", event: "welcome", you: "p9" });
const forgedTo = await a.next();
expect("not even to one person", forgedTo?.type === "state" && forgedTo.from === "p2" && !("event" in forgedTo));

// to one person: a newcomer's state
const c = await join(invite, carol, "&known=1");
expect("a window that has the map is not sent it again", c.welcome?.you === "p3" && c.welcome.session.runCode === undefined);
await a.until((m) => m.event === "joined" && m.person.id === "p3");
await b.until((m) => m.event === "joined" && m.person.id === "p3");
a.json({ type: "state", to: "p3", tases: [{ id: "t1", name: "Nosebug line" }] });
expect("a state sent to Carol reaches her", (await c.next())?.type === "state");
expect("and only her", await b.quiet(400));
a.json({ type: "lend", on: true });
expect("lending says to whom", (await a.next())?.event === "error");
// a history row's inputs: asked of its owner, answered to the one who asked
c.json({ type: "ask", to: "p1", row: "s1:3" });
const ask = await a.next();
expect("Carol's ask for a row's inputs reaches its owner alone", ask?.type === "ask" && ask.from === "p3" && ask.row === "s1:3" &&
  await b.quiet(300));
a.json({ type: "inputs", to: "p3", row: "s1:3", inputs: "eJzL", seed: 7 });
const answer = await c.next();
expect("and the answer reaches her alone", answer?.type === "inputs" && answer.from === "p1" && answer.inputs === "eJzL" &&
  await b.quiet(300));
c.json({ type: "ask", row: "s1:3" });
expect("an ask says of whom", (await c.next())?.event === "error");
// a room's code reaches a lender only from that room's own window (its secret proves it, and goes no further)
const room = await post("/rooms", {});
c.json({ type: "room", to: "p1", code: room.body.code });
expect("a room's code without its secret is refused", (await c.next())?.event === "error");
c.json({ type: "room", to: "p1", code: room.body.code, secret: "0".repeat(48) });
expect("someone else's room is refused, and nothing reaches the lender",
  (await c.next())?.message?.includes("not a room of yours") && await a.quiet(300));
c.json({ type: "room", to: "p1", code: room.body.code, secret: room.body.secret });
const given = await a.next();
expect("a room of one's own reaches the lender, without its secret",
  given?.type === "room" && given.code === room.body.code && given.from === "p3" && !("secret" in given));
c.json({ type: "room", to: "p9", code: room.body.code, secret: room.body.secret });
expect("someone not here gets nothing", (await c.next())?.message?.includes("not here"));

// limits
a.json({ type: "lend", to: "p2", on: true, pad: "x".repeat(300) });
expect("a message too large is refused", (await a.next())?.message?.includes("too large"));
a.json({ type: "teleport" });
expect("an unknown message is refused", (await a.next())?.message?.includes("no such message"));
expect("and neither reaches anyone", await b.quiet(300));
for (let i = 0; i < 200; ++i) b.json({ type: "update", position: { tas: "t9", time: i, camera: {} } });
await sleep(1500);
const seen = a.drain().filter((m) => m.type === "update").length;
const told = b.drain().some((m) => m.event === "error" && m.message.includes("too many"));
expect(`a flood is cut short (${seen} of 200 passed on, the sender told)`, seen >= 55 && seen <= 90 && told);
c.drain();

// a connection replaced by the same member's new one: no one sees it go
const b2 = await join(invite, bob);
expect(`Bob's new connection replaces the old one (${(await b.closed).code})`, b2.welcome?.you === "p2");
const backAgain = await a.until((m) => m.event === "joined" || m.event === "away");
expect("the others see him back, never away", backAgain?.event === "joined" && backAgain.back === true);

// dropping out: away, then (not back in time) left; back later, the same person
b2.terminate();
const away = await a.until((m) => m.event === "away" || m.event === "left");
expect("Bob's dropped connection shows him away", away?.event === "away" && away.person.id === "p2");
if (short) {
  expect("away too long, he has left", (await a.until((m) => m.event === "left", 4000))?.person?.id === "p2");
  const b3 = await join(invite, bob);
  expect("coming back later, he is p2 again", b3.welcome?.you === "p2");
  await a.until((m) => m.event === "joined");
  const d = await join(invite, dave);
  const e = await join(invite, person("Eve"));
  expect(`a full session refuses (${e.welcome?.message})`, e.welcome?.event === "refused");
  d.close();
  b3.json({ type: "leave" });
  expect("leaving: the others see him go", (await a.until((m) => m.event === "left" && m.person.id === "p2"))?.event === "left");
} else {
  const b3 = await join(invite, bob);
  expect("back within the wait, he is p2 again", b3.welcome?.you === "p2" && (await a.until((m) => m.event === "joined"))?.back === true);
  b3.json({ type: "leave" });
  expect("leaving: the others see him go", (await a.until((m) => m.event === "left" && m.person.id === "p2"))?.event === "left");
}

// floods of anything are cut short: closing by someone not its host, messages that are not text
for (const [what, message] of [["asking to close it", JSON.stringify({ type: "close" })], ["binary messages", Buffer.from([1, 2, 3])]]) {
  const m = await join(invite, person("Mallory"));
  for (let i = 0; i < 400; ++i) m.send(message);
  const closed = await Promise.race([m.closed, sleep(5000).then(() => null)]);
  expect(`a flood of ${what} by someone not its host closes their connection (${closed?.code})`, closed?.code === 4008);
  await a.until((m2) => m2.event === "away" || m2.event === "left");
}
a.drain();
c.drain();

// closing: the host only
c.json({ type: "close" });
expect("only the host closes the session", (await c.until((m) => m.event === "error"))?.message?.includes("only"));
a.json({ type: "close" });
expect("the host closes it: everyone is told why", (await c.until((m) => m.event === "closed"))?.reason === "host" && (await c.closed).code === 4001);
const late = await join(invite, dave);
expect("an ended session refuses", late.welcome?.event === "refused" && late.welcome.reason === "ended");
const after = await (await fetch(http(`/groups/${group.body.id}/sessions?member=${bob.member}&secret=${bob.secret}`))).json();
expect("and the group no longer shows it", after.sessions?.length === 0);

if (short) {
  // a session everyone left ends after its wait; until then someone can come back
  const second = (await post("/together", { ...alice, map, runCode })).body.invite;
  const s1 = await join(second, alice);
  s1.terminate();
  await sleep(1000);
  const s2 = await join(second, alice);
  expect("back before the empty session's end, it carries on", s2.welcome?.event === "welcome" && s2.welcome.you === "p1");
  s2.json({ type: "leave" });
  await sleep(3500);
  expect("left empty, the session ends", (await join(second, alice)).welcome?.event === "refused");
}

console.log(`${failures === 0 ? "all passed" : `${failures} failed`} (${((Date.now() - started) / 1000).toFixed(1)} s)`);
process.exit(failures === 0 ? 0 : 1);
