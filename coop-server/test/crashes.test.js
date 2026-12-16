import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import net from 'node:net';
import zlib from 'node:zlib';
import { spawnSync } from 'node:child_process';
import { parseMinidump, readPe, walkStack, FATAL_ERROR_CODE } from '../src/crashdump.js';
import { openSymbols, readMap, readPdbId, shortPath } from '../src/symbols.js';
import { openCrashes, readReason, formatGroup } from '../src/crashes.js';
import { startServer } from '../src/server.js';
import { startAdmin } from '../src/admin.js';
import { M, PROTOCOL_VERSION, encode, encodeText, createDecoder } from '../src/protocol.js';

// Mini dumps and an exe made here, byte by byte, as Windows lays them out: a game exe with three functions and their
// unwind data, and a crash in ntdll called from them.
//   crasher 0x1000: push rbx; sub rsp, 20h            (prolog 5 bytes)
//   caller  0x1100: push rbp; mov rbp, rsp; sub rsp, 30h (frame pointer rbp)
//   outer   0x1200: sub rsp, 100h, chained to the part that did push rsi
const BASE = 0x140000000n;
const TIMESTAMP = 0x6b21d261;
const SIZE_OF_IMAGE = 0x4000;
const GUID = Buffer.from('00112233445566778899aabbccddeeff', 'hex');
const NTDLL = 0x7ff800000000n;

function makeExe() {
  const buf = Buffer.alloc(0x2000); // headers 0x400, .text raw 0x400.., .rdata raw 0x1000..
  buf.write('MZ', 0, 'latin1');
  buf.writeUInt32LE(0x80, 0x3c);
  buf.write('PE\0\0', 0x80, 'latin1');
  const coff = 0x84;
  buf.writeUInt16LE(0x8664, coff);
  buf.writeUInt16LE(2, coff + 2);
  buf.writeUInt32LE(TIMESTAMP, coff + 4);
  buf.writeUInt16LE(240, coff + 16);
  const opt = coff + 20;
  buf.writeUInt16LE(0x20b, opt);
  buf.writeBigUInt64LE(BASE, opt + 24);
  buf.writeUInt32LE(SIZE_OF_IMAGE, opt + 56);
  buf.writeUInt32LE(16, opt + 108);
  const section = (i, name, rva, size, raw, flags) => {
    const at = opt + 240 + i * 40;
    buf.write(name, at, 'latin1');
    buf.writeUInt32LE(size, at + 8);
    buf.writeUInt32LE(rva, at + 12);
    buf.writeUInt32LE(size, at + 16);
    buf.writeUInt32LE(raw, at + 20);
    buf.writeUInt32LE(flags, at + 36);
  };
  section(0, '.text', 0x1000, 0x400, 0x400, 0x60000020);
  section(1, '.rdata', 0x2000, 0x1000, 0x1000, 0x40000040);
  const rdata = (rva) => 0x1000 + (rva - 0x2000);
  // .pdata at 0x2000: crasher, caller, outer, outer's chained part (sorted by address)
  const pdata = [[0x1000, 0x1100, 0x2100], [0x1100, 0x1200, 0x2120], [0x1200, 0x1280, 0x2140], [0x1280, 0x1300, 0x2160]];
  pdata.forEach(([b, e, u], i) => {
    buf.writeUInt32LE(b, rdata(0x2000) + i * 12);
    buf.writeUInt32LE(e, rdata(0x2000) + i * 12 + 4);
    buf.writeUInt32LE(u, rdata(0x2000) + i * 12 + 8);
  });
  buf.writeUInt32LE(0x2000, opt + 112 + 3 * 8);
  buf.writeUInt32LE(pdata.length * 12, opt + 116 + 3 * 8);
  // unwind infos: version 1, flags, prolog size, code count, frame register/offset, codes (offset, op | info << 4)
  const unwind = (rva, flags, prolog, frame, codes, chained) => {
    const at = rdata(rva);
    buf[at] = 1 | (flags << 3);
    buf[at + 1] = prolog;
    buf[at + 2] = codes.length;
    buf[at + 3] = frame;
    codes.forEach(([a, b], i) => { buf[at + 4 + i * 2] = a; buf[at + 5 + i * 2] = b; });
    if (chained) {
      const c = at + 4 + ((codes.length + 1) & ~1) * 2;
      chained.forEach((v, i) => buf.writeUInt32LE(v, c + i * 4));
    }
  };
  unwind(0x2100, 0, 5, 0, [[5, 2 | (3 << 4)], [1, 0 | (3 << 4)]]);               // ALLOC_SMALL 20h, PUSH rbx
  unwind(0x2120, 0, 8, 5, [[8, 2 | (5 << 4)], [4, 3], [1, 0 | (5 << 4)]]);       // ALLOC_SMALL 30h, SET_FPREG, PUSH rbp
  unwind(0x2140, 4, 7, 0, [[7, 1], [0x20, 0]], [0x1280, 0x1300, 0x2160]);         // ALLOC_LARGE 100h, then the chain
  unwind(0x2160, 0, 1, 0, [[1, 0 | (6 << 4)]]);                                   // PUSH rsi
  // the debug directory: a CodeView entry naming AnomalyDX11.pdb
  const cv = 0x2300;
  buf.write('RSDS', rdata(cv), 'latin1');
  GUID.copy(buf, rdata(cv) + 4);
  buf.writeUInt32LE(1, rdata(cv) + 20);
  buf.write('X:\\build\\AnomalyDX11.pdb\0', rdata(cv) + 24, 'latin1');
  const dbg = rdata(0x2200);
  buf.writeUInt32LE(2, dbg + 12);
  buf.writeUInt32LE(48, dbg + 16);
  buf.writeUInt32LE(cv, dbg + 20);
  buf.writeUInt32LE(rdata(cv), dbg + 24);
  buf.writeUInt32LE(0x2200, opt + 112 + 6 * 8);
  buf.writeUInt32LE(28, opt + 116 + 6 * 8);
  return buf;
}

