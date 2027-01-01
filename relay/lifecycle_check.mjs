// The coordinator and the sessions on a pretended Cloudflare (node lifecycle_check.mjs: no relay, no network; needs
// `npm install`): what depends on the order of events, and what is left in storage, neither of which a client on a
// real relay can see.
import { build } from "esbuild";
import assert from "node:assert/strict";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

globalThis.WebSocketRequestResponsePair = class {};
const folder = mkdtempSync(join(tmpdir(), "forevertas-relay-"));
const built = await build({
  stdin: { contents: 'export { Group, Shard, Together } from "./src/index.ts";', resolveDir: fileURLToPath(new URL(".", import.meta.url)) },
  bundle: true, format: "esm", write: false,
});
writeFileSync(join(folder, "relay.mjs"), built.outputFiles[0].text);
const { Group, Shard, Together } = await import(pathToFileURL(join(folder, "relay.mjs")).href);
rmSync(folder, { recursive: true });

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let checks = 0;
const check = (value, message) => { assert.ok(value, message); ++checks; console.log("ok  ", message); };

class Socket {
  sent = []; closed = null; attachment = null;
  constructor(tags) { this.tags = tags; }
  send(text) { this.sent.push(JSON.parse(text)); }
  close(code, reason) { this.closed ??= { code, reason }; }
  serializeAttachment(value) { this.attachment = structuredClone(value); }
  deserializeAttachment() { return structuredClone(this.attachment); }
  events(name) { return this.sent.filter((m) => m.event === name || m.type === name); }
}
class State {
  data = new Map(); sockets = []; alarm = null;
  storage = {
    get: async (key) => structuredClone(this.data.get(key)),
    put: async (key, value) => {
      for (const [k, v] of typeof key === "string" ? [[key, value]] : Object.entries(key)) this.data.set(k, structuredClone(v));
    },
    delete: async (key) => { for (const k of [key].flat()) this.data.delete(k); },
    list: async ({ prefix }) => new Map([...this.data].filter(([k]) => k.startsWith(prefix)).map(([k, v]) => [k, structuredClone(v)])),
    getAlarm: async () => this.alarm, setAlarm: async (at) => { this.alarm = at; }, deleteAlarm: async () => { this.alarm = null; },
    deleteAll: async () => { this.data.clear(); },
  };
  setWebSocketAutoResponse() {}
  getWebSockets(tag) { return this.sockets.filter((s) => !s.gone && (!tag || s.tags.includes(tag))); }
}

const hello = { type: "hello", version: "9.9", packs: {}, gpus: [{ name: "T4" }], cpu: { threads: 2 } };
const machine = (id, more = {}) => ({ id, member: "b", shard: 0, hello, search: null, stopping: false, since: 0, perSecond: 0, failedFor: [], ...more });
const search = (id, more = {}) => ({ id, member: "a", version: "9.9", instance: "i" + id[0], packs: {}, slots: 0, cooldownMs: 1000, best: null, lost: 0, stopping: 0, ...more });
const A = "a".repeat(32), B = "b".repeat(32), job = { version: "9.9", request: {} };

// a group whose shard answers when the check lets it
function group(entries, onShard = async () => new Response("{}")) {
  const state = new State(), asked = [];
  state.data.set("id", "GROUP222"); state.data.set("name", "Test");
  for (const entry of entries) state.data.set(`${"slots" in entry ? "search" : "machine"}:${entry.id}`, entry);
  for (const entry of entries) if ("slots" in entry) state.data.set(`job:${entry.id}`, JSON.stringify(job));
  const env = { SHARDS: { idFromName: (name) => name, get: (name) => ({ fetch: async (url, init) => {
    const body = JSON.parse(init.body), path = new URL(url).pathname, shard = Number(name.split("/")[1]);
    asked.push({ path, body, shard });
    return onShard(path, body, shard);
  } }) } };
  const object = new Group(state, env);
  const window = (id) => { const s = new Socket(["client"]); s.attachment = { member: "a", search: id }; state.sockets.push(s); return s; };
  return { state, object, asked, window, get: (key) => state.data.get(key) };
}
const say = (object, socket, message) => object.webSocketMessage(socket, JSON.stringify(message));

