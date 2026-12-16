// Simulated games for the replication bench and tests (Notion task 5): they speak the engine's wire format, the
// states in the engine's own byte layouts (coop_net.cpp send_actor_state + coop_puppet.cpp write_look,
// coop_npc.cpp write_state), and count what reaches them by message type.
import net from 'node:net';
import { M, PROTOCOL_VERSION, encode, createDecoder, encodeText, readStringZ } from '../src/protocol.js';
import { NPC_KIND, HELI_ENTITY, applyDelta } from '../src/replication.js';

const z = (s) => Buffer.concat([encodeText(s), Buffer.from([0])]);
const f32 = (...values) => {
  const b = Buffer.alloc(values.length * 4);
  values.forEach((v, i) => b.writeFloatLE(v, i * 4));
  return b;
};
const u8 = (v) => Buffer.from([v]);
const u16 = (v) => {
  const b = Buffer.alloc(2);
  b.writeUInt16LE(v, 0);
  return b;
};
const u32 = (v) => {
  const b = Buffer.alloc(4);
  b.writeUInt32LE(v >>> 0, 0);
  return b;
};

// A game connected to the server. bandwidth (bytes/s, 0: unlimited): it reads no faster, as a slow link would let it.
// latencyMs: what it reads is handled that much later.
// keep: every message it gets is kept in game.kept ([type, payload]), those that come with the welcome too
export function simGame(port, name, { secret = null, bandwidth = 0, latencyMs = 0, ack = true, keep = false } = {}) {
  const socket = net.connect(port, '127.0.0.1');
  socket.setNoDelay(true);
  const game = {
    name, socket, id: null,
    got: {},             // type -> { messages, bytes }
    kept: [],
    handlers: new Map(), // type -> [fn(payload)]
    send: (type, payload = Buffer.alloc(0)) => socket.write(encode(type, payload)),
    on(type, fn) {
      if (!this.handlers.has(type)) this.handlers.set(type, []);
      this.handlers.get(type).push(fn);
    },
    bytes: () => Object.values(game.got).reduce((a, t) => a + t.bytes, 0),
    handledBytes: () => handled,
    reset() {
      game.got = {};
    },
    close: () => socket.destroy(),
  };
  let handled = 0; // bytes of messages handled, as the engine counts them for M.ACK
  const handle = (type, payload) => {
    handled = (handled + payload.length + 6) >>> 0;
    if (keep) game.kept.push([type, payload]);
    const t = (game.got[type] ??= { messages: 0, bytes: 0 });
    t.messages++;
    t.bytes += payload.length + 6;
    for (const fn of game.handlers.get(type) ?? []) fn(payload);
  };
  const decode = createDecoder((type, payload) => {
    const copy = Buffer.from(payload);
    if (latencyMs) setTimeout(() => handle(type, copy), latencyMs);
    else handle(type, copy);
  });
  // a bandwidth cap: after each chunk read, nothing more until that chunk's time on such a link has passed
  socket.on('data', (chunk) => {
    decode(chunk);
    if (!bandwidth) return;
    socket.pause();
    setTimeout(() => socket.resume(), (chunk.length / bandwidth) * 1000);
  });
  socket.on('error', () => {});
  return new Promise((resolve, reject) => {
    socket.once('error', reject);
    socket.on('connect', () => {
      game.on(M.WELCOME, (p) => {
        game.id = p.readUInt32LE(0);
        // as coop_net.cpp OnFrame: how much it has handled, every 100 ms (ack: false, a game from before M.ACK)
        if (ack) {
          const timer = setInterval(() => !socket.destroyed && game.send(M.ACK, u32(handled)), 100);
          socket.on('close', () => clearInterval(timer));
        }
        resolve(game);
      });
      game.send(M.HELLO, Buffer.concat([u16(PROTOCOL_VERSION), z(name), z('dev'),
        ...(secret ? [u8(1), z(secret)] : [])]));
    });
  });
}

// a game has handled everything the server sent before this
export function roundTrip(game) {
  return new Promise((resolve) => {
    const fn = () => {
      game.handlers.set(M.PONG, (game.handlers.get(M.PONG) ?? []).filter((f) => f !== fn));
      resolve();
    };
    game.on(M.PONG, fn);
    game.send(M.PING, Buffer.alloc(8));
  });
}

