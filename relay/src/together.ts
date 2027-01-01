// TAS together (docs/REMOTE.md, "TAS together"): one Durable Object per session, on one map.
//
// The session carries what its people say to each other and keeps almost nothing: in storage, only what lets
// people join and come back while it lives (its invite's hash, the map's run code, who is who, who dropped out
// and when); in each connection's attachment, its person. Everything a person shares (their TASes, bests,
// settings, history, where they are) is passed on as it comes and never kept: someone who joins gets it from the
// others, who answer their arrival with their state. When the session ends, everything is deleted.
//
// Each message a person sends is billed (incoming WebSocket messages), what the relay sends is not: a person's
// window sends only what changed, throttled (docs/REMOTE.md has the rates); the relay passes each message on at
// once (no timers: the object sleeps between messages, and its connections stay open while it does).

import { json, plainName } from "./group";

export interface TogetherEnv {
  GROUPS: DurableObjectNamespace;
  ROOMS: DurableObjectNamespace;
  // (tests: shorter waits, a smaller session)
  TOGETHER_AWAY_MS?: string;
  TOGETHER_EMPTY_MS?: string;
  TOGETHER_MAX_PEOPLE?: string;
}

const MAX_PEOPLE = 16;
const NEVER_JOINED_MS = 10 * 60 * 1000; // a session nobody joined ends after this
const EMPTY_MS = 2 * 60 * 1000; // a session everyone left (or dropped out of) ends after this
const AWAY_MS = 60 * 1000; // someone whose connection dropped and who is not back within this has left
const MAX_RUN_CODE_BYTES = 512 * 1024;
// the largest message of each kind; anything else is refused. An update carries what changed of a person's TASes
// (the list, bests, settings, searches), history rows and position, at most 3 a second; a state, everything (to a
// newcomer, or to everyone on connecting)
const MESSAGE_BYTES: Record<string, number> = {
  update: 512 * 1024,
  state: 1024 * 1024,
  lend: 256,
  room: 256,
  // a history row's inputs, asked of its owner and its answer (rows travel without them)
  ask: 512,
  inputs: 512 * 1024,
  leave: 256,
  close: 256,
  // the name a person goes by, changed while in the session
  name: 256,
  // a borrower telling a lender how many of their machines are connected to its room, and whether a search uses them
  lent: 256,
};
// per person: a burst of 60 messages, then 10 a second (a window sends 3 updates a second at most, and keeps
// within this whatever the others ask of it); every message counts but leaving, and closing by the host
const BUCKET_SIZE = 60;
const BUCKET_PER_SECOND = 10;
const DROPPED_BEFORE_CLOSE = 300; // messages refused for speed before the connection is closed
// what a person's message may say to the others: its type and its fields, never the relay's own (`event`), never
// who it is from (`from`: the relay's word); a room's code goes on only once its secret proved it the sender's
const ROOM_CODE = /^[A-Z2-9]{8}$/;

// codes as rooms' and groups' (no 0/O, 1/I/L)
export const TOGETHER_ALPHABET = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";

// An invite's last letter: a check of the rest (the session's id and the key's other letters), so that a mistyped
// invite is told apart from one whose session has ended. Each letter is weighted by its place (31 is prime: any one
// letter changed, or two neighbours swapped, changes the check).
export function inviteCheck(text: string): string {
  let sum = 0;
  for (let index = 0; index < text.length; ++index) sum += (index + 1) * Math.max(0, TOGETHER_ALPHABET.indexOf(text[index]));
  return TOGETHER_ALPHABET[sum % TOGETHER_ALPHABET.length];
}

export function randomCode(length: number): string {
  // (rejection sampling: every letter equally likely)
  let code = "";
  while (code.length < length) {
    for (const byte of crypto.getRandomValues(new Uint8Array(length * 2))) {
      if (byte < 248 && code.length < length) code += TOGETHER_ALPHABET[byte % TOGETHER_ALPHABET.length];
    }
  }
  return code;
}

