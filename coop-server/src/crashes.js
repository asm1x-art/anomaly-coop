import fs from 'node:fs';
import path from 'node:path';
import { parseMinidump, walkStack, exceptionName, hex, FATAL_ERROR_CODE } from './crashdump.js';

// The players' crashes, grouped: every mini dump the server has (the games' own, sent with the logs: logs/<player>/
// *.mdmp; the launchers' crash reports: crashes/<player>/<id>/*.mdmp) is read, its stack put into names with the
// symbol store (symbols.js), and the same crash in different games and builds becomes one group.
// Read on demand (the admin page, tools/crashes.js), remembered until the dump or the store changes.

// modules whose frames say nothing about which crash it is (Windows, the C runtime): not in a group's signature
const SYSTEM = /^(ntdll|kernelbase|kernel32|ucrtbase|ucrtbased|vcruntime140(_1)?d?|msvcp140d?|user32|win32u|gdi32|dbghelp|wow64.*)\.dll$/i;
// frames of the error handling itself (a fatal error's dump is written from inside it)
const HANDLER = /xrDebug::|save_mini_dump|UnhandledFilter|handler_base|_CxxThrowException|RaiseException|invalid_parameter_handler|pure_call_handler|abort_handler|std_out_of_memory_handler|terminate/;
const SIGNATURE_FRAMES = 3;

// "[error]Expression : x\r\n..." (xrDebug::gather_info, as the dump's reason has it) -> { expression, file, line, ... }
export function readReason(text) {
  const fields = {};
  for (const line of String(text ?? '').split(/\r?\n/)) {
    const m = /^(?:\[error\])?\s*(Expression|Function|File|Line|Description|Arguments?(?: \d)?)\s*:\s?(.*)$/.exec(line);
    if (m && !(m[1].toLowerCase() in fields)) fields[m[1].toLowerCase()] = m[2].trim();
  }
  return fields;
}

const baseFile = (p) => String(p ?? '').split(/[\\/]/).pop();

