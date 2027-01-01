// ForeverTAS@home's groups (docs/REMOTE.md, "Groups").
//
// A group is a coordinator (class Group: members, invites, searches, which
// machine searches for which search, each search's job and overall best,
// credit) and shards (class Shard: up to SHARD_SIZE machines' connections
// each). A searching window connects to the coordinator; a machine to the
// shard the coordinator places it in. Everything is an event: a machine that
// searches sends nothing until it has a best worth sending (at most one per
// waiting period), stops, or fails; the coordinator tells the window only
// what changed. Idle connections are kept by "ping"/"pong", which Cloudflare
// answers without waking anything.

export interface GroupEnv {
  GROUPS: DurableObjectNamespace;
  SHARDS: DurableObjectNamespace;
  TOGETHER: DurableObjectNamespace;
}

const SHARD_SIZE = 200;
const RETRY_MS = 5000; // machines a shard could not be told about are given a search again after this
const BEST_BUDGET_PER_SECOND = 20; // bests a search may receive a second, whatever its size
const MIN_COOLDOWN_MS = 1000;
const WINDOW_GRACE_MS = 60 * 1000; // a search whose window is gone stops after this
const STOP_GRACE_MS = 30 * 1000; // machines told to stop that never answer are freed after this
const MAX_SEARCHES_PER_MEMBER_PUBLIC = 2;
const MAX_MACHINES_PER_SEARCH_PUBLIC = 2000; // (a group of one's own has no cap: its searches share evenly)
const MAX_JOB_BYTES = 1_900_000; // (a stored value is at most 2 MB)
const MAX_MESSAGE_BYTES = 256 * 1024;
const OVERALL_BUDGET_PER_SECOND = 1000; // overall bests sent down a second per search (one per machine each)
const SHARD_BATCH_MS = 100; // a shard passes its machines' messages up this often, in one request
const MAX_ATTEMPTS_PER_SECOND = 1e7; // more than any machine makes: a count over this is made up
const MAX_SESSIONS_SHOWN = 50; // TAS together sessions a group shows its members at once

export function json(body: unknown, status = 200): Response {
  return new Response(JSON.stringify(body), {
    status,
    headers: { "content-type": "application/json", "cache-control": "no-store" },
  });
}

export function randomHex(bytes: number): string {
  return Array.from(crypto.getRandomValues(new Uint8Array(bytes)), (b) => b.toString(16).padStart(2, "0")).join("");
}

async function sha256(text: string): Promise<string> {
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(text));
  return Array.from(new Uint8Array(digest), (b) => b.toString(16).padStart(2, "0")).join("");
}

// A name others are shown: one line, without what a window could take for markup, control characters, or marks that
// turn the direction of the text around it.
export function plainName(name: unknown, length: number): string {
  const text = typeof name === "string" ? name.replace(/\s+/g, " ").replace(/[<>\p{Cc}\u202a-\u202e\u2066-\u2069]/gu, "") : "";
  return text.trim().slice(0, length);
}

function cleanName(name: unknown): string {
  return plainName(name, 40) || "Someone";
}

// A count a machine gives, within what is possible (JSON's 1e999 is Infinity).
function bounded(value: unknown, most: number): number {
  const number = Number(value);
  return Number.isNaN(number) ? 0 : Math.min(most, Math.max(0, number));
}

interface Member {
  name: string;
  hash: string;
  owner?: boolean;
}

interface Credit {
  attempts: number;
  seconds: number;
}

interface Lends {
  gpus?: unknown[];
  cpu?: { threads?: number };
}

// A protocol is positively negotiated, never inferred from a pack or app
// version. A worker may advertise future features; a v2 job may only require
// features this broker knows how to fence.
const KNOWN_FEATURES = new Set(["lastImprovementCar", "carTriggerDistance",
  "stuntsExpressions", "bodyAngularVelocityV1", "conditionWindowState", "attemptWindowOrdinalV1",
  "attemptWindowClockV1", "temporalTickPredicatesV1"]);
const MAX_ORDERED_WORKERS = 2;
const RESERVE_MS = 15_000;
const ORDERED_COMMANDS = new Set(["job", "ordered-lease", "stop", "cancel"]);
const ORDERED_EVENTS = new Set(["ordered-seed", "ordered-claim", "ordered-attempt", "live", "statistics",
  "progress", "result", "error"]);
// Only independent attempt-window shares can exchange regular allocator/baseline messages.
const WINDOW_COMMANDS = new Set(["job","claimed","baseline","stop","cancel"]);
const WINDOW_EVENTS = new Set(["claim","live","statistics","progress","result","error"]);
type Obj = Record<string, unknown>;
interface Caps { protocol: 2; abi: string; features: string[] }
interface Hello extends Lends {
  type: "hello"; version: string; packs: Record<string, string>; searchCapabilities?: Caps;
  searchFamiliesV2?: boolean;
}
interface Reservation {
  search: string; slot: number; tag: string; requires: Caps; ordered: boolean; ready: boolean; stopping?: boolean; job?: string;
}
interface MachineSocket { group: string; machine: string; busy?: boolean; reserve?: Reservation; retired?: string }
interface WindowSocket { member: string; search: string | null; ownerToken?: string }
const obj = (v: unknown): v is Obj => !!v && typeof v === "object" && !Array.isArray(v);
function caps(v: unknown, version: string, required = false): Caps | undefined {
  if (!obj(v) || v.protocol !== 2 || !version || typeof v.abi !== "string" ||
      !v.abi.startsWith(version + ":") || v.abi.length <= version.length + 1 || v.abi.length > 256 ||
      !/^[!-~]+$/.test(v.abi) || !Array.isArray(v.features) || v.features.length > 64 ||
      (required && !v.features.length)) return undefined;
  const f = v.features;
  if (!f.every((x) => typeof x === "string" && /^[A-Za-z][A-Za-z0-9_-]{0,63}$/.test(x) &&
      (!required || KNOWN_FEATURES.has(x))) || new Set(f).size !== f.length) return undefined;
  return {protocol: 2, abi: v.abi, features: [...f] as string[]};
}
function offers(hello: Hello | null | undefined, need: Caps): boolean {
  const has = hello?.searchCapabilities;
  return !!has && has.protocol === need.protocol && has.abi === need.abi && need.features.every(f => has.features.includes(f));
}
function workerHello(m: Obj): Hello {
  const version = typeof m.version === "string" ? m.version : "";
  const c = caps(m.searchCapabilities, version);
  // Only volunteer search capabilities, never arbitrary hello data or lender identities.
  return {type:"hello", version, packs: (obj(m.packs) ? m.packs : {}) as Record<string,string>,
    gpus: Array.isArray(m.gpus) ? m.gpus : [], cpu: obj(m.cpu) ? m.cpu : {},
    ...(m.searchFamiliesV2 === true ? {searchFamiliesV2:true} : {}),
    ...(c ? {searchCapabilities:c} : {})};
}
function windowShare(need?: Caps): boolean {
  return !!need && !need.features.includes("lastImprovementCar") &&
    (need.features.includes("attemptWindowOrdinalV1") || need.features.includes("attemptWindowClockV1"));
}
function sameWindowRequest(a:unknown,b:unknown): boolean {
  if (!obj(a) || !obj(b) || a.requestVersion!==2 || b.requestVersion!==2 || !obj(a.body) || !obj(b.body)) return false;
  const route = new Set(["backend","parallelSampleCount","calibrate"]);
  const normalize=(v:Obj) => Object.fromEntries(Object.entries(v).filter(([k])=>!route.has(k)).sort(([k],[m])=>k.localeCompare(m)));
  return JSON.stringify(normalize(a.body))===JSON.stringify(normalize(b.body)) &&
         Object.keys(a).every(k=>k==="requestVersion"||k==="body") &&
         Object.keys(b).every(k=>k==="requestVersion"||k==="body");
}
function requirement(job: Obj): { need?: Caps; ordered: boolean } | null {
  const version = typeof job.version === "string" ? job.version : "";
  const requested = job.requiresSearch !== undefined;
  const need = requested ? caps(job.requiresSearch, version, true) : undefined;
  if ((requested && !need) || (job.orderedWire !== undefined && typeof job.orderedWire !== "boolean")) return null;
  if (obj(job.request) && "requestVersion" in job.request && (job.request.requestVersion !== 2 || !need)) return null;
  const ordered = job.orderedWire === true;
  if (ordered !== (!!need?.features.includes("lastImprovementCar") || windowShare(need))) return null;
  return {need, ordered};
}
function innerPacket(m: unknown, allowed: Set<string>): m is Obj & {type:string;job:string} {
  return obj(m) && typeof m.type === "string" && allowed.has(m.type) && typeof m.job === "string" &&
    /^[A-Za-z0-9_.:-]{1,128}$/.test(m.job);
}
function fitsHello(h: Hello | null | undefined, search: Pick<Search,"version"|"packs"|"requires">) {
  return !!h && lendsSomething(h) && h.version === search.version && (!search.requires || offers(h, search.requires)) &&
    Object.entries(search.packs).every(([pack,hash]) => h.packs[pack] === undefined || h.packs[pack] === hash);
}

