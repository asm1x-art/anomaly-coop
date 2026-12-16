import fs from 'node:fs';
import path from 'node:path';
import { M, readStringZ } from './protocol.js';

// The anti-cheat (server.cfg [anticheat]): what a game sends that would change the others' games is checked before it
// is passed on, so a cheat stays in the cheater's own game. Off (enabled = 0, the default) there is no anti-cheat at
// all: startServer gets null and checks nothing, keeps nothing. On, a message that fails a check is not passed on (nor
// put in the journal), and the violation is logged, written to data/anticheat.log and counted for the session;
// kick_after violations drop the player (0: never).
// Stage 1 (docs: Notion task №9): money between players (coop_trade.script "money"), things that belong to another
// player (theft and duping through ITEM_PARENT, OBJECT_RELEASE, OBJECT_STATE), new things (OBJECT_SPAWN: sections no
// player may make, a flood), the world events' outcome and who took part (coop_events.script facts).

export const ANTICHEAT_DEFAULTS = {
  enabled: false,
  kick_after: 0, // violations in a session before the player is dropped; 0: never
  money_transfer_max: 1000000, // money in one transfer to another player; 0: no limit
  money_hour_max: 5000000, // money one player gives the others within an hour; 0: no limit
  spawn_per_minute: 600, // new things a game shares, on average; 0: no limit
  spawn_burst: 3000, // ...and at once (a character coming back makes its things again in one go)
  spawn_deny: '', // sections no player's game may make, comma-separated; "name*": all that start with it
};

export const ANTICHEAT_LIMITS = {
  kick_after: [0, 100000],
  money_transfer_max: [0, 2000000000],
  money_hour_max: [0, 2000000000],
  spawn_per_minute: [0, 1000000],
  spawn_burst: [1, 1000000],
};

const ACTOR_ID = 0; // the actor's object id in every game (AC_ID): a thing with this parent is the sender's player's
// M_ITEM_PARENT's places (coop_world.cpp EPlace)
const PLACE = { GROUND: 0, OBJECT: 1, SENDER_ACTOR: 2, PLAYER: 3 };
const HOUR_MS = 3600000;
const ANTICHEAT_LOG = 'anticheat.log';

// an M_SPAWN packet (CSE_Abstract::Spawn_Write, 32-bit ids): its section, id and parent; null if it is too short
export function parseSpawn(buf) {
  if (buf.length < 2) return null;
  const sectionEnd = buf.indexOf(0, 2);
  const nameEnd = sectionEnd === -1 ? -1 : buf.indexOf(0, sectionEnd + 1);
  if (nameEnd === -1) return null;
  const at = nameEnd + 1 + 2 + 24 + 2; // u8 header, u8 rp, vec3 position, vec3 angle, u16 respawn time
  if (buf.length < at + 8) return null;
  return { section: readStringZ(buf, 2), id: buf.readUInt32LE(at), parent: buf.readUInt32LE(at + 4) };
}

// the M_SPAWN packet of an OBJECT_SPAWN or OBJECT_STATE message (u16 size, then it)
function spawnOf(payload) {
  if (payload.length < 2) return null;
  const size = payload.readUInt16LE(0);
  return payload.length >= 2 + size ? parseSpawn(payload.subarray(2, 2 + size)) : null;
}

// "<host>|<run>|<state>" of a world event's fact (coop_events.script)
function eventState(value) {
  const [host, run, state] = (value ?? '').split('|');
  return { host: host ?? '', run: Number(run), state: state ?? '' };
}

