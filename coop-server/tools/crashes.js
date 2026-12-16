#!/usr/bin/env node
// The players' crashes, grouped (src/crashes.js): the same crash once, with how often, who, which builds and the stack
// of the newest one, read with the symbol store (tools/symbols.js).
//   node tools/crashes.js [--data <dir>] [--symbolizer <llvm-symbolizer>] [--frames N] [--json]
// --data: the server's data folder (server.cfg data_dir), "data" by default.
import path from 'node:path';
import { openSymbols } from '../src/symbols.js';
import { openCrashes, formatGroup } from '../src/crashes.js';

const args = process.argv.slice(2);
const option = (name, fallback) => {
  const at = args.indexOf(name);
  return at >= 0 ? args.splice(at, 2)[1] : fallback;
};
const dataDir = option('--data', 'data');
const symbolizer = option('--symbolizer', 'llvm-symbolizer');
const frames = Number(option('--frames', 12));
const json = args.includes('--json');
const log = (line) => console.error(line);

const symbols = openSymbols(path.join(dataDir, 'symbols'), { symbolizer, log });
const groups = await openCrashes(dataDir, symbols, { log }).groups();
if (json) console.log(JSON.stringify(groups, null, 1));
else if (!groups.length) console.log('no crash dumps');
else console.log(groups.map((g) => formatGroup(g, { frames })).join('\n\n'));