async function sha256(text: string): Promise<string> {
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(text));
  return Array.from(new Uint8Array(digest), (b) => b.toString(16).padStart(2, "0")).join("");
}

function clean(text: unknown, length: number, fallback: string): string {
  return plainName(text, length) || fallback;
}

interface Meta {
  id: string;
  key: string; // the invite key's hash
  name: string;
  map: { uid: string; name: string };
  group: string; // the group whose members see it ("": none)
  host: string; // who created it (a person's hash)
  created: number;
  next: number; // the next person's number
}

interface Person {
  id: string; // "p1", "p2"... (the same each time someone comes back)
  who: string; // sha256(member:secret)
  name: string;
  host: boolean;
  replaced?: boolean; // its member connected again (this connection is closing)
  left?: boolean; // said it leaves
}

interface Away {
  name: string;
  since: number;
}

const ENDED = 4001; // the session ended (closed by its host, or empty)
const REPLACED = 4000;
const REFUSED = 4004; // no such session, not its invite, full (the refusal says which: its `reason`)
const TOO_FAST = 4008;

export class Together implements DurableObject {
  private buckets = new Map<string, { tokens: number; at: number; dropped: number; told: number }>();

  constructor(private readonly state: DurableObjectState, private readonly env: TogetherEnv) {
    this.state.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
  }

  private number(value: string | undefined, fallback: number): number {
    const parsed = Number(value);
    return Number.isFinite(parsed) && parsed > 0 ? parsed : fallback;
  }
  private get awayMs() { return this.number(this.env.TOGETHER_AWAY_MS, AWAY_MS); }
  private get emptyMs() { return this.number(this.env.TOGETHER_EMPTY_MS, EMPTY_MS); }
  private get maxPeople() { return this.number(this.env.TOGETHER_MAX_PEOPLE, MAX_PEOPLE); }

  // The people in (connections not replaced, not left).
  private present(except?: WebSocket): { socket: WebSocket; person: Person }[] {
    const list: { socket: WebSocket; person: Person }[] = [];
    for (const socket of this.state.getWebSockets()) {
      if (socket === except) continue;
      const person = socket.deserializeAttachment() as Person | null;
      if (person && !person.replaced && !person.left) list.push({ socket, person });
    }
    return list;
  }

  private send(socket: WebSocket, text: string): void {
    try {
      socket.send(text);
    } catch {
      // closing: its close handler tidies up
    }
  }

  private broadcast(message: unknown, except?: WebSocket): void {
    const text = JSON.stringify(message);
    for (const { socket } of this.present(except)) this.send(socket, text);
  }

  // A connection refused after the upgrade (the window learns why, and does not try again). reason: "ended" (no
  // such session: with a well-formed invite, one that has ended), "key" (not the session's invite), "member" (no
  // member's credentials), "full".
  private refuse(code: number, reason: string, why: string): Response {
    const pair = new WebSocketPair();
    pair[1].accept();
    pair[1].send(JSON.stringify({ event: "refused", reason, message: why }));
    pair[1].close(code, why);
    return new Response(null, { status: 101, webSocket: pair[0] });
  }

  private group(id: string): DurableObjectStub {
    return this.env.GROUPS.get(this.env.GROUPS.idFromName(id));
  }

  // What a group's members see of it (docs/REMOTE.md: GET /groups/ID/sessions).
  private async summary(meta: Meta): Promise<unknown> {
    const away = await this.state.storage.list<Away>({ prefix: "away:" });
    return {
      id: meta.id,
      name: meta.name,
      map: meta.map,
      since: meta.created,
      people: [
        ...this.present().map(({ person }) => ({ name: person.name, host: person.host })),
        ...Array.from(away.values(), (person) => ({ name: person.name, away: true })),
      ],
    };
  }

