// Replication bench (Notion task 5): one scenario with simulated games, what each one receives per second.
//   node bench/replication.js [--seconds 5] [--old]
// --old: the server set to pass states on as protocol 28 did (every state to everyone, no throttles).
// Scenario: level l01 with 30 stalkers and 10 mutants online in its authority's game (A, at the centre), a player near
// A (B, 30 m), one far off on the same level (C, ~250 m), one on another level (D), and the world's host (H). Every
// player sends its state 10 times a second, A its NPCs 10 times a second.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { startServer } from '../src/server.js';
import { M } from '../src/protocol.js';
import { simGame, roundTrip, actorState, npcWorld, npcStatesLegacy } from './netsim.js';

const arg = (name, def) => {
  const at = process.argv.indexOf(name);
  return at === -1 ? def : process.argv[at + 1];
};
const seconds = Number(arg('--seconds', 5));
const old = process.argv.includes('--old');

export async function runScenario({ seconds = 5, net = {}, log = () => {} } = {}) {
  const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'coop-bench-'));
  const server = await startServer({ port: 0, host: '127.0.0.1', dataDir, log, hostSecret: 'bench', net });
  const { port } = server.address();
  const names = { A: [0, 0, 0], B: [30, 0, 0], C: [180, 0, 180] };
  const games = {};
  for (const name of ['A', 'B', 'C', 'D']) games[name] = await simGame(port, name);
  games.H = await simGame(port, 'H', { secret: 'bench' });
  const world = npcWorld();
  const tickMs = 100;
  const tick = () => {
    for (const [name, pos] of Object.entries(names)) games[name].send(M.ACTOR_STATE, actorState('l01_escape', pos, 0));
    games.D.send(M.ACTOR_STATE, actorState('l02_garbage', [0, 0, 0], 0));
    games.H.send(M.ACTOR_STATE, actorState('', [0, 0, 0], 0));
    world.step(tickMs / 1000);
    games.A.send(M.NPC_STATES, npcStatesLegacy('l01_escape', world.npcs));
  };
  tick();
  for (const g of Object.values(games)) await roundTrip(g);
  for (const g of Object.values(games)) g.reset();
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
  }
  result.serverOut = Math.round(Object.values(result).reduce((a, r) => a + r.total, 0));
  for (const g of Object.values(games)) g.close();
  server.close();
  return result;
}

if (import.meta.url === `file://${process.argv[1]}`) {
  const net = old ? { peer_other_level_ms: 0, host_npc_ms: 0, congest_kb: 1024 * 1024 } : {};
  const r = await runScenario({ seconds, net });
  console.log(`${old ? 'protocol 28 relay' : 'this server'}: bytes/s received (${seconds} s)`);
  for (const [name, x] of Object.entries(r)) if (name !== 'serverOut') console.log(name.padEnd(3), String(x.total).padStart(8), JSON.stringify(x.byType));
  console.log('server out', r.serverOut, 'B/s');
}
