import { test } from 'node:test';
import assert from 'node:assert/strict';
import net from 'node:net';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { startServer } from '../src/server.js';
import { parseSpawn } from '../src/anticheat.js';
import { M, PROTOCOL_VERSION, encode, createDecoder, encodeText, readStringZ, readStringsZ } from '../src/protocol.js';

// The anti-cheat (anticheat.js, server.cfg [anticheat]): forged messages a cheating game could send, as a bot would.
// Off, every one of them goes on as before; on, they are refused, logged and written to data/anticheat.log.

function start(anticheat, extra = {}) {
  const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'coop-test-'));
  const lines = [];
  return startServer({ port: 0, host: '127.0.0.1', dataDir, log: (line) => lines.push(line), anticheat, ...extra })
    .then((server) => {
      const events = [];
      for (const e of ['cheat', 'cheat_kick']) server.coop.on(e, (d) => events.push({ e, ...d }));
      return Object.assign(server, { lines, dataDir, events });
    });
}

// every client of a test, closed in its finally: an assert failing with one open hangs node --test
const open = new Set();
const closeAll = () => {
  for (const socket of open) socket.destroy();
  open.clear();
};

function connect(port) {
  const socket = net.connect(port, '127.0.0.1');
  open.add(socket);
  const got = [];
  const waiters = [];
  const client = { socket, got, closed: new Promise((r) => socket.on('close', () => r(true))) };
  socket.on('error', () => {});
  socket.on('data', createDecoder((type, payload) => {
    got.push({ type, payload: Buffer.from(payload) });
    for (const w of waiters.splice(0)) w();
  }));
  client.wait = async (type, match = () => true) => {
    for (;;) {
      const at = got.findIndex((m) => m.type === type && match(m));
      if (at !== -1) return got.splice(at, 1)[0];
      await new Promise((r) => waiters.push(r));
    }
  };
  client.send = (type, payload) => socket.write(encode(type, payload));
  return new Promise((r) => socket.on('connect', () => r(client)));
}

const z = (s) => Buffer.concat([encodeText(s), Buffer.from([0])]);
const u8 = (v) => Buffer.from([v]);
const u16 = (v) => { const b = Buffer.alloc(2); b.writeUInt16LE(v); return b; };
const u32 = (v) => { const b = Buffer.alloc(4); b.writeUInt32LE(v); return b; };

function hello(name, hostSecret = null) {
  return Buffer.concat([u16(PROTOCOL_VERSION), z(name), z('dev'), ...(hostSecret ? [u8(1), z(hostSecret)] : [])]);
}

async function join(port, name, hostSecret = null) {
  const c = await connect(port);
  c.send(M.HELLO, hello(name, hostSecret));
  c.id = (await c.wait(M.WELCOME)).payload.readUInt32LE(0);
  return c;
}

// an M_SPAWN packet as CSE_Abstract::Spawn_Write makes it (32-bit ids), and the rest of it
function mSpawn(section, id, parent) {
  return Buffer.concat([u16(1), z(section), z(''), u8(1), u8(0xfe), Buffer.alloc(24), u16(0), u32(id), u32(parent),
    u32(0xffffffff), u16(0), Buffer.alloc(16)]);
}
const ACTOR = 0;
const NONE = 0xffffffff;
const spawn = (section, id, parent = ACTOR) => { const p = mSpawn(section, id, parent); return Buffer.concat([u16(p.length), p]); };
const state = (section, id, parent = ACTOR) => Buffer.concat([spawn(section, id, parent), u16(0), z('')]);
const PLACE = { GROUND: 0, OBJECT: 1, SENDER_ACTOR: 2, PLAYER: 3 };
const take = (id, section) => Buffer.concat([u32(id), z(section), u8(PLACE.SENDER_ACTOR)]);
const drop = (id, section) => Buffer.concat([u32(id), z(section), u8(PLACE.GROUND), Buffer.alloc(12), u16(1), u32(2)]);
const give = (id, section, peer) => Buffer.concat([u32(id), z(section), u8(PLACE.PLAYER), u32(peer)]);
const release = (id, section) => Buffer.concat([u32(id), z(section)]);
const scriptEvent = (name, ...fields) => Buffer.concat([z(name), z(fields.join('\t'))]);
const fact = (key, value) => Buffer.concat([z(key), z(value)]);

