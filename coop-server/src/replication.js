// How the server passes states on (Notion «Сетевой слой: репликация», task 5).
// Events (world changes, deaths, hits, facts...) go to every game reliably and in the order they came. States (where
// a player is, a level's NPCs) are only worth their newest: a game whose link is backed up gets the latest one when
// it drains, those in between are dropped, so its events don't wait behind states nobody needs any more.
import { encode } from './protocol.js';

// server.cfg [net] (config.js), the defaults
export const NET_DEFAULTS = {
  peer_other_level_ms: 1000, // a player on another level (or in the menu) hears where a player is this often at most
  peer_strings_ms: 5000,     // a player's model, item in hands and faction go to each game when they change, and at
                             // least this often (protocol 30)
  host_npc_ms: 1000,         // the host gets each NPC this often (it only keeps track of the squads)
  congest_kb: 64,            // a game's link with more than this waiting to go out is backed up: states wait for it
  inflight_kb: 16,           // ... or with more than this sent and not yet handled by the game, as its ACKs say (the
                             // system's own send buffer can hold seconds of a slow link: the game's word is what counts)
  ack_stall_ms: 10000,       // a game whose ACKs keep coming but stay more than inflight_kb behind this long counts
                             // wrong (0: never): taken as caught up, so states don't stop for it for good
  // a level's NPCs (protocol 29, createNpcReplication)
  npc_near_m: 50,        // m: NPCs this near a player go to its game with every snapshot of the authority's
  npc_mid_m: 120,        // m: up to here at most every npc_mid_ms, farther every npc_far_ms
  npc_mid_ms: 200,
  npc_far_ms: 400,       // keep it under the games' npc_fresh_ms (mod_system_coop.ltx [coop_net])
  npc_cut_m: 0,          // m: farther NPCs don't go at all (0: all go); must be more than the games' online radius
  npc_keyframe_ms: 3000, // a full block at least this often, whatever went before
  npc_delta: true,       // changes only (0: every block in full)
};

const FLUSH_CHECK_MS = 20;

// all bytes and messages that went out, by message type, and the states dropped for newer ones
export function createNetStats() {
  return { out: {}, in: {}, held: 0, replaced: 0, skipped: 0 };
}

const count = (table, type, bytes) => {
  const t = (table[type] ??= { messages: 0, bytes: 0 });
  t.messages++;
  t.bytes += bytes;
};

export function countIn(stats, type, bytes) {
  count(stats.in, type, bytes);
}