const LOOK_STRINGS = ['actors\\stalker_neutral\\stalker_neutral_1', 'wpn_ak74', 'actor_stalker'];

// ACTOR_STATE as the engine writes it (protocol 30): level, where, where it looks, SLook's numbers, then its strings
// (model, item, faction) only with strings: true (the game sends them when they change and every 2 s)
export function actorState(level, [x, y, z3], yaw, { pitch = 0, legs = 3, torso = 7, head = 1, seq = 0, strings = true,
  look = LOOK_STRINGS } = {}) {
  return Buffer.concat([z(level), f32(x, y, z3, yaw), f32(pitch, yaw, 0.1, pitch, 0), u16(legs), u16(torso), u16(head),
    u8(seq), u8(0), u8(0), u8(140), u8(strings ? 1 : 0), ...(strings ? look.map(z) : [])]);
}

// protocol 29's ACTOR_STATE: the strings in the middle, every time
export function actorStateLegacy(level, [x, y, z3], yaw) {
  return Buffer.concat([z(level), f32(x, y, z3, yaw), f32(0, yaw, 0.1, 0, 0), u16(3), u16(7), u16(1),
    u8(0), z(LOOK_STRINGS[0]), z(LOOK_STRINGS[1]), u8(0), u8(0), z(LOOK_STRINGS[2]), u8(140)]);
}

// a shot as the engine sends it: ACTOR_ACTION eShot, then eBullets (u32 no NPC, weapon, ammo, SCartridgeParam (7 f32,
// as the engine's struct), u8 flags, vec3, f32 speed, u8 count, per bullet vec3 + s32 seed)
export function shot() {
  return [Buffer.from([0, 0]), Buffer.concat([u8(3), u32(0xffff), z('wpn_ak74'), z('ammo_5.45x39_fmj'),
    Buffer.alloc(28), u8(0), f32(0, 1, 0, 800), u8(1), f32(0, 0, 1), u32(12345)])];
}

