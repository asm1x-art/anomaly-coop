// Replication bench (Notion task 5): one scenario with simulated games, what each one receives per second.
//   node bench/replication.js [--seconds 5] [--old] [--busy]
// --old: the server's throttles off, the games send no ACK (the server can't tell a slow link), and the NPCs as protocol 28 sent them (every NPC in full to every game on the
// level and the host, each snapshot): those bytes worked out from the very snapshots this run sends.
// --busy: every NPC walks and the stalkers aim (a fight), instead of 40% walking and 15% aiming.
// --crowd: the NPCs stand within 60 m of A (a base), not over 400 x 400 m.
// --link <KB/s>: B reads no faster than that (a slow link); A sends an event (ENTITY_DEATH) every 500 ms and the run
// tells how late they reach B, on average and at worst.
// Scenario: level l01 with 30 stalkers and 10 mutants online in its authority's game (A, at the centre), a player near
// A (B, 30 m), one far off on the same level (C, ~250 m), one on another level (D), and the world's host (H). Every
// player sends its state 10 times a second (its strings every 2 s; --old: every time, protocol 29's layout), A its NPCs
// 10 times a second; A, B and D fire 5 shots a second (ACTOR_ACTION eShot + eBullets each).
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { startServer } from '../src/server.js';
import { M } from '../src/protocol.js';
import { simGame, roundTrip, actorState, actorStateLegacy, shot, npcWorld, npcStates, npcStatesLegacy, npcReceiver } from './netsim.js';

const arg = (name, def) => {
  const at = process.argv.indexOf(name);
  return at === -1 ? def : process.argv[at + 1];
};
const seconds = Number(arg('--seconds', 5));
const old = process.argv.includes('--old');
const busy = process.argv.includes('--busy');
const crowd = process.argv.includes('--crowd');
const link = Number(arg('--link', 0));
const layout29 = process.argv.includes('--layout29'); // the players' states as protocol 29 had them (strings every time)

export async function runScenario({ seconds = 5, net = {}, log = () => {}, old = false, world = npcWorld(), linkKBs = 0,
  legacyStates = old } = {}) {
  const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'coop-bench-'));
  const server = await startServer({ port: 0, host: '127.0.0.1', dataDir, log, hostSecret: 'bench', net });
  const { port } = server.address();
  const names = { A: [0, 0, 0], B: [30, 0, 0], C: [180, 0, 180] };
  const games = {};
  for (const name of ['A', 'B', 'C', 'D'])
    games[name] = await simGame(port, name, { ack: !old, ...(name === 'B' && linkKBs ? { bandwidth: linkKBs * 1024 } : {}) });
  const delays = [];
  games.B.on(M.ENTITY_DEATH, (p) => delays.push(Date.now() - Number(p.readBigUInt64LE(0))));
  games.H = await simGame(port, 'H', { secret: 'bench' });
  for (const name of ['B', 'C', 'H']) npcReceiver(games[name]);
  const tickMs = 100;
  let legacyBytes = 0; // one protocol 28 NPC_STATES as the server relayed it (u32 sender in front), per receiver
  let ticks = 0;
  const state = (level, pos) => (legacyStates ? actorStateLegacy(level, pos, 0) : actorState(level, pos, 0, { strings: ticks % 20 === 0 }));
  const tick = () => {
    if (++ticks % 5 === 0) {
      const death = Buffer.alloc(30);
      death.writeBigUInt64LE(BigInt(Date.now()), 0);
      games.A.send(M.ENTITY_DEATH, death);
    }
    for (const [name, pos] of Object.entries(names)) games[name].send(M.ACTOR_STATE, state('l01_escape', pos));
    games.D.send(M.ACTOR_STATE, state('l02_garbage', [0, 0, 0]));
    games.H.send(M.ACTOR_STATE, state('', [0, 0, 0]));
    if (ticks % 2 === 0) for (const name of ['A', 'B', 'D']) for (const m of shot()) games[name].send(M.ACTOR_ACTION, m);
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
  await new Promise((r) => setTimeout(r, linkKBs ? 2000 : 0)); // a slow link catches up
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
  result.events = delays.length ? { count: delays.length, avgMs: Math.round(delays.reduce((a, d) => a + d, 0) / delays.length),
    maxMs: Math.max(...delays) } : null;
  result.serverOut = Math.round(Object.values(result).reduce((a, r) => a + (r?.total ?? 0), 0));
  for (const g of Object.values(games)) g.close();
  server.close();
  return result;
}

if (import.meta.url === `file://${process.argv[1]}`) {
  const net = old ? { peer_other_level_ms: 0, host_npc_ms: 0, congest_kb: 1024 * 1024 } : {};
  const world = npcWorld({ ...(busy ? { walking: 1, aiming: 1 } : {}), ...(crowd ? { size: 120 } : {}) });
  const r = await runScenario({ seconds, net, old, world, linkKBs: link, legacyStates: old || layout29 });
  console.log(`${old ? 'protocol 28 relay' : 'this server'}${busy ? ', a fight' : ''}${crowd ? ', a crowd' : ''}: bytes/s received (${seconds} s)`);
  if (link) console.log(`B's link ${link} KB/s: events late by ${r.events.avgMs} ms on average, ${r.events.maxMs} ms at worst (${r.events.count})`);
  for (const [name, x] of Object.entries(r)) if (!['serverOut', 'events'].includes(name)) console.log(name.padEnd(3), String(x.total).padStart(8), JSON.stringify(x.byType));
  console.log('server out', r.serverOut, 'B/s');
}