// a window that starts another search leaves none behind
{
  const g = group([]), w = g.window(null);
  await say(g.object, w, { type: "search", id: A, job });
  await say(g.object, w, { type: "search", id: B, job });
  check(!g.get(`search:${A}`) && !g.get(`job:${A}`), "the search a window left for another is stopped");
  check(g.get(`search:${B}`)?.stopping === 0 && w.events("ended").length === 0, "the new one runs, and the window hears no end");
}
// a search nothing serves any more (left by an earlier relay) ends after the grace
{
  const g = group([search(A)]);
  await g.object.alarm();
  const lost = g.get(`search:${A}`)?.lost;
  check(lost > 0 && g.state.alarm > 0, "a search without a window waits for it, with an alarm set");
  g.state.data.set(`search:${A}`, { ...g.get(`search:${A}`), lost: Date.now() - 61_000 });
  await g.object.alarm();
  check(!g.get(`search:${A}`), "and ends after the grace");
}
// the old connection's end, noticed after the window is back, does not count as the window gone
{
  const g = group([search(A)]), old = g.window(A), back = g.window(null);
  await say(g.object, back, { type: "search", id: A, resume: true });
  check(back.events("resumed").length === 1 && old.closed?.code === 4000, "a window back on a new connection replaces the old one");
  await g.object.webSocketClose(old);
  check(g.get(`search:${A}`).lost === 0, "the old connection's end leaves the search alone");
  const late = g.window(A);
  await g.object.webSocketClose(late);
  check(g.get(`search:${A}`).lost === 0, "nor does another one's, while a window serves it");
  late.gone = old.gone = true;
  await g.object.webSocketClose(back);
  check(g.get(`search:${A}`).lost > 0, "the last one's end does");
}
// a search stopped while another's machines are being given is not written back
{
  let release; const held = new Promise((r) => { release = r; });
  const g = group([search(A), search(B), machine("m1"), machine("m2")],
    async (path, body) => { if (path === "/assign" && body.search === A) await held; return new Response("{}"); });
  const wa = g.window(A), wb = g.window(B);
  await say(g.object, wa, { type: "best", inputs: [], sample: {} });
  const pass = g.object.schedule();
  await sleep(20);
  const other = g.get("machine:m1").search === B ? "m1" : "m2";
  check(g.get(`machine:${other}`).search === B, "both searches have their machine stored before any shard is asked");
  await say(g.object, wb, { type: "stop" });
  release(); await pass; await sleep(250);
  check(!g.get(`search:${B}`) && wb.events("ended").length === 1, "a search stopped meanwhile ends");
  check(!g.asked.some((a) => a.path === "/assign" && a.body.search === B), "its machine never gets its job");
  check(g.get(`machine:${other}`).search !== B && !g.get(`machine:${other}`).stopping, "and is free for another");
}
// a machine that leaves while a pass waits stays gone
{
  let release; const held = new Promise((r) => { release = r; });
  const g = group([search(A), machine("m1"), machine("m2"), machine("m3")],
    async (path) => { if (path === "/assign") await held; return new Response("{}"); });
  g.window(A); g.window(B);
  const pass = g.object.schedule();
  await sleep(10);
  await g.object.machineGone("m3");
  g.state.data.set(`search:${B}`, search(B));
  release(); await pass; await sleep(250);
  check(!g.get("machine:m3"), "a machine that left while jobs were given stays gone");
}
// a shard that cannot be reached costs its own machines their job, not the other searches' machines theirs
{
  for (const closes of [true, false]) {
    let broken = true;
    const g = group([search(A), search(B), machine("m1"), machine("m2", { shard: 1 })], async (path, body, shard) => {
      if (broken && shard === 0 && (path === "/assign" || !closes)) throw new Error("Network connection lost.");
      return new Response("{}");
    });
    g.window(A); g.window(B);
    await g.object.schedule();
    const given = g.asked.filter((a) => a.path === "/assign" && a.shard === 1);
    check(given.length === 1 && g.get("machine:m2").search === given[0].body.search, "the other shard's machine gets its job");
    check(g.get("machine:m1").search === null && !g.get("machine:m1").stopping, "the unreachable one's is nobody's");
    if (closes) {
      check(g.asked.some((a) => a.path === "/close" && a.body.machine === "m1") && g.get("machine:m1").hello === null,
        "it is let go, to connect again, and given nothing until then");
    } else {
      check(g.get("machine:m1").hello !== null, "one that cannot be let go either can be given a search");
      broken = false;
      await g.object.schedule();
      check(g.get("machine:m1").search !== null, "and is, once its shard answers");
    }
  }
}
// a machine that cannot be told to move goes on with its search
{
  let broken = true;
  const g = group([search(A), search(B), machine("m1", { search: A }), machine("m2", { search: A, shard: 1 })],
    async (path) => { if (broken && path === "/deliver") throw new Error("Network connection lost."); return new Response("{}"); });
  g.window(A); g.window(B);
  await g.object.schedule();
  check(["m1", "m2"].every((id) => g.get(`machine:${id}`).search === A && !g.get(`machine:${id}`).stopping),
    "a move its machine was not told of is taken back");
  broken = false;
  await g.object.schedule();
  check(["m1", "m2"].filter((id) => g.get(`machine:${id}`).stopping).length === 1, "and made once it can be told");
}
// a search stopped while its machines cannot be told still ends after the grace
{
  const g = group([search(A), machine("m1", { search: A })],
    async (path) => { if (path === "/deliver") throw new Error("Network connection lost."); return new Response("{}"); });
  await say(g.object, g.window(A), { type: "stop" }).catch(() => {});
  check(g.get(`search:${A}`).stopping > 0 && g.state.alarm > 0, "a stop its machines did not hear has its grace");
}
// an ordered search keeps its machines when another search starts
{
  const requires = { protocol: 2, abi: "9.9:x", features: ["lastImprovementCar"] };
  const reservation = (slot) => ({ slot, deadline: 0, ready: true, job: "j" });
  const g = group([search(A, { ordered: true, ownerToken: "t", requires }), search(B),
    machine("m1", { search: A, reservation: reservation(0) }), machine("m2", { search: A, reservation: reservation(1) })]);
  const w = g.window(A); w.attachment.ownerToken = "t"; g.window(B);
  await g.object.schedule();
  check(w.events("ordered-left").length === 0 && !g.get("machine:m1").stopping && !g.get("machine:m2").stopping,
    "an ordered search's machines are not moved to another");
}
// a machine's counts within what is possible
{
  const g = group([search(A), machine("m1", { search: A, since: Date.now() - 2000 })]), w = g.window(A);
  await g.object.fromMachine("m1", { type: "speed", search: A, perSecond: 1e300 });
  check(g.get("machine:m1").perSecond <= 1e7, "a made-up speed is bounded");
  await g.object.fromMachine("m1", { type: "final", search: A, iterations: 1e300, seconds: 1e300 });
  g.object.flushOutbox();
  const credit = g.get("credit:b");
  check(w.events("batch")[0].finals[0].iterations <= 3e7 && credit.attempts <= 3e7 && credit.seconds <= 3, "and a made-up count, and its credit");
}
// a stop that overtakes the job in the shard
{
  const state = new State(); let release; const held = new Promise((r) => { release = r; });
  const up = [];
  const shard = new Shard(state, { GROUPS: { idFromName: (n) => n, get: () => ({ fetch: async (url, init) => {
    if (url.includes("/job?")) { await held; return new Response(JSON.stringify(job)); }
    up.push(...JSON.parse(init.body).items); return new Response("{}");
  } }) } });
  const s = new Socket(["m1"]); s.attachment = { group: "G", machine: "m1" }; state.sockets.push(s);
  const post = (path, body) => shard.fetch(new Request(`https://shard/${path}`, { method: "POST", body: JSON.stringify(body) }));
  const assigning = post("assign", { group: "G", search: A, instance: "i", assigned: [{ machine: "m1", slot: 0 }], cooldownMs: 1000, best: null });
  await sleep(10);
  await post("deliver", { group: "G", machines: ["m1"], message: { type: "stop", search: A }, tags: {} });
  release(); await assigning; await sleep(150);
  check(s.sent.length === 0 && up.some((item) => item.message?.type === "final" && item.message.search === A), "a machine stopped before its job came gets no job");
}
// a session that ended leaves nothing in storage
{
  const state = new State(), session = new Together(state, {});
  state.data.set("meta", { id: "S", group: "" }); state.data.set("run", "code");
  const people = ["p1", "p2"].map((id) => { const s = new Socket([id]); s.attachment = { id, who: id, name: `Name ${id}`, host: id === "p1" }; state.sockets.push(s); return s; });
  await say(session, people[0], { type: "close" });
  for (const s of people) { s.gone = true; await session.webSocketClose(s); }
  check(state.data.size === 0 && state.alarm === null, "a session that ended keeps nobody's name");
  state.data.set("away:p3", { name: "Old", since: 1 });
  await session.alarm();
  check(state.data.size === 0, "what an earlier relay left is deleted");
}
console.log(`lifecycle: ${checks} checks passed`);
process.exit(0);
