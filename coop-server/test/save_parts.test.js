import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { splitSave, crc32, SAVE_MAGIC, SAVE_FILE_VERSION } from '../src/save_parts.js';
import { openStorage } from '../src/storage.js';
import { startServer } from '../src/server.js';
import { M, PROTOCOL_VERSION, encode, createDecoder, encodeText, readStringZ } from '../src/protocol.js';

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), 'coop-parts-'));

// a .scop in the engine's parts layout (save_file.cpp): parts are opaque here, stream sizes made up
function partsSave(parts, { alife = 7 } = {}) {
  const table = Buffer.alloc(parts.length * 12);
  parts.forEach((p, i) => {
    table.writeUInt32LE(p.length * 3, i * 12);
    table.writeUInt32LE(p.length, i * 12 + 4);
    table.writeUInt32LE(crc32(p), i * 12 + 8);
  });
  const head = Buffer.alloc(24);
  head.writeUInt32LE(SAVE_MAGIC, 0);
  head.writeUInt32LE(SAVE_FILE_VERSION, 4);
  head.writeUInt32LE(alife, 8);
  head.writeUInt32LE(parts.reduce((n, p) => n + p.length * 3, 0), 12);
  head.writeUInt32LE(parts.length, 16);
  head.writeUInt32LE(crc32(table), 20);
  return Buffer.concat([head, table, ...parts]);
}
const part = (tag, size = 3000) => Buffer.alloc(size, tag);
const legacySave = () => Buffer.concat([Buffer.from([0xff, 0xff, 0xff, 0xff, 7, 0, 0, 0, 10, 0, 0, 0]), Buffer.from('lzo')]);
const partFiles = (dir) => (fs.existsSync(path.join(dir, 'parts'))
  ? fs.readdirSync(path.join(dir, 'parts')).flatMap((d) => fs.readdirSync(path.join(dir, 'parts', d))) : []);

test('save parts: CRC-32 is zlib\'s', () => {
  assert.equal(crc32(Buffer.from('123456789')), 0xcbf43926);
});

test('save parts: a parts save splits back into its parts; legacy and foreign files are not in parts', () => {
  const parts = [part(1), part(2, 10), part(3)];
  const file = partsSave(parts);
  const split = splitSave(file);
  assert.equal(split.error, undefined);
  assert.deepEqual(split.parts, parts);
  assert.deepEqual(Buffer.concat([split.head, ...split.parts]), file);
  assert.equal(splitSave(legacySave()), null);
  assert.equal(splitSave(Buffer.from('lua state')), null);
});

test('save parts: a damaged parts save is found (a changed byte, cut short, extra bytes, a newer file version)', () => {
  const file = partsSave([part(1), part(2)]);
  const flipped = Buffer.from(file);
  flipped[file.length - 5] ^= 1;
  assert.match(splitSave(flipped).error, /part 1 checksum/);
  const table = Buffer.from(file);
  table[24] ^= 1;
  assert.match(splitSave(table).error, /table checksum/);
  assert.match(splitSave(file.subarray(0, file.length - 1)).error, /past the end/);
  assert.match(splitSave(Buffer.concat([file, Buffer.from([0])])).error, /after the last part/);
  const newer = Buffer.from(file);
  newer.writeUInt32LE(SAVE_FILE_VERSION + 1, 4);
  assert.match(splitSave(newer).error, /newer/);
});

test('storage: world saves in parts keep each part once, read back byte for byte, parts go with the last save that had them', () => {
  const dir = tmp();
  const storage = openStorage(dir, () => {});
  const first = partsSave([part(1), part(2), part(3)]);
  const second = partsSave([part(1), part(4), part(3)]); // one part changed
  const r1 = storage.writeWorld('host', [first, Buffer.from('lua 1')]);
  assert.deepEqual(storage.lastWrite(), { bytes: first.length, parts: 3, newParts: 3, newBytes: 9000 });
  const r2 = storage.writeWorld('host', [second, Buffer.from('lua 2')]);
  assert.deepEqual(storage.lastWrite(), { bytes: second.length, parts: 3, newParts: 1, newBytes: 3000 });
  assert.equal(partFiles(dir).length, 4);
  assert.ok(!fs.existsSync(path.join(dir, 'saves', String(r2), 'world.scop')));
  assert.deepEqual(storage.readWorld(r1), [first, Buffer.from('lua 1')]);
  assert.deepEqual(storage.readWorld(), [second, Buffer.from('lua 2')]);
  const bytes = storage.worldBytes();
  assert.equal(bytes.saves, 2);
  assert.equal(bytes.whole, first.length + second.length + 10);
  assert.equal(bytes.stored, 4 * 3000 + 10);

  // a rollback is a new save of the same parts: nothing new on disk
  const r3 = storage.rollback(r1);
  assert.equal(storage.lastWrite().newParts, 0);
  assert.deepEqual(storage.readWorld(r3)[0], first);

  // dropping a save drops only the parts no other save has
  assert.ok(storage.deleteSave(r2));
  assert.equal(partFiles(dir).length, 3);
  assert.ok(storage.deleteSave(r1));
  assert.equal(partFiles(dir).length, 3); // r3 still has them
  fs.rmSync(dir, { recursive: true });
});