interface Machine {
  id: string;
  member: string;
  shard: number;
  hello: Hello | null;
  assignmentTag?: string; // unique per search incarnation and allocation
  reservation?: {slot: number; deadline: number; ready: boolean; job?: string};
  search: string | null; // the search it is given to
  stopping: boolean; // told to stop (moved, the search ended): its final count is awaited
  since: number; // when it got the search
  perSecond: number; // its speed in that search (attempts a second, its word)
  failedFor: string[]; // searches whose job failed on it (not given again)
  busy?: boolean; // searching for an earlier place it lends to (its room, another group): given nothing meanwhile
}

interface Search {
  requires?: Caps;
  ordered?: boolean;
  ownerToken?: string;
  instance?: string;
  id: string;
  member: string;
  version: string;
  packs: Record<string, string>;
  slots: number; // the next machine's candidate range
  cooldownMs: number; // the waiting period last sent to its machines
  best: string | null; // the overall best (JSON), sent down to machines
  lost: number; // when its window went (0: there)
  stopping: number; // when it was told to stop (0: running)
}

const lendsSomething = (hello: Lends | null) => !!hello && ((hello.gpus?.length ?? 0) > 0 || (hello.cpu?.threads ?? 0) > 0);

function cooldownFor(machines: number): number {
  return Math.max(MIN_COOLDOWN_MS, Math.ceil((machines * 1000) / BEST_BUDGET_PER_SECOND));
}

// ---- the coordinator ----

export class Group implements DurableObject {
  constructor(private readonly state: DurableObjectState, private readonly env: GroupEnv) {
    this.state.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
  }

  private groupId = "";
  private waiting = new Map<string,boolean>();
  private async wakeBy(at: number) {
    const current = await this.state.storage.getAlarm();
    if (current === null || at < current) await this.state.storage.setAlarm(at);
  }
  private orderedWindow(search: Search, msg: unknown) {
    for (const ws of this.windowsOf(search.id)) {
      const a = ws.deserializeAttachment() as WindowSocket;
      if (a.member === search.member && a.ownerToken === search.ownerToken)
        try { ws.send(JSON.stringify(msg)); } catch { /* closing */ }
    }
  }

  private async member(id: string | null, secret: string | null): Promise<Member | null> {
    if (!id || !secret) return null;
    const member = await this.state.storage.get<Member>(`member:${id}`);
    return member && member.hash === (await sha256(secret)) ? member : null;
  }

  private async isPublic(): Promise<boolean> {
    return (await this.state.storage.get<boolean>("public")) === true;
  }

  private shard(index: number): DurableObjectStub {
    return this.env.SHARDS.get(this.env.SHARDS.idFromName(`${this.groupId}/${index}`));
  }

  // A message to machines, through their shards (one request a shard).
  private async deliver(machines: Machine[], message: unknown): Promise<void> {
    const byShard = new Map<number, string[]>();
    for (const machine of machines) byShard.set(machine.shard, [...(byShard.get(machine.shard) ?? []), machine.id]);
    await Promise.all(Array.from(byShard, ([index, ids]) =>
      this.shard(index).fetch("https://shard/deliver", {
        method: "POST",
        body: JSON.stringify({ group: this.groupId, machines: ids, message,
          tags:Object.fromEntries(machines.filter(m=>m.shard===index && m.assignmentTag).map(m=>[m.id,m.assignmentTag])) }),
      })));
  }

  // A message to a search's window (none while it is gone).
  private toWindow(search: string, message: unknown): void {
    const text = JSON.stringify(message);
    for (const socket of this.windowsOf(search)) {
      try {
        socket.send(text);
      } catch {
        // closing: its close handler tidies up
      }
    }
  }

  // (after sleeping, a handler other than fetch learns which group this is)
  private async ensureId(): Promise<void> {
    if (!this.groupId) this.groupId = (await this.state.storage.get<string>("id")) ?? "";
  }

  private async machines(): Promise<Machine[]> {
    return Array.from((await this.state.storage.list<Machine>({ prefix: "machine:" })).values());
  }

  private async searches(): Promise<Search[]> {
    return Array.from((await this.state.storage.list<Search>({ prefix: "search:" })).values());
  }

  // The search's machines and their summed speed, told to its window at most once a second.
  private summaries = new Map<string, number>(); // search -> when the last went
  private summaryTimers = new Set<string>();
  private async summary(search: string): Promise<void> {
    if (this.summaryTimers.has(search)) return;
    const wait = Math.max(0, (this.summaries.get(search) ?? 0) + 1000 - Date.now());
    this.summaryTimers.add(search);
    setTimeout(async () => {
      this.summaryTimers.delete(search);
      this.summaries.set(search, Date.now());
      const of = (await this.machines()).filter((m) => m.search === search && !m.stopping && (!m.reservation || m.reservation.ready));
      this.toWindow(search, {
        event: "machines", search,
        count: of.length,
        perSecond: of.reduce((sum, machine) => sum + machine.perSecond, 0),
      });
    }, wait);
  }

  // What machines said, for each search's window: one message a batch.
  private outbox = new Map<string, { bests: unknown[]; finals: unknown[]; failed: unknown[]; left: string[] }>();
  private out(search: string) {
    let box = this.outbox.get(search);
    if (!box) this.outbox.set(search, (box = { bests: [], finals: [], failed: [], left: [] }));
    return box;
  }
  private flushOutbox(): void {
    for (const [search, box] of this.outbox) {
      this.toWindow(search, {
        event: "batch", search,
        ...(box.bests.length ? { bests: box.bests } : {}), ...(box.finals.length ? { finals: box.finals } : {}),
        ...(box.failed.length ? { failed: box.failed } : {}), ...(box.left.length ? { left: box.left } : {}),
      });
    }
    this.outbox.clear();
  }