// null when off. cfg: server.cfg [anticheat]; dataDir: anticheat.log goes there; nameOf(clientId): a player's name
export function createAnticheat(cfg, { log = console.log, dataDir = null, nameOf = () => null, now = Date.now } = {}) {
  const c = { ...ANTICHEAT_DEFAULTS, ...cfg };
  if (!c.enabled) return null;
  const deny = c.spawn_deny.split(/[\s,]+/).filter(Boolean).map((s) => s.toLowerCase());
  const denied = (section) => deny.some((d) => (d.endsWith('*') ? section.startsWith(d.slice(0, -1)) : section === d));
  const holders = new Map(); // thing id -> the player whose actor holds it, as the server last heard
  const refused = new Map(); // thing id -> the player whose spawn of it was refused: what they do with it goes nowhere
  const given = new Map(); // player -> [{ at, amount }] of the last hour's money to others
  const buckets = new Map(); // player -> { tokens, at }: the spawns' bucket
  const counts = new Map(); // client id -> violations this session
  const file = dataDir ? path.join(dataDir, ANTICHEAT_LOG) : null;

  const spawnAllowed = (name) => {
    if (!c.spawn_per_minute) return true;
    const t = now();
    const b = buckets.get(name) ?? { tokens: c.spawn_burst, at: t };
    b.tokens = Math.min(c.spawn_burst, b.tokens + ((t - b.at) * c.spawn_per_minute) / 60000);
    b.at = t;
    buckets.set(name, b);
    if (b.tokens < 1) return false;
    b.tokens -= 1;
    return true;
  };

  const hold = (id, name) => (name ? holders.set(id, name) : holders.delete(id));

  // A world message (ITEM_PARENT, OBJECT_RELEASE, OBJECT_SPAWN, OBJECT_STATE) from client: null to pass it on, or
  // { why } (a violation), { quiet } (the follow-up of a refused spawn: not passed on, not counted). What passes
  // is noted: who holds what.
  const item = (client, type, payload) => {
    if (type === M.OBJECT_SPAWN || type === M.OBJECT_STATE) {
      const spawn = spawnOf(payload);
      if (!spawn) return null; // the games skip what they can't read too
      // the host's game has no player: what it makes or moves is nobody's
      if (client.host) {
        hold(spawn.id, null);
        return null;
      }
      if (refused.get(spawn.id) === client.name) return { quiet: true };
      const holder = holders.get(spawn.id);
      if (type === M.OBJECT_STATE && holder && holder !== client.name)
        return { why: `the state of ${spawn.section} (id ${spawn.id}), which ${holder} holds` };
      if (type === M.OBJECT_SPAWN) {
        if (denied(spawn.section.toLowerCase())) {
          refused.set(spawn.id, client.name);
          return { why: `made ${spawn.section} (id ${spawn.id}), which no player may make` };
        }
        if (!spawnAllowed(client.name)) {
          refused.set(spawn.id, client.name);
          return { why: `made ${spawn.section} (id ${spawn.id}) over ${c.spawn_per_minute} a minute (${c.spawn_burst} at once)` };
        }
      }
      hold(spawn.id, spawn.parent === ACTOR_ID ? client.name : null);
      return null;
    }
    if (payload.length < 5) return null;
    const id = payload.readUInt32LE(0);
    const section = readStringZ(payload, 4);
    if (client.host) {
      hold(id, null);
      return null;
    }
    if (refused.get(id) === client.name) {
      if (type === M.OBJECT_RELEASE) refused.delete(id);
      return { quiet: true };
    }
    const holder = holders.get(id);
    if (holder && holder !== client.name)
      return { why: `${type === M.OBJECT_RELEASE ? 'released' : 'moved'} ${section} (id ${id}), which ${holder} holds` };
    const at = payload.indexOf(0, 4) + 1;
    const place = at > 0 ? payload[at] : PLACE.GROUND;
    if (type === M.OBJECT_RELEASE) hold(id, null);
    else if (place === PLACE.SENDER_ACTOR) hold(id, client.name);
    else if (place === PLACE.PLAYER && payload.length >= at + 5) hold(id, nameOf(payload.readUInt32LE(at + 1)));
    else hold(id, null);
    return null;
  };

  // a Lua event (SCRIPT_EVENT): null, or why it isn't passed on
  const event = (client, name, text) => {
    if (name !== 'trade' || client.host) return null;
    const [action, to, amountText] = text.split('\t');
    if (action !== 'money') return null;
    const amount = Number(amountText);
    if (!Number.isInteger(amount) || amount <= 0) return `gave ${to} money "${amountText}"`;
    if (c.money_transfer_max && amount > c.money_transfer_max)
      return `gave ${to} ${amount} money, more than ${c.money_transfer_max} at once`;
    if (c.money_hour_max) {
      const t = now();
      const list = (given.get(client.name) ?? []).filter((g) => t - g.at < HOUR_MS);
      const sum = list.reduce((s, g) => s + g.amount, 0);
      if (sum + amount > c.money_hour_max) {
        given.set(client.name, list);
        return `gave ${to} ${amount} money, ${sum} already within the hour (at most ${c.money_hour_max})`;
      }
      list.push({ at: t, amount });
      given.set(client.name, list);
    }
    return null;
  };

  // a fact (FACT): null, or why it isn't kept. facts: what the server keeps. A world event is won by its host only,
  // and only while it runs; only who takes part in a running event is told
  const fact = (client, key, value, facts) => {
    if (client.host) return null;
    if (key.startsWith('event:') && value) {
      const next = eventState(value);
      if (next.state !== 'won') return null;
      const was = eventState(facts[key]);
      if (was.state !== 'running' || was.host !== client.name || next.host !== client.name || was.run !== next.run)
        return `said ${key.slice(6)} is won (${value}), the server has it as "${facts[key] ?? ''}"`;
      return null;
    }
    if (key.startsWith('eventpart:') && value) {
      const name = key.slice(10, key.lastIndexOf(':'));
      const was = eventState(facts[`event:${name}`]);
      if (was.state !== 'running' || was.run !== Number(value))
        return `said ${key.slice(key.lastIndexOf(':') + 1)} took part in ${name} (run ${value}), which isn't running`;
    }
    return null;
  };

  // a violation of clientId's: logged, kept; { kick, first }
  const violation = (clientId, client, why) => {
    const count = (counts.get(clientId) ?? 0) + 1;
    counts.set(clientId, count);
    const line = `[anticheat] [${clientId}] '${client.name}' ${why}: refused (${count} this session)`;
    log(line);
    if (file) {
      try {
        fs.appendFileSync(file, `${new Date(now()).toISOString()} ${line.slice(12)}\n`);
      } catch (e) {
        log(`[anticheat] ${file}: ${e.message}`);
      }
    }
    return { kick: c.kick_after > 0 && count >= c.kick_after, first: count === 1, count };
  };

  return {
    item,
    event,
    fact,
    violation,
    left: (clientId) => counts.delete(clientId),
    // the world went back to a save: who holds what is the save's now, the server doesn't know it
    forgetWorld: () => {
      holders.clear();
      refused.clear();
    },
    violations: (clientId) => counts.get(clientId) ?? 0,
    // for the games (SETTINGS): the money limits, so their own transfers stay within them (coop_trade.script) and a
    // player's money never goes for a transfer the server would refuse
    settingsText: () => `ac_money_max=${c.money_transfer_max}\nac_money_hour=${c.money_hour_max}`,
  };
}