// what of `from`'s messages reached `to`: `from` sends them, then a marker; `to` gets them in order before it (the
// marker itself is not in the list)
let markers = 0;
async function passed(from, to, messages) {
  const marker = `mark${++markers}`;
  for (const [type, payload] of messages) from.send(type, payload);
  from.send(M.SCRIPT_EVENT, scriptEvent('marker', marker));
  await to.wait(M.SCRIPT_EVENT, (m) => readStringZ(m.payload, 4) === 'marker' && readStringsZ(m.payload, 4, 2)[1] === marker);
  const relayed = [M.ITEM_PARENT, M.OBJECT_RELEASE, M.OBJECT_SPAWN, M.OBJECT_STATE, M.SCRIPT_EVENT, M.FACT];
  const got = to.got.filter((m) => relayed.includes(m.type));
  to.got.splice(0, to.got.length, ...to.got.filter((m) => !relayed.includes(m.type)));
  return got.map((m) => m.type);
}

const refusals = (server) => server.lines.filter((l) => l.startsWith('[anticheat]'));
const logFile = (server) => path.join(server.dataDir, 'anticheat.log');

// every forged message of the tests below
const forged = (victim) => [
  [M.SCRIPT_EVENT, scriptEvent('trade', 'money', 'друг', '999999999')],
  [M.ITEM_PARENT, take(5000, 'wpn_ak74')], // the friend's rifle
  [M.OBJECT_RELEASE, release(5000, 'wpn_ak74')],
  [M.OBJECT_SPAWN, spawn('dev_money_bag', 9000)],
  [M.FACT, fact('event:pump_station', `${victim}|100|won`)],
];

test('anticheat: parseSpawn reads the section, id and parent of an M_SPAWN packet', () => {
  assert.deepEqual(parseSpawn(mSpawn('wpn_ak74', 123456, ACTOR)), { section: 'wpn_ak74', id: 123456, parent: 0 });
  assert.deepEqual(parseSpawn(mSpawn('af_medusa', 7, 42)), { section: 'af_medusa', id: 7, parent: 42 });
  assert.equal(parseSpawn(mSpawn('x', 1, 2).subarray(0, 20)), null);
});

test('anticheat off (the default): forged messages go on as before, nothing is checked or written', async () => {
  for (const config of [undefined, { enabled: false, kick_after: 1, spawn_deny: 'dev_*', money_transfer_max: 1 }]) {
    const server = await start(config);
    const { port } = server.address();
    try {
      const friend = await join(port, 'друг');
      const cheater = await join(port, 'читер');
      friend.send(M.OBJECT_SPAWN, spawn('wpn_ak74', 5000));
      friend.send(M.FACT, fact('event:pump_station', 'друг|100|running'));
      await passed(friend, cheater, []);
      const got = await passed(cheater, friend, forged('читер'));
      assert.deepEqual(got, [M.SCRIPT_EVENT, M.ITEM_PARENT, M.OBJECT_RELEASE, M.OBJECT_SPAWN, M.FACT]);
      assert.ok(server.lines.includes('anti-cheat off'));
      assert.doesNotMatch(readStringZ((await cheater.wait(M.SETTINGS)).payload, 0), /ac_money/);
      assert.deepEqual(refusals(server), []);
      assert.equal(fs.existsSync(logFile(server)), false);
      assert.deepEqual(server.events, []);
    } finally {
      closeAll();
      server.close();
    }
  }
});

test('anticheat: money to another player within the limits goes, beyond them is refused and logged', async () => {
  const server = await start({ enabled: true, money_transfer_max: 1000, money_hour_max: 1500 });
  const { port } = server.address();
  try {
    const a = await join(port, 'друг');
    const b = await join(port, 'читер');
    const money = (n) => [M.SCRIPT_EVENT, scriptEvent('trade', 'money', 'друг', n)];
    assert.ok(server.lines.includes('anti-cheat on'));
    // the games hear the limits, so their own transfers stay within them (coop_trade.script money_limit)
    const settings = readStringZ((await b.wait(M.SETTINGS)).payload, 0).split('\n');
    assert.ok(settings.includes('ac_money_max=1000') && settings.includes('ac_money_hour=1500'));
    // a trade's offer and the like are not money moving
    assert.equal((await passed(b, a, [[M.SCRIPT_EVENT, scriptEvent('trade', 'offer', 'друг', '', '999999999')]])).length, 1);
    assert.equal((await passed(b, a, [money('800')])).length, 1);
    assert.equal((await passed(b, a, [money('1001')])).length, 0); // over one transfer's limit
    assert.equal((await passed(b, a, [money('800')])).length, 0); // over the hour's: 1600
    assert.equal((await passed(b, a, [money('700')])).length, 1); // 1500
    assert.equal((await passed(b, a, [money('-5')])).length, 0);
    assert.equal((await passed(b, a, [money('1e3')])).length, 0);
    assert.equal((await passed(a, b, [money('1000')])).length, 1); // each player has their own hour
    const lines = refusals(server);
    assert.equal(lines.length, 4);
    assert.match(lines[0], /^\[anticheat\] \[\d+\] 'читер' gave друг 1001 money, more than 1000 at once: refused \(1 this session\)$/);
    assert.match(lines[1], /800 money, 800 already within the hour \(at most 1500\): refused \(2 this session\)/);
    const file = fs.readFileSync(logFile(server), 'utf8').trim().split('\n');
    assert.equal(file.length, 4);
    assert.match(file[0], /^\d{4}-\d\d-\d\dT[\d:.]+Z \[\d+\] 'читер' gave друг 1001 money/);
    // the admins hear of the first only
    assert.deepEqual(server.events.map((e) => [e.e, e.name]), [['cheat', 'читер']]);
  } finally {
    closeAll();
    server.close();
  }
});