  // An overall best goes down to the search's machines at most once a period (the latest one), the period longer
  // as the search has more machines: the relay sends the same number a second whatever its size.
  private broadcasts = new Map<string, number>();
  private broadcastTimers = new Set<string>();
  private async broadcastSoon(searchId: string): Promise<void> {
    if (this.broadcastTimers.has(searchId)) return;
    const of = (await this.machines()).filter((machine) => machine.search === searchId && !machine.stopping);
    const period = Math.max(MIN_COOLDOWN_MS, Math.ceil((of.length * 1000) / OVERALL_BUDGET_PER_SECOND));
    const wait = Math.max(0, (this.broadcasts.get(searchId) ?? 0) + period - Date.now());
    this.broadcastTimers.add(searchId);
    setTimeout(async () => {
      this.broadcastTimers.delete(searchId);
      this.broadcasts.set(searchId, Date.now());
      const search = await this.state.storage.get<Search>(`search:${searchId}`);
      if (!search?.best || search.stopping) return;
      const now = (await this.machines()).filter((machine) => machine.search === searchId && !machine.stopping);
      await this.deliver(now, { type: "overall", search: searchId, best: JSON.parse(search.best) });
    }, wait);
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    const parts = url.pathname.split("/").filter(Boolean);
    const [id, action] = parts.slice(-2);
    this.groupId = id;
    if (!(await this.state.storage.get("id"))) await this.state.storage.put("id", id);
    if (action === "create") {
      if (await this.state.storage.get("name")) return json({ error: "taken" }, 409);
      const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
      if (typeof body.member !== "string" || typeof body.secret !== "string" || body.secret.length < 16)
        return json({ error: "a group is created by a member (id and secret)" }, 400);
      const invite = randomHex(6).toUpperCase();
      await this.state.storage.put({
        name: cleanName(body.name),
        invite: await sha256(invite),
        [`member:${body.member}`]: { name: cleanName(body.memberName), hash: await sha256(body.secret), owner: true } satisfies Member,
      });
      return json({ id, name: cleanName(body.name), invite: `${id}-${invite}` });
    }
    if (id === "public" && !(await this.state.storage.get("name")))
      await this.state.storage.put({ name: "Public pool", public: true });
    if (!(await this.state.storage.get("name"))) return json({ error: "no such group" }, 404);

    // from a shard: a machine's message, or its connection's end
    if (action === "machines" && request.method === "POST") {
      const { items } = (await request.json()) as { items: { machine: string; message?: Record<string, unknown>; gone?: boolean }[] };
      for (const item of items) {
        if (item.gone) await this.machineGone(item.machine);
        else if (item.message) await this.fromMachine(item.machine, item.message);
      }
      this.flushOutbox();
      return json({});
    }
    if (action === "job" && request.method === "GET") {
      const job = await this.state.storage.get<string>(`job:${url.searchParams.get("search")}`);
      return job ? new Response(job) : json({ error: "no such search" }, 404);
    }

    // from a TAS together session: shown to the members (only if its creator is one), or no more
    if (action === "session" && request.method === "POST") {
      const body = (await request.json()) as { op: string; member?: string; secret?: string; session: string; invite?: string };
      if (body.op === "add") {
        if (await this.isPublic()) return json({ error: "a session is shown to a group of your own, not the public pool" }, 403);
        if (!(await this.member(body.member ?? null, body.secret ?? null))) return json({ error: "not a member of this group" }, 403);
        if ((await this.state.storage.list({ prefix: "together:" })).size >= MAX_SESSIONS_SHOWN)
          return json({ error: "this group shows too many sessions already" }, 429);
        await this.state.storage.put(`together:${body.session}`, body.invite ?? "");
      } else if (body.op === "remove") {
        await this.state.storage.delete(`together:${body.session}`);
      }
      return json({});
    }

    const body = request.method === "POST" ? ((await request.json().catch(() => ({}))) as Record<string, unknown>) : {};
    if (action === "join" && request.method === "POST") {
      if (typeof body.member !== "string" || typeof body.secret !== "string" || body.secret.length < 16)
        return json({ error: "a member joins with an id and a secret" }, 400);
      const known = await this.state.storage.get<Member>(`member:${body.member}`);
      if (known && known.hash !== (await sha256(body.secret))) return json({ error: "not this member" }, 403);
      if (!known && !(await this.isPublic())) {
        const invite = typeof body.invite === "string" ? body.invite.split("-").pop() ?? "" : "";
        if ((await sha256(invite.toUpperCase())) !== (await this.state.storage.get<string>("invite")))
          return json({ error: "this invite is not the group's (any more)" }, 403);
      }
      await this.state.storage.put(`member:${body.member}`, {
        name: cleanName(body.memberName),
        hash: await sha256(body.secret),
        ...(known?.owner ? { owner: true } : {}),
      } satisfies Member);
      return json({ id, name: await this.state.storage.get<string>("name") });
    }
    if (action === "invite" && request.method === "POST") {
      const member = await this.member(body.member as string, body.secret as string);
      if (!member?.owner) return json({ error: "only the group's owner makes invites" }, 403);
      const invite = randomHex(6).toUpperCase();
      await this.state.storage.put("invite", await sha256(invite));
      return json({ invite: `${id}-${invite}` });
    }
    if (action === "leave" && request.method === "POST") {
      if (!(await this.member(body.member as string, body.secret as string))) return json({ error: "not a member" }, 403);
      await this.state.storage.delete(`member:${body.member}`);
      for (const socket of this.state.getWebSockets(`member:${body.member}`)) socket.close(4003, "left the group");
      for (const machine of await this.machines())
        if (machine.member === body.member) {
          await this.shard(machine.shard).fetch("https://shard/close", {
            method: "POST",
            body: JSON.stringify({ group: id, machine: machine.id, code: 4003, reason: "left the group" }),
          });
        }
      return json({});
    }
    // a machine to place: in the shard with the fewest machines (a new one when all are full)
    if (action === "place" && request.method === "POST") {
      const memberId = body.member as string;
      if (!(await this.member(memberId, body.secret as string))) return json({ error: "not a member of this group" }, 403);
      const shards = (await this.state.storage.get<number[]>("shards")) ?? [];
      let index = shards.findIndex((count) => count < SHARD_SIZE);
      if (index < 0) {
        index = shards.length;
        shards.push(0);
      }
      for (let i = 0; i < shards.length; ++i) if (shards[i] < shards[index]) index = i;
      shards[index] += 1;
      const count = ((await this.state.storage.get<number>("machineCount")) ?? 0) + 1;
      const machine: Machine = {
        id: `m${count}`, member: memberId, shard: index, hello: null, search: null, stopping: false, since: 0,
        perSecond: 0, failedFor: [],
      };
      await this.state.storage.put({ shards, machineCount: count, [`machine:${machine.id}`]: machine });
      return json({ machine: machine.id, shard: index });
    }

    const self = await this.member(url.searchParams.get("member"), url.searchParams.get("secret"));
    if (!self) return json({ error: "not a member of this group" }, 403);
    const memberId = url.searchParams.get("member")!;
    if (action === "status") {
      const members = await this.state.storage.list<Member>({ prefix: "member:" });
      const credits = await this.state.storage.list<Credit>({ prefix: "credit:" });
      const machines = await this.machines();
      return json({
        id,
        name: await this.state.storage.get<string>("name"),
        public: await this.isPublic(),
        owner: self.owner === true,
        members: (await this.isPublic()) ? undefined : members.size,
        machines: machines.filter((machine) => machine.hello).length,
        searches: (await this.searches()).filter((search) => !search.stopping).length,
        yours: machines.filter((machine) => machine.member === memberId).length,
        shards: ((await this.state.storage.get<number[]>("shards")) ?? []).length,
        credits: Array.from(credits, ([key, credit]) => ({
          name: members.get(`member:${key.slice(7)}`)?.name ?? "Someone who left",
          you: key.slice(7) === memberId,
          attempts: credit.attempts,
          hours: credit.seconds / 3600,
        })).sort((a, b) => b.attempts - a.attempts).slice(0, 100),
      });
    }
    if (action === "sessions") {
      // the TAS together sessions open to the members: each asked how it is now (one that ended is forgotten)
      const shown = await this.state.storage.list<string>({ prefix: "together:" });
      const sessions: { since?: number; invite?: string }[] = [];
      await Promise.all(Array.from(shown, async ([key, invite]) => {
        const session = this.env.TOGETHER.get(this.env.TOGETHER.idFromName(key.slice(9)));
        const answer = await session.fetch("https://together/summary");
        if (answer.status === 404) await this.state.storage.delete(key);
        else if (answer.ok) sessions.push({ ...((await answer.json()) as object), invite });
      }));
      return json({ sessions: sessions.sort((a, b) => (a.since ?? 0) - (b.since ?? 0)) });
    }
    if (action === "client") {
      const pair = new WebSocketPair();
      this.state.acceptWebSocket(pair[1], ["client", `member:${memberId}`]);
      pair[1].serializeAttachment({ member: memberId, search: null });
      pair[1].send(JSON.stringify({type:"searchCapabilities",protocol:2,orderedWire:true}));
      return new Response(null, { status: 101, webSocket: pair[0] });
    }
    return json({ error: "not found" }, 404);
  }