  async fetch(request: Request): Promise<Response> {
    const url = new URL(request.url);
    if (url.pathname === "/create" && request.method === "POST") return this.create(request);
    const meta = await this.state.storage.get<Meta>("meta");
    if (url.pathname === "/summary") return meta ? json(await this.summary(meta)) : json({ error: "ended" }, 404);
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket")
      return json({ error: "a session is joined with a WebSocket" }, 426);
    if (!meta) return this.refuse(REFUSED, "ended", "this session has ended");
    if ((await sha256((url.searchParams.get("key") ?? "").toUpperCase())) !== meta.key)
      return this.refuse(REFUSED, "key", "this is not the session's invite");
    const member = url.searchParams.get("member") ?? "", secret = url.searchParams.get("secret") ?? "";
    if (member.length < 8 || secret.length < 16) return this.refuse(REFUSED, "member", "a member joins with an id and a secret");
    const who = await sha256(`${member}:${secret}`);

    // the same member again (a new connection after a drop the relay has not noticed yet): it replaces the old one
    let back = false;
    for (const { socket, person } of this.present()) {
      if (person.who !== who) continue;
      socket.serializeAttachment({ ...person, replaced: true } satisfies Person);
      try {
        socket.close(REPLACED, "replaced");
      } catch {
        // closed already
      }
      back = true;
    }
    if (this.present().length >= this.maxPeople) return this.refuse(REFUSED, "full", "the session is full");
    let id = await this.state.storage.get<string>(`person:${who}`);
    if (!id) {
      id = `p${meta.next}`;
      meta.next += 1;
      await this.state.storage.put({ meta, [`person:${who}`]: id });
    }
    if (await this.state.storage.get(`away:${id}`)) {
      back = true;
      await this.state.storage.delete(`away:${id}`);
    }
    await this.state.storage.delete("endAt");
    // (a new connection starts with what was left of the person's budget, none of its dropped messages)
    const bucket = this.buckets.get(id);
    if (bucket) bucket.dropped = 0;
    const person: Person = { id, who, name: clean(url.searchParams.get("name"), 40, "Someone"), host: who === meta.host };
    const pair = new WebSocketPair();
    this.state.acceptWebSocket(pair[1], [id]);
    pair[1].serializeAttachment(person);
    const away = await this.state.storage.list<Away>({ prefix: "away:" });
    pair[1].send(JSON.stringify({
      event: "welcome",
      you: id,
      host: person.host,
      session: {
        id: meta.id, invite: `${meta.id}-${(url.searchParams.get("key") ?? "").toUpperCase()}`, name: meta.name,
        map: meta.map, group: meta.group || undefined,
        // (a window that has the map already does not need it again)
        ...(url.searchParams.get("known") === "1" ? {} : { runCode: await this.state.storage.get<string>("run") }),
      },
      people: [
        ...this.present(pair[1]).map(({ person: other }) => ({ id: other.id, name: other.name, host: other.host })),
        ...Array.from(away, ([key, other]) => ({ id: key.slice(5), name: other.name, away: true })),
      ],
    }));
    this.broadcast({ event: "joined", person: { id, name: person.name, host: person.host }, ...(back ? { back } : {}) }, pair[1]);
    await this.scheduleAlarm();
    return new Response(null, { status: 101, webSocket: pair[0] });
  }

  private async create(request: Request): Promise<Response> {
    if (await this.state.storage.get("meta")) return json({ error: "taken" }, 409);
    const body = (await request.json().catch(() => ({}))) as Record<string, unknown>;
    const { id, key } = body as { id: string; key: string };
    if (typeof body.member !== "string" || body.member.length < 8 || typeof body.secret !== "string" || body.secret.length < 16)
      return json({ error: "a session is created by a member (id and secret)" }, 400);
    if (typeof body.runCode !== "string" || !body.runCode || body.runCode.length > MAX_RUN_CODE_BYTES)
      return json({ error: "a session needs its map's run code (at most 512 KB)" }, 400);
    const map = (body.map ?? {}) as Record<string, unknown>;
    const group = typeof body.group === "string" ? body.group : "";
    const meta: Meta = {
      id,
      key: await sha256(key),
      name: clean(body.name, 60, clean(map.name, 60, "TAS together")),
      map: { uid: clean(map.uid, 100, ""), name: clean(map.name, 120, "") },
      group,
      host: await sha256(`${body.member}:${body.secret}`),
      created: Date.now(),
      next: 1,
    };
    if (group) {
      // shown to the group's members (only if this is one of them)
      const listed = await this.group(group).fetch(`https://group/groups/${group}/session`, {
        method: "POST",
        body: JSON.stringify({ op: "add", member: body.member, secret: body.secret, session: id, invite: `${id}-${key}` }),
      });
      if (!listed.ok) return listed;
    }
    await this.state.storage.put({ meta, run: body.runCode, endAt: meta.created + NEVER_JOINED_MS });
    await this.state.storage.setAlarm(meta.created + NEVER_JOINED_MS);
    return json({ id, invite: `${id}-${key}`, name: meta.name });
  }