// A dump of a crash: the context at the crash (rip, rsp, rbp), the stack's words from rsp up, the comment
function makeDump({ code = 0xc0000005, rip, rsp, rbp, stack, comment = '', time = 1797400000 }) {
  const parts = [];
  let size = 32;
  const place = (data) => {
    const rva = size;
    parts.push(data);
    size += data.length;
    return rva;
  };
  const words = Buffer.alloc(stack.length * 8);
  stack.forEach((w, i) => words.writeBigUInt64LE(BigInt(w), i * 8));
  const stackRva = place(words);
  const context = Buffer.alloc(1232);
  context.writeBigUInt64LE(BigInt(rsp), 152);
  context.writeBigUInt64LE(BigInt(rbp), 160);
  context.writeBigUInt64LE(BigInt(rip), 248);
  const contextRva = place(context);
  const name = (s) => {
    const b = Buffer.alloc(4 + s.length * 2 + 2);
    b.writeUInt32LE(s.length * 2, 0);
    b.write(s, 4, 'utf16le');
    return place(b);
  };
  const exeName = name('AnomalyDX11.exe');
  const ntName = name('ntdll.dll');
  const cvRecord = Buffer.alloc(24 + 16);
  cvRecord.write('RSDS', 0, 'latin1');
  GUID.copy(cvRecord, 4);
  cvRecord.writeUInt32LE(1, 20);
  cvRecord.write('AnomalyDX11.pdb\0', 24, 'latin1');
  const cvRva = place(cvRecord);
  const modules = Buffer.alloc(4 + 2 * 108);
  modules.writeUInt32LE(2, 0);
  const module = (i, base, sz, stamp, nameRva, cv) => {
    const at = 4 + i * 108;
    modules.writeBigUInt64LE(base, at);
    modules.writeUInt32LE(sz, at + 8);
    modules.writeUInt32LE(stamp, at + 16);
    modules.writeUInt32LE(nameRva, at + 20);
    if (cv) {
      modules.writeUInt32LE(cvRecord.length, at + 76);
      modules.writeUInt32LE(cv, at + 80);
    }
  };
  module(0, BASE, SIZE_OF_IMAGE, TIMESTAMP, exeName, cvRva);
  module(1, NTDLL, 0x10000, 0x12345678, ntName, 0);
  const modulesRva = place(modules);
  const threads = Buffer.alloc(4 + 48);
  threads.writeUInt32LE(1, 0);
  threads.writeUInt32LE(77, 4);
  threads.writeBigUInt64LE(BigInt(rsp), 4 + 24);
  threads.writeUInt32LE(words.length, 4 + 32);
  threads.writeUInt32LE(stackRva, 4 + 36);
  threads.writeUInt32LE(context.length, 4 + 40);
  threads.writeUInt32LE(contextRva, 4 + 44);
  const threadsRva = place(threads);
  const exception = Buffer.alloc(168);
  exception.writeUInt32LE(77, 0);
  exception.writeUInt32LE(code, 8);
  exception.writeBigUInt64LE(BigInt(rip), 8 + 16);
  exception.writeUInt32LE(2, 8 + 24);
  exception.writeBigUInt64LE(0n, 8 + 32);
  exception.writeBigUInt64LE(0x10n, 8 + 40);
  exception.writeUInt32LE(context.length, 160);
  exception.writeUInt32LE(contextRva, 164);
  const exceptionRva = place(exception);
  const text = Buffer.from(comment + '\0', 'latin1');
  const commentRva = place(text);
  const system = Buffer.alloc(56);
  system.writeUInt16LE(9, 0);
  const systemRva = place(system);
  const streams = [[3, threads.length, threadsRva], [4, modules.length, modulesRva], [6, exception.length, exceptionRva],
    [7, system.length, systemRva], [10, text.length, commentRva]];
  const dir = Buffer.alloc(streams.length * 12);
  streams.forEach(([t, s, r], i) => { dir.writeUInt32LE(t, i * 12); dir.writeUInt32LE(s, i * 12 + 4); dir.writeUInt32LE(r, i * 12 + 8); });
  const dirRva = place(dir);
  const header = Buffer.alloc(32);
  header.writeUInt32LE(0x504d444d, 0);
  header.writeUInt32LE(0xa793, 4);
  header.writeUInt32LE(streams.length, 8);
  header.writeUInt32LE(dirRva, 12);
  header.writeUInt32LE(time, 20);
  return Buffer.concat([header, ...parts]);
}

