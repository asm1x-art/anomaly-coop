import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { readPe, baseName, hex } from './crashdump.js';

// The symbol store (data/symbols): every release's game exe with its PDB and/or the linker's map, so a crash dump of
// that build can be read with names, files and lines. Laid out as Microsoft's symbol servers are:
//   symbols/<exe name>/<TimeDateStamp><SizeOfImage>/<exe>   (+ <exe>.map, the map of that link)
//   symbols/<pdb name>/<GUID><age>/<pdb>
// Names are lower case. `node tools/symbols.js add <files...>` fills it (at every release); a map goes next to the
// exe it names in its "Timestamp is" line, so that exe must be added first or with it.
// Reading: llvm-symbolizer (apt install llvm) with the PDB gives function, file and line; without a PDB (or without
// llvm-symbolizer) the map gives the function; with neither the frame stays module+offset.

const PDB_MAGIC = 'Microsoft C/C++ MSF 7.00\r\n\x1aDS\0\0\0';

// a PDB's GUID and age (its info stream, stream 1 of the MSF file): what a module's CodeView record names
export function readPdbId(buf) {
  if (buf.length < 56 || buf.toString('latin1', 0, 32) !== PDB_MAGIC) throw new Error('not a PDB');
  const blockSize = buf.readUInt32LE(32);
  const dirBytes = buf.readUInt32LE(44);
  const dirMapBlock = buf.readUInt32LE(52);
  const block = (n) => n * blockSize;
  // the directory's blocks are listed in the block the superblock names
  const dirBlocks = Math.ceil(dirBytes / blockSize);
  const dir = Buffer.alloc(dirBlocks * blockSize);
  for (let i = 0; i < dirBlocks; ++i) buf.copy(dir, i * blockSize, block(buf.readUInt32LE(block(dirMapBlock) + i * 4)));
  const streams = dir.readUInt32LE(0);
  const sizes = [];
  for (let i = 0; i < streams; ++i) sizes.push(dir.readUInt32LE(4 + i * 4));
  let at = 4 + streams * 4;
  if (sizes[0] !== 0xffffffff) at += Math.ceil(sizes[0] / blockSize) * 4; // past stream 0's blocks
  const first = dir.readUInt32LE(at); // stream 1 is short: its first block has the header
  const info = block(first);
  const age = buf.readUInt32LE(info + 8);
  const g = info + 12;
  const guid = (hex(buf.readUInt32LE(g), 8) + hex(buf.readUInt16LE(g + 4), 4) + hex(buf.readUInt16LE(g + 6), 4) +
    buf.subarray(g + 8, g + 16).toString('hex')).toUpperCase();
  return { guid, age, key: guid + hex(age).toUpperCase() };
}

// a linker map's (MSVC or lld-link /map) "Timestamp is xxxxxxxx"
function mapTimestamp(text) {
  const m = /Timestamp is ([0-9a-f]{8})/i.exec(text.slice(0, 4096));
  return m ? m[1].toUpperCase() : null;
}

