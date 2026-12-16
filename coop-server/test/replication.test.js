// How states reach the games (replication.js, Notion task 5): throttles by level, the host's NPC stream, states held
// back on a backed-up link, events never behind or reordered with them.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { EventEmitter } from 'node:events';
import { startServer } from '../src/server.js';
import { M, encodeText } from '../src/protocol.js';
import { createOutbox, createNetStats, encodeDelta, applyDelta, HELI_ENTITY, splitActorState, withStrings } from '../src/replication.js';
import { simGame, roundTrip, actorState, npcWorld, npcStates, npcBlob, npcReceiver } from '../bench/netsim.js';

const options = (net = {}, extra = {}) => ({ port: 0, host: '127.0.0.1', log: () => {}, net, ...extra,
  dataDir: fs.mkdtempSync(path.join(os.tmpdir(), 'coop-repl-')) });
const level = (name) => Buffer.concat([encodeText(name), Buffer.from([0])]);
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
// every game a test opens, closed after it (an open one would keep the server, and the test run, alive)
const opened = [];
const game = async (...args) => {
  const g = await simGame(...args);
  opened.push(g);
  return g;
};
const closeAll = (server) => {
  for (const g of opened.splice(0)) g.close();
  server.close();
};

// a socket stand-in whose backlog the test sets
function fakeSocket() {
  const s = new EventEmitter();
  s.writableLength = 0;
  s.written = [];
  s.write = (frame) => s.written.push(frame.readUInt16LE(4));
  return s;
}

test('outbox: states wait while the link is backed up, the newest one per key goes when it drains', () => {
  const socket = fakeSocket();
  const stats = createNetStats();
  const out = createOutbox(socket, { congestBytes: 100, stats });
  assert.equal(out.state('peer:1', 1, M.PEER_STATE, Buffer.from('a')), true);
  socket.writableLength = 500;
  out.state('peer:1', 1, M.PEER_STATE, Buffer.from('b'));
  out.state('peer:1', 1, M.PEER_STATE, Buffer.from('c')); // takes b's place
  out.state('peer:2', 2, M.PEER_STATE, Buffer.from('d'));
  assert.deepEqual(socket.written, [M.PEER_STATE]);
  assert.equal(out.heldCount(), 2);
  // an event from player 1: its held states are older and must not come after it
  out.send(M.ENTITY_DEATH, Buffer.alloc(4), 1);
  assert.equal(out.heldCount(), 1);
  socket.writableLength = 0;
  socket.emit('drain');
  assert.deepEqual(socket.written, [M.PEER_STATE, M.ENTITY_DEATH, M.PEER_STATE]);
  assert.equal(stats.replaced, 1);
  assert.equal(stats.out[M.PEER_STATE].messages, 2);
});

test('outbox: ACKs that keep coming but stay behind (a game that lost count) are taken as caught up after ack_stall_ms', () => {
  const socket = fakeSocket();
  const stalls = [];
  const out = createOutbox(socket, { inflightBytes: 100, stallMs: 1000, onStall: (behind) => stalls.push(behind) });
  out.send(M.ENTITY_DEATH, Buffer.alloc(200)); // 206 bytes
  out.ack(6, 0); // the game counts 200 bytes short (messages it dropped without counting them)
  out.state('peer:1', 1, M.PEER_STATE, Buffer.from('a'));
  assert.equal(out.heldCount(), 1);
  out.ack(6, 500);
  assert.equal(out.heldCount(), 1); // behind for half the time: may still be a slow game
  out.ack(6, 1000);
  assert.deepEqual(stalls, [200]);
  const peerFrame = 6 + 1;
  assert.equal(out.heldCount(), 0); // taken as caught up: the state went
  assert.equal(out.inFlight(), peerFrame);
  // from then on its count is read 200 further on: a state goes at once while it keeps up that way
  out.ack(6 + peerFrame, 1100);
  assert.equal(out.state('peer:1', 1, M.PEER_STATE, Buffer.from('b')), true);
  // a game ahead of that (it counted right after all) is read as it says
  out.ack(206 + 2 * peerFrame, 1200);
  assert.equal(out.inFlight(), 0);
  // one that only stands still for a moment (a level loading) is not touched
  out.send(M.ENTITY_DEATH, Buffer.alloc(200));
  out.ack(206 + 2 * peerFrame, 1300);
  out.ack(206 + 2 * peerFrame, 2200);
  assert.deepEqual(stalls, [200]);
});

