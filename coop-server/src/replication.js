// How the server passes states on (Notion «Сетевой слой: репликация», task 5).
// Events (world changes, deaths, hits, facts...) go to every game reliably and in the order they came. States (where
// a player is, a level's NPCs) are only worth their newest: a game whose link is backed up gets the latest one when
// it drains, those in between are dropped, so its events don't wait behind states nobody needs any more.
import { encode } from './protocol.js';

// server.cfg [net] (config.js), the defaults
export const NET_DEFAULTS = {
  peer_other_level_ms: 1000, // a player on another level (or in the menu) hears where a player is this often at most
  host_npc_ms: 1000,         // the host follows the levels' NPCs this often (it only keeps track of the squads)
  congest_kb: 64,            // a game's link with more than this waiting to go out is backed up: states wait for it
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
// one taking the older one's place; burstMs: one sent within that long of the held one joins it (the parts of one
// snapshot, sent in the same frame). The held ones go when the link has drained.
export function createOutbox(socket, { congestBytes = NET_DEFAULTS.congest_kb * 1024, stats = createNetStats(),
  onBytes = () => {}, now = Date.now } = {}) {
  const held = new Map(); // key -> { from, at, messages: [[type, payload]] }
  const write = (type, payload) => {
    const frame = encode(type, payload);
    count(stats.out, type, frame.length);
    onBytes(frame.length);
    socket.write(frame);
  };
  const flush = () => {
    const all = [...held.values()];
    held.clear();
    for (const h of all) for (const [type, payload] of h.messages) write(type, payload);
  };
  // held ones go once the backlog is down again: on 'drain', or (a backlog under the socket's own high-water mark
  // brings no 'drain') when a look a moment later finds it so
  let timer = null;
  const check = () => {
    timer = null;
    if (!held.size || socket.destroyed) return;
    if (socket.writableLength <= congestBytes) flush();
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
    state(key, from, type, payload, burstMs = 0) {
      if (socket.writableLength <= congestBytes && !held.has(key)) {
        write(type, payload);
        return true;
      }
      const h = held.get(key);
      const t = now();
      if (h && t - h.at <= burstMs) h.messages.push([type, payload]);
      else {
        if (h) stats.replaced += h.messages.length;
        held.set(key, { from, at: t, messages: [[type, payload]] });
      }
      stats.held++;
      timer ??= setTimeout(check, FLUSH_CHECK_MS);
      return false;
    },
    forget,
    backedUp: () => socket.writableLength > congestBytes,
    heldCount: () => held.size,
  };
}

// Throttle per receiver and key: true when a message may go now. A burst (the parts of one snapshot) within burstMs of
// the one that opened the window goes as well. A tenth of the interval is slack: a sender at that very rate is not
// cut to every other message by its jitter.
export function createThrottle(now = Date.now) {
  const windows = new Map(); // key -> when its window opened
  return (key, intervalMs, burstMs = 0) => {
    const t = now();
    const opened = windows.get(key);
    if (opened !== undefined && t - opened < intervalMs * 0.9) return t - opened <= burstMs;
    windows.set(key, t);
    return true;
  };
}
