// A machine that ignores a stop on a relay (node stop_grace_check.mjs [BASE], default the live one): the window hears
// the end after the stop grace, the machine is let go, and the next search goes to a machine that answers.
import WebSocket from "ws";

const base = new URL(process.argv[2] ?? "https://forevertas.tmtas.exchange");
const http = (path) => new URL(path, base).toString();
const ws = (path) => { const url = new URL(path, base); url.protocol = base.protocol === "http:" ? "ws:" : "wss:"; return url.toString(); };
const post = async (path, body) => { const r = await fetch(http(path), { method: "POST", body: JSON.stringify(body) }); return { status: r.status, body: await r.json() }; };
const secret = () => crypto.randomUUID().replaceAll("-", "");
let failures = 0;
const expect = (what, ok) => { console.log(`${ok ? "ok  " : "FAIL"} ${what}`); if (!ok) ++failures; };

// a socket whose messages queue up, read in order (next: the next one; until: the next one that matches)
function open(path) {
  // (wrangler dev: each connection its own address; Cloudflare refuses the header from outside)
  const socket = new WebSocket(ws(path), base.protocol === "http:"
    ? { headers: { "CF-Connecting-IP": `10.0.${Math.floor(Math.random() * 250)}.${Math.floor(Math.random() * 250)}` } } : {});
  const queue = [], waiting = [];
  socket.on("message", (data) => { const text = data.toString(); if (text === "pong") return; const value = JSON.parse(text);
    waiting.length ? waiting.shift()(value) : queue.push(value); });
  socket.closed = new Promise((resolve) => socket.on("close", (code, reason) => resolve(`${code} ${reason}`)));
  socket.on("error", () => {});
  socket.next = (ms = 5000) => queue.length ? Promise.resolve(queue.shift())
    : new Promise((resolve) => {
      waiting.push(resolve);
      setTimeout(() => { const at = waiting.indexOf(resolve); if (at >= 0) { waiting.splice(at, 1); resolve(null); } }, ms);
    });
  socket.until = async (test, ms = 8000) => {
    const end = Date.now() + ms;
    for (;;) { const left = end - Date.now(); if (left <= 0) return null; const m = await socket.next(left); if (!m || test(m)) return m; }
  };
  socket.quiet = async (ms = 1000) => (await socket.next(ms)) === null;
  socket.ready = new Promise((resolve, reject) => { socket.on("open", resolve); socket.on("error", reject); });
  socket.json = (value) => socket.send(JSON.stringify(value));
  return socket;
}

const a = { member: secret(), secret: secret(), memberName: "Alice" };
const created = await post("/groups", { name: "Stop grace", ...a });
const id = created.body.id;
const q = (m) => `member=${m.member}&secret=${m.secret}`;
const hello = { type: "hello", version: "9.9", packs: { "Stadium.pak": "aa" }, gpus: [{ backend: "cuda", name: "T4" }], cpu: { threads: 2 } };
const job = { version: "9.9", packs: { "Stadium.pak": "aa" }, request: { anything: 1 } };
const stuck = open(`/groups/${id}/worker?${q(a)}`);
await stuck.ready;
stuck.json(hello);
const window = open(`/groups/${id}/client?${q(a)}`);
await window.ready;
window.json({ type: "search", id: "c".repeat(32), job });
expect("the stuck machine gets the job", (await stuck.until((m) => m.type === "job"))?.search === "c".repeat(32));
const started = Date.now();
window.json({ type: "stop" });
expect("it is told to stop", (await stuck.until((m) => m.type === "stop")) !== null);
const ended = await window.until((m) => m.event === "ended", 40000);
expect(`the window hears the end after the grace (${((Date.now() - started) / 1000).toFixed(1)} s)`, ended !== null);
const closed = await Promise.race([stuck.closed, new Promise((r) => setTimeout(() => r("open"), 5000))]);
expect(`the stuck machine is let go (${closed})`, closed.startsWith("4008"));
const good = open(`/groups/${id}/worker?${q(a)}`);
await good.ready;
good.json(hello);
window.json({ type: "search", id: "d".repeat(32), job });
expect("the next search goes to a working machine", (await good.until((m) => m.type === "job"))?.search === "d".repeat(32));
window.json({ type: "stop" });
const s = await good.until((m) => m.type === "stop");
good.json({ type: "final", search: s?.search, iterations: 1, seconds: 1 });
expect("and ends at once when it answers", (await window.until((m) => m.event === "ended", 5000)) !== null);
await post(`/groups/${id}/leave`, a);
for (const socket of [window, good]) socket.close();
console.log(failures ? `${failures} FAILED` : "all ok");
process.exit(failures ? 1 : 0);