test('a player on another level hears where a player is once a peer_other_level_ms, at once when it changes level', async () => {
  const server = await startServer(options({ peer_other_level_ms: 400 }));
  const { port } = server.address();
  try {
    const a = await game(port, 'a');
    const b = await game(port, 'b');
    const c = await game(port, 'c');
    b.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0));
    c.send(M.ACTOR_STATE, actorState('l02_garbage', [0, 0, 0], 0));
    for (const g of [a, b, c]) await roundTrip(g);
    for (const g of [a, b, c]) g.reset();
    for (let i = 0; i < 10; i++) a.send(M.ACTOR_STATE, actorState('l01_escape', [i, 0, 0], 0));
    await roundTrip(a);
    for (const g of [b, c]) await roundTrip(g);
    assert.equal(b.got[M.PEER_STATE].messages, 10);
    assert.equal(c.got[M.PEER_STATE].messages, 1);
    // a goes to c's level: c hears it at once, b (now another level) once more at once too
    a.send(M.ACTOR_STATE, actorState('l02_garbage', [0, 0, 0], 0));
    a.send(M.ACTOR_STATE, actorState('l02_garbage', [1, 0, 0], 0));
    await roundTrip(a);
    for (const g of [b, c]) await roundTrip(g);
    assert.equal(c.got[M.PEER_STATE].messages, 3);
    assert.equal(b.got[M.PEER_STATE].messages, 11);
    await wait(400);
    a.send(M.ACTOR_STATE, actorState('l02_garbage', [2, 0, 0], 0));
    await roundTrip(a);
    await roundTrip(b);
    assert.equal(b.got[M.PEER_STATE].messages, 12);
  } finally {
    closeAll(server);
  }
});