// the stack of a crash in ntdll called by crasher <- caller <- outer (see the layout at the top)
const S = 0x100000n;
function crashStack(rbx = 0xb0b) {
  const w = new Array(50).fill(0);
  const at = (addr, v) => { w[Number((addr - S) / 8n)] = v; };
  at(S, 0x1111);                       // ntdll's own
  at(S + 8n, BASE + 0x1050n);          // ntdll was called from crasher+0x50
  at(S + 48n, rbx);                    // crasher's push rbx
  at(S + 56n, BASE + 0x1150n);         // crasher <- caller+0x50
  at(S + 112n, 0x7777);                // caller's push rbp (outer's rbp)
  at(S + 120n, BASE + 0x1290n);        // caller <- outer+0x90 (in the chained part)
  at(S + 384n, 0x5151);                // outer's push rsi
  return w;
}
const crashDump = (extra = {}) => makeDump({ rip: NTDLL + 0x1234n, rsp: S, rbp: S + 112n, stack: crashStack(), ...extra });

// a linker map of the exe (MSVC's format, as lld-link /map writes it too)
const MAP = ` AnomalyDX11

 Timestamp is ${TIMESTAMP.toString(16)} (Tue Dec 15 23:50:57 2026)

 Preferred load address is 0000000140000000

  Address         Publics by Value              Rva+Base               Lib:Object

 0001:00000000       crasher                    0000000140001000 f   xrGame:a.obj
 0001:00000100       caller                     0000000140001100 f   xrGame:a.obj
 0001:00000200       outer                      0000000140001200 f   xrGame:b.obj
`;

const tmp = (prefix) => fs.mkdtempSync(path.join(os.tmpdir(), prefix));