export function openSymbols(dir, { symbolizer = 'llvm-symbolizer', undname = null, log = () => {} } = {}) {
  const lower = (n) => baseName(n).toLowerCase();
  const tools = new Map(); // which of the LLVM tools run here
  const tool = async (name) => {
    if (!tools.has(name)) {
      const r = await run(name, ['--version'], '');
      tools.set(name, !r.error && r.status === 0);
      if (r.error) log(`symbols: no ${name} (${r.error.code}): ${name === symbolizer ? 'no files and lines, maps only' : 'names stay mangled'}`);
    }
    return tools.get(name);
  };
  const undnameTool = undname ?? (symbolizer.includes('/') ? path.join(path.dirname(symbolizer), 'llvm-undname') : 'llvm-undname');
  const images = new Map(); // path -> readPe(), the exes being read
  const maps = new Map();   // path -> { rvas, names }

  const store = {
    dir,
    // a change of the store (a new build's symbols): what has been read with the old ones is read again
    version() {
      try {
        return fs.statSync(path.join(dir, 'added.txt')).mtimeMs;
      } catch {
        return 0;
      }
    },

    // files: paths of exes/dlls, PDBs and maps; returns [{ file, stored }] or throws on a file it can't place
    add(files) {
      const placed = [];
      const put = (name, key, data) => {
        const at = path.join(dir, lower(name), key);
        fs.mkdirSync(at, { recursive: true });
        fs.writeFileSync(path.join(at, lower(name)), data);
        return path.join(lower(name), key, lower(name));
      };
      const sorted = files.slice().sort((a, b) => Number(/\.map$/i.test(a)) - Number(/\.map$/i.test(b)));
      for (const f of sorted) {
        const data = fs.readFileSync(f);
        if (/\.pdb$/i.test(f)) {
          placed.push({ file: f, stored: put(f, readPdbId(data).key, data) });
        } else if (/\.map$/i.test(f)) {
          const stamp = mapTimestamp(data.toString('latin1', 0, 4096));
          const exe = lower(f).replace(/\.map$/, '').replace(/^(?!.*\.(exe|dll)$)(.*)$/, '$2.exe');
          const dirs = stamp && fs.existsSync(path.join(dir, exe)) ? fs.readdirSync(path.join(dir, exe)).filter((k) => k.startsWith(stamp)) : [];
          if (!dirs.length) throw new Error(`${f}: no stored ${exe} with timestamp ${stamp ?? '?'} (add the exe first)`);
          const rel = path.join(exe, dirs[0], exe + '.map');
          fs.writeFileSync(path.join(dir, rel), data);
          placed.push({ file: f, stored: rel });
        } else {
          placed.push({ file: f, stored: put(f, readPe(data).key, data) });
        }
      }
      fs.mkdirSync(dir, { recursive: true });
      fs.appendFileSync(path.join(dir, 'added.txt'), placed.map((p) => `${new Date().toISOString()} ${p.stored}\n`).join(''));
      return placed;
    },

    // the files the store has for a module of a dump: { exe, pdb, map } (paths or null)
    find(module) {
      const exeDir = path.join(dir, lower(module.name), module.key);
      const exe = path.join(exeDir, lower(module.name));
      const map = [path.join(exeDir, lower(module.name) + '.map')].find((p) => fs.existsSync(p)) ?? null;
      let pdb = null;
      if (module.pdb) {
        // by GUID and age; a PDB's info stream may count its age apart from the exe's record: then by GUID alone
        const pdbDir = path.join(dir, lower(module.pdb.name));
        const keys = fs.existsSync(pdbDir) ? fs.readdirSync(pdbDir) : [];
        const key = keys.includes(module.pdb.key) ? module.pdb.key : keys.find((k) => k.startsWith(module.pdb.guid));
        if (key && fs.existsSync(path.join(pdbDir, key, lower(module.pdb.name)))) pdb = path.join(pdbDir, key, lower(module.pdb.name));
      }
      return { exe: fs.existsSync(exe) ? exe : null, pdb, map };
    },

    // readPe() of a module's stored image, for unwinding; null when not stored
    image(module) {
      const { exe } = store.find(module);
      if (!exe) return null;
      if (!images.has(exe)) {
        try {
          images.set(exe, readPe(fs.readFileSync(exe)));
        } catch (e) {
          log(`symbols: ${exe}: ${e.message}`);
          images.set(exe, null);
        }
        if (images.size > 8) images.delete(images.keys().next().value);
      }
      return images.get(exe);
    },

    // rvas of one module -> [{ function, file, line, inlined: [functions inlined there, innermost first] } | null]
    async lookup(module, rvas) {
      const { exe, pdb, map } = store.find(module);
      if (exe && pdb && (await tool(symbolizer))) {
        const found = await symbolize(exe, pdb, rvas);
        if (found) return found;
      }
      if (map) return fromMap(map, rvas);
      return rvas.map(() => null);
    },
  };

  // llvm-symbolizer opens the PDB at the path the exe names (the build machine's: X:\...\AnomalyDX11.pdb), or a
  // name without folders next to the exe. So it gets a copy of the exe that names the PDB without folders, in a
  // folder of the store's with the PDB linked in under that name: <exe dir>/symbolizer/
  const prepared = (exe, pdb) => {
    const at = path.join(path.dirname(exe), 'symbolizer');
    const copy = path.join(at, path.basename(exe));
    const link = path.join(at, path.basename(pdb));
    if (fs.existsSync(copy) && fs.existsSync(link)) return copy;
    const data = Buffer.from(fs.readFileSync(exe));
    const record = readPe(data).pdb;
    if (!record?.nameAt) return null;
    const name = Buffer.from(path.basename(pdb) + '\0', 'utf8');
    if (name.length > record.nameRoom) return null;
    data.fill(0, record.nameAt, record.nameAt + record.nameRoom);
    name.copy(data, record.nameAt);
    fs.mkdirSync(at, { recursive: true });
    fs.writeFileSync(copy, data);
    fs.rmSync(link, { force: true });
    fs.symlinkSync(path.resolve(pdb), link);
    return copy;
  };

  const symbolize = async (exe, pdb, rvas) => {
    let obj;
    try {
      obj = prepared(exe, pdb);
    } catch (e) {
      log(`symbols: ${exe}: ${e.message}`);
    }
    if (!obj) return null;
    const r = await run(symbolizer, [`--obj=${obj}`, '--relative-address', '--output-style=JSON', '--inlines', '--demangle'],
      rvas.map((rva) => '0x' + hex(rva)).join('\n') + '\n');
    const out = r.status === 0 ? r.stdout.trim().split('\n').filter(Boolean).map((l) => JSON.parse(l)) : [];
    const error = r.status !== 0 ? r.stderr || r.error?.message : out.find((o) => o.Error)?.Error?.Message;
    if (error) {
      log(`symbols: ${symbolizer}: ${error}`);
      return null;
    }
    return rvas.map((rva, i) => {
      const symbols = (out[i]?.Symbol ?? []).filter((x) => x.FunctionName && x.FunctionName !== '??');
      if (!symbols.length) return null;
      // the function the code is in (the outermost), the place in the source of the innermost inlined one
      const s = symbols[0];
      return { function: symbols.at(-1).FunctionName, file: shortPath(s.FileName), line: s.Line || null,
        inlined: symbols.slice(0, -1).map((o) => o.FunctionName) };
    });
  };

  const fromMap = async (file, rvas) => {
    if (!maps.has(file)) {
      maps.set(file, readMap(fs.readFileSync(file, 'latin1')));
      if (maps.size > 4) maps.delete(maps.keys().next().value);
    }
    const { rvas: starts, names } = maps.get(file);
    const found = rvas.map((rva) => {
      let lo = 0;
      let hi = starts.length - 1;
      let best = -1;
      while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        if (starts[mid] <= rva) {
          best = mid;
          lo = mid + 1;
        } else hi = mid - 1;
      }
      return best < 0 ? null : { mangled: names[best], offset: rva - starts[best] };
    });
    const plain = await demangle(found.map((f) => f?.mangled ?? ''));
    return found.map((f, i) => (f ? { function: `${plain[i]}+0x${hex(f.offset)}`, file: null, line: null, inlined: [] } : null));
  };

  const demangle = async (names) => {
    if (!names.some((n) => n.startsWith('?')) || !(await tool(undnameTool))) return names;
    const r = await run(undnameTool, [], names.join('\n') + '\n');
    if (r.status !== 0) return names;
    // llvm-undname echoes each name, then its plain form, then an empty line
    const lines = r.stdout.split('\n');
    const plain = [];
    for (let i = 0; i < lines.length && plain.length < names.length; ++i) {
      if (lines[i] !== names[plain.length]) continue;
      const next = lines[i + 1] ?? '';
      plain.push(next && !next.startsWith('error') && !next.startsWith('invalid') ? next : names[plain.length]);
      ++i;
    }
    while (plain.length < names.length) plain.push(names[plain.length]);
    return plain;
  };

  return store;
}