test('delta: the changed words, the last one short; stepped over without a base', () => {
  let seed = 7;
  const rnd = () => ((seed = (seed * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff);
  for (const size of [1, 4, 5, 13, 119, 300]) {
    const base = Buffer.from(Array.from({ length: size }, () => Math.floor(rnd() * 256)));
    const blob = Buffer.from(base);
    for (let i = 0; i < size; i++) if (rnd() < 0.2) blob[i] ^= 0x5a;
    const delta = Buffer.concat([encodeDelta(base, blob), Buffer.from('tail')]);
    const got = applyDelta(base, delta, 0);
    assert.deepEqual(got.blob, blob);
    assert.equal(delta.toString('latin1', got.at), 'tail');
    const blind = applyDelta(null, delta, 0);
    assert.equal(blind.blob, null);
    assert.equal(blind.at, got.at);
  }
});

// a level's authority with its NPCs and players about it, the world's host; snapshots every tickMs
async function npcScene(port, { net, ticks, tickMs = 100, world = npcWorld(), host = true } = {}) {
  const a = await game(port, 'a');
  const near = await game(port, 'near');
  const far = await game(port, 'far');
  const other = await game(port, 'other');
  const h = host ? await game(port, 'h', { secret: 'f00d' }) : null;
  a.send(M.ACTOR_STATE, actorState('l01_escape', [0, 12, 0], 0));
  await roundTrip(a);
  near.send(M.ACTOR_STATE, actorState('l01_escape', [10, 12, 0], 0));
  far.send(M.ACTOR_STATE, actorState('l01_escape', [190, 12, 190], 0));
  other.send(M.ACTOR_STATE, actorState('l02_garbage', [0, 0, 0], 0));
  const all = [a, near, far, other, ...(h ? [h] : [])];
  for (const g of all) await roundTrip(g);
  const views = Object.fromEntries([['near', near], ['far', far], ['other', other], ...(h ? [['h', h]] : [])]
    .map(([k, g]) => [k, npcReceiver(g)]));
  const send = () => npcStates('l01_escape', world.npcs).forEach((m) => a.send(M.NPC_STATES, m));
  for (let i = 0; i < ticks; i++) {
    world.step(tickMs / 1000);
    send();
    await wait(tickMs);
  }
  return { a, near, far, other, h, all, views, world, send };
}

const truth = (world) => new Map(world.npcs.map((n) => [n.id, npcBlob(n)]));

test('NPCs: every game on the level ends with the authority\'s very blocks, near ones every snapshot, far ones less often; none to other levels', async () => {
  const server = await startServer(options({ host_npc_ms: 1000 }, { hostSecret: 'f00d' }));
  const { port } = server.address();
  try {
    const s = await npcScene(port, { ticks: 30 });
    // the world stands still: the far ones and the host catch up too
    for (let i = 0; i < 12; i++) {
      s.send();
      await wait(100);
    }
    for (const g of s.all) await roundTrip(g);
    const want = truth(s.world);
    for (const name of ['near', 'far', 'h']) {
      const v = s.views[name];
      const got = v.levels.get('l01_escape');
      assert.equal(v.stale, 0, `${name}: no record on a base it did not have`);
      for (const [id, blob] of want) assert.deepEqual(got.get(id)?.blob, blob, `${name}: NPC ${id}`);
      assert.deepEqual(got.get(HELI_ENTITY)?.blob, Buffer.from([0]));
    }
    assert.equal(s.views.other.records, 0);
    // most NPCs are far from both players: well under a record per NPC and snapshot; the host fewer still
    const most = 36 * (want.size + 1);
    for (const name of ['near', 'far']) assert.ok(s.views[name].records < most / 2, `${name}: ${s.views[name].records} of ${most}`);
    assert.ok(s.views.h.records < s.views.far.records / 2, `${s.views.h.records} vs ${s.views.far.records}`);
  } finally {
    closeAll(server);
  }
});

test('NPCs: one the authority no longer has goes (GONE), a non-authority\'s snapshot is ignored, a big level comes in several messages', async () => {
  const server = await startServer(options());
  const { port } = server.address();
  try {
    const world = npcWorld({ stalkers: 250, monsters: 50 });
    const s = await npcScene(port, { ticks: 3, world, host: false });
    await roundTrip(s.near);
    assert.ok(s.near.got[M.NPC_REPL].messages >= 3, 'over 15000 bytes: split');
    assert.equal(s.views.near.levels.get('l01_escape').size, 301);
    world.npcs.splice(0, 10);
    s.send();
    await wait(50);
    await roundTrip(s.near);
    assert.equal(s.views.near.levels.get('l01_escape').size, 291);
    assert.equal(s.views.near.gone, 10);
    // the far player is no authority: what it says of the level's NPCs changes nothing
    const before = s.near.got[M.NPC_REPL].messages;
    npcStates('l01_escape', []).forEach((m) => s.far.send(M.NPC_STATES, m));
    await roundTrip(s.far);
    await roundTrip(s.near);
    assert.equal(s.near.got[M.NPC_REPL].messages, before);
    assert.equal(s.views.near.levels.get('l01_escape').size, 291);
  } finally {
    closeAll(server);
  }
});

test('NPCs: a game that left the level and came back starts from full blocks; npc_delta 0 sends only full ones', async () => {
  for (const delta of [true, false]) {
    const server = await startServer(options({ npc_delta: delta }));
    const { port } = server.address();
    try {
      const s = await npcScene(port, { ticks: 5, host: false });
      s.near.send(M.ACTOR_STATE, actorState('l02_garbage', [0, 0, 0], 0));
      await roundTrip(s.near);
      s.views.near.levels.clear(); // its game dropped them with the level
      s.near.send(M.ACTOR_STATE, actorState('l01_escape', [10, 12, 0], 0));
      await roundTrip(s.near);
      for (let i = 0; i < 3; i++) {
        s.world.step(0.1);
        s.send();
        await wait(100);
      }
      await roundTrip(s.near);
      assert.equal(s.views.near.stale, 0);
      const got = s.views.near.levels.get('l01_escape');
      for (const [id, blob] of truth(s.world))
        if (Math.hypot(blob.readFloatLE(0) - 10, blob.readFloatLE(8)) <= 50) assert.deepEqual(got.get(id)?.blob, blob);
    } finally {
      closeAll(server);
    }
  }
});

test('a backed-up link: states in between are dropped, an event is not, and no older state comes after it', async () => {
  const server = await startServer(options({ congest_kb: 1 }));
  const { port } = server.address();
  try {
    const a = await game(port, 'a');
    const b = await game(port, 'b');
    a.send(M.ACTOR_STATE, actorState('l01_escape', [0, 0, 0], 0));
    b.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0));
    for (const g of [a, b]) await roundTrip(g);
    const order = [];
    // the x of a's position: which state it was
    b.on(M.PEER_STATE, (p) => order.push(p.readFloatLE(p.indexOf(0, p.indexOf(0, 4) + 1) + 1)));
    b.on(M.ENTITY_DEATH, () => order.push('death'));
    b.socket.pause(); // a link that takes nothing for a while
    const padding = Buffer.alloc(8000); // states this big fill the kernel's buffers sooner
    const sent = 4000; // loopback buffers in the kernel take ~10 MB before the server sees a backlog
    for (let i = 0; i < sent; i++) {
      a.send(M.ACTOR_STATE, Buffer.concat([actorState('l01_escape', [i, 0, 0], 0), padding]));
      if (i === 3000) a.send(M.ENTITY_DEATH, Buffer.alloc(30));
      if (i % 100 === 0) await wait(5);
    }
    await roundTrip(a);
    b.socket.resume();
    await wait(300); // the held ones go once the backlog is down
    await roundTrip(b);
    const states = order.filter((x) => x !== 'death');
    const deathAt = order.indexOf('death');
    assert.ok(deathAt !== -1, 'the event arrived');
    assert.ok(states.length < sent / 2, `states in between dropped (${states.length} of ${sent} arrived)`);
    assert.ok(order.slice(deathAt + 1).every((i) => i > 3000), 'nothing older than the event came after it');
    assert.equal(states.at(-1), sent - 1, 'the newest state arrived');
    assert.ok(server.coop.netStats().replaced > 0);
  } finally {
    closeAll(server);
  }
});