test('storage: a restarted server knows its parts; a legacy (one piece) world file is kept and read as before', () => {
  const dir = tmp();
  let storage = openStorage(dir, () => {});
  const legacy = legacySave();
  storage.writeWorld('host', [legacy, Buffer.from('lua')]);
  assert.equal(storage.lastWrite(), null);
  const parts = partsSave([part(5), part(6)]);
  storage.writeWorld('host', [parts, Buffer.from('lua')]);
  storage = openStorage(dir, () => {});
  assert.deepEqual(storage.readWorld(1)[0], legacy);
  assert.deepEqual(storage.readWorld()[0], parts);
  storage.writeWorld('host', [partsSave([part(5), part(7)]), Buffer.from('lua')]);
  assert.equal(storage.lastWrite().newParts, 1); // part 5 known from before the restart
  storage.resetWorld();
  assert.equal(partFiles(dir).length, 0);
  fs.rmSync(dir, { recursive: true });
});

test('storage: a newest save with a part lost on disk is moved aside on start, the save before it is the world', () => {
  const dir = tmp();
  let storage = openStorage(dir, () => {});
  const good = partsSave([part(1), part(2)]);
  storage.writeWorld('host', [good, Buffer.from('lua')]);
  storage.writeWorld('host', [partsSave([part(1), part(9)]), Buffer.from('lua')]);
  const lost = partFiles(dir).find((h) => fs.readFileSync(path.join(dir, 'parts', h.slice(0, 2), h))[0] === 9);
  fs.rmSync(path.join(dir, 'parts', lost.slice(0, 2), lost));
  const lines = [];
  storage = openStorage(dir, (l) => lines.push(l));
  assert.equal(storage.worldInfo().revision, 1);
  assert.deepEqual(storage.readWorld()[0], good);
  assert.ok(fs.existsSync(path.join(dir, 'damaged-saves', '2', 'meta.json')));
  assert.match(lines.join('\n'), /save 2: world\.scop is damaged/);
  // the moved save's parts no longer count; the good one's stay
  assert.equal(partFiles(dir).length, 2);
  fs.rmSync(dir, { recursive: true });
});

function connect(port) {
  const socket = net.connect(port, '127.0.0.1');
  const queue = [];
  const waiters = [];
  const client = { socket, worldInfo: [] };
  socket.on('data', createDecoder((type, payload) => {
    const msg = { type, payload: Buffer.from(payload) };
    if (type === M.WORLD_INFO) return client.worldInfo.push(msg.payload);
    const w = waiters.shift();
    w ? w(msg) : queue.push(msg);
  }));
  client.next = () => new Promise((r) => (queue.length ? r(queue.shift()) : waiters.push(r)));
  client.send = (type, payload) => socket.write(encode(type, payload));
  return new Promise((r) => socket.on('connect', () => r(client)));
}
const hello = (name) => {
  const p = Buffer.alloc(2);
  p.writeUInt16LE(PROTOCOL_VERSION, 0);
  return Buffer.concat([p, encodeText(name), Buffer.from([0]), encodeText('dev'), Buffer.from([0])]);
};
const revisionOf = (payload) => payload.readUInt32LE(payload.indexOf(0, 1) + 1);
async function until(c, type) {
  for (;;) {
    const msg = await c.next();
    if (msg.type === type) return msg;
  }
}
async function settle(c) {
  c.send(M.PING, Buffer.alloc(4));
  await until(c, M.PONG);
}
async function uploadWorld(c, files) {
  const sizes = Buffer.alloc(8);
  sizes.writeUInt32LE(files[0].length, 0);
  sizes.writeUInt32LE(files[1].length, 4);
  c.send(M.WORLD_UPLOAD, sizes);
  files.forEach((data, file) => {
    for (let at = 0; at < data.length; at += 15000) {
      const off = Buffer.alloc(4);
      off.writeUInt32LE(at);
      c.send(M.WORLD_CHUNK, Buffer.concat([Buffer.from([file]), off, data.subarray(at, at + 15000)]));
    }
  });
  c.send(M.WORLD_DONE);
}

test('server: a world in parts is kept and sent back byte for byte; a damaged one never becomes the world', async () => {
  const dir = tmp();
  const lines = [];
  const server = await startServer({ port: 0, host: '127.0.0.1', dataDir: dir, log: (l) => lines.push(l) });
  const { port } = server.address();
  const a = await connect(port);
  try {
    a.send(M.HELLO, hello('artem'));
    await a.next();
    const world = partsSave([part(1, 20000), part(2, 20000), part(3, 100)]);
    await uploadWorld(a, [world, Buffer.from('lua')]);
    await settle(a);
    assert.equal(revisionOf(a.worldInfo.at(-1)), 1);
    assert.match(lines.join('\n'), /revision 1 \(auto[^)]*\): 39 KB in 3 parts, 3 new/);

    const damaged = Buffer.from(partsSave([part(1, 20000), part(4, 20000), part(3, 100)]));
    damaged[damaged.length - 50] ^= 0xff;
    await uploadWorld(a, [damaged, Buffer.from('lua')]);
    await settle(a);
    assert.match(lines.join('\n'), /uploaded a damaged world \(part 2 checksum\), not kept: the world stays revision 1/);

    a.send(M.WORLD_REQUEST);
    const got = [Buffer.alloc(world.length), Buffer.alloc(3)];
    for (;;) {
      const msg = await a.next();
      if (msg.type === M.WORLD_DONE) {
        assert.equal(msg.payload.readUInt32LE(msg.payload.indexOf(0) + 1), 1);
        break;
      }
      if (msg.type === M.WORLD_CHUNK) msg.payload.copy(got[msg.payload[0]], msg.payload.readUInt32LE(1), 5);
    }
    assert.deepEqual(got[0], world);
    assert.equal(readStringZ(Buffer.concat([got[1], Buffer.from([0])]), 0), 'lua');
  } finally {
    a.socket.destroy();
    server.close();
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