// One game's way out. send: an event, written at once; the states held from the same sender go (they are older,
// and must not come after it). state: written at once unless the link is backed up, else held under key, the newer
// one taking the older one's place. The held ones go when the link has drained. Backed up: more than congestBytes
// waiting in Node, or, once the game has said how much it handled (ack, M.ACK), more than inflightBytes on the way.
// stallMs, onStall(behindBytes): ACKs that keep coming yet stay more than inflightBytes behind for stallMs are off (a
// game that lost count: PC check 2026-12-16, every state held from it for 30 min): from then on its count is taken
// as that much further on, and onStall says so.
export function createOutbox(socket, { congestBytes = NET_DEFAULTS.congest_kb * 1024,
  inflightBytes = NET_DEFAULTS.inflight_kb * 1024, stallMs = NET_DEFAULTS.ack_stall_ms, onStall = () => {},
  stats = createNetStats(), onBytes = () => {} } = {}) {
  const held = new Map(); // key -> { from, type, payload }
  let written = 0; // bytes written this connection, wrapping at 32 bits as the game's count does
  let acked = null; // what the game last said it handled (null: it never said: an older game)
  let skew = 0; // added to the game's count once it was found off
  let behindSince = null; // the first ACK of a run that stayed more than inflightBytes behind
  const inFlight = () => (written - acked - skew) >>> 0;
  const backedUp = () => socket.writableLength > congestBytes || (acked !== null && inFlight() > inflightBytes);
  const write = (type, payload) => {
    const frame = encode(type, payload);
    written = (written + frame.length) >>> 0;
    count(stats.out, type, frame.length);
    onBytes(frame.length);
    socket.write(frame);
  };
  const flush = () => {
    const all = [...held.values()];
    held.clear();
    for (const h of all) {
      write(h.type, h.payload);
      h.onWrite?.();
    }
  };
  // held ones go once the backlog is down again: on 'drain', or (a backlog under the socket's own high-water mark
  // brings no 'drain') when a look a moment later finds it so
  let timer = null;
  const check = () => {
    timer = null;
    if (!held.size || socket.destroyed) return;
    if (!backedUp()) flush();
    else timer = setTimeout(check, FLUSH_CHECK_MS);
  };
  socket.on('drain', () => held.size && flush());
  socket.on('close', () => {
    clearTimeout(timer);
    held.clear();
  });
  const forget = (from) => {
    for (const [key, h] of held) if (h.from === from) held.delete(key);
  };
  return {
    send(type, payload, from = null) {
      if (from !== null && held.size) forget(from);
      write(type, payload);
    },
    // onWrite: called once it is really written (a held one may be dropped instead)
    state(key, from, type, payload, onWrite = null) {
      if (!backedUp() && !held.has(key)) {
        write(type, payload);
        onWrite?.();
        return true;
      }
      if (held.has(key)) stats.replaced++;
      held.set(key, { from, type, payload, onWrite });
      stats.held++;
      timer ??= setTimeout(check, FLUSH_CHECK_MS);
      return false;
    },
    forget,
    backedUp,
    ack(bytes, now = Date.now()) {
      acked = bytes >>> 0;
      if (inFlight() >= 0x80000000) skew = (written - acked) >>> 0; // ahead of what it was taken for: as it says
      if (inFlight() <= inflightBytes) behindSince = null;
      else if (behindSince === null) behindSince = now;
      else if (stallMs && now - behindSince >= stallMs) {
        const behind = inFlight();
        skew = (written - acked) >>> 0;
        behindSince = null;
        onStall(behind);
      }
      if (held.size && !backedUp()) flush();
    },
    inFlight: () => (acked === null ? null : inFlight()),
    written: () => written,
    heldCount: () => held.size,
  };
}

// ---------------------------------------------------------------------------------------------------------------
// A player's state (protocol 30). ACTOR_STATE: stringZ level, vec3, f32 yaw, then SLook's numbers (5 f32, 3 u16, u8
// torso seq, u8 addons, u8 flags, u8 luminocity), u8 1 when its strings follow (stringZ model, item in hands, faction;
// the game sends them when they change and every 2 s), else 0. The server keeps the newest strings and puts them into a
// game's PEER_STATE when that game has not had them (peer_strings_ms at the latest), so most states go without.
const LOOK_FLAG_AT = 16 + 30; // from the end of the level's name: where, yaw, SLook's numbers

// { state: the payload with no strings (its flag 0), strings: the three strings' bytes or null }
export function splitActorState(payload) {
  const at = payload.indexOf(0) + 1 + LOOK_FLAG_AT;
  if (at <= LOOK_FLAG_AT || payload.length <= at) return { state: payload, strings: null }; // an older layout
  const state = Buffer.from(payload.subarray(0, at + 1));
  state[at] = 0;
  return { state, strings: payload[at] ? Buffer.from(payload.subarray(at + 1)) : null };
}

// a state as splitActorState gave it, with the strings put back in
export function withStrings(state, strings) {
  const at = state.indexOf(0) + 1 + LOOK_FLAG_AT;
  if (!strings || at <= LOOK_FLAG_AT || state.length !== at + 1) return state;
  const full = Buffer.concat([state, strings]);
  full[at] = 1;
  return full;
}

// ACTOR_ACTION kinds (coop_puppet.h EActorAction) that change the world, not just what is seen on a level: every game
// gets them; the others only the games on the sender's level (or all, while it is on none: the host, the menu)
export const WORLD_ACTIONS = new Set([
  9,  // eBodyRest: a body lies still, where it is in every game's A-Life
  10, // ePropRest: a thing lies still, in every game's A-Life
  11, // eGlassBreak: a pane broke (only an online one breaks; cheap, kept world-wide to be safe)
  13, // eHeliBreak: a helicopter broke into pieces, the world's
]);
// COOP_HIT kinds (coop_combat.cpp EHitKind) for every game: eGrudge (a squad's grudge against a player), eFallen (a
// player fell: squads settle with them). eHitNpc and eHitPlayer only matter on the sender's level.
export const WORLD_HITS = new Set([2, 3]);

