import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { openStorage, DATA_FORMAT } from '../src/storage.js';

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), 'coop-storage-'));

test('storage: a new data dir gets the current format and no world is moved', () => {
  const dir = tmp();
  const storage = openStorage(dir, () => {});
  assert.equal(storage.movedOldWorld(), null);
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(dir, 'format.json'), 'utf8')), { format: DATA_FORMAT });
  fs.rmSync(dir, { recursive: true });
});

test('storage: a world of 16-bit ids (no format.json) is moved aside, settings and logs stay', () => {
  const dir = tmp();
  fs.mkdirSync(path.join(dir, 'saves', '1'), { recursive: true });
  fs.writeFileSync(path.join(dir, 'saves', '1', 'world.scop'), 'old');
  fs.writeFileSync(path.join(dir, 'leases.json'), '{"3":"artem"}');
  fs.writeFileSync(path.join(dir, 'journal.jsonl'), '');
  fs.writeFileSync(path.join(dir, 'settings.json'), '{}');
  fs.mkdirSync(path.join(dir, 'logs'));
  const lines = [];
  const storage = openStorage(dir, (l) => lines.push(l));
  const moved = storage.movedOldWorld();
  assert.match(moved, /^old-worlds[\\/]format1-/);
  assert.equal(fs.readFileSync(path.join(dir, moved, 'saves', '1', 'world.scop'), 'utf8'), 'old');
  assert.ok(fs.existsSync(path.join(dir, moved, 'leases.json')));
  assert.ok(!fs.existsSync(path.join(dir, 'saves')) && !fs.existsSync(path.join(dir, 'leases.json')));
  assert.ok(fs.existsSync(path.join(dir, 'settings.json')) && fs.existsSync(path.join(dir, 'logs')));
  assert.equal(storage.saves().length, 0);
  assert.equal(storage.loadLeases().size, 0);
  assert.equal(lines.length, 1);
  // the next start finds the current format: nothing moves again
  assert.equal(openStorage(dir, () => {}).movedOldWorld(), null);
  fs.rmSync(dir, { recursive: true });
});
