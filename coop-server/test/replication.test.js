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
import { createOutbox, createThrottle, createNetStats } from '../src/replication.js';
import { simGame, roundTrip, actorState } from '../bench/netsim.js';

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
  let t = 0;
  const stats = createNetStats();
  const out = createOutbox(socket, { congestBytes: 100, stats, now: () => t });
  assert.equal(out.state('peer:1', 1, M.PEER_STATE, Buffer.from('a')), true);
  socket.writableLength = 500;
  out.state('peer:1', 1, M.PEER_STATE, Buffer.from('b'));
  t = 100;
  out.state('peer:1', 1, M.PEER_STATE, Buffer.from('c')); // takes b's place
  out.state('npc:1', 1, M.NPC_STATES, Buffer.from('1'));
  t = 120;
  out.state('npc:1', 1, M.NPC_STATES, Buffer.from('2'), 50); // the same snapshot's second part: kept with it
  out.state('peer:2', 2, M.PEER_STATE, Buffer.from('d'));
  assert.deepEqual(socket.written, [M.PEER_STATE]);
  assert.equal(out.heldCount(), 3);
  // an event from player 1: its held states are older and must not come after it
  out.send(M.ENTITY_DEATH, Buffer.alloc(4), 1);
  assert.equal(out.heldCount(), 1);
  socket.writableLength = 0;
  socket.emit('drain');
  assert.deepEqual(socket.written, [M.PEER_STATE, M.ENTITY_DEATH, M.PEER_STATE]);
  assert.equal(stats.replaced, 1);
  assert.equal(stats.out[M.PEER_STATE].messages, 2);
});

test('throttle: once an interval per key, a burst with the first, a tenth of slack', () => {
  let t = 0;
  const allow = createThrottle(() => t);
  assert.equal(allow('k', 1000, 50), true);
  t = 30;
  assert.equal(allow('k', 1000, 50), true); // the same burst
  t = 200;
  assert.equal(allow('k', 1000, 50), false);
  assert.equal(allow('other', 1000, 50), true);
  t = 950; // a sender at the very rate, a little early
  assert.equal(allow('k', 1000, 50), true);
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

test('the host gets a level\'s NPC stream once a host_npc_ms, all parts of a snapshot; the players on it every time', async () => {
  const server = await startServer(options({ host_npc_ms: 5000 }, { hostSecret: 'f00d' }));
  const { port } = server.address();
  try {
    const a = await game(port, 'a');
    const b = await game(port, 'b');
    const h = await game(port, 'h', { secret: 'f00d' });
    a.send(M.ACTOR_STATE, actorState('l01_escape', [0, 0, 0], 0));
    b.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0));
    for (const g of [a, b, h]) await roundTrip(g);
    for (const g of [b, h]) g.reset();
    for (let i = 0; i < 5; i++) {
      a.send(M.NPC_STATES, Buffer.concat([level('l01_escape'), Buffer.from('part one')]));
      a.send(M.NPC_STATES, Buffer.concat([level('l01_escape'), Buffer.from('part two')]));
      await wait(80);
    }
    await roundTrip(a);
    for (const g of [b, h]) await roundTrip(g);
    assert.equal(b.got[M.NPC_STATES].messages, 10);
    assert.equal(h.got[M.NPC_STATES].messages, 2);
  } finally {
    closeAll(server);
  }
});

test('a backed-up link: NPC states in between are dropped, an event is not, and no older state comes after it', async () => {
  const server = await startServer(options({ congest_kb: 1 }));
  const { port } = server.address();
  try {
    const a = await game(port, 'a');
    const b = await game(port, 'b');
    a.send(M.ACTOR_STATE, actorState('l01_escape', [0, 0, 0], 0));
    b.send(M.ACTOR_STATE, actorState('l01_escape', [5, 0, 0], 0));
    for (const g of [a, b]) await roundTrip(g);
    const order = [];
    b.on(M.NPC_STATES, (p) => order.push(p.readUInt32LE(p.indexOf(0, 4) + 1)));
    b.on(M.ENTITY_DEATH, () => order.push('death'));
    b.socket.pause(); // a link that takes nothing for a while
    const big = Buffer.alloc(8000);
    const sent = 4000; // loopback buffers in the kernel take ~10 MB before the server sees a backlog
    for (let i = 0; i < sent; i++) {
      big.writeUInt32LE(i, 0);
      a.send(M.NPC_STATES, Buffer.concat([level('l01_escape'), big]));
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