// ---------------------------------------------------------------------------------------------------------------
// NPCs (protocol 29). A level's authority sends its online NPCs as blocks of bytes, one per NPC, in the engine's own
// layout (coop_npc.cpp write_state; the first 12 bytes where it is), and its helicopters as one block (HELI_ENTITY).
// The server keeps the newest block of each and passes them on to each game in M.NPC_REPL: those near the game's
// player every snapshot, the farther ones less often, and as a change against the block that game had last (the
// 4-byte words that differ), a full block now and then.
//   c->s NPC_STATES: stringZ level, u16 snapshot, u8 part, u8 parts, u16 count, per NPC u32 id, u16 size, bytes
//   s->c NPC_REPL: stringZ level, u16 count, per NPC u32 id, u8 NPC_KIND, u8 seq, then
//     FULL: u16 size, bytes | DELTA: u16 size, mask ((size + 3) / 4 words, a bit each), the changed words (the last
//     one as long as the block has left) | SAME, GONE: nothing. A game can step over any record, base or not.
// seq goes up by one with every FULL and DELTA a game gets of that NPC: a DELTA is on top of seq - 1, a SAME is seq;
// a game whose block has another seq leaves the record be until the next FULL.

export const NPC_KIND = { FULL: 0, DELTA: 1, SAME: 2, GONE: 3 };
export const HELI_ENTITY = 0xffffffff;
const REPL_MESSAGE_MAX = 15000; // a NET_Packet (16 KB) with its header


// the parts of a snapshot as the authority sent them
export function parseNpcStates(payload) {
  const end = payload.indexOf(0);
  if (end === -1 || payload.length < end + 7) return null;
  const level = payload.toString('latin1', 0, end);
  let at = end + 1;
  const snapshot = payload.readUInt16LE(at);
  const part = payload[at + 2];
  const parts = payload[at + 3];
  const count = payload.readUInt16LE(at + 4);
  at += 6;
  const entities = [];
  for (let i = 0; i < count; i++) {
    if (at + 6 > payload.length) return null;
    const id = payload.readUInt32LE(at);
    const size = payload.readUInt16LE(at + 4);
    at += 6;
    if (at + size > payload.length) return null;
    entities.push([id, Buffer.from(payload.subarray(at, at + size))]);
    at += size;
  }
  return { level, snapshot, part, parts, entities };
}

const words = (size) => (size + 3) >> 2;

// the words of blob that differ from base (the same size): u16 size, mask, then those words
export function encodeDelta(base, blob) {
  const n = words(blob.length);
  const mask = Buffer.alloc(2 + ((n + 7) >> 3));
  mask.writeUInt16LE(blob.length, 0);
  const changed = [];
  for (let w = 0; w < n; w++) {
    const from = w * 4;
    const to = Math.min(from + 4, blob.length);
    if (blob.compare(base, from, to, from, to) === 0) continue;
    mask[2 + (w >> 3)] |= 1 << (w & 7);
    changed.push(blob.subarray(from, to));
  }
  return Buffer.concat([mask, ...changed]);
}

// a delta at payload[at] on top of base (null: none, it is only stepped over): { blob (null without a base or of
// another size), at: past it }
export function applyDelta(base, payload, at) {
  const size = payload.readUInt16LE(at);
  const n = words(size);
  const maskAt = at + 2;
  at = maskAt + ((n + 7) >> 3);
  const blob = base && base.length === size ? Buffer.from(base) : null;
  for (let w = 0; w < n; w++) {
    if (!(payload[maskAt + (w >> 3)] & (1 << (w & 7)))) continue;
    const len = Math.min(4, size - w * 4);
    if (blob) payload.copy(blob, w * 4, at, at + len);
    at += len;
  }
  return { blob, at };
}

const distance = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
const positionOf = (id, blob) => (id === HELI_ENTITY || blob.length < 12 ? null :
  [blob.readFloatLE(0), blob.readFloatLE(4), blob.readFloatLE(8)]);