export function openCrashes(dataDir, symbols, { log = () => {} } = {}) {
  const cache = new Map(); // dump path -> { stamp, crash }

  // [{ player, file, source: 'game'|'launcher', path, mtime }]
  const dumps = () => {
    const list = [];
    const players = (sub) => {
      const at = path.join(dataDir, sub);
      return fs.existsSync(at) ? fs.readdirSync(at).map((d) => ({ dir: path.join(at, d), player: Buffer.from(d, 'hex').toString('utf8') })) : [];
    };
    const add = (p, player, source, file) => {
      try {
        list.push({ player, file, source, path: p, mtime: fs.statSync(p).mtimeMs });
      } catch {
        // gone meanwhile
      }
    };
    for (const { dir, player } of players('logs')) {
      for (const f of fs.readdirSync(dir)) if (/\.mdmp$/i.test(f)) add(path.join(dir, f), player, 'game', f);
    }
    for (const { dir, player } of players('crashes')) {
      for (const id of fs.readdirSync(dir)) {
        if (id.endsWith('.tmp') || !fs.statSync(path.join(dir, id)).isDirectory()) continue;
        for (const f of fs.readdirSync(path.join(dir, id))) if (/\.mdmp$/i.test(f)) add(path.join(dir, id, f), player, 'launcher', `${id}/${f}`);
      }
    }
    return list;
  };

  // the session's log of a game's crash (logs/<player>/<stem>_<local time>.log, kept by name of its last write):
  // the first written at or after the crash, within 15 minutes
  const logOf = (dump, localTime) => {
    if (dump.source !== 'game' || !localTime) return null;
    const stamp = (s) => {
      const m = /(\d{4})-(\d\d)-(\d\d)_(\d\d)-(\d\d)-(\d\d)/.exec(s);
      return m ? Date.UTC(+m[1], m[2] - 1, +m[3], +m[4], +m[5], +m[6]) : null;
    };
    const at = stamp(localTime);
    if (at === null) return null;
    let best = null;
    for (const f of fs.readdirSync(path.dirname(dump.path))) {
      if (!/\.log$/i.test(f)) continue;
      const t = stamp(f);
      if (t !== null && t >= at - 5000 && t - at <= 15 * 60000 && (!best || t < best.t)) best = { f, t };
    }
    return best?.f ?? null;
  };

  const analyse = async (dump) => {
    const buf = fs.readFileSync(dump.path);
    const md = parseMinidump(buf);
    const frames = walkStack(md, (m) => symbols?.image(m) ?? null);
    // names: one lookup per module, a return address looked up one byte back (the call, not the next line)
    const byModule = new Map();
    frames.forEach((f, i) => {
      if (f.module < 0) return;
      if (!byModule.has(f.module)) byModule.set(f.module, []);
      byModule.get(f.module).push(i);
    });
    for (const [module, indexes] of byModule) {
      const found = (await symbols?.lookup(md.modules[module], indexes.map((i) => frames[i].rva - (frames[i].how === 'context' ? 0 : 1)))) ?? [];
      indexes.forEach((i, k) => { frames[i].symbol = found[k] ?? null; });
    }
    const ex = md.exception;
    const reason = readReason(md.comment.reason);
    const crash = {
      path: dump.path,
      player: dump.player,
      file: dump.file,
      source: dump.source,
      time: md.time * 1000,
      build: md.comment.build ?? null,
      reason: md.comment.reason ?? null,
      code: ex ? ex.code : null,
      what: ex ? exceptionName(ex.code) : 'no exception in the dump',
      access: ex?.access !== undefined ? { kind: { 0n: 'read', 1n: 'write', 8n: 'execute' }[ex.access] ?? 'access', address: '0x' + hex(ex.target) } : null,
      log: logOf(dump, md.comment.time),
      frames: frames.map((f) => ({
        module: f.module >= 0 ? md.modules[f.module].name : null,
        rva: f.rva,
        address: '0x' + hex(f.address),
        how: f.how,
        function: f.symbol?.function ?? null,
        file: f.symbol?.file ?? null,
        line: f.symbol?.line ?? null,
        inlined: f.symbol?.inlined ?? [],
      })),
      symbols: [...byModule.keys()].some((m) => !!symbols?.find(md.modules[m]).exe || !!symbols?.find(md.modules[m]).pdb),
    };
    crash.signature = signature(crash, reason);
    crash.title = title(crash, reason);
    return crash;
  };

  // what makes two crashes the same: a fatal error's place in the code (R_ASSERT/FATAL: file and line, and the
  // expression); an exception's code and the first frames in the game's code, by name (by module+offset without
  // symbols: that only matches within one build)
  const signature = (crash, reason) => {
    if (crash.code === FATAL_ERROR_CODE && reason.file) {
      return `fatal|${baseFile(reason.file)}:${reason.line ?? ''}|${reason.expression ?? ''}`;
    }
    const ours = crash.frames.filter((f) => f.module && !SYSTEM.test(f.module) && !HANDLER.test(f.function ?? ''));
    const keys = ours.slice(0, SIGNATURE_FRAMES).map((f) => f.function ? f.function.replace(/\+0x[0-9a-f]+$/, '') : `${f.module}+0x${hex(f.rva)}`);
    return `${crash.code === null ? 'none' : hex(crash.code, 8)}|${keys.join('|') || 'no frames'}`;
  };

  // a frame for a title: its function without arguments and offset, else module+offset
  const place = (f) => (f.function ? f.function.replace(/\(.*$/, '').replace(/\+0x[0-9a-f]+$/, '')
    : f.module ? `${f.module}+0x${hex(f.rva)}` : f.address);
  const title = (crash, reason) => {
    if (crash.code === FATAL_ERROR_CODE && reason.file) {
      const what = reason.description && reason.description !== 'fatal error' ? reason.description : reason.expression;
      return `${crash.what}: ${baseFile(reason.file)}:${reason.line ?? '?'}${what ? ` — ${what.slice(0, 160)}` : ''}`;
    }
    const top = crash.frames.find((f) => f.module && !SYSTEM.test(f.module) && !HANDLER.test(f.function ?? '')) ?? crash.frames[0];
    return `${crash.what}${top ? ` в ${place(top)}` : ''}`;
  };

  const read = async (dump) => {
    const stamp = `${dump.mtime}|${symbols?.version() ?? 0}`;
    const hit = cache.get(dump.path);
    if (hit?.stamp === stamp) return hit.crash;
    let crash;
    try {
      crash = await analyse(dump);
    } catch (e) {
      crash = { path: dump.path, player: dump.player, file: dump.file, source: dump.source, time: dump.mtime, build: null, reason: null,
        code: null, what: `unreadable dump: ${e.message}`, frames: [], signature: 'unreadable', title: 'нечитаемый дамп', log: null };
      log(`crashes: ${dump.path}: ${e.message}`);
    }
    cache.set(dump.path, { stamp, crash });
    return crash;
  };

  // one reading at a time (the admin page asks every 30 s, a dump's news asks too): the others wait for it
  let reading = null;
  const list = async () => {
    const crashes = [];
    for (const dump of dumps()) crashes.push(await read(dump));
    for (const gone of [...cache.keys()].filter((p) => !crashes.some((c) => c.path === p))) cache.delete(gone);
    return crashes.sort((a, b) => b.time - a.time);
  };

  const api = {
    // every crash, newest first
    list() {
      reading ??= list().finally(() => { reading = null; });
      return reading;
    },
    // [{ signature, title, count, players, builds, first, last, frames (the newest's), crashes: [newest first] }],
    // the group crashed last first
    async groups() {
      const groups = new Map();
      for (const crash of await api.list()) {
        let g = groups.get(crash.signature);
        if (!g) {
          g = { signature: crash.signature, title: crash.title, what: crash.what, count: 0, players: [], builds: [],
            first: crash.time, last: crash.time, frames: crash.frames, reason: crash.reason, crashes: [] };
          groups.set(crash.signature, g);
        }
        g.count++;
        if (!g.players.includes(crash.player)) g.players.push(crash.player);
        if (crash.build && !g.builds.includes(crash.build)) g.builds.push(crash.build);
        g.first = Math.min(g.first, crash.time);
        g.crashes.push({ player: crash.player, file: crash.file, source: crash.source, time: crash.time, build: crash.build, log: crash.log });
      }
      return [...groups.values()].sort((a, b) => b.last - a.last);
    },
    // a game's dump just came (server.js): its group, for the news
    async arrived(player, file) {
      const groups = await api.groups();
      return groups.find((g) => g.crashes.some((c) => c.player === player && c.file === file && c.source === 'game')) ?? null;
    },
  };
  return api;
}

// a group as text: the CLI's and the Telegram bot's
export function formatGroup(g, { frames = 12 } = {}) {
  const when = (t) => new Date(t).toISOString().slice(0, 16).replace('T', ' ');
  const lines = [`${g.count}× ${g.title}`,
    `  игроки: ${g.players.join(', ')} · сборки: ${g.builds.map((b) => b.slice(0, 8)).join(', ') || '?'} · ${when(g.first)} … ${when(g.last)}`];
  for (const f of g.frames.slice(0, frames)) {
    const where = f.function ? `!${f.function}${f.file ? ` (${f.file}${f.line ? ':' + f.line : ''})` : ''}` : f.rva !== null ? `+0x${hex(f.rva)}` : ` ${f.address}`;
    lines.push(`    ${f.module ?? '?'}${where}${f.how === 'scan' ? ' ?' : ''}${f.inlined?.length ? ` [встроено в ${f.inlined.at(-1)}]` : ''}`);
  }
  if (g.frames.length > frames) lines.push(`    … ещё ${g.frames.length - frames}`);
  return lines.join('\n');
}