  // ---- people's messages ----

  private allowed(person: Person, socket: WebSocket): boolean {
    const now = Date.now();
    const bucket = this.buckets.get(person.id) ?? { tokens: BUCKET_SIZE, at: now, dropped: 0, told: 0 };
    bucket.tokens = Math.min(BUCKET_SIZE, bucket.tokens + ((now - bucket.at) / 1000) * BUCKET_PER_SECOND);
    bucket.at = now;
    this.buckets.set(person.id, bucket);
    if (bucket.tokens >= 1) {
      bucket.tokens -= 1;
      return true;
    }
    bucket.dropped += 1;
    if (bucket.dropped >= DROPPED_BEFORE_CLOSE) {
      socket.close(TOO_FAST, "too many messages");
    } else if (now - bucket.told > 5000) {
      bucket.told = now;
      this.send(socket, JSON.stringify({ event: "error", message: "too many messages: some were dropped" }));
    }
    return false;
  }

  async webSocketMessage(socket: WebSocket, data: string | ArrayBuffer): Promise<void> {
    const person = socket.deserializeAttachment() as Person | null;
    if (!person || person.replaced || person.left) return;
    const say = (message: string) => this.send(socket, JSON.stringify({ event: "error", message }));
    let message: Record<string, unknown> = {};
    if (typeof data === "string") {
      try {
        const parsed: unknown = JSON.parse(data);
        if (typeof parsed === "object" && parsed !== null && !Array.isArray(parsed)) message = parsed as Record<string, unknown>;
      } catch {
        // (refused below, counted like any other)
      }
    }
    const type = typeof message.type === "string" ? message.type : "";
    // (leaving is never dropped, nor the host closing: whoever sent too much can still go)
    if (type !== "leave" && !(type === "close" && person.host) && !this.allowed(person, socket)) return;
    if (typeof data !== "string") return say("messages are text");
    const limit = MESSAGE_BYTES[type];
    if (!limit) return say(`no such message: ${type.slice(0, 20)}`);
    if (data.length > limit) return say(`${type}: too large (at most ${limit} bytes)`);

    if (type === "leave") {
      socket.serializeAttachment({ ...person, left: true } satisfies Person);
      this.broadcast({ event: "left", person: { id: person.id, name: person.name } }, socket);
      socket.close(1000, "left");
      await this.scheduleAlarm(socket);
      return;
    }
    if (type === "close") {
      if (!person.host) return say("only the person who started the session closes it");
      await this.end("host", "closed by its host");
      return;
    }
    if (type === "name") {
      // the name this person goes by from now on (for everyone, the newcomers too)
      const name = clean(message.name, 40, person.name);
      socket.serializeAttachment({ ...person, name } satisfies Person);
      this.broadcast({ event: "renamed", person: { id: person.id, name } });
      return;
    }
    const to = message.to;
    if (to !== undefined && typeof to !== "string") return say(`${type}: to whom?`);
    if (!to && (type === "lend" || type === "room" || type === "ask" || type === "inputs" || type === "lent"))
      return say(`${type}: to whom?`);
    // (the relay's events and who sent it are the relay's to say)
    const { event: _event, from: _from, secret, ...passed } = message;
    if (type === "room") {
      // a borrower's room, given to a lender: only a room of the sender's own (its secret proves it)
      if (typeof passed.code !== "string" || !ROOM_CODE.test(passed.code) || typeof secret !== "string" || secret.length > 100)
        return say("room: a room's code and its secret");
      const owned = await this.env.ROOMS.get(this.env.ROOMS.idFromName(passed.code)).fetch("https://room/owner", {
        method: "POST",
        body: JSON.stringify({ secret }),
      });
      if (!owned.ok) return say("room: not a room of yours");
    }
    const text = JSON.stringify({ ...passed, from: person.id });
    if (to) {
      // to one person (a newcomer's state, lending, a row's inputs)
      const target = this.present(socket).find(({ person: other }) => other.id === to);
      if (!target) return say(`${to.slice(0, 20)} is not here`);
      this.send(target.socket, text);
      return;
    }
    for (const { socket: other } of this.present(socket)) this.send(other, text);
  }

