// Replication bench (Notion task 5): one scenario with simulated games, what each one receives per second.
//   node bench/replication.js [--seconds 5] [--old] [--busy]
// --old: the server's throttles off, and the NPCs as protocol 28 sent them (every NPC in full to every game on the
// level and the host, each snapshot): those bytes worked out from the very snapshots this run sends.
// --busy: every NPC walks and the stalkers aim (a fight), instead of 40% walking and 15% aiming.
// --crowd: the NPCs stand within 60 m of A (a base), not over 400 x 400 m.
// Scenario: level l01 with 30 stalkers and 10 mutants online in its authority's game (A, at the centre), a player near
// A (B, 30 m), one far off on the same level (C, ~250 m), one on another level (D), and the world's host (H). Every
// player sends its state 10 times a second, A its NPCs 10 times a second.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { startServer } from '../src/server.js';
import { M } from '../src/protocol.js';
import { simGame, roundTrip, actorState, npcWorld, npcStates, npcStatesLegacy, npcReceiver } from './netsim.js';

const arg = (name, def) => {
  const at = process.argv.indexOf(name);
  return at === -1 ? def : process.argv[at + 1];
};
const seconds = Number(arg('--seconds', 5));
const old = process.argv.includes('--old');
const busy = process.argv.includes('--busy');
const crowd = process.argv.includes('--crowd');

export async function runScenario({ seconds = 5, net = {}, log = () => {}, old = false, world = npcWorld() } = {}) {
  const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'coop-bench-'));
  const server = await startServer({ port: 0, host: '127.0.0.1', dataDir, log, hostSecret: 'bench', net });
  const { port } = server.address();
  const names = { A: [0, 0, 0], B: [30, 0, 0], C: [180, 0, 180] };
  const games = {};
  for (const name of ['A', 'B', 'C', 'D']) games[name] = await simGame(port, name);
  games.H = await simGame(port, 'H', { secret: 'bench' });
  for (const name of ['B', 'C', 'H']) npcReceiver(games[name]);
  const tickMs = 100;
  let legacyBytes = 0; // one protocol 28 NPC_STATES as the server relayed it (u32 sender in front), per receiver
  const tick = () => {
    for (const [name, pos] of Object.entries(names)) games[name].send(M.ACTOR_STATE, actorState('l01_escape', pos, 0));
    games.D.send(M.ACTOR_STATE, actorState('l02_garbage', [0, 0, 0], 0));
    games.H.send(M.ACTOR_STATE, actorState('', [0, 0, 0], 0));
    world.step(tickMs / 1000);
    for (const m of npcStates('l01_escape', world.npcs)) games.A.send(M.NPC_STATES, m);
    legacyBytes += 6 + 4 + npcStatesLegacy('l01_escape', world.npcs).length;
  };
  tick();
  for (const g of Object.values(games)) await roundTrip(g);
  for (const g of Object.values(games)) g.reset();
  legacyBytes = 0;
  const start = Date.now();
  await new Promise((resolve) => {
    const timer = setInterval(() => {
      tick();
      if (Date.now() - start >= seconds * 1000) {
        clearInterval(timer);
        resolve();
      }
    }, tickMs);
  });
  for (const g of Object.values(games)) await roundTrip(g);
  const elapsed = (Date.now() - start) / 1000;
  const typeName = Object.fromEntries(Object.entries(M).map(([k, v]) => [v, k]));
  const result = {};
  for (const [name, g] of Object.entries(games)) {
    const byType = {};
    for (const [type, t] of Object.entries(g.got))
      if (t.bytes > 200) byType[typeName[type]] = Math.round(t.bytes / elapsed);
    result[name] = { total: Math.round(g.bytes() / elapsed), byType };
    // protocol 28: the whole NPC stream to the players on the level and the host, instead of NPC_REPL
    if (old && ['B', 'C', 'H'].includes(name)) {
      const npc = Math.round(legacyBytes / elapsed);
      result[name].total += npc - (byType.NPC_REPL ?? 0);
      delete result[name].byType.NPC_REPL;
      result[name].byType.NPC_STATES = npc;
    }
  }
  result.serverOut = Math.round(Object.values(result).reduce((a, r) => a + r.total, 0));
  for (const g of Object.values(games)) g.close();
  server.close();
  return result;
}

if (import.meta.url === `file://${process.argv[1]}`) {
  const net = old ? { peer_other_level_ms: 0, host_npc_ms: 0, congest_kb: 1024 * 1024 } : {};
  const world = npcWorld({ ...(busy ? { walking: 1, aiming: 1 } : {}), ...(crowd ? { size: 120 } : {}) });
  const r = await runScenario({ seconds, net, old, world });
  console.log(`${old ? 'protocol 28 relay' : 'this server'}${busy ? ', a fight' : ''}${crowd ? ', a crowd' : ''}: bytes/s received (${seconds} s)`);
  for (const [name, x] of Object.entries(r)) if (name !== 'serverOut') console.log(name.padEnd(3), String(x.total).padStart(8), JSON.stringify(x.byType));
  console.log('server out', r.serverOut, 'B/s');
}