test('crash dump: read (exception, modules, PDB, comment) and its stack unwound by the exe, through ntdll by scan', () => {
  const dump = parseMinidump(crashDump({ comment: 'build=abc123\ntime=2026-12-16_01-02-03\nreason=line 1\nline 2' }));
  assert.equal(dump.exception.code, 0xc0000005);
  assert.equal(dump.exception.target, 0x10n);
  assert.deepEqual(dump.modules.map((m) => m.name), ['AnomalyDX11.exe', 'ntdll.dll']);
  assert.equal(dump.modules[0].key, '6B21D2614000');
  assert.equal(dump.modules[0].pdb.key, '33221100554477668899AABBCCDDEEFF1');
  assert.deepEqual(dump.comment, { build: 'abc123', time: '2026-12-16_01-02-03', reason: 'line 1\nline 2' });

  const exe = readPe(makeExe());
  assert.equal(exe.key, dump.modules[0].key);
  assert.equal(exe.pdb.key, dump.modules[0].pdb.key);
  const frames = walkStack(dump, (m) => (m.name === 'AnomalyDX11.exe' ? exe : null));
  assert.deepEqual(frames.map((f) => [f.module, f.rva, f.how]), [
    [1, 0x1234, 'context'], [0, 0x1050, 'scan'], [0, 0x1150, 'unwind'], [0, 0x1290, 'unwind']]);

  // without the exe every frame is a guess from the stack: the same return addresses here, plus what looks like one
  const guessed = walkStack(dump);
  assert.deepEqual(guessed.slice(0, 4).map((f) => f.rva), [0x1234, 0x1050, 0x1150, 0x1290]);
  assert.ok(guessed.slice(1).every((f) => f.how === 'scan'));
  assert.throws(() => parseMinidump(Buffer.from('not a dump at all, really not')), /not a mini dump/);
});

test('symbol store: exe by timestamp+size, map next to it, PDB by GUID+age; frames named by the map', async () => {
  const dir = tmp('coop-sym-');
  const src = tmp('coop-sym-src-');
  fs.writeFileSync(path.join(src, 'AnomalyDX11.exe'), makeExe());
  fs.writeFileSync(path.join(src, 'AnomalyDX11.exe.map'), MAP);
  const symbols = openSymbols(dir, { symbolizer: '/nonexistent/llvm-symbolizer' });
  assert.throws(() => symbols.add([path.join(src, 'AnomalyDX11.exe.map')]), /add the exe first/);
  const placed = symbols.add([path.join(src, 'AnomalyDX11.exe.map'), path.join(src, 'AnomalyDX11.exe')]);
  assert.deepEqual(placed.map((p) => p.stored).sort(), [
    path.join('anomalydx11.exe', '6B21D2614000', 'anomalydx11.exe'),
    path.join('anomalydx11.exe', '6B21D2614000', 'anomalydx11.exe.map')]);
  const module = parseMinidump(crashDump()).modules[0];
  assert.ok(symbols.find(module).exe);
  assert.ok(symbols.version() > 0);
  const named = await symbols.lookup(module, [0x104f, 0x1100, 0x128f, 0x10]);
  assert.deepEqual(named.map((n) => n?.function ?? null), ['crasher+0x4f', 'caller+0x0', 'outer+0x8f', null]);

  assert.deepEqual(readMap(MAP).names, ['crasher', 'caller', 'outer']);
  assert.equal(shortPath('X:\\coop\\xray-monolith\\src\\xrGame\\Weapon.cpp'), 'src/xrGame/Weapon.cpp');
  assert.equal(shortPath('/srv/x/src/xrEngine/../xrCore/xrDebug.h'), 'src/xrCore/xrDebug.h');
  assert.throws(() => readPdbId(Buffer.alloc(100)), /not a PDB/);
});

