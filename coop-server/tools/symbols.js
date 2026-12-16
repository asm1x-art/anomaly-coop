#!/usr/bin/env node
// The symbol store (src/symbols.js): a release's game exe and its PDB and/or linker map go in, so the crash dumps of
// that build read with names, files and lines.
//   node tools/symbols.js add [--data <dir>] <AnomalyDX11.exe> [AnomalyDX11.pdb] [AnomalyDX11.exe.map] ...
//   node tools/symbols.js list [--data <dir>]
// --data: the server's data folder (server.cfg data_dir), "data" by default.
import fs from 'node:fs';
import path from 'node:path';
import { openSymbols } from '../src/symbols.js';

const args = process.argv.slice(2);
const at = args.indexOf('--data');
const dataDir = at >= 0 ? args.splice(at, 2)[1] : 'data';
const [command, ...files] = args;
const symbols = openSymbols(path.join(dataDir, 'symbols'));

try {
  if (command === 'add' && files.length) {
    for (const p of symbols.add(files)) console.log(`${p.file} -> ${path.join(symbols.dir, p.stored)}`);
  } else if (command === 'list') {
    const added = path.join(symbols.dir, 'added.txt');
    process.stdout.write(fs.existsSync(added) ? fs.readFileSync(added, 'utf8') : 'the store is empty\n');
  } else {
    console.log('usage: node tools/symbols.js add [--data <dir>] <exe> [pdb] [map]...  |  list [--data <dir>]');
    process.exitCode = 2;
  }
} catch (e) {
  console.error(`symbols: ${e.message}`);
  process.exitCode = 1;
}