  // ---- a window's messages ----

  async webSocketMessage(socket: WebSocket, data: string | ArrayBuffer): Promise<void> {
    if (typeof data !== "string") return;
    await this.ensureId();
    if (data.length > MAX_JOB_BYTES + 64 * 1024) {
      socket.close(4009, "message too large");
      return;
    }
    let message: Record<string, unknown>;
    try {
      message = JSON.parse(data);
    } catch {
      return;
    }
    if (!obj(message)) return;
    const attachment = socket.deserializeAttachment() as WindowSocket;
    const say = (what: unknown) => socket.send(JSON.stringify(what));
    if (message.type === "search") {
      const id = typeof message.id === "string" ? message.id.slice(0, 64) : "";
      if (!/^[0-9a-f]{16,64}$/.test(id)) return say({ event: "error", message: "a search needs an id" });
      if (attachment.search && attachment.search !== id) {
        const prior = await this.state.storage.get<Search>(`search:${attachment.search}`);
        if (prior?.ordered && !prior.stopping)
          return say({event:"error",search:id,message:"Stop the active ordered search before starting another."});
      }
      const existing = await this.state.storage.get<Search>(`search:${id}`);
      if (message.resume === true) {
        // the window back within its grace: the search carries on
        if (!existing || existing.member !== attachment.member || existing.stopping) return say({ event: "gone", search: id });
        // The departed ordered host owned the sole accepted-state sequence.
        // Never reconstruct its leases or let a second connection drive them.
        if (existing.ordered) return say({event:"gone",search:id, message:"An ordered search needs its original window."});
        this.waiting.delete(id);
        existing.lost = 0;
        // (a connection it had before, whose end the relay has not noticed yet, is its window no more)
        for (const old of this.windowsOf(id)) {
          if (old === socket) continue;
          this.attach(old, old.deserializeAttachment() as WindowSocket, null);
          try {
            old.close(4000, "replaced");
          } catch {
            // closed already
          }
        }
        const before = attachment.search;
        this.attach(socket, attachment, id);
        await this.state.storage.put(`search:${id}`, existing);
        await this.stopLeft(before, id);
        say({ event: "resumed", search: id, best: existing.best ? JSON.parse(existing.best) : null });
        await this.summary(id);
        return;
      }
      if (existing) return say({ event: "error", message: "that search exists" });
      const job = message.job as Record<string, unknown> | undefined;
      const text = job ? JSON.stringify(job) : "";
      if (!obj(job) || new TextEncoder().encode(text).length > MAX_JOB_BYTES) return say({ event: "error", message: "the search is missing or too large" });
      const spec = requirement(job);
      if (!spec) return say({event:"error",search:id,message:"Invalid search capability requirements or ordered protocol."});
      if (await this.isPublic()) {
        // (the one this window leaves for the new one is stopped below)
        const mine = (await this.searches()).filter((search) =>
          search.member === attachment.member && !search.stopping && search.id !== attachment.search);
        if (mine.length >= MAX_SEARCHES_PER_MEMBER_PUBLIC)
          return say({ event: "error", message: `at most ${MAX_SEARCHES_PER_MEMBER_PUBLIC} searches each in the public pool` });
      }
      const search: Search = {
        id, member: attachment.member, version: String(job.version ?? ""), instance: randomHex(8),
        ...(spec.need ? {requires:spec.need} : {}), ...(spec.ordered ? {ordered:true,ownerToken:randomHex(12)} : {}),
        packs: (job.packs ?? {}) as Record<string, string>, slots: 0, cooldownMs: MIN_COOLDOWN_MS, best: null,
        lost: 0, stopping: 0,
      };
      const before = attachment.search;
      this.attach(socket, attachment, id, search.ownerToken);
      await this.state.storage.put({ [`search:${id}`]: search, [`job:${id}`]: text });
      say({ event: "searching", search: id });
      await this.stopLeft(before, id);
      await this.scheduleSoon(); // (machines still saying hello are given in the same pass)
      return;
    }
    const id = attachment.search;
    if (!id) return;
    const search = await this.state.storage.get<Search>(`search:${id}`);
    if (!search || search.member !== attachment.member || (search.ordered && search.ownerToken !== attachment.ownerToken)) return;
    if (message.type === "ordered-command") {
      const inner = message.message;
      if (!search.ordered || search.stopping || message.search !== id || !innerPacket(inner, windowShare(search.requires)?WINDOW_COMMANDS:ORDERED_COMMANDS) ||
          typeof message.worker !== "string") return;
      const machine = await this.state.storage.get<Machine>(`machine:${message.worker}`);
      const r = machine?.reservation;
      if (!machine || machine.search !== id || machine.stopping || !r?.ready || !search.requires || !offers(machine.hello,search.requires)) return;
      if (inner.type === "job") {
        if (r.job) return;
        const text = await this.state.storage.get<string>(`job:${id}`);
        const saved = text ? JSON.parse(text) as Obj : null;
        // A reservation is for this specific scenario and native ordered
        // engine, not a way to start a second independent device search.
        const independent = windowShare(search.requires);
        if (!saved || (independent
              ? inner.windowShare !== true || inner.ordered !== false || !sameWindowRequest(inner.request,saved.request)
              : inner.ordered !== true || inner.windowShare === true) ||
            !obj(inner.request) || inner.request.requestVersion !== 2 ||
            inner.replay !== saved.replay || inner.replayName !== saved.replayName)
          return say({event:"error",search:id,message:"The ordered job no longer matches the reserved scenario."});
        r.job = inner.job;
        await this.state.storage.put(`machine:${machine.id}`,machine);
      } else if (inner.job !== r.job) return;
      await this.deliver([machine],{type:"ordered-command",search:id,slot:r.slot,message:inner});
      return;
    }
    if (message.type === "best" && !search.ordered) {
      // an overall best the window checked: every machine of the search learns it
      const best = JSON.stringify({ inputs: message.inputs, sample: message.sample });
      if (best.length > MAX_MESSAGE_BYTES) return;
      search.best = best;
      await this.state.storage.put(`search:${id}`, search);
      await this.broadcastSoon(id);
      return;
    }
    // (a stop meant for a search it served before is not this one's)
    if (message.type === "stop" && (message.search === undefined || message.search === id)) await this.stopSearch(search);
  }

  // A window's connection serves one search at a time.
  private attach(socket: WebSocket, attachment: WindowSocket, id: string | null, ownerToken?: string): void {
    attachment.ownerToken = ownerToken;
    attachment.search = id;
    socket.serializeAttachment(attachment);
  }