test('anticheat: a thing another player holds can be neither taken, released nor restated; given, it is the new holder\'s', async () => {
  const server = await start({ enabled: true });
  const { port } = server.address();
  try {
    const a = await join(port, 'друг');
    const b = await join(port, 'читер');
    // the friend's game makes a rifle in his hands, and states a medkit he has
    assert.equal((await passed(a, b, [[M.OBJECT_SPAWN, spawn('wpn_ak74', 5000)], [M.OBJECT_STATE, state('medkit', 5001)]])).length, 2);
    // the cheater's game says it took them, gives one to itself, releases one, states it lying elsewhere
    assert.deepEqual(await passed(b, a, [
      [M.ITEM_PARENT, take(5000, 'wpn_ak74')],
      [M.ITEM_PARENT, give(5001, 'medkit', b.id)],
      [M.OBJECT_RELEASE, release(5001, 'medkit')],
      [M.OBJECT_STATE, state('wpn_ak74', 5000, NONE)],
    ]), []);
    assert.equal(refusals(server).length, 4);
    assert.match(refusals(server)[0], /'читер' moved wpn_ak74 \(id 5000\), which друг holds: refused/);
    assert.match(refusals(server)[2], /'читер' released medkit \(id 5001\), which друг holds/);
    // the friend trades the rifle to him: his now, and the friend's game can't have it back
    assert.equal((await passed(a, b, [[M.ITEM_PARENT, give(5000, 'wpn_ak74', b.id)]])).length, 1);
    assert.equal((await passed(b, a, [[M.OBJECT_STATE, state('wpn_ak74', 5000)]])).length, 1);
    assert.equal((await passed(a, b, [[M.ITEM_PARENT, take(5000, 'wpn_ak74')]])).length, 0);
    // dropped on the ground it is nobody's: the friend picks it up, then it is the friend's
    assert.equal((await passed(b, a, [[M.ITEM_PARENT, drop(5000, 'wpn_ak74')]])).length, 1);
    assert.equal((await passed(a, b, [[M.ITEM_PARENT, take(5000, 'wpn_ak74')]])).length, 1);
    // the friend's own release of his medkit (used up) goes, and then nobody holds that id
    assert.equal((await passed(a, b, [[M.OBJECT_RELEASE, release(5001, 'medkit')]])).length, 1);
    assert.equal((await passed(b, a, [[M.OBJECT_SPAWN, spawn('medkit', 5001)]])).length, 1);
    // things in a box or an NPC's body aren't a player's: anyone moves them
    assert.equal((await passed(a, b, [[M.OBJECT_STATE, state('bread', 5002, 777)]])).length, 1);
    assert.equal((await passed(b, a, [[M.ITEM_PARENT, take(5002, 'bread')]])).length, 1);
    // two taking one thing at once: the second take is the race's (not passed on), no violation
    assert.equal((await passed(a, b, [[M.ITEM_PARENT, take(5003, 'vodka')]])).length, 1);
    assert.equal((await passed(b, a, [[M.ITEM_PARENT, take(5003, 'vodka')]])).length, 0);
    assert.ok(server.lines.some((l) => l.includes("'читер' took item 5003 that 'друг' took")));
    assert.equal(refusals(server).length, 5);
  } finally {
    closeAll();
    server.close();
  }
});