test('a game that handles nothing (its ACK stands still) gets states held back, events still; the newest once it catches up', async () => {
  const server = await startServer(options({ inflight_kb: 2 }));
  const { port } = server.address();
  try {
    const a = await game(port, 'a');
    const b = await game(port, 'b', { ack: false });
    a.send(M.ACTOR_STATE, actorState('l01_escape', [0, 0, 0], 0));
    b.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0));
    for (const g of [a, b]) await roundTrip(g);
    const xs = [];
    b.on(M.PEER_STATE, (p) => xs.push(p.readFloatLE(p.indexOf(0, p.indexOf(0, 4) + 1) + 1)));
    let deaths = 0;
    b.on(M.ENTITY_DEATH, () => deaths++);
    // b says it handled nothing past its welcome: everything since is on its way
    const stamp = Buffer.alloc(4);
    b.send(M.ACK, stamp);
    await roundTrip(b);
    for (let i = 0; i < 100; i++) a.send(M.ACTOR_STATE, actorState('l01_escape', [i, 0, 0], 0));
    a.send(M.ENTITY_DEATH, Buffer.alloc(30));
    for (let i = 100; i < 110; i++) a.send(M.ACTOR_STATE, actorState('l01_escape', [i, 0, 0], 0));
    await roundTrip(a);
    await roundTrip(b);
    assert.equal(deaths, 1);
    assert.ok(xs.length < 40, `states held back (${xs.length} of 110)`);
    assert.notEqual(xs.at(-1), 109);
    // it catches up
    const stats = () => server.coop.netStats();
    const heldBefore = stats().held;
    assert.ok(heldBefore > 0);
    b.send(M.ACK, Buffer.from([0, 0, 0, 0])); // still nothing handled: nothing changes
    await wait(60);
    assert.notEqual(xs.at(-1), 109);
    b.send(M.ACK, (() => { const x = Buffer.alloc(4); x.writeUInt32LE(b.handledBytes(), 0); return x; })());
    await wait(60);
    await roundTrip(b);
    assert.equal(xs.at(-1), 109);
  } finally {
    closeAll(server);
  }
});

// a PEER_STATE's model, item and faction, null when it came without them
function peerStrings(p) {
  const levelAt = p.indexOf(0, 4) + 1;
  const flagAt = p.indexOf(0, levelAt) + 1 + 46;
  if (!p[flagAt]) return null;
  const out = [];
  for (let at = flagAt + 1, i = 0; i < 3; i++) {
    const end = p.indexOf(0, at);
    out.push(p.toString('latin1', at, end));
    at = end + 1;
  }
  return out;
}