  // The search a window's connection served before the one it serves now: stopped, or nothing would ever end it.
  private async stopLeft(before: string | null, now: string): Promise<void> {
    if (!before || before === now || this.windowsOf(before).length > 0) return;
    const search = await this.state.storage.get<Search>(`search:${before}`);
    if (search) await this.stopSearch(search);
  }

  // A running search no connection serves ends like one whose window went (after the grace).
  private async loseUnattended(): Promise<void> {
    const attended = new Set(this.state.getWebSockets("client").map(
      (socket) => (socket.deserializeAttachment() as WindowSocket).search));
    for (const search of await this.searches()) {
      if (search.lost || search.stopping || attended.has(search.id)) continue;
      search.lost = Date.now();
      await this.state.storage.put(`search:${search.id}`, search);
      await this.wakeBy(search.lost + WINDOW_GRACE_MS);
    }
  }

  private windowsOf(search: string): WebSocket[] {
    return this.state.getWebSockets("client").filter(
      (socket) => (socket.deserializeAttachment() as { search: string | null }).search === search);
  }

  private async stopSearch(search: Search): Promise<void> {
    if (search.stopping) return;
    search.stopping = Date.now();
    await this.state.storage.put(`search:${search.id}`, search);
    const machines = await this.machines();
    const of = machines.filter((machine) => machine.search === search.id);
    for (const machine of of) {
      machine.stopping = true;
      if (machine.reservation && !machine.reservation.ready) machine.reservation.deadline=Date.now()+STOP_GRACE_MS;
      await this.state.storage.put(`machine:${machine.id}`, machine);
    }
    if (of.length === 0) return this.dropSearch(search.id);
    // (the grace first: machines a shard cannot tell are let go after it)
    await this.wakeBy(Date.now() + STOP_GRACE_MS);
    await this.deliver(of, { type: "stop", search: search.id });
  }

  private async dropSearch(id: string): Promise<void> {
    await this.state.storage.delete([`search:${id}`, `job:${id}`]);
    this.flushOutbox(); // (its machines' last words before it ends)
    this.toWindow(id, { event: "ended", search: id });
    this.waiting.delete(id);
    for (const ws of this.windowsOf(id)) {
      const a = ws.deserializeAttachment() as WindowSocket; a.search = null; delete a.ownerToken; ws.serializeAttachment(a);
    }
    await this.schedule();
  }

  async webSocketClose(socket: WebSocket): Promise<void> {
    await this.ensureId();
    const { search: id } = socket.deserializeAttachment() as { search: string | null };
    if (!id) return;
    const search = await this.state.storage.get<Search>(`search:${id}`);
    if (!search || search.stopping) return;
    if (search.ordered) {
      const a = socket.deserializeAttachment() as WindowSocket;
      if (a.ownerToken === search.ownerToken && a.member === search.member) await this.stopSearch(search);
      return;
    }
    // (its window is back on another connection already: this is the old one's end, noticed late)
    if (this.windowsOf(id).some((other) => other !== socket)) return;
    // the window is gone: its search waits for it a while
    search.lost = Date.now();
    await this.state.storage.put(`search:${id}`, search);
    await this.wakeBy(Date.now() + WINDOW_GRACE_MS);
  }

  async webSocketError(socket: WebSocket): Promise<void> {
    await this.webSocketClose(socket);
  }

  async alarm(): Promise<void> {
    await this.ensureId();
    const now = Date.now();
    let next = Infinity;
    for (const machine of await this.machines()) {
      if (!machine.search || !machine.reservation || machine.reservation.ready) continue;
      const at = machine.reservation.deadline;
      if (at > now) { next = Math.min(next, at); continue; }
      // A silent reservation must not occupy one of the two indefinitely.
      await this.shard(machine.shard).fetch("https://shard/close", {
        method:"POST",body:JSON.stringify({group:this.groupId,machine:machine.id,code:4008,reason:"ordered reservation did not acknowledge"})
      });
    }
    await this.loseUnattended();
    for (const { id } of await this.searches()) {
      // (read again: the shards' answers awaited meanwhile let other events in)
      const search = await this.state.storage.get<Search>(`search:${id}`);
      if (!search) continue;
      if (search.lost && !search.stopping) {
        if (now - search.lost >= WINDOW_GRACE_MS) await this.stopSearch(search);
        else next = Math.min(next, search.lost + WINDOW_GRACE_MS);
      }
      if (search.stopping) {
        if (now - search.stopping >= STOP_GRACE_MS) {
          // machines that never answered are freed and let go: one that is stuck would take every next search (one
          // that works connects again)
          for (const { id: stuck } of (await this.machines()).filter((machine) => machine.search === search.id)) {
            const machine = await this.state.storage.get<Machine>(`machine:${stuck}`);
            if (machine?.search === search.id) {
              machine.hello = null; // (given nothing until it is gone)
              await this.freeMachine(machine, search.id, 0);
              await this.shard(machine.shard).fetch("https://shard/close", {
                method: "POST",
                body: JSON.stringify({ group: this.groupId, machine: machine.id, code: 4008, reason: "did not answer a stop" }),
              });
            }
          }
          await this.dropSearch(search.id);
        } else next = Math.min(next, search.stopping + STOP_GRACE_MS);
      }
    }
    if (Number.isFinite(next)) await this.wakeBy(next);
  }

  // ---- machines (through their shards) ----

  private async fromMachine(id: string, message: Record<string, unknown>): Promise<void> {
    const machine = await this.state.storage.get<Machine>(`machine:${id}`);
    if (!machine) return;
    if (message.type === "hello") {
      machine.hello = workerHello(message);
      await this.state.storage.put(`machine:${id}`, machine);
      void this.scheduleSoon();
      return;
    }
    if (message.type === "busy" || message.type === "free") {
      machine.busy = message.type === "busy";
      await this.state.storage.put(`machine:${id}`, machine);
      if (!machine.busy) void this.scheduleSoon();
      return;
    }
    const searchId = typeof message.search === "string" ? message.search : "";
    if (!searchId || machine.search !== searchId) return;
    if (machine.assignmentTag && message.assignmentTag !== machine.assignmentTag) return;
    if (message.type === "reservation-rejected") {
      const current = await this.state.storage.get<Search>(`search:${searchId}`);
      if (!current?.requires || (machine.reservation && machine.reservation.slot !== message.slot)) return;
      machine.failedFor = [...machine.failedFor.slice(-7),searchId];
      await this.freeMachine(machine,searchId,0,0);
      if (current.stopping && !(await this.machines()).some(m=>m.search === searchId)) await this.dropSearch(searchId);
      else void this.scheduleSoon();
      return;
    }
    if (message.type === "ordered-ready" || message.type === "ordered-event") {
      const search = await this.state.storage.get<Search>(`search:${searchId}`), r=machine.reservation;
      if (!search?.ordered || search.stopping || machine.stopping || !r || !search.requires ||
          !offers(machine.hello, search.requires) || message.slot !== r.slot) return;
      if (message.type === "ordered-ready") {
        if (r.ready) return;
        r.ready=true; await this.state.storage.put(`machine:${id}`,machine);
        this.orderedWindow(search,{event:"ordered-worker",search:searchId,worker:id,hello:machine.hello});
        await this.summary(searchId);
      } else if (r.ready && innerPacket(message.message,windowShare(search.requires)?WINDOW_EVENTS:ORDERED_EVENTS) && message.message.job === r.job) {
        this.orderedWindow(search,{event:"ordered-event",search:searchId,worker:id,message:message.message});
      }
      return;
    }
    if (machine.reservation && (message.type === "best" || message.type === "speed")) return;
    if (message.type === "speed") {
      machine.perSecond = bounded(message.perSecond, MAX_ATTEMPTS_PER_SECOND);
      await this.state.storage.put(`machine:${id}`, machine);
      await this.summary(searchId);
      return;
    }
    if (message.type === "best") {
      this.out(searchId).bests.push({ machine: id, live: message.live });
      return;
    }
    if (message.type === "final" || message.type === "error") {
      if (message.type === "error") machine.failedFor = [...machine.failedFor.slice(-7), searchId];
      // (its word, within what it could have done since it got the search)
      const elapsed = machine.since ? Math.max(1, (Date.now() - machine.since) / 1000) : 1;
      const iterations = Math.floor(bounded(message.iterations, MAX_ATTEMPTS_PER_SECOND * elapsed));
      const seconds = bounded(message.seconds, elapsed);
      if (message.type === "final")
        this.out(searchId).finals.push({ machine: id, iterations, ...(message.live ? { live: message.live } : {}) });
      else this.out(searchId).failed.push({ machine: id, iterations, message: String(message.message ?? "") });
      await this.freeMachine(machine, searchId, iterations, seconds);
      const search = await this.state.storage.get<Search>(`search:${searchId}`);
      if (search?.stopping && !(await this.machines()).some((other) => other.search === searchId)) {
        await this.dropSearch(searchId);
        return;
      }
      await this.schedule();
    }
  }

