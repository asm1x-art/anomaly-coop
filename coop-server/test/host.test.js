import { test } from 'node:test';
import assert from 'node:assert/strict';
import { EventEmitter } from 'node:events';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { startHost } from '../src/host.js';

// The host starts with sound (no -nosound: it stalls the time events) on OpenAL's null device. On Linux the game goes
// through `wine`: a stand-in wine on PATH records what it was given.
test('host: no -nosound, OpenAL null device', { skip: process.platform === 'win32' }, async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'coop-host-'));
  const out = path.join(dir, 'out.txt');
  fs.mkdirSync(path.join(dir, 'bin')); // the game's cwd
  fs.writeFileSync(path.join(dir, 'wine'), `#!/bin/sh\necho "$ALSOFT_DRIVERS|$*" > '${out}'\nsleep 30\n`, { mode: 0o755 });
  const oldPath = process.env.PATH;
  const oldDrivers = process.env.ALSOFT_DRIVERS;
  process.env.PATH = `${dir}:${oldPath}`;
  delete process.env.ALSOFT_DRIVERS;
  const host = startHost({ gameDir: dir, exe: 'bin\\AnomalyDX11.exe', args: '-null_render', port: 7777, secret: 's',
    events: new EventEmitter(), log: () => {} });
  try {
    let text = '';
    for (let i = 0; i < 50 && !text; i++) {
      await new Promise((r) => setTimeout(r, 100));
      text = fs.existsSync(out) ? fs.readFileSync(out, 'utf8').trim() : '';
    }
    const [drivers, args] = text.split('|');
    assert.equal(drivers, 'null');
    assert.ok(!args.includes('-nosound'), args);
    assert.match(args, /AnomalyDX11\.exe -coop_host s -silent_error_mode -null_render -coop_connect 127\.0\.0\.1:7777 host$/);
  } finally {
    host.stop();
    process.env.PATH = oldPath;
    if (oldDrivers !== undefined) process.env.ALSOFT_DRIVERS = oldDrivers;
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