test('crashes grouped: an exception by its first frames in the game, a fatal error by file and line; the log found', async () => {
  const dataDir = tmp('coop-crashes-');
  const src = tmp('coop-crashes-src-');
  fs.writeFileSync(path.join(src, 'AnomalyDX11.exe'), makeExe());
  fs.writeFileSync(path.join(src, 'AnomalyDX11.exe.map'), MAP);
  const symbols = openSymbols(path.join(dataDir, 'symbols'), { symbolizer: '/nonexistent/llvm-symbolizer' });
  const hexName = (n) => Buffer.from(n, 'utf8').toString('hex');
  const put = (player, file, data) => {
    fs.mkdirSync(path.join(dataDir, 'logs', hexName(player)), { recursive: true });
    fs.writeFileSync(path.join(dataDir, 'logs', hexName(player), file), data);
  };
  const reason = (line, what) => `\r\nFATAL ERROR\r\n\r\nExpression    : ${what}\r\nFunction      : CWeapon::Load\r\nFile          : X:\\src\\xrGame\\Weapon.cpp\r\nLine          : ${line}\r\nDescription   : fatal error\r\nArguments     : bad section\r\n`;
  // the same access violation from two players and two builds, a third one also through the launcher
  put('друг', 'AnomalyDX11_12-16-26_01-02-03.mdmp', crashDump({ comment: 'build=aaa\ntime=2026-12-16_01-02-03\nreason=', time: 1797400000 }));
  put('друг', 'xray_friend_2026-12-16_01-02-09.log', 'the log of that session');
  put('друг', 'xray_friend_2026-12-15_20-00-00.log', 'an older one');
  put('АРЕС', 'AnomalyDX11_12-16-26_02-00-00.mdmp', crashDump({ comment: 'build=bbb\ntime=2026-12-16_02-00-00\nreason=', time: 1797403600 }));
  fs.mkdirSync(path.join(dataDir, 'crashes', hexName('АРЕС'), '2026-12-16_03-00-00'), { recursive: true });
  fs.writeFileSync(path.join(dataDir, 'crashes', hexName('АРЕС'), '2026-12-16_03-00-00', 'dump.mdmp'), crashDump({ time: 1797407200 }));
  // two R_ASSERTs at the same place (other text), one elsewhere
  const fatal = (line, what, time) => makeDump({ code: FATAL_ERROR_CODE, rip: BASE + 0x1150n, rsp: S + 64n, rbp: S + 112n,
    stack: crashStack(), comment: `build=aaa\ntime=x\nreason=${reason(line, what)}`, time });
  put('друг', 'AnomalyDX11_a.mdmp', fatal(120, 'pSettings->section_exist(a)', 1797300000));
  put('АРЕС', 'AnomalyDX11_b.mdmp', fatal(120, 'pSettings->section_exist(a)', 1797300100));
  put('АРЕС', 'AnomalyDX11_c.mdmp', fatal(300, 'other', 1797300200));
  put('АРЕС', 'AnomalyDX11_bad.mdmp', 'garbage');
  // an unreadable dump counts by its file time: a fixed one among the made-up times (left at "now", it became the
  // newest once the clock passed them, and the order changed)
  const badAt = new Date(1797350000 * 1000);
  fs.utimesSync(path.join(dataDir, 'logs', hexName('АРЕС'), 'AnomalyDX11_bad.mdmp'), badAt, badAt);

  const crashes = openCrashes(dataDir, symbols);
  let groups = await crashes.groups();
  assert.deepEqual(groups.map((g) => g.count), [3, 1, 1, 2]); // the newest crash's group first; unreadable: its mtime
  // the access violation, unnamed (no symbols yet): by module+offset
  const av = groups[0];
  assert.match(av.title, /^access violation в AnomalyDX11\.exe\+0x1050$/);
  assert.deepEqual(av.players.sort(), ['АРЕС', 'друг'].sort());
  assert.deepEqual(av.builds.sort(), ['aaa', 'bbb']);
  assert.equal(av.crashes.find((c) => c.player === 'друг').log, 'xray_friend_2026-12-16_01-02-09.log');
  assert.equal(av.crashes.find((c) => c.source === 'launcher').file, '2026-12-16_03-00-00/dump.mdmp');

  // the build's symbols come: the same groups, now with names
  symbols.add([path.join(src, 'AnomalyDX11.exe'), path.join(src, 'AnomalyDX11.exe.map')]);
  groups = await crashes.groups();
  assert.equal(groups[0].title, 'access violation в crasher');
  assert.deepEqual(groups[0].frames.map((f) => f.function), [null, 'crasher+0x4f', 'caller+0x4f', 'outer+0x8f']);
  assert.match(formatGroup(groups[0]), /3× access violation в crasher[\s\S]*AnomalyDX11\.exe!caller\+0x4f/);
  const asserts = groups.filter((g) => g.signature.startsWith('fatal|'));
  assert.deepEqual(asserts.map((g) => [g.count, g.title]).sort(), [
    [1, 'fatal error (R_ASSERT/FATAL): Weapon.cpp:300 — other'],
    [2, 'fatal error (R_ASSERT/FATAL): Weapon.cpp:120 — pSettings->section_exist(a)'],
  ]);
  assert.equal(groups.find((g) => g.signature === 'unreadable').title, 'нечитаемый дамп');
  assert.deepEqual(readReason(reason(7, 'x')), { expression: 'x', function: 'CWeapon::Load', file: 'X:\\src\\xrGame\\Weapon.cpp',
    line: '7', description: 'fatal error', arguments: 'bad section' });
});