  // A machine is a search's no more: its credit counted (its final count, or speed x time when it vanished).
  private async freeMachine(machine: Machine, searchId: string, iterations: number, seconds?: number): Promise<void> {
    const elapsed = machine.since ? (Date.now() - machine.since) / 1000 : 0;
    const counted = iterations || machine.perSecond * elapsed;
    const credit = (await this.state.storage.get<Credit>(`credit:${machine.member}`)) ?? { attempts: 0, seconds: 0 };
    credit.attempts += counted;
    credit.seconds += seconds ?? elapsed;
    if (machine.reservation) {
      const search=await this.state.storage.get<Search>(`search:${searchId}`);
      if (search?.ordered && machine.reservation.ready)
        this.orderedWindow(search,{event:"ordered-left",search:searchId,worker:machine.id});
      delete machine.reservation;
    }
    delete machine.assignmentTag;
    machine.search = null;
    machine.stopping = false;
    machine.since = 0;
    machine.perSecond = 0;
    await this.state.storage.put({ [`credit:${machine.member}`]: credit, [`machine:${machine.id}`]: machine });
    await this.summary(searchId);
  }

  private async machineGone(id: string): Promise<void> {
    const machine = await this.state.storage.get<Machine>(`machine:${id}`);
    if (!machine) return;
    await this.state.storage.delete(`machine:${id}`);
    const shards = (await this.state.storage.get<number[]>("shards")) ?? [];
    if (shards[machine.shard]) shards[machine.shard] -= 1;
    await this.state.storage.put("shards", shards);
    if (machine.search) {
      const searchId = machine.search;
      this.out(searchId).left.push(id);
      await this.freeMachine({ ...machine }, searchId, 0);
      await this.state.storage.delete(`machine:${id}`);
      const search = await this.state.storage.get<Search>(`search:${searchId}`);
      if (search?.stopping && !(await this.machines()).some((other) => other.search === searchId)) {
        await this.dropSearch(searchId);
        return;
      }
    }
    void this.scheduleSoon();
  }

  // A burst of events (a thousand machines joining at once) makes one scheduling pass, not one each.
  private scheduled: Promise<void> | null = null;
  private scheduleSoon(): Promise<void> {
    if (!this.scheduled) {
      this.scheduled = new Promise<void>((resolve) => setTimeout(resolve, 100)).then(async () => {
        this.scheduled = null;
        await this.schedule();
      });
    }
    return this.scheduled;
  }

  // Free machines to the searches with the fewest (their version, packs that agree); then even shares, by moving
  // machines from the searches with the most (a moved machine stops, hands in its count, and is placed again).
  private scheduling: Promise<void> = Promise.resolve();
  private schedule(): Promise<void> {
    // Socket/alarm callbacks can interleave while a shard RPC is in flight.
    // Allocate each reservation once; re-read state for each queued pass.
    const run = this.scheduling.then(() => this.schedulePass());
    this.scheduling = run.catch(() => {});
    return run;
  }
  // Everything is decided and stored first, on one reading of the storage; only then are the shards asked: while
  // their answers are awaited other events run (a search stops, a machine leaves), and nothing read before may be
  // written after.
  private async schedulePass(): Promise<void> {
    await this.loseUnattended();
    const asks: (() => Promise<void>)[] = [];
    const searches = (await this.searches()).filter((search) => !search.stopping);
    const machines = await this.machines();
    const cap = (await this.isPublic()) ? MAX_MACHINES_PER_SEARCH_PUBLIC : Number.POSITIVE_INFINITY;
    const fits = (m:Machine,s:Search) => !m.busy && !m.failedFor.includes(s.id) && fitsHello(m.hello,s);
    const limit = (s:Search) => s.ordered ? Math.min(MAX_ORDERED_WORKERS,cap) : cap;
    const share = new Map(searches.map((search) => [search.id, 0]));
    for (const machine of machines)
      if (machine.search && !machine.stopping && share.has(machine.search))
        share.set(machine.search, share.get(machine.search)! + 1);
    const given = new Map<string, Machine[]>();
    for (const machine of machines) {
      if (machine.search || !machine.hello) continue;
      const fitting = searches.filter((search) => fits(machine, search) && share.get(search.id)! < limit(search));
      if (fitting.length === 0) continue;
      fitting.sort((a, b) => share.get(a.id)! - share.get(b.id)!);
      const search = fitting[0];
      machine.search = search.id;
      machine.since = Date.now();
      share.set(search.id, share.get(search.id)! + 1);
      given.set(search.id, [...(given.get(search.id) ?? []), machine]);
    }
    for (const [searchId, list] of given) {
      const search = searches.find((s) => s.id === searchId)!;
      const cooldownMs = cooldownFor(share.get(searchId)!);
      // (sent again once it is off by half: the budget holds while a search fills up)
      const changed = cooldownMs * 2 >= 3 * search.cooldownMs || cooldownMs * 3 <= 2 * search.cooldownMs;
      const slots: Record<string, number> = {};
      for (const machine of list) {
        slots[machine.id] = search.slots++;
        if (search.requires) machine.assignmentTag=String(search.instance)+":"+slots[machine.id];
        if (search.ordered) machine.reservation={slot:slots[machine.id],deadline:Date.now()+RESERVE_MS,ready:false};
      }
      if (search.ordered) await this.wakeBy(Date.now()+RESERVE_MS);
      if (changed) search.cooldownMs = cooldownMs;
      const puts: Record<string, unknown> = { [`search:${searchId}`]: search };
      for (const machine of list) puts[`machine:${machine.id}`] = machine;
      await this.state.storage.put(puts);
      asks.push(() => this.assign(searchId, list.map((machine) => ({ machine: machine.id, shard: machine.shard, slot: slots[machine.id] }))));
      if (changed && !search.ordered) {
        const others = machines.filter((machine) => machine.search === searchId && !machine.stopping && !list.includes(machine));
        // (a shard that cannot be told: its machines keep the waiting period they have)
        asks.push(() => this.deliver(others, { type: "cooldown", search: searchId, cooldownMs }).catch(() => {}));
      }
      await this.summary(searchId);
    }
    for (const s of searches) if (s.requires) {
      if ((share.get(s.id) ?? 0) > 0) { this.waiting.delete(s.id); continue; }
      const compatiblePresent=machines.some(m=>!m.failedFor.includes(s.id) && fitsHello(m.hello,s));
      if (this.waiting.get(s.id) !== compatiblePresent) {
        this.waiting.set(s.id,compatiblePresent);
        this.toWindow(s.id,{event:"capability-wait",search:s.id,features:s.requires.features,compatiblePresent,
          message:(compatiblePresent ? "Compatible workers are busy: " : "No worker advertises the required features: ")+
                  s.requires.features.join(", ")+" (ABI "+s.requires.abi+")"});
      }
    }
    // even shares: a machine moves from a search with at least two more than another that it fits
    for (const poor of searches) {
      if (share.get(poor.id)! >= limit(poor)) continue;
      const candidates = machines.filter((machine) =>
        // (never one an ordered search holds: its window drives it, and losing it would fail the whole search)
        machine.search && !machine.stopping && !machine.reservation && share.get(machine.search)! >= share.get(poor.id)! + 2 && fits(machine, poor));
      if (candidates.length === 0) continue;
      candidates.sort((a, b) => share.get(b.search!)! - share.get(a.search!)!);
      const machine = candidates[0];
      share.set(machine.search!, share.get(machine.search!)! - 1);
      machine.stopping = true;
      await this.state.storage.put(`machine:${machine.id}`, machine);
      asks.push(() => this.move(machine, machine.search!));
      await this.summary(machine.search!);
    }
    // each on its own: what one shard cannot be told must not cost the others, stored above, their jobs
    for (const ask of asks) {
      try {
        await ask();
      } catch (error) {
        console.error("schedule:", error);
      }
    }
  }