// a program's run, without blocking the server: { status, stdout, stderr, error }
function run(cmd, args, input) {
  return new Promise((resolve) => {
    let child;
    try {
      child = spawn(cmd, args, { stdio: ['pipe', 'pipe', 'pipe'] });
    } catch (error) {
      return resolve({ status: null, stdout: '', stderr: '', error });
    }
    const out = [];
    const err = [];
    child.stdout.on('data', (d) => out.push(d));
    child.stderr.on('data', (d) => err.push(d));
    child.on('error', (error) => resolve({ status: null, stdout: '', stderr: '', error }));
    child.on('close', (status) => resolve({ status, stdout: Buffer.concat(out).toString('utf8'), stderr: Buffer.concat(err).toString('utf8') }));
    child.stdin.on('error', () => {}); // a tool that doesn't read its input (--version)
    child.stdin.end(input);
  });
}

// "X:\...\src\xrGame\Weapon.cpp" -> "src/xrGame/Weapon.cpp": the build machine's folders are of no use here
export function shortPath(p) {
  if (!p) return null;
  const s = path.posix.normalize(String(p).replace(/\\/g, '/'));
  const at = s.toLowerCase().lastIndexOf('/src/');
  return at >= 0 ? s.slice(at + 1) : s.split('/').slice(-3).join('/');
}

// A linker map (MSVC's, or lld-link /map, the same format): its functions' rvas, sorted, with their (mangled) names
export function readMap(text) {
  const base = /Preferred load address is ([0-9a-f]+)/i.exec(text);
  const imageBase = base ? BigInt('0x' + base[1]) : 0x140000000n;
  const entries = [];
  const re = /^\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s/gim;
  let m;
  while ((m = re.exec(text))) {
    const va = BigInt('0x' + m[2]);
    if (va > imageBase) entries.push([Number(va - imageBase), m[1]]);
  }
  entries.sort((a, b) => a[0] - b[0]);
  return { rvas: entries.map((e) => e[0]), names: entries.map((e) => e[1]) };
}