test('player state: split into the numbers and the strings, put back together as it was', () => {
  const full = actorState('l01_escape', [1, 2, 3], 0.5);
  const { state, strings } = splitActorState(full);
  assert.ok(strings && state.length + strings.length === full.length);
  assert.equal(state.at(-1), 0);
  assert.deepEqual(withStrings(state, strings), full);
  assert.equal(splitActorState(actorState('l01_escape', [1, 2, 3], 0.5, { strings: false })).strings, null);
  const old = Buffer.concat([Buffer.from('l01_escape\0'), Buffer.alloc(16)]); // shorter than SLook: as it is
  assert.deepEqual(splitActorState(old), { state: old, strings: null });
});

test('player state: model, item and faction go to a game once, again when they change or a newcomer comes', async () => {
  const server = await startServer(options({ peer_strings_ms: 60000 }));
  const { port } = server.address();
  try {
    const a = await game(port, 'a');
    const b = await game(port, 'b');
    b.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0));
    await roundTrip(b);
    const seen = [];
    b.on(M.PEER_STATE, (p) => p.readUInt32LE(0) === a.id && seen.push(peerStrings(p)));
    a.send(M.ACTOR_STATE, actorState('l01_escape', [0, 0, 0], 0));
    for (let i = 1; i < 5; i++) a.send(M.ACTOR_STATE, actorState('l01_escape', [i, 0, 0], 0, { strings: i % 2 === 0 }));
    const knife = ['actors\\stalker_neutral\\stalker_neutral_1', 'wpn_knife', 'actor_stalker'];
    a.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0, { look: knife }));
    a.send(M.ACTOR_STATE, actorState('l01_escape', [6, 0, 0], 0, { strings: false }));
    await roundTrip(a);
    await roundTrip(b);
    assert.equal(seen.length, 7);
    assert.equal(seen[0][1], 'wpn_ak74');
    assert.deepEqual(seen.slice(1, 5), [null, null, null, null]); // the same strings again: not passed on
    assert.deepEqual(seen[5], knife);
    assert.equal(seen[6], null);
    // a newcomer gets them with the first state it hears
    const c = await game(port, 'c', { keep: true });
    await roundTrip(c);
    const first = c.kept.find(([type, p]) => type === M.PEER_STATE && p.readUInt32LE(0) === a.id);
    assert.deepEqual(peerStrings(first[1]), knife);
  } finally {
    closeAll(server);
  }
});

test('actions and hits: seen ones only on the sender\'s level, the world\'s (bodies, things, grudges, falls) everywhere', async () => {
  const server = await startServer(options({}, { hostSecret: 'f00d' }));
  const { port } = server.address();
  try {
    const a = await game(port, 'a');
    const b = await game(port, 'b');
    const c = await game(port, 'c');
    const h = await game(port, 'h', { secret: 'f00d' });
    a.send(M.ACTOR_STATE, actorState('l01_escape', [0, 0, 0], 0));
    b.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0));
    c.send(M.ACTOR_STATE, actorState('l02_garbage', [0, 0, 0], 0));
    for (const g of [a, b, c, h]) await roundTrip(g);
    const got = new Map([[b, []], [c, []], [h, []]]);
    for (const [g, list] of got) {
      g.on(M.ACTOR_ACTION, (p) => list.push(`action ${p[4]}`));
      g.on(M.COOP_HIT, (p) => list.push(`hit ${p[4]}`));
    }
    for (const kind of [0, 3, 9, 10, 11, 12, 13]) a.send(M.ACTOR_ACTION, Buffer.from([kind, 0, 0, 0, 0]));
    for (const kind of [0, 1, 2, 3]) a.send(M.COOP_HIT, Buffer.from([kind, 0, 0, 0, 0]));
    await roundTrip(a);
    for (const g of [b, c, h]) await roundTrip(g);
    const world = ['action 9', 'action 10', 'action 11', 'action 13', 'hit 2', 'hit 3'];
    assert.deepEqual(got.get(b), ['action 0', 'action 3', 'action 9', 'action 10', 'action 11', 'action 12', 'action 13',
      'hit 0', 'hit 1', 'hit 2', 'hit 3']);
    assert.deepEqual(got.get(c), world);
    assert.deepEqual(got.get(h), world);
    // from a game on no level (the host), everything to everyone
    h.send(M.ACTOR_ACTION, Buffer.from([0, 0, 0, 0, 0]));
    await roundTrip(h);
    await roundTrip(c);
    assert.equal(got.get(c).at(-1), 'action 0');
  } finally {
    closeAll(server);
  }
});