  // A machine stops for another search. When its shard cannot be told, it goes on with the one it has.
  private async move(machine: Machine, searchId: string): Promise<void> {
    try {
      await this.deliver([machine], { type: "stop", search: searchId, moved: true });
    } catch {
      const now = await this.state.storage.get<Machine>(`machine:${machine.id}`);
      const search = await this.state.storage.get<Search>(`search:${searchId}`);
      if (now?.search !== searchId || !now.stopping || !search || search.stopping) return;
      now.stopping = false;
      await this.state.storage.put(`machine:${now.id}`, now);
      await this.summary(searchId);
      this.scheduleLater();
    }
  }

  // Each machine its job (its shard fetches the job once), its candidate range and the waiting period.
  private async assign(searchId: string, list: { machine: string; shard: number; slot: number }[]): Promise<void> {
    const search = await this.state.storage.get<Search>(`search:${searchId}`);
    if (!search || search.stopping) return this.unassign(searchId, list.map(({ machine }) => machine));
    const byShard = new Map<number, { machine: string; slot: number }[]>();
    for (const { machine, shard, slot } of list) byShard.set(shard, [...(byShard.get(shard) ?? []), { machine, slot }]);
    await Promise.all(Array.from(byShard, async ([index, assigned]) => {
      const ids = assigned.map(({ machine }) => machine);
      let answer: Response;
      try {
        answer = await this.shard(index).fetch("https://shard/assign", {
          method: "POST",
          body: JSON.stringify({
            group: this.groupId, search: searchId, instance: search.instance, assigned, cooldownMs: search.cooldownMs,
            best: search.best ? JSON.parse(search.best) : null,
          }),
        });
      } catch {
        return this.letGo(searchId, index, ids);
      }
      if (!answer.ok) await this.unassign(searchId, ids);
    }));
  }

  // Machines whose shard did not answer when it was given their job: they may have it or not. Their connections are
  // closed (one that works connects again, with nothing left of it); if that cannot be told either, they are free.
  private async letGo(searchId: string, shard: number, ids: string[]): Promise<void> {
    let reached = true;
    for (const id of ids) {
      const machine = await this.state.storage.get<Machine>(`machine:${id}`);
      if (machine?.search !== searchId) continue;
      const hello = machine.hello;
      machine.hello = null; // (given nothing until it is gone)
      await this.freeMachine(machine, searchId, 0, 0);
      if (reached)
        try {
          await this.shard(shard).fetch("https://shard/close", {
            method: "POST",
            body: JSON.stringify({ group: this.groupId, machine: id, code: 4008, reason: "its job may not have arrived" }),
          });
          continue;
        } catch {
          reached = false; // (nor for the others of this shard)
        }
      const now = await this.state.storage.get<Machine>(`machine:${id}`);
      if (now && !now.hello) await this.state.storage.put(`machine:${id}`, { ...now, hello });
    }
    await this.endIfOver(searchId);
    if (!reached) this.scheduleLater();
  }

  // A search told to stop whose last machine is free ends (not awaited: it waits for the pass this is part of).
  private async endIfOver(searchId: string): Promise<boolean> {
    const search = await this.state.storage.get<Search>(`search:${searchId}`);
    if (!search?.stopping || (await this.machines()).some((machine) => machine.search === searchId)) return false;
    void this.dropSearch(searchId);
    return true;
  }

  private later: ReturnType<typeof setTimeout> | null = null;
  private scheduleLater(): void {
    this.later ??= setTimeout(() => {
      this.later = null;
      void this.schedule();
    }, RETRY_MS);
  }

  // Machines that were given a search and never got its job (it ended meanwhile): free again.
  private async unassign(searchId: string, ids: string[]): Promise<void> {
    for (const id of ids) {
      const machine = await this.state.storage.get<Machine>(`machine:${id}`);
      if (machine?.search === searchId) await this.freeMachine(machine, searchId, 0, 0);
    }
    // (not awaited: it waits for the pass this is part of)
    if (!(await this.endIfOver(searchId))) void this.scheduleSoon();
  }
}


// ---- a shard: machines' connections ----

export class Shard implements DurableObject {
  private jobs = new Map<string, string>(); // search -> its job (kept while this shard is awake)
  // machine/search -> a stop that came while the machine's job was still being fetched
  private assigning = new Map<string, { stopped: boolean }>();

  constructor(private readonly state: DurableObjectState, private readonly env: GroupEnv) {
    this.state.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
  }

  private coordinator(group: string): DurableObjectStub {
    return this.env.GROUPS.get(this.env.GROUPS.idFromName(group));
  }

  private socketOf(machine: string): WebSocket | undefined {
    return this.state.getWebSockets(machine)[0];
  }