test('anticheat: denied sections and a flood of new things are refused; what the game does with them after goes nowhere', async () => {
  const server = await start({ enabled: true, spawn_deny: 'dev_*, af_compass', spawn_per_minute: 1, spawn_burst: 3 });
  const { port } = server.address();
  try {
    const a = await join(port, 'друг');
    const b = await join(port, 'читер');
    assert.deepEqual(await passed(b, a, [
      [M.OBJECT_SPAWN, spawn('dev_money_bag', 9000)],
      [M.OBJECT_SPAWN, spawn('AF_Compass', 9001)],
      [M.ITEM_PARENT, give(9000, 'dev_money_bag', a.id)], // its follow-ups: refused, not counted again
      [M.OBJECT_STATE, state('dev_money_bag', 9000)],
      [M.OBJECT_RELEASE, release(9000, 'dev_money_bag')],
      [M.OBJECT_SPAWN, spawn('af_compass_fake', 9002)], // not on the list
      [M.OBJECT_SPAWN, spawn('bread', 9003)],
      [M.OBJECT_SPAWN, spawn('bread', 9004)],
      [M.OBJECT_SPAWN, spawn('bread', 9005)], // the 4th at once
    ]), [M.OBJECT_SPAWN, M.OBJECT_SPAWN, M.OBJECT_SPAWN]);
    const lines = refusals(server);
    assert.equal(lines.length, 3);
    assert.match(lines[0], /'читер' made dev_money_bag \(id 9000\), which no player may make: refused/);
    assert.match(lines[2], /made bread \(id 9005\) over 1 a minute \(3 at once\)/);
    // the friend has his own bucket
    assert.equal((await passed(a, b, [[M.OBJECT_SPAWN, spawn('bread', 9100)]])).length, 1);
  } finally {
    closeAll();
    server.close();
  }
});

test('anticheat: a world event is won by its host while it runs; who took part only while it runs', async () => {
  const server = await start({ enabled: true });
  const { port } = server.address();
  try {
    const a = await join(port, 'друг');
    const b = await join(port, 'читер');
    const f = (key, value) => [M.FACT, fact(key, value)];
    // nothing runs: no win, no taking part
    assert.deepEqual(await passed(b, a, [f('event:pump_station', 'читер|100|won'), f('eventpart:pump_station:читер', '100')]), []);
    // the friend's event runs: taking part goes (seen in any game), the cheater's win doesn't, nor a part of another run
    assert.equal((await passed(a, b, [f('event:pump_station', 'друг|100|running')])).length, 1);
    assert.deepEqual(await passed(b, a, [
      f('eventpart:pump_station:читер', '100'),
      f('event:pump_station', 'читер|100|won'),
      f('event:pump_station', 'друг|100|won'), // in his name
      f('eventpart:pump_station:читер', '99'),
    ]), [M.FACT]);
    // the host wins it; a part after that is refused, the event's other states go
    assert.equal((await passed(a, b, [f('event:pump_station', 'друг|100|won')])).length, 1);
    assert.equal((await passed(b, a, [f('eventpart:pump_station:читер', '100')])).length, 0);
    assert.equal((await passed(b, a, [f('event:barrier_defense_zombie', '|200|announced'), f('event:pump_station', '')])).length, 2);
    assert.equal(refusals(server).length, 6);
    assert.match(refusals(server)[3], /'читер' said pump_station is won \(друг\|100\|won\), the server has it as "друг\|100\|running"/);
  } finally {
    closeAll();
    server.close();
  }
});

test('anticheat: kick_after violations drop the player; the host\'s game is not checked', async () => {
  const server = await start({ enabled: true, kick_after: 2, spawn_deny: 'dev_*' }, { hostSecret: 'secret' });
  const { port } = server.address();
  try {
    const a = await join(port, 'друг');
    const host = await join(port, 'хост', 'secret');
    a.send(M.OBJECT_SPAWN, spawn('wpn_ak74', 5000));
    await passed(a, host, []);
    // the host's game: moves what a player holds, makes a denied section
    assert.equal((await passed(host, a, [[M.ITEM_PARENT, take(5000, 'wpn_ak74')], [M.OBJECT_SPAWN, spawn('dev_x', 7000)]])).length, 2);
    const b = await join(port, 'читер');
    b.send(M.OBJECT_SPAWN, spawn('dev_money_bag', 9000));
    b.send(M.OBJECT_SPAWN, spawn('dev_money_bag', 9001));
    b.send(M.SCRIPT_EVENT, scriptEvent('marker', 'after'));
    assert.equal(await b.closed, true);
    await new Promise((r) => setTimeout(r, 50));
    assert.ok(!a.got.some((m) => m.type === M.SCRIPT_EVENT && readStringZ(m.payload, 4) === 'marker'));
    assert.ok(server.lines.some((l) => /\[anticheat\] \[\d+\] 'читер' dropped after 2 violations/.test(l)));
    assert.deepEqual(server.events.map((e) => [e.e, e.name]), [['cheat', 'читер'], ['cheat_kick', 'читер']]);
    assert.deepEqual(server.coop.status().online.map((p) => p.name), ['друг']);
  } finally {
    closeAll();
    server.close();
  }
});