// The levels' NPCs as their authorities last sent them, and what each game was sent of them.
export function createNpcReplication(cfg = NET_DEFAULTS, stats = createNetStats()) {
  const levels = new Map(); // level -> { entities: Map id -> blob, pending: { sender, snapshot, got, entities } }
  const level = (name) => {
    if (!levels.has(name)) levels.set(name, { entities: new Map(), pending: null });
    return levels.get(name);
  };
  return {
    // a part of a snapshot from the level's authority: true once all of it is in (the level's NPCs are those now)
    take(sender, msg) {
      const l = level(msg.level);
      let p = l.pending;
      if (!p || p.sender !== sender || p.snapshot !== msg.snapshot)
        p = l.pending = { sender, snapshot: msg.snapshot, got: 0, entities: new Map() };
      for (const [id, blob] of msg.entities) p.entities.set(id, blob);
      if (++p.got < Math.max(1, msg.parts)) return false;
      l.entities = p.entities;
      l.pending = null;
      return true;
    },
    entities: (name) => levels.get(name)?.entities ?? new Map(),
    // nobody runs that level any more
    drop(name) {
      levels.delete(name);
    },
    // M.NPC_REPL messages for a game: view is what it has been sent (level -> Map id -> { seq, blob, sentAt, keyAt });
    // where: its player's position (null: none, all NPCs as far ones); host: the host, every NPC once a host_npc_ms
    messages(name, view, now, { where = null, host = false } = {}) {
      const entities = levels.get(name)?.entities;
      if (!entities) return [];
      if (!view.has(name)) view.set(name, new Map());
      const sent = view.get(name);
      const records = [];
      const gone = (id) => {
        const r = Buffer.alloc(6);
        r.writeUInt32LE(id, 0);
        r[4] = NPC_KIND.GONE;
        r[5] = sent.get(id).seq;
        sent.delete(id);
        records.push(r);
      };
      for (const id of [...sent.keys()]) if (!entities.has(id)) gone(id);
      for (const [id, blob] of entities) {
        const pos = positionOf(id, blob);
        const far = pos && where ? distance(pos, where) : Infinity;
        let interval = 0;
        if (host) interval = cfg.host_npc_ms;
        else if (pos) {
          if (cfg.npc_cut_m > 0 && far > cfg.npc_cut_m) {
            if (sent.has(id)) gone(id);
            continue;
          }
          interval = far <= cfg.npc_near_m ? 0 : far <= cfg.npc_mid_m ? cfg.npc_mid_ms : cfg.npc_far_ms;
        }
        const v = sent.get(id);
        if (v && now - v.sentAt < interval * 0.9) {
          stats.skipped++;
          continue;
        }
        const head = Buffer.alloc(6);
        head.writeUInt32LE(id, 0);
        if (!v || v.blob.length !== blob.length || !cfg.npc_delta || now - v.keyAt >= cfg.npc_keyframe_ms) {
          const seq = v ? (v.seq + 1) & 0xff : 0;
          head[4] = NPC_KIND.FULL;
          head[5] = seq;
          const size = Buffer.alloc(2);
          size.writeUInt16LE(blob.length, 0);
          records.push(Buffer.concat([head, size, blob]));
          sent.set(id, { seq, blob, sentAt: now, keyAt: now });
        } else if (v.blob.equals(blob)) {
          head[4] = NPC_KIND.SAME;
          head[5] = v.seq;
          records.push(head);
          v.sentAt = now;
        } else {
          const seq = (v.seq + 1) & 0xff;
          head[4] = NPC_KIND.DELTA;
          head[5] = seq;
          records.push(Buffer.concat([head, encodeDelta(v.blob, blob)]));
          sent.set(id, { seq, blob, sentAt: now, keyAt: v.keyAt });
        }
      }
      if (!records.length) return [];
      // as many messages as it takes, each under a NET_Packet's size
      const levelZ = Buffer.concat([Buffer.from(name, 'latin1'), Buffer.from([0])]);
      const out = [];
      let batch = [];
      let size = 0;
      const close = () => {
        const count = Buffer.alloc(2);
        count.writeUInt16LE(batch.length, 0);
        out.push(Buffer.concat([levelZ, count, ...batch]));
        batch = [];
        size = 0;
      };
      for (const r of records) {
        if (batch.length && levelZ.length + 2 + size + r.length > REPL_MESSAGE_MAX) close();
        batch.push(r);
        size += r.length;
      }
      close();
      return out;
    },
  };
}