  private send(socket: WebSocket | undefined, text: string): void {
    try {
      socket?.send(text);
    } catch {
      // closing
    }
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    if (request.headers.get("Upgrade")?.toLowerCase() === "websocket") {
      const group = url.searchParams.get("group") ?? "", machine = url.searchParams.get("machine") ?? "";
      const pair = new WebSocketPair();
      this.state.acceptWebSocket(pair[1], [machine]);
      pair[1].serializeAttachment({ group, machine });
      return new Response(null, { status: 101, webSocket: pair[0] });
    }
    const body = (await request.json()) as Record<string, unknown>;
    if (url.pathname === "/deliver") {
      const m = body.message;
      if (!obj(m)) return json({error:"invalid relay command"},400);
      for (const id of body.machines as string[]) {
        const ws=this.socketOf(id); if (!ws) continue;
        const a=ws.deserializeAttachment() as MachineSocket;
        if (a.group !== body.group) continue;
        const r=a.reserve;
        const tag=obj(body.tags) ? body.tags[id] : undefined;
        if (typeof tag === "string" && m.type === "stop") {
          // A stop can reach the shard while /assign is still fetching this
          // job. Remember the allocation tag so no delayed job can start.
          if (r && r.tag !== tag) continue;
          a.retired=tag; ws.serializeAttachment(a);
          if (!r) continue;
        }
        const coming = m.type === "stop" ? this.assigning.get(`${id}/${m.search}`) : undefined;
        if (coming) { coming.stopped = true; continue; }
        if (m.type === "ordered-command") {
          if (!r?.ordered || !r.ready || r.stopping || r.tag !== tag || r.search !== m.search || r.slot !== m.slot ||
              !innerPacket(m.message,windowShare(r.requires)?WINDOW_COMMANDS:ORDERED_COMMANDS)) continue;
          if (!offers(await this.state.storage.get<Hello>(`hello:${id}`),r.requires)) continue;
          // Re-read after the storage await: replacement of a reservation invalidates the command.
          const now=(ws.deserializeAttachment() as MachineSocket).reserve;
          if (!now || now.tag !== tag || now.slot !== r.slot || now.search !== r.search || now.stopping) continue;
          if (m.message.type === "job") {
            if (now.job) continue;
            now.job=m.message.job; a.reserve=now; ws.serializeAttachment(a);
          } else if (now.job !== m.message.job) continue;
          this.send(ws,JSON.stringify({type:"ordered-command",search:r.search,message:m.message}));
          continue;
        }
        if (r) {
          if (r.search !== m.search) continue;
          if (m.type === "stop") { r.stopping=true; ws.serializeAttachment(a); }
          else if (r.ordered) continue;  // no independent overall/baseline/cooldown
        }
        this.send(ws,JSON.stringify(m));
      }
      return json({});
    }
    if (url.pathname === "/assign") {
      const group=body.group as string, search=body.search as string;
      const key=search+":"+String(body.instance ?? "");
      let job=this.jobs.get(key);
      const given=body.assigned as {machine:string;slot:number}[], stopped=new Set<string>();
      if (job === undefined) {
        const coming=given.map(({machine}) => ({machine, state:{stopped:false}}));
        for (const {machine,state} of coming) this.assigning.set(`${machine}/${search}`,state);
        let answer:Response;
        try {
          answer=await this.coordinator(group).fetch(
            `https://group/groups/${group}/job?search=${encodeURIComponent(search)}`);
        } finally {
          for (const {machine,state} of coming) {
            if (this.assigning.get(`${machine}/${search}`) === state) this.assigning.delete(`${machine}/${search}`);
            if (state.stopped) stopped.add(machine);
          }
        }
        if (!answer.ok) return json({error:"no such search"},404);
        job=await answer.text();
        if (this.jobs.size >= 8) this.jobs.delete(this.jobs.keys().next().value!);
        this.jobs.set(key,job);
      }
      const parsed=JSON.parse(job) as Obj, spec=requirement(parsed);
      if (!spec) return json({error:"invalid stored capability requirement"},400);
      for (const {machine,slot} of given) {
        const ws=this.socketOf(machine);
        if (!ws) { this.queue(group,{machine,gone:true}); continue; }
        if (spec.need) {
          const hello=await this.state.storage.get<Hello>(`hello:${machine}`);
          const a=ws.deserializeAttachment() as MachineSocket;
          const tag=String(body.instance)+":"+slot;
          if (a.group !== group || a.busy || a.reserve || a.retired === tag || !fitsHello(hello,{
              version:String(parsed.version),packs:parsed.packs as Record<string,string> ?? {},requires:spec.need})) {
            this.queue(group,{machine,message:{type:"reservation-rejected",search,slot,assignmentTag:tag}}); continue;
          }
          a.reserve={search,slot,tag,requires:spec.need,ordered:spec.ordered,ready:!spec.ordered};
          ws.serializeAttachment(a);
          if (spec.ordered) {
            this.send(ws,JSON.stringify({type:"ordered-reserve",search,slot,...(windowShare(spec.need)?{windowShare:true}:{})}));
            continue;
          }
        }
        if (stopped.has(machine)) {   // (told to stop before it had the job: done, nothing searched)
          this.queue(group,{machine,message:{type:"final",search,iterations:0,seconds:0}});
          continue;
        }
        this.send(ws,`{"type":"job","search":${JSON.stringify(search)},"slot":${slot},` +
          `"cooldownMs":${Number(body.cooldownMs)},"best":${JSON.stringify(body.best ?? null)},"job":${job}}`);
      }
      return json({});
    }
    if (url.pathname === "/close") {
      const ws = this.socketOf(body.machine as string);
      if (ws) ws.close(Number(body.code) || 4000, String(body.reason ?? ""));
      else this.queue(body.group as string, { machine: body.machine as string, gone: true });
      return json({});
    }
    return json({ error: "not found" }, 404);
  }

  async webSocketMessage(socket: WebSocket, data: string | ArrayBuffer): Promise<void> {
    if (typeof data !== "string") return;
    if (data.length > MAX_MESSAGE_BYTES) {
      socket.close(4009, "message too large");
      return;
    }
    let message: unknown;
    try {
      message = JSON.parse(data);
    } catch {
      return;
    }
    if (!obj(message)) return;
    const a=socket.deserializeAttachment() as MachineSocket;
    const r=a.reserve;
    if (message.type === "hello") {
      const h=workerHello(message);
      // A Durable Object WebSocket attachment is only 2 KiB. Store the
      // complete verified device list in shard storage instead of the socket.
      await this.state.storage.put(`hello:${a.machine}`,h);
      if (r && !offers(h,r.requires)) {
        // No more frames reach a reservation whose real socket withdrew its capability.
        r.ready=false; r.stopping=true; socket.serializeAttachment(a);
        socket.close(4003,"search capabilities changed");return;
      }
      this.queue(a.group,{machine:a.machine,message:h}); return;
    }
    if (message.type === "busy" || message.type === "free") {
      a.busy=message.type === "busy"; socket.serializeAttachment(a);
    }
    if (message.type === "ordered-ready" || message.type === "ordered-event") {
      if (!r?.ordered || r.stopping || r.search !== message.search) return;
      if (message.type === "ordered-ready") {
        if (a.busy || r.ready || message.slot !== r.slot) return;
        r.ready=true; socket.serializeAttachment(a);
        this.queue(a.group,{machine:a.machine,message:{type:"ordered-ready",search:r.search,slot:r.slot,assignmentTag:r.tag}});
      } else if (r.ready && innerPacket(message.message,windowShare(r.requires)?WINDOW_EVENTS:ORDERED_EVENTS) && r.job === message.message.job) {
        this.queue(a.group,{machine:a.machine,message:{type:"ordered-event",search:r.search,slot:r.slot,assignmentTag:r.tag,message:message.message}});
      }
      return;
    }
    if (!["busy","free","speed","best","final","error"].includes(String(message.type))) return;
    if (r && message.search !== undefined && message.search !== r.search) return;
    if (r?.ordered && (message.type === "speed" || message.type === "best")) return;
    if (r && (message.type === "final" || message.type === "error") && message.search === r.search) {
      delete a.reserve; socket.serializeAttachment(a);
    }
    this.queue(a.group,{machine:a.machine,message:{...message,assignmentTag:r?.tag}});
  }

  async webSocketClose(socket: WebSocket): Promise<void> {
    const {group,machine}=socket.deserializeAttachment() as MachineSocket;
    await this.state.storage.delete(`hello:${machine}`);
    this.queue(group,{machine,gone:true});
  }

  // What its machines say goes up in one request a batch (the coordinator sees this shard a few times a second at
  // most, however many machines it holds).
  private pending: { machine: string; message?: unknown; gone?: boolean }[] = [];
  private pendingGroup = "";
  private flushing: ReturnType<typeof setTimeout> | null = null;
  private queue(group: string, item: { machine: string; message?: unknown; gone?: boolean }): void {
    this.pendingGroup = group;
    this.pending.push(item);
    if (this.flushing) return;
    this.flushing = setTimeout(async () => {
      this.flushing = null;
      const items = this.pending;
      this.pending = [];
      await this.coordinator(this.pendingGroup).fetch(`https://group/groups/${this.pendingGroup}/machines`, {
        method: "POST",
        body: JSON.stringify({ items }),
      });
    }, SHARD_BATCH_MS);
  }

  async webSocketError(socket: WebSocket): Promise<void> {
    await this.webSocketClose(socket);
  }
}