  async webSocketClose(socket: WebSocket): Promise<void> {
    const person = socket.deserializeAttachment() as Person | null;
    if (!person || person.replaced) return;
    if (!(await this.state.storage.get<Meta>("meta"))) return;   // (the session has ended: nothing is kept of it)
    if (!person.left) {
      // dropped out (the network, the window closed): away until it comes back
      try {
        socket.serializeAttachment({ ...person, left: true } satisfies Person);
      } catch {
        // (a closed connection keeps its attachment as it was; it is not counted anyway)
      }
      await this.state.storage.put(`away:${person.id}`, { name: person.name, since: Date.now() } satisfies Away);
      this.broadcast({ event: "away", person: { id: person.id, name: person.name } }, socket);
    }
    await this.scheduleAlarm(socket);
  }

  async webSocketError(socket: WebSocket): Promise<void> {
    await this.webSocketClose(socket);
  }

  // The next thing to do: someone away too long leaves, an empty session ends.
  private async scheduleAlarm(closing?: WebSocket): Promise<void> {
    let endAt = await this.state.storage.get<number>("endAt");
    if (this.present(closing).length === 0 && !endAt) {
      endAt = Date.now() + this.emptyMs;
      await this.state.storage.put("endAt", endAt);
    }
    let next = endAt ?? Number.POSITIVE_INFINITY;
    for (const away of (await this.state.storage.list<Away>({ prefix: "away:" })).values())
      next = Math.min(next, away.since + this.awayMs);
    if (Number.isFinite(next)) await this.state.storage.setAlarm(next);
    else await this.state.storage.deleteAlarm();
  }

  async alarm(): Promise<void> {
    if (!(await this.state.storage.get<Meta>("meta"))) {
      await this.state.storage.deleteAll();   // (what a session that had ended left behind)
      return;
    }
    const now = Date.now();
    for (const [key, away] of await this.state.storage.list<Away>({ prefix: "away:" })) {
      if (now - away.since < this.awayMs) continue;
      await this.state.storage.delete(key);
      this.broadcast({ event: "left", person: { id: key.slice(5), name: away.name } });
    }
    const endAt = await this.state.storage.get<number>("endAt");
    if (endAt && now >= endAt && this.present().length === 0) {
      await this.end("empty", "everyone left");
      return;
    }
    await this.scheduleAlarm();
  }

  // The session ends: its people are told (reason: "host", "empty"), its group forgets it, nothing of it is kept.
  private async end(reason: string, why: string): Promise<void> {
    const meta = await this.state.storage.get<Meta>("meta");
    this.broadcast({ event: "closed", reason, message: why });
    for (const socket of this.state.getWebSockets()) {
      try {
        socket.close(ENDED, why);
      } catch {
        // closed already
      }
    }
    if (meta?.group) {
      await this.group(meta.group).fetch(`https://group/groups/${meta.group}/session`, {
        method: "POST",
        body: JSON.stringify({ op: "remove", session: meta.id }),
      }).catch(() => undefined);
    }
    await this.state.storage.deleteAlarm();
    await this.state.storage.deleteAll();
  }
}