test('a game sends its crash dump with the logs: grouped, told to the admins; one over log_max_mb is not taken', async () => {
  const dataDir = tmp('coop-crash-log-');
  const lines = [];
  const server = await startServer({ port: 0, host: '127.0.0.1', dataDir, log: (l) => lines.push(l), logMaxMb: 1,
    symbolizer: '/nonexistent/llvm-symbolizer' });
  const news = [];
  server.coop.on('crash', (e) => news.push(e));
  const socket = net.connect(server.address().port, '127.0.0.1');
  try {
    await new Promise((r) => socket.on('connect', r));
    const hello = Buffer.alloc(2);
    hello.writeUInt16LE(PROTOCOL_VERSION, 0);
    const welcomed = new Promise((r) => socket.on('data', createDecoder((type) => type === M.WELCOME && r())));
    socket.write(encode(M.HELLO, Buffer.concat([hello, encodeText('друг'), Buffer.from([0])])));
    await welcomed;
    const send = (file, raw) => {
      const packed = zlib.deflateSync(raw);
      for (let offset = 0; offset === 0 || offset < packed.length; offset += 14000) {
        const head = Buffer.alloc(12);
        head.writeUInt32LE(raw.length, 0);
        head.writeUInt32LE(packed.length, 4);
        head.writeUInt32LE(offset, 8);
        socket.write(encode(M.LOG, Buffer.concat([Buffer.from(file + '\0'), head, packed.subarray(offset, offset + 14000)])));
      }
    };
    send('AnomalyDX11_12-16-26_01-02-03.mdmp', crashDump({ comment: 'build=aaa\ntime=t\nreason=' }));
    send('huge.log', Buffer.alloc(2 * 1024 * 1024, 65));
    const refused = () => lines.some((l) => l.includes('sends huge.log of 2097152 bytes: over log_max_mb, not taken'));
    for (let i = 0; i < 100 && (!news.length || !refused()); i++) await new Promise((r) => setTimeout(r, 20));
    assert.deepEqual(news, [{ name: 'друг', title: 'access violation в AnomalyDX11.exe+0x1050', count: 1 }]);
    assert.ok(refused());
    assert.deepEqual(server.coop.logs().map((l) => l.file), ['AnomalyDX11_12-16-26_01-02-03.mdmp']);
    assert.equal((await server.coop.crashGroups())[0].crashes[0].build, 'aaa');
    // the admin page has the groups too
    const admin = await startAdmin({ port: 0, host: '127.0.0.1', password: 'secret', coop: server.coop, log: () => {} });
    try {
      const res = await fetch(`http://127.0.0.1:${admin.address().port}/api/crash-groups`,
        { headers: { Authorization: 'Basic ' + Buffer.from('admin:secret').toString('base64') } });
      assert.deepEqual((await res.json()).map((g) => [g.count, g.players]), [[1, ['друг']]]);
    } finally {
      admin.close();
    }
  } finally {
    socket.destroy();
    server.close();
  }
});

test('the store and the list from the command line (tools/crashes.js, tools/symbols.js)', () => {
  const dataDir = tmp('coop-cli-');
  const src = tmp('coop-cli-src-');
  fs.writeFileSync(path.join(src, 'AnomalyDX11.exe'), makeExe());
  fs.writeFileSync(path.join(src, 'AnomalyDX11.exe.map'), MAP);
  const dir = path.join(dataDir, 'logs', Buffer.from('друг').toString('hex'));
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, 'AnomalyDX11_x.mdmp'), crashDump());
  const tool = (name, ...args) => spawnSync(process.execPath, [path.join(import.meta.dirname, '..', 'tools', name), ...args], { encoding: 'utf8' });
  let r = tool('symbols.js', 'add', '--data', dataDir, path.join(src, 'AnomalyDX11.exe'), path.join(src, 'AnomalyDX11.exe.map'));
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, /anomalydx11\.exe.6B21D2614000.anomalydx11\.exe\.map/);
  r = tool('crashes.js', '--data', dataDir, '--symbolizer', '/nonexistent/llvm-symbolizer');
  assert.equal(r.status, 0, r.stderr);
  assert.match(r.stdout, /1× access violation в crasher/);
  assert.match(r.stdout, /AnomalyDX11\.exe!outer\+0x8f/);
  r = tool('crashes.js', '--data', dataDir, '--json', '--symbolizer', '/nonexistent/llvm-symbolizer');
  assert.equal(JSON.parse(r.stdout)[0].count, 1);
  r = tool('symbols.js', 'add', '--data', dataDir, path.join(src, 'nope.exe'));
  assert.notEqual(r.status, 0);
});