// A level's NPCs as the authority's game has them, moving on with step(dt): some walk, some aim, motions play on
export function npcWorld({ stalkers = 30, monsters = 10, size = 400, seed = 1, walking = 0.4, aiming = 0.15 } = {}) {
  let s = seed;
  const rnd = () => ((s = (s * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff);
  const npcs = [];
  for (let i = 0; i < stalkers + monsters; i++) {
    const stalker = i < stalkers;
    npcs.push({
      id: 1000 + i, stalker,
      pos: [rnd() * size - size / 2, 10 + rnd() * 5, rnd() * size - size / 2],
      heading: rnd() * 6.28, walks: rnd() < walking, aims: stalker && rnd() < aiming,
      health: 1, parts: stalker ? 3 : 1,
      motions: stalker ? [0x10001, 0x10020, 0x10030] : [0x20005],
      times: stalker ? [0, 0, 0] : [0], lengths: stalker ? [1.2, 2.0, 3.0] : [1.5],
      aim: Array.from({ length: 12 }, () => rnd()), item: stalker ? 5000 + i : 0xffffffff,
    });
  }
  return {
    npcs,
    step(dt) {
      for (const n of npcs) {
        if (n.walks) {
          n.pos[0] += Math.sin(n.heading) * 1.5 * dt;
          n.pos[2] += Math.cos(n.heading) * 1.5 * dt;
          if (rnd() < 0.02) n.heading += rnd() - 0.5;
        }
        if (n.aims) n.aim = n.aim.map((q) => q + (rnd() - 0.5) * 0.01);
        n.times = n.times.map((t, i) => (t + dt) % n.lengths[i]);
        if (rnd() < 0.005) n.motions[0] ^= 1;
      }
    },
  };
}

const s16 = (...values) => {
  const b = Buffer.alloc(values.length * 2);
  values.forEach((v, i) => b.writeInt16LE(Math.max(-32767, Math.min(32767, Math.round(v))), i * 2));
  return b;
};
const angle16 = (a) => s16((Math.atan2(Math.sin(a), Math.cos(a)) / Math.PI) * 32767);

// one NPC as coop_npc.cpp write_state writes it, without its id: heading and aim quaternions in 16 bits
export function npcBlob(n) {
  return Buffer.concat([f32(...n.pos), angle16(n.heading), f32(n.heading, 0, n.heading, 0, n.health), u8(n.stalker ? 1 : 0),
    ...(n.stalker ? [u8(1), s16(...n.aim.map((q) => Math.max(-1, Math.min(1, q - 0.5)) * 32767))] : []), u8(n.parts),
    ...n.motions.map((m, i) => Buffer.concat([u32(m), f32(n.times[i])])), u32(n.item)]);
}

// protocol 28's layout (every value a float), for the old protocol's bytes in the bench
export function npcBlobFloats(n) {
  return Buffer.concat([f32(...n.pos, n.heading, n.heading, 0, n.heading, 0, n.health), u8(n.stalker ? 1 : 0),
    ...(n.stalker ? [u8(1), f32(...n.aim)] : []), u8(n.parts),
    ...n.motions.map((m, i) => Buffer.concat([u32(m), f32(n.times[i])])), u32(n.item)]);
}

// protocol 28: NPC_STATES as the authority sends it, every NPC in full (no helicopters: their count 0)
export function npcStatesLegacy(level, npcs) {
  return Buffer.concat([z(level), u16(npcs.length), ...npcs.map((n) => Buffer.concat([u32(n.id), npcBlobFloats(n)])), u8(0)]);
}

// protocol 29: a snapshot as the authority sends it (coop_npc.cpp send_states): parts of at most perPart NPCs, the
// helicopters' block (HELI_ENTITY) in the first
let snapshotSeq = 0;
export function npcStates(level, npcs, { perPart = 100, heli = Buffer.from([0]) } = {}) {
  const snapshot = snapshotSeq++ & 0xffff;
  const entities = [...npcs.map((n) => [n.id, npcBlob(n)]), ...(heli ? [[HELI_ENTITY, heli]] : [])];
  const parts = Math.max(1, Math.ceil(entities.length / perPart));
  const out = [];
  for (let part = 0; part < parts; part++) {
    const these = entities.slice(part * perPart, (part + 1) * perPart);
    out.push(Buffer.concat([z(level), u16(snapshot), u8(part), u8(parts), u16(these.length),
      ...these.map(([id, blob]) => Buffer.concat([u32(id), u16(blob.length), blob]))]));
  }
  return out;
}

// A game's side of NPC_REPL, as coop_npc.cpp on_npc_repl does it: the blocks it has (level -> Map id ->
// { seq, blob, at }), records left be when their base is another, and the GONE ones.
export function npcReceiver(game) {
  const r = { levels: new Map(), stale: 0, gone: 0, records: 0 };
  game.on(M.NPC_REPL, (p) => {
    const level = readStringZ(p, 0);
    let at = p.indexOf(0) + 1;
    if (!r.levels.has(level)) r.levels.set(level, new Map());
    const bases = r.levels.get(level);
    for (let count = p.readUInt16LE(at), i = (at += 2, 0); i < count; i++) {
      const id = p.readUInt32LE(at);
      const kind = p[at + 4];
      const seq = p[at + 5];
      at += 6;
      r.records++;
      const base = bases.get(id);
      if (kind === NPC_KIND.FULL) {
        const size = p.readUInt16LE(at);
        bases.set(id, { seq, blob: Buffer.from(p.subarray(at + 2, at + 2 + size)), at: Date.now() });
        at += 2 + size;
      } else if (kind === NPC_KIND.DELTA) {
        const next = applyDelta(base?.blob ?? null, p, at);
        at = next.at;
        if (!next.blob || base.seq !== ((seq - 1) & 0xff)) r.stale++;
        else bases.set(id, { seq, blob: next.blob, at: Date.now() });
      } else if (kind === NPC_KIND.SAME) {
        if (!base || base.seq !== seq) r.stale++;
        else base.at = Date.now();
      } else if (kind === NPC_KIND.GONE) {
        bases.delete(id);
        r.gone++;
      }
    }
  });
  return r;
}
