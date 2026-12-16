import net from 'node:net';
import crypto from 'node:crypto';
import zlib from 'node:zlib';
import { EventEmitter } from 'node:events';
import { M, REFUSED, ROLLBACK, LOAD, GROUP, GROUP_NOTE, GROUP_FLAG, PROTOCOL_VERSION, ID_BLOCK_MAX, NO_BLOCK, CHUNK_SIZE, MAX_SAVES_LISTED,
  EXIT_SAVE_NAME, AUTO_SAVE_NAME, TIME_FLAG, TIME_SET, TIME_TICK_MS, encode, createDecoder, readStringZ, readStringsZ, stringZ, u16, u32 } from './protocol.js';
import { openStorage, WORLD_FILES, safeFileName } from './storage.js';
import { splitSave } from './save_parts.js';
import { settingsText, FACTIONS } from './settings.js';
import { WORLD, RULES, FACTION_NAMES, setSetting, setFaction, saveLabel, yesNo, WORLD_EVENTS, worldEventOf, toEveryGame, eventActions } from './admin_commands.js';
import { createClock } from './clock.js';
import { createBuildCheck } from './builds.js';
import { createNews, NEWS_FACT, DEFAULT_NEWS_TYPES } from './news.js';
import { NET_DEFAULTS, createNetStats, countIn, createOutbox, createNpcReplication, parseNpcStates, splitActorState, withStrings,
  WORLD_ACTIONS, WORLD_HITS } from './replication.js';
import { openSymbols } from './symbols.js';
import { openCrashes } from './crashes.js';
import { createAnticheat } from './anticheat.js';
import path from 'node:path';

const PUBLIC_NEWS = 30; // the newest news in the public status

// hostSecret: the world's host (the headless game host.js starts) says it in its HELLO; null: no host is let in
// journalOverlapMs: how long before a save's upload began the journal keeps its changes (tests make it 0).
// autosaveMinutes: server.cfg's [host] (config.js), for the host. pauseWhenEmpty: the host's world may stand while
// no player is in it, as the rule offline_sim says (off: it stands). allowTests: a test server, whose admins have
// the test modes and cheats for themselves (server.cfg allow_tests). adminPassword: the admin page's,
// for the in-game admin window too (null: the one made up in data/admin.json). builds: { file, allowDev } for
// builds.js; none lets every build in. idleTimeoutMs: a connection nothing came from for that long is dead and is
// dropped (server.cfg idle_timeout; 0: never): a game that lost its way here without a word (its packets lost, its PC
// gone) would hold its place until the system gave up resending, a quarter of an hour. logMaxMb: the most a log or
// crash dump a game sends may be, unpacked (server.cfg log_max_mb; 0: none taken). symbolizer: llvm-symbolizer's
// path, for the crash dumps' files and lines (server.cfg symbolizer). anticheat: server.cfg [anticheat] (anticheat.js);
// off (the default) nothing is checked
export function startServer({ port = 7777, host = '0.0.0.0', dataDir = 'data', log = console.log, hostSecret = null,
  journalOverlapMs = 60000, autosaveMinutes = null, pauseWhenEmpty = false, adminPassword = null, builds = {},
  news: newsConfig = {}, adminLockMs = 5 * 60000, allowTests = false, language = 'rus', idleTimeoutMs = 0, logMaxMb = 32,
  symbolizer = 'llvm-symbolizer', net: netConfig = {}, anticheat: anticheatConfig = {} } = {}) {
  // how states go out (replication.js, server.cfg [net])
  const netCfg = { ...NET_DEFAULTS, ...netConfig };
  const netStats = createNetStats();
  const npcRepl = createNpcReplication(netCfg, netStats);
  const storage = openStorage(dataDir, log);
  // the crash dumps the games and launchers sent, read with the symbol store and grouped (crashes.js)
  const symbols = openSymbols(path.join(dataDir, 'symbols'), { symbolizer, log });
  const crashes = openCrashes(dataDir, symbols, { log });
  // the world's important news, for the launchers (news.js)
  const news = createNews({ load: () => storage.loadNews(), save: (list) => storage.saveNews(list),
    types: newsConfig.types ?? DEFAULT_NEWS_TYPES, keep: newsConfig.keep ?? 50 });
  const buildAllowed = createBuildCheck({ ...builds, log });
  const clock = createClock({ load: () => storage.loadClock(), save: (state) => storage.saveClock(state) });
  // id -> name: every player and the host so far, for the journal's ids; ids go on growing across runs
  const names = storage.clientNames();
  let nextId = Math.max(0, ...names.keys()) + 1;
  // null when off: then nothing below checks or keeps anything for it
  const anticheat = createAnticheat(anticheatConfig, { log, dataDir, nameOf: (id) => names.get(id) ?? null });
  log(anticheat ? 'anti-cheat on' : 'anti-cheat off');
  const clients = new Map(); // id -> { send, name, state, host, socket }
  // what happened, for the Telegram bot (coop.on): joined, left { name }; host_up, host_down; save_failed;
  // crash { name, title, count }: a game sent its crash dump
  const events = new EventEmitter();
  const traffic = { in: 0, out: 0, since: Date.now() }; // bytes through the game port, for the admins
  let hostId = null; // the world's host, connected
  const players = () => [...clients].filter(([, c]) => !c.host);
  // a game's crash dump came: read (llvm-symbolizer runs aside, the games don't wait), logged and told the admins
  const crashArrived = (name, file) => {
    crashes.arrived(name, safeFileName(file)).then((group) => {
      if (!group) return;
      log(`crash of '${name}': ${group.title} (${group.count} so far)`);
      events.emit('crash', { name, title: group.title, count: group.count });
    }).catch((e) => log(`crash of '${name}' ${file}: ${e.message}`));
  };
  // id block -> player name. Leases follow the name, so a player who reconnects
  // gets the same blocks back and keeps owning the objects created with them.
  const idLeases = storage.loadLeases();

  const leaseBlock = (name, freeCounts) => {
    let best = -1;
    for (let block = 0; block < freeCounts.length; block++) {
      if (idLeases.has(block) || freeCounts[block] === 0) continue;
      if (best === -1 || freeCounts[block] > freeCounts[best]) best = block;
    }
    if (best !== -1) {
      idLeases.set(best, name);
      storage.saveLeases(idLeases);
    }
    return best;
  };

  // an event from fromId (null: the server's own) to all the others; states held from fromId before it go
  const broadcast = (fromId, type, payload) => {
    for (const [id, c] of clients) if (id !== fromId) c.send(type, payload, fromId);
  };
  // where a player is, to the others: those on its level (and the host) every time, the rest once a
  // peer_other_level_ms, and at once when the player is on another level than they last heard. Its model, item and
  // faction (client.strings) only to those who have not had them (or not for peer_strings_ms)
  const relayPeerState = (id, client) => {
    const bare = peerState(id, client, false);
    let full = null;
    const now = Date.now();
    for (const [cid, c] of clients) {
      if (cid === id) continue;
      const near = c.host || (!!client.level && c.level === client.level);
      const last = c.peerSent.get(id);
      if (!near && last && last.level === client.level && now - last.at < netCfg.peer_other_level_ms) {
        netStats.skipped++;
        continue;
      }
      c.peerSent.set(id, { level: client.level, at: now });
      const had = c.peerStrings.get(id);
      if (!client.strings || (had && had.version === client.stringsVersion && now - had.at < netCfg.peer_strings_ms))
        c.out.state(`peer:${id}`, id, M.PEER_STATE, bare);
      else {
        const version = client.stringsVersion;
        c.out.state(`peer:${id}`, id, M.PEER_STATE, (full ??= peerState(id, client)),
          () => c.peerStrings.set(id, { version, at: Date.now() }));
      }
    }
  };
  // ACTOR_ACTION, COOP_HIT: what changes the world to everyone, what is only seen or felt on a level to the games on
  // the sender's level (everyone while the sender is on none)
  const relayAction = (id, client, type, payload) => {
    const relayed = Buffer.concat([u32(id), payload]);
    const world = (type === M.ACTOR_ACTION ? WORLD_ACTIONS : WORLD_HITS).has(payload[0]);
    for (const [cid, c] of clients) {
      if (cid === id) continue;
      if (!world && client.level && c.level !== client.level) {
        netStats.skipped++;
        continue;
      }
      c.send(type, relayed, id);
    }
  };
  // a player's states nobody is to get any more (it left the world): those held for the others go
  const forgetStates = (id) => {
    for (const c of clients.values()) {
      c.out.forget(id);
      c.peerStrings.delete(id); // its strings again with its next state: a game may have dropped the player
      c.peerSent.delete(id);
    }
  };
  // the facts about one player (coop_relations.script): "grudge:<squad>:<player>", "penalty:<player>:<faction>"
  const forgetPlayerFacts = (name) => {
    let gone = 0;
    for (const key of Object.keys(storage.facts())) {
      const grudge = /^grudge:\d+:(.*)$/s.exec(key);
      const penalty = key.startsWith('penalty:') && key.slice(8, key.lastIndexOf(':'));
      if ((grudge ? grudge[1] : penalty) !== name || !storage.setFact(key, '')) continue;
      broadcast(null, M.FACT, Buffer.concat([stringZ(key), stringZ('')]));
      gone++;
    }
    if (gone) log(`'${name}' has no character: ${gone} fact(s) about the old one dropped`);
  };
  const peerState = (id, c, strings = true) => Buffer.concat([u32(id), stringZ(c.name),
    strings ? withStrings(c.state, c.strings) : c.state]);
  // the sim master runs offline A-Life and world spawns for empty levels, and saves the world: the host once it
  // runs the world; else the longest-connected player in the world (ids only grow), or anyone while nobody is in it
  const masterId = () => {
    if (hostId !== null && clients.get(hostId).inWorld) return hostId;
    const all = players().map(([cid]) => cid);
    const inWorld = players().filter(([, c]) => c.inWorld).map(([cid]) => cid);
    return Math.min(...(inWorld.length ? inWorld : all.length ? all : clients.keys()));
  };
  // the world's settings for the games; the host also takes its autosave interval from them; tests=1 on a test
  // server (its cheats: fast travel to points not seen yet, coop_travel.script); language: the world's (server.cfg),
  // the host runs in it (coop_rules.script), so the news and the answers to the admins come in it
  const settingsPayload = () => stringZ(settingsText(storage.settings()) + `
language=${language}` +
    (autosaveMinutes === null ? '' : `
autosave_minutes=${autosaveMinutes}`) + (allowTests ? `
tests=1` : '') + (anticheat ? `
${anticheat.settingsText()}` : ''));
  // The host's world with no player in it: it lives on (the rule offline_sim: time, A-Life, surges, as the host's
  // game runs them), or stands while nobody is in it (time in the Zone runs many times faster). Only the host is
  // told, the players' games never run an empty world.
  let emptyPaused = false;
  let saveWhileEmpty = false; // the host goes on for a save asked while the world stood empty
  const updateEmptyPause = () => {
    const hostClient = hostId === null ? null : clients.get(hostId);
    const empty = pauseWhenEmpty && !storage.settings().rules.offline_sim && !!hostClient?.inWorld && !pausedBy &&
      !players().some(([, c]) => c.inWorld);
    if (empty !== emptyPaused) {
      emptyPaused = empty;
      log(empty ? 'nobody in the world: the host pauses it' : 'a player is in the world: the host lets it go on');
      hostClient?.send(M.PAUSED, Buffer.concat([Buffer.from([empty ? 1 : 0]), stringZ(empty ? 'server' : '')]));
    }
    updateClock(); // the clock stands with the world
  };
  const hostPayload = () => Buffer.concat([u32(hostId ?? 0), stringZ(hostId === null ? '' : clients.get(hostId).name)]);
  const announceHost = () => {
    const payload = hostPayload();
    for (const c of clients.values()) c.send(M.HOST, payload);
  };
  const announceRoles = () => {
    if (!clients.size) return;
    for (const c of clients.values()) c.send(M.ROLES, u32(masterId()));
  };

  // A level with players on it is run by the one who came to it first (its authority); when they go, by the
  // next to have come. level -> ids in the order they came.
  const levels = new Map();
  const levelsPayload = () => Buffer.concat([Buffer.from([levels.size]),
    ...[...levels].map(([level, ids]) => Buffer.concat([stringZ(level), u32(ids[0])]))]);
  // from: the player who moved (its states held for the others are older than this and go)
  const announceLevels = (from = null) => {
    const payload = levelsPayload();
    for (const c of clients.values()) c.send(M.LEVELS, payload, from);
  };
  // the player is on that level now (null: on none); true when a level's authority changed
  const moveToLevel = (id, client, level) => {
    if (client.level === level) return false;
    let changed = false;
    const queue = levels.get(client.level);
    if (queue) {
      const at = queue.indexOf(id);
      if (at !== -1) queue.splice(at, 1);
      if (!queue.length) {
        levels.delete(client.level);
        // nobody runs its NPCs now: what the games were sent of them goes too
        npcRepl.drop(client.level);
        for (const c of clients.values()) c.npcView?.delete(client.level);
      }
      if (at === 0) changed = true;
    }
    client.level = level;
    client.npcView = new Map(); // NPCs of another level: what it had goes with the level it left
    if (level) {
      if (!levels.has(level)) {
        levels.set(level, []);
        changed = true;
      }
      levels.get(level).push(id);
    }
    return changed;
  };

  // Groups of players, by character name, leader first; kept between runs like the characters.
  // An invite lasts a minute and makes a group of two when the inviter has none. The leader may make the group
  // share its story ({ members, story }).
  const INVITE_MS = 60000;
  const PDA_INVITE_MS = 30 * 60000; // one sent from the PDA waits there to be answered
  const groups = storage.loadGroups();
  const invites = new Map(); // `${inviter id}:${invited id}` -> when it runs out
  const groupOf = (name) => groups.find((g) => g.members.includes(name));
  const groupsPayload = () => Buffer.concat([Buffer.from([groups.length]),
    ...groups.map((g) => Buffer.concat([Buffer.from([g.members.length]), ...g.members.map(stringZ),
      Buffer.from([g.story ? GROUP_FLAG.STORY : 0])]))]);
  const announceGroups = () => {
    storage.saveGroups(groups);
    const payload = groupsPayload();
    for (const c of clients.values()) c.send(M.GROUPS, payload);
  };
  const leaveGroup = (name) => {
    const g = groupOf(name);
    if (!g) return;
    g.members.splice(g.members.indexOf(name), 1);
    if (g.members.length < 2) groups.splice(groups.indexOf(g), 1);
  };
  const groupNote = (c, note, name) => c.send(M.GROUP_NOTE, Buffer.concat([Buffer.from([note]), stringZ(name)]));
  const onGroup = (id, client, payload) => {
    const max = storage.settings().rules.group_max;
    const action = payload[0];
    if (action === GROUP.INVITE || action === GROUP.ACCEPT || action === GROUP.DECLINE) {
      const otherId = payload.readUInt32LE(1);
      const other = clients.get(otherId);
      if (!other || other.host) return;
      if (action === GROUP.INVITE) {
        const g = groupOf(client.name);
        if (g?.members.includes(other.name)) return groupNote(client, GROUP_NOTE.ALREADY, other.name);
        if (g && g.members.length >= max) return groupNote(client, GROUP_NOTE.FULL, other.name);
        const viaPda = payload[5] === 1;
        invites.set(`${id}:${otherId}`, Date.now() + (viaPda ? PDA_INVITE_MS : INVITE_MS));
        other.send(M.GROUP_INVITE, Buffer.concat([u32(id), stringZ(client.name), Buffer.from([viaPda ? 1 : 0])]));
        log(`[${id}] '${client.name}' invited '${other.name}' to a group`);
        return;
      }
      const key = `${otherId}:${id}`;
      const valid = (invites.get(key) ?? 0) > Date.now();
      invites.delete(key);
      if (action === GROUP.DECLINE) return groupNote(other, GROUP_NOTE.DECLINED, client.name);
      if (!valid) return groupNote(client, GROUP_NOTE.EXPIRED, other.name);
      const g = groupOf(other.name);
      if (g?.members.includes(client.name)) return;
      if (g && g.members.length >= max) return groupNote(client, GROUP_NOTE.FULL, other.name);
      leaveGroup(client.name);
      if (g) g.members.push(client.name);
      else groups.push({ members: [other.name, client.name], story: false });
      log(`[${id}] '${client.name}' joined the group of '${other.name}'`);
    } else if (action === GROUP.LEAVE) {
      if (!groupOf(client.name)) return;
      leaveGroup(client.name);
      log(`[${id}] '${client.name}' left their group`);
    } else if (action === GROUP.KICK) {
      const name = readStringZ(payload, 1);
      const g = groupOf(client.name);
      if (!g || g.members[0] !== client.name || name === client.name || !g.members.includes(name)) return;
      leaveGroup(name);
      log(`[${id}] '${client.name}' put '${name}' out of the group`);
    } else if (action === GROUP.STORY) {
      const g = groupOf(client.name);
      if (!g || g.members[0] !== client.name) return;
      g.story = payload[1] === 1;
      log(`[${id}] '${client.name}' turned the group's common story ${g.story ? 'on' : 'off'}`);
    } else return;
    announceGroups();
  };

  // two new games on an empty server would be two worlds: the first player to claim it makes it, until
  // the upload or until they leave
  let creatorId = null;
  const worldInfo = () => {
    const info = storage.worldInfo();
    const creator = creatorId === null ? '' : clients.get(creatorId).name;
    return Buffer.concat([Buffer.from([info ? 1 : 0]), stringZ(info?.owner ?? ''), u32(info?.revision ?? 0), stringZ(creator)]);
  };
  const announceWorld = () => {
    const info = worldInfo();
    for (const c of clients.values()) c.send(M.WORLD_INFO, info);
  };
  // The journal: the world changes since the world's last save, as relayed. A player coming in gets the save and
  // then these, and replays them while it loads: nobody saves for them. A game that says with its upload how much
  // of this connection's messages its save has (bytes handled and sent, coop_save.cpp) gets exactly those dropped;
  // from an older game, or for changes from before its connection, a new save keeps those that came within
  // journalOverlapMs before its upload began (the game made the save a little earlier, and may not have applied
  // the latest yet). Replaying a change the save has doesn't break it, but each one logs "no such ..." (a death of
  // a body already released): 145 of them after an exit save.
  // Lua events that change the world (coop_sync.script, coop_events.script); the others are for the players there
  // the admin window's script events (coop_admin_do.script): the server's to a game, a game's report to the server
  const ADMIN_EVENT = 'coop_admin';
  const ADMIN_INFO = 'coop_admin_info';
  const EVENTS_INFO = 'coop_admin_events'; // the world's game on its events (coop_world_events.script)
  const JOURNAL_EVENTS = new Set(['loot_created', 'loot_kept', 'mutant_loot', 'stash_revealed', 'stash_opened', 'logic_assign']);
  // facts two games may change at the same moment (a door two players use at once, coop_physics.script): the sender
  // is told the server's word too, so the last change the server took is the one every game ends with
  const ECHOED_FACTS = ['door:'];
  // Two players taking one thing at once (an item on the ground both picked up before hearing of the other): each
  // game moved it into the other's shadow when the other's take came, and nobody had it. The first take the server
  // hears is the world's; a second one this soon, of a thing the first one holds, isn't passed on (the second game has
  // the first one's take, which moves the thing out of its hands)
  const PLACE_SENDER_ACTOR = 2; // M_ITEM_PARENT's place: the sender's actor took it (coop_world.cpp EPlace)
  const TAKE_RACE_MS = 10000;
  const takes = new Map(); // item id -> { by: client id, at }: its last take, until it moves again
  let journal = storage.journal(); // { time, message: u16 type, then the payload as relayed }, on disk too
  // from, inAt: the sender and how many bytes it had sent this connection with it; outAt: client id -> how many
  // bytes that client's connection had been sent with it (relayed right after record). In memory only.
  const record = (type, payload, from = null, inAt = null) => {
    if (!storage.worldInfo()) return;
    const entry = { time: Date.now(), message: Buffer.concat([u16(type), payload]), from, inAt, outAt: new Map() };
    const frame = 6 + payload.length;
    for (const [cid, c] of clients) if (cid !== from) entry.outAt.set(cid, (c.out.written() + frame) >>> 0);
    journal.push(entry);
    storage.appendJournal(entry);
  };
  // byte counts wrap at 32 bits as the game's do
  const upTo = (at, mark) => ((mark - at) >>> 0) < 0x80000000;
  const inSave = (entry, uploader, marks, since) => {
    if (marks && entry.from === uploader && entry.inAt != null) return upTo(entry.inAt, marks.sent);
    if (marks && entry.outAt?.has(uploader)) return upTo(entry.outAt.get(uploader), marks.handled);
    return entry.time < since;
  };
  const setJournal = (entries) => {
    journal = entries;
    storage.saveJournal(entries);
  };
  const namesPayload = () => Buffer.concat([u16(names.size),
    ...[...names].map(([cid, n]) => Buffer.concat([u32(cid), stringZ(n)]))]);

  // the player's own progress goes with it, before WORLD_DONE: the game puts it on its actor while loading
  const sendWorld = (send, name) => {
    const info = storage.worldInfo();
    storage.readWorld().forEach((data, file) => {
      for (let offset = 0; offset < data.length; offset += CHUNK_SIZE)
        send(M.WORLD_CHUNK, Buffer.concat([Buffer.from([file]), u32(offset), data.subarray(offset, offset + CHUNK_SIZE)]));
    });
    for (const [key, value] of Object.entries(storage.facts())) send(M.FACT, Buffer.concat([stringZ(key), stringZ(value)]));
    send(M.NAMES, namesPayload());
    for (const entry of journal) send(M.JOURNAL, entry.message);
    // the things of a save the character was put back to: given once
    const things = storage.things(name);
    if (things) {
      for (let at = 0; at < things.length; at += CHUNK_SIZE)
        send(M.SNAPSHOT_THINGS, Buffer.concat([u32(things.length), u32(at), things.subarray(at, at + CHUNK_SIZE)]));
      storage.setThings(name, null);
    }
    const progress = storage.progress(name) ?? Buffer.alloc(0);
    let offset = 0;
    do {
      send(M.PROGRESS, Buffer.concat([u32(progress.length), u32(offset), progress.subarray(offset, offset + CHUNK_SIZE)]));
      offset += CHUNK_SIZE;
    } while (offset < progress.length);
    send(M.WORLD_DONE, Buffer.concat([stringZ(info.owner), u32(info.revision)]));
  };

  // Saves (storage.js): the master's game saves the world when asked and uploads it with the reason
  // Everyone in the world sends their own progress with it, kept with the save (storage.writeWorld).
  const requestSave = (reason, who, name = '') => {
    const master = clients.get(masterId());
    if (!master?.inWorld) return false;
    // the host stands while the world is empty: it goes on for the save, then stands again (WORLD_DONE)
    if (emptyPaused && master.host) {
      emptyPaused = false;
      saveWhileEmpty = true;
      master.send(M.PAUSED, Buffer.concat([Buffer.from([0]), stringZ('')]));
    }
    for (const c of clients.values()) if (c.inWorld) c.send(M.PROGRESS_REQUEST);
    master.send(M.SAVE_NOW, Buffer.concat([stringZ(name), stringZ(reason), stringZ(who)]));
    return true;
  };
  // A character's saves: the game's snapshots (SNAPSHOT), asked of everyone saved together. snapshots: save id ->
  // { meta, waiting: names }; each game's snapshot is kept as it comes, the save is listed once all are in.
  const SNAPSHOT_WAIT_MS = 60000;
  const snapshots = new Map();
  const savesPayload = (name) => {
    const list = storage.characterSaves(name).slice(0, MAX_SAVES_LISTED);
    return Buffer.concat([u16(list.length), ...list.map((m) => Buffer.concat([u32(m.id), u32(Math.floor(m.time / 1000)),
      stringZ(m.name), stringZ(m.exit ? 'exit' : m.auto ? 'auto' : m.group ? 'group' : m.name ? 'named' : 'quick'),
      stringZ(m.by), u32(0)]))]);
  };
  // a snapshot: u32 size, the record; u32 size, the progress; the things
  const splitSnapshot = (data) => {
    const recordEnd = 4 + data.readUInt32LE(0);
    const progressEnd = recordEnd + 4 + data.readUInt32LE(recordEnd);
    return { record: data.subarray(4, recordEnd), progress: data.subarray(recordEnd + 4, progressEnd),
      things: data.subarray(progressEnd) };
  };
  // the character as the save has it: record, progress, and its things for its next download; a game running the
  // world loads it again
  // What the character took since the save (TAKEN) comes after the things: those things go back where they were
  // taken from (coop_world.cpp restore_things).
  const putBack = (name, snapshot, since) => {
    const { record, progress, things } = splitSnapshot(snapshot);
    storage.saveCharacter(name, Buffer.from(record));
    if (progress.length) storage.saveProgress(name, Buffer.from(progress));
    const taken = storage.taken(name).filter((e) => e.time >= since); // in the save too: the save says
    storage.setThings(name, Buffer.concat([things.length ? things : u16(0), u16(taken.length),
      ...taken.map((e) => Buffer.concat([u16(e.message.length), e.message]))]));
    const found = players().find(([, c]) => c.name === name);
    if (!found) return;
    found[1].send(M.CHARACTER, record); // a game in the menu loads the world with it
    if (!found[1].inWorld) return;
    found[1].send(M.WORLD_RELOAD);
    found[1].send(M.WORLD_INFO, worldInfo());
  };

  // A player who leaves the world (to the menu, quitting, a lost connection) gets an exit save: their record and
  // progress as the server has them, and the things the host's world has in their shadow (EXIT_THINGS_REQUEST;
  // none without a host). One per character, made anew each time; next time in they choose (SAVE_CHOICE).
  const EXIT_THINGS_WAIT_MS = 15000;
  const exits = new Map(); // save id -> { name, record, progress, data, got, timer }
  const writeExitSave = (saveId, things) => {
    const pending = exits.get(saveId);
    if (!pending) return;
    exits.delete(saveId);
    clearTimeout(pending.timer);
    const { name, record, progress } = pending;
    const meta = { id: saveId, time: Date.now(), name: EXIT_SAVE_NAME, by: name, group: null, exit: true };
    for (const old of storage.characterSaves(name)) if (old.exit) storage.deleteCharacterSave(name, old.id);
    storage.saveCharacterSave(name, meta, Buffer.concat([u32(record.length), record, u32(progress.length), progress,
      things ?? u16(0)]));
    log(`'${name}' left: exit save ${saveId}${things ? '' : ' (no things from the host)'}`);
  };
  const makeExitSave = (name) => {
    const record = storage.character(name);
    if (!record) return;
    const saveId = storage.nextCharacterSaveId();
    exits.set(saveId, { name, record, progress: storage.progress(name) ?? Buffer.alloc(0), data: null, got: 0,
      timer: setTimeout(() => writeExitSave(saveId, null), EXIT_THINGS_WAIT_MS).unref() });
    const hostClient = hostId === null ? null : clients.get(hostId);
    if (hostClient?.inWorld) hostClient.send(M.EXIT_THINGS_REQUEST, Buffer.concat([u32(saveId), stringZ(name)]));
    else writeExitSave(saveId, null);
  };
  // The sim master keeps bodies and boxes with good things near where a player left or saved from the game's
  // cleanup for a while (coop_cleanup.script): a script event from the server, "level\tx\ty\tz\tname"
  const protectNear = (c) => {
    if (!c.state) return;
    const level = readStringZ(c.state, 0);
    const at = c.state.indexOf(0) + 1;
    const [x, y, z] = [0, 4, 8].map((o) => c.state.readFloatLE(at + o));
    const master = clients.get(masterId());
    if (!master?.inWorld || master === c) return;
    master.send(M.SCRIPT_EVENT, Buffer.concat([u32(0), stringZ('coop_protect'),
      stringZ([level, x.toFixed(2), y.toFixed(2), z.toFixed(2), c.name].join('\t'))]));
  };
  // what's left of a player in the world as they go out of it
  const leaving = (c) => {
    protectNear(c);
    makeExitSave(c.name);
  };

  // Votes: everyone in the world agrees (the one who asks does), within VOTE_MS; those in the menu don't run
  // it and have no say. A vote takes the world back to a save, or pauses it, or lets it go on again.
  const VOTE_MS = 30000;
  let vote = null; // { kind: 'rollback' | 'pause' | 'resume', revision, proposer, proposerId, waiting: Set of ids, timer }
  let pausedBy = ''; // who asked for the pause the world is in, '' while it goes on
  const pausedPayload = () => Buffer.concat([Buffer.from([pausedBy ? 1 : 0]), stringZ(pausedBy)]);
  const setPaused = (by) => {
    pausedBy = by;
    log(by ? `world paused ('${by}' asked)` : 'world goes on');
    const payload = pausedPayload();
    for (const c of clients.values()) c.send(M.PAUSED, payload);
    emptyPaused = false; // the host was told with the others
    updateEmptyPause();
  };

  // The world's clock (clock.js): every game in the world runs its game time. It runs while someone is in the
  // world and the world isn't paused, and stands still otherwise.
  const timePayload = () => {
    const p = Buffer.alloc(25);
    p.writeBigUInt64LE(BigInt(clock.now()), 0);
    p.writeFloatLE(clock.factor(), 8);
    p[12] = (clock.running() ? TIME_FLAG.RUNNING : 0) | (clock.isSet() ? TIME_FLAG.SET : 0);
    p.writeUInt32LE(clock.epoch(), 13);
    p.writeBigUInt64LE(BigInt(Date.now()), 17); // real time (UTC ms): the Zone's events' clock, the same in every game
    return p;
  };
  const announceTime = () => {
    const payload = timePayload();
    for (const c of clients.values()) c.send(M.TIME, payload);
  };
  const updateClock = () => {
    if (!clock.setRunning([...clients.values()].some((c) => c.inWorld) && !pausedBy && !emptyPaused)) return;
    if (clock.isSet()) log(`clock ${clock.running() ? 'runs' : 'stands'} at ${clock.now()}`);
    announceTime();
  };
  const onTimeSet = (id, client, payload) => {
    const kind = payload[0];
    if (kind === TIME_SET.INIT && payload.length >= 13) {
      const game = Number(payload.readBigUInt64LE(1));
      if (!client.inWorld || !clock.init(game, payload.readFloatLE(9))) return sendTo(id, M.TIME, timePayload());
      log(`[${id}] '${client.name}' set the clock: ${game}, x${clock.factor()}`);
    } else if (kind === TIME_SET.JUMP && payload.length >= 5) {
      const ms = payload.readUInt32LE(1);
      if (!client.inWorld || !clock.jump(ms)) return;
      log(`[${id}] '${client.name}' moved the clock ${Math.round(ms / 60000)} game min on`);
    } else if (kind === TIME_SET.FACTOR && payload.length >= 5) {
      const factor = payload.readFloatLE(1);
      if (id !== masterId() || !clock.setFactor(factor)) return;
      log(`[${id}] '${client.name}' set the time factor x${factor}`);
    } else return;
    announceTime();
  };
  const sendTo = (id, type, payload) => clients.get(id)?.send(type, payload);
  const tick = setInterval(() => {
    if (!clock.isSet()) return;
    clock.persist();
    announceTime();
  }, TIME_TICK_MS).unref();
  // every connection, said HELLO or not: { id, heard, drop }, for the idle check
  const links = new Set();
  const idleCheck = idleTimeoutMs > 0 && setInterval(() => {
    const now = Date.now();
    for (const link of links) {
      if (now - link.heard < idleTimeoutMs) continue;
      const c = clients.get(link.id);
      log(`[${link.id}] ${c ? `'${c.name}'` : 'a connection that never said hello'}: nothing from it for `
        + `${Math.round((now - link.heard) / 1000)} s, ${link.pending()} bytes not taken: dropped as dead`);
      link.drop();
    }
  }, Math.max(20, Math.min(5000, idleTimeoutMs / 4))).unref();
  const rollback = (revision, how) => {
    const now = storage.rollback(revision);
    if (!now) return 0;
    setJournal([]); // the changes since were made to the world as it was
    anticheat?.forgetWorld();
    log(`world taken back to revision ${revision} (${how}): revision ${now}`);
    // the clock goes back with it, to the time that save was made
    const back = storage.saves().at(-1).clock;
    if (back && clock.set(back)) {
      log(`clock taken back to ${back}`);
      announceTime();
    }
    // each game puts its character where that save had it
    for (const c of clients.values()) {
      const record = storage.character(c.name);
      if (record) c.send(M.CHARACTER, record);
      c.send(M.WORLD_RELOAD);
    }
    announceWorld();
    return now;
  };
  const endVote = (result, who = '') => {
    const { kind, proposer, timer } = vote;
    clearTimeout(timer);
    vote = null;
    const accepted = result === ROLLBACK.ACCEPTED;
    if (accepted) setPaused(kind === 'pause' ? proposer : '');
    const payload = Buffer.concat([Buffer.from([result]), stringZ(who), Buffer.from([kind === 'pause' ? 1 : 0])]);
    for (const c of clients.values()) c.send(M.PAUSE_RESULT, payload);
  };
  // asks the others in the world (msg with ask to all), or decides at once when there are none
  const startVote = (kind, id, client, extra, msg, ask) => {
    vote = { kind, ...extra, proposer: client.name, proposerId: id,
      waiting: new Set(players().filter(([cid, c]) => cid !== id && c.inWorld).map(([cid]) => cid)) };
    if (!vote.waiting.size) return endVote(ROLLBACK.ACCEPTED);
    vote.timer = setTimeout(() => endVote(ROLLBACK.TIMEOUT,
      [...vote.waiting].map((cid) => clients.get(cid)?.name).filter(Boolean).join(', ')), VOTE_MS).unref();
    for (const c of clients.values()) c.send(msg, ask);
  };

  // The in-game admin window: a connection that gave the admin password may do what the admin page does.
  // ADMIN_TRIES wrong passwords from one address close the window's login there for adminLockMs (a reconnect
  // doesn't lift it). The window keeps a token, not the password: the password's HMAC with this server's salt, so
  // it stops working once the password changes, and the password (the admin page's too) is never on the disk.
  const ADMIN_TRIES = 5;
  const adminLocks = new Map(); // address -> { tries, until }
  const adminPasswordNow = () => adminPassword || storage.adminPassword().password;
  const adminToken = () => 'token:' + crypto.createHmac('sha256', adminPasswordNow()).update(`coop-admin:${storage.adminSalt()}`).digest('hex');
  const sameText = (a, b) => {
    const [x, y] = [Buffer.from(a), Buffer.from(b)];
    return x.length === y.length && crypto.timingSafeEqual(x, y);
  };
  // the password or the token: 'ok'; a wrong one: 'wrong', or 'locked' with the seconds left
  const adminCheck = (address, secret) => {
    const now = Date.now();
    let lock = adminLocks.get(address);
    if (lock?.until && lock.until <= now) {
      adminLocks.delete(address); // served its time: tries from nothing again
      lock = null;
    }
    if (lock?.until) return { result: 'locked', seconds: Math.ceil((lock.until - now) / 1000) };
    if (sameText(secret, adminPasswordNow()) || sameText(secret, adminToken())) {
      adminLocks.delete(address);
      return { result: 'ok' };
    }
    lock ??= { tries: 0, until: 0 };
    lock.tries++;
    if (lock.tries >= ADMIN_TRIES) lock.until = now + adminLockMs;
    adminLocks.set(address, lock);
    return lock.until ? { result: 'locked', seconds: Math.ceil(adminLockMs / 1000) } : { result: 'wrong', left: ADMIN_TRIES - lock.tries };
  };
  const minutes = (seconds) => (seconds < 60 ? `${seconds} с` : `${Math.ceil(seconds / 60)} мин`);
  // the window's login, as the first line of ADMIN_STATE: auth ok <token> | auth wrong 0 <text> | auth locked
  // <seconds> <text> | auth need 0 <text>
  const authLine = (check) => {
    if (check.result === 'ok') return ['auth', 'ok', adminToken()].join('\t');
    if (check.result === 'locked')
      return ['auth', 'locked', check.seconds, `Слишком много неверных паролей: вход в админку закрыт на ${minutes(check.seconds)}.`].join('\t');
    if (check.result === 'need') return ['auth', 'need', 0, 'Сначала пароль админки.'].join('\t');
    return ['auth', 'wrong', 0, `Неверный пароль админки. Попыток до блокировки: ${check.left}.`].join('\t');
  };
  // a player's place, as their last ACTOR_STATE has it: { level, x, y, z } or null
  const placeOf = (c) => {
    if (!c?.state) return null;
    const at = c.state.indexOf(0) + 1;
    if (at <= 0 || c.state.length < at + 12) return null;
    return { level: readStringZ(c.state, 0), x: c.state.readFloatLE(at), y: c.state.readFloatLE(at + 4), z: c.state.readFloatLE(at + 8) };
  };
  // what the admin window asks of a player's game: a script event from no player (coop_admin_do.script)
  const adminEvent = (c, ...fields) =>
    c.send(M.SCRIPT_EVENT, Buffer.concat([u32(0), stringZ(ADMIN_EVENT), stringZ(fields.join('\t'))]));
  // the players' games report their state for the window (health, rank...) when asked, at most this often
  const REPORT_MS = 4000;
  let reportAsked = 0;
  const askReports = () => {
    if (Date.now() - reportAsked < REPORT_MS) return;
    reportAsked = Date.now();
    for (const [, c] of players()) if (c.inWorld) adminEvent(c, 'report', 'server');
    const master = clients.get(masterId());
    if (master?.inWorld) adminEvent(master, 'events_report', 'server');
  };
  // The world's events (admin_commands.js WORLD_EVENTS): the sim master's game reports where they are (EVENTS_INFO,
  // "key=value" fields: surge, surge_in, psi, psi_in, cool, cool_left, cool_next, bar_next, bar_rule, barman,
  // weather, factor; result: what it just did, for the journal). Only the game running the world is heard.
  let worldEvents = null; // { time, from, values }
  let eventResult = null; // { time, text }
  const onEventsReport = (id, client, text) => {
    const values = {};
    for (const field of text.split('\t')) {
      const at = field.indexOf('=');
      if (at > 0) values[field.slice(0, at)] = field.slice(at + 1);
    }
    const from = client.host ? 'хост' : client.name;
    const { result } = values;
    delete values.result;
    worldEvents = { time: Date.now(), from, values };
    if (result) {
      eventResult = { time: Date.now(), text: result };
      log(`[${id}] '${client.name}' on the world's events: ${result}`);
      journalAdmin(from, result);
    }
  };
  // an event started or stopped by an admin (who): the answer for them; level: where a Zone's event starts
  const worldEvent = (name, action, who, level = '') => {
    const e = worldEventOf(name);
    if (!e) return `Нет такого события: ${name || '?'}. Есть: ${WORLD_EVENTS.map((x) => x.id).join(', ')}.`;
    const actions = eventActions(e);
    if (!actions.includes(action)) {
      if (action === 'stop') return `${e.title}: остановить нельзя, это разовое событие.`;
      return `Как: event ${name} ${actions.join('|')}${e.zone ? ' [локация]' : ''}.`;
    }
    const master = clients.get(masterId());
    if (!master?.inWorld) return 'Мир сейчас никто не держит (ни хоста, ни игроков в мире): запускать некому.';
    const to = toEveryGame(name, action) ? [...clients.values()].filter((c) => c.inWorld) : [master];
    const where = e.zone && action === 'start' && /^\w+$/.test(level) ? [level] : [];
    for (const c of to) adminEvent(c, 'event', name, action, ...where, who);
    const done = { start: 'запуск', stop: 'остановка', outcome: 'исход' }[action];
    return `${e.title}: ${done}${where.length ? ` (${level})` : ''} - отправлено ${master.host ? 'хосту' : `мастеру симуляции (${master.name})`}.`
      + (emptyPaused ? ' Мир без игроков сейчас стоит (offline_sim выключено): пойдёт, когда кто-то войдёт.' : '');
  };
  const SAVES_PAGE = 10;
  const adminStatePayload = (client) => {
    const st = server.coop.status();
    const s = storage.settings();
    const h = st.host;
    const lines = [['host', !h ? 'нет: мир держит игра игрока' : [h.running === false ? 'не работает' : 'работает',
      h.master ? 'держит мир' : h.connected ? 'загружает мир' : 'не подключён', h.gave_up ? 'упал 3 раза, ждёт перезапуска' : '']
      .filter(Boolean).join(', '), h?.uptime ?? '', h ? 1 : 0]];
    // the server: a test server; the pause and who asked for it; the world's clock; the time here (unix s)
    lines.push(['server', allowTests ? 1 : 0, st.paused ?? '', st.clock?.game ?? '', st.clock?.factor ?? '',
      st.clock?.running ? 1 : 0, Math.floor(Date.now() / 1000), emptyPaused ? 1 : 0]);
    if (st.world) lines.push(['world', st.world.revision, st.world.owner, Math.floor((st.saves[0]?.time ?? 0) / 1000)]);
    for (const p of st.online) {
      const c = clients.get(p.id);
      const at = placeOf(c);
      const g = groupOf(p.name);
      const i = c?.info ?? {};
      lines.push(['player', p.name, p.level ?? '', p.ping ?? '', p.authority ? 1 : 0, p.master ? 1 : 0,
        Math.floor((c?.since ?? 0) / 1000), g ? g.members[0] : '', g ? g.members.length : 0, i.health ?? '', i.rank ?? '',
        i.god ?? '', i.money ?? '', at ? at.x.toFixed(1) : '', at ? at.y.toFixed(1) : '', at ? at.z.toFixed(1) : '']);
    }
    for (const [group, list] of [['world', WORLD], ['rules', RULES]])
      for (const [key, title, min, max, choices] of list) {
        lines.push(['setting', group, key, Number(s[group][key]), min ?? '', max ?? '', title, choices ? choices.join('|') : '']);
      }
    for (const f of FACTIONS) lines.push(['faction', f, s.factions.includes(f) ? 1 : 0, FACTION_NAMES[f] ?? f]);
    const offset = Math.max(0, Math.min(client?.adminSaves ?? 0, Math.max(0, st.saves.length - 1)));
    lines.push(['saves', st.saves.length, offset]);
    for (const m of st.saves.slice(offset, offset + SAVES_PAGE)) lines.push(['save', m.revision, Math.floor(m.time / 1000), saveLabel(m)]);
    for (const n of news.list().slice(-5)) lines.push(['news', Math.floor(n.time / 1000), n.text.replace(/\s+/g, ' ').slice(0, 160)]);
    for (const e of adminJournal.slice(-8)) lines.push(['journal', Math.floor(e.time / 1000), e.who, e.text.replace(/\s+/g, ' ').slice(0, 160)]);
    // the world's events: how old the report is and whose, its values, the last thing done
    if (worldEvents) {
      lines.push(['events', Math.floor((Date.now() - worldEvents.time) / 1000), worldEvents.from]);
      for (const [key, value] of Object.entries(worldEvents.values)) lines.push(['ev', key, value.replace(/\s+/g, ' ')]);
    }
    if (eventResult) lines.push(['event_result', Math.floor(eventResult.time / 1000), eventResult.text.replace(/\s+/g, ' ').slice(0, 160)]);
    return stringZ([authLine({ result: 'ok' }), ...lines.map((l) => l.join('\t'))].join('\n'));
  };
  // what the admins did, from the window: the server's log and data/admin_log.jsonl (the newest kept in memory)
  const adminJournal = storage.adminLog().slice(-50);
  const journalAdmin = (who, text) => {
    const entry = { time: Date.now(), who, text };
    adminJournal.push(entry);
    if (adminJournal.length > 50) adminJournal.shift();
    storage.appendAdminLog(entry);
  };
  // a player online by name, in the world (their game takes script events in a level only)
  const inWorldPlayer = (name) => players().find(([, c]) => c.name === name && c.inWorld)?.[1] ?? null;
  // a command on a player (or the admin themselves, test servers only): the target's game does it
  const PLAYER_COMMANDS = new Set(['give', 'money', 'god', 'heal', 'goto', 'bring', 'logs']);
  const playerCommand = (cmd, name, a, b, client) => {
    const target = inWorldPlayer(name);
    if (!target) return `${name || '?'}: нет в мире (в меню или не на сервере).`;
    if (target === client && cmd !== 'logs' && !allowTests) return 'Читы для себя - только на тестовом сервере (allow_tests в server.cfg).';
    switch (cmd) {
      case 'give': {
        const count = Number(b || 1);
        if (!/^[\w.-]+$/.test(a) || !Number.isInteger(count) || count < 1 || count > 100) return 'Как: give <игрок> <секция> <1..100>.';
        adminEvent(target, 'give', a, count, client.name);
        return `${name}: выдаётся ${a} x ${count}.`;
      }
      case 'money': {
        const amount = Number(a);
        if (!Number.isInteger(amount) || !amount || Math.abs(amount) > 10000000) return 'Сумма: целое, не 0, до 10 000 000 (минус - забрать).';
        adminEvent(target, 'money', amount, client.name);
        return `${name}: ${amount > 0 ? 'выдано' : 'забрано'} ${Math.abs(amount)} RU.`;
      }
      case 'god': {
        const on = ['1', 'on', 'да'].includes(a);
        adminEvent(target, 'god', on ? 1 : 0, client.name);
        target.info = { ...target.info, god: on ? 1 : 0 };
        return `${name}: бессмертие ${on ? 'включено' : 'выключено'}.`;
      }
      case 'heal':
        adminEvent(target, 'heal', client.name);
        return `${name}: вылечен.`;
      case 'logs':
        adminEvent(target, 'logs', client.name);
        return `${name}: логи отправляются на сервер.`;
      case 'goto':
      case 'bring': {
        // goto: the admin to the player; bring: the player to the admin
        const [who, to] = cmd === 'goto' ? [client, target] : [target, client];
        if (who === to) return 'Это вы сами.';
        if (!client.inWorld) return 'Сначала войдите в мир.';
        const at = placeOf(to);
        if (!at) return `${to.name}: место ещё неизвестно.`;
        const sameLevel = placeOf(who)?.level === at.level;
        if (!sameLevel && !(to.info?.lvid >= 0 && to.info?.gvid >= 0)) return `${to.name}: на другом уровне, его точка ещё неизвестна - повторите через 5 с.`;
        adminEvent(who, 'teleport', at.level, at.x.toFixed(2), at.y.toFixed(2), at.z.toFixed(2), sameLevel ? '' : to.info.lvid,
          sameLevel ? '' : to.info.gvid, client.name);
        return cmd === 'goto' ? `Телепорт к ${name}.` : `${name} - телепорт к вам.`;
      }
    }
    return '';
  };
  // the test modes' actions (coop_admin_tests.script): a test server's, done by the admin's own game
  const TEST_ACTION = /^[a-z_0-9]+$/;
  // '' for state: nothing to say
  const adminCommand = ([cmd, a = '', b = '', c = ''], id, client) => {
    switch (cmd) {
      case 'state':
        askReports();
        return '';
      case 'saves':
        client.adminSaves = Math.max(0, Number(a) || 0);
        return '';
      case 'set':
        return setSetting(server.coop, a, b);
      case 'faction':
        return setFaction(server.coop, a, b) ?? `${FACTION_NAMES[a] ?? a}: ${yesNo(storage.settings().factions.includes(a))}`;
      case 'save':
        return server.coop.saveWorld() ? 'Мир сохраняется.' : 'Сохранить сейчас некому: мир никто не держит.';
      case 'restart_host':
        return server.coop.restartHost() ? 'Хост перезапускается.' : 'Хоста нет: в server.cfg не указана папка игры.';
      case 'kick':
        return server.coop.kick(a) ? `Отключён: ${a}` : `Нет такого игрока онлайн: ${a}`;
      case 'rollback':
        if (Number(a) === storage.worldInfo()?.revision) return `№${a} - это мир сейчас: откатывать не к чему.`;
        return server.coop.rollback(Number(a)) ? `Мир возвращён к №${a}.` : `Нет сохранения №${a}.`;
      case 'resume':
        return server.coop.resume() ? 'Пауза снята.' : 'Мир и так не на паузе.';
      case 'say': {
        const text = [a, b, c].filter(Boolean).join(' ').trim().slice(0, 200);
        if (!text) return 'Пустое сообщение.';
        const to = players().filter(([, p]) => p.inWorld);
        for (const [, p] of to) adminEvent(p, 'say', text, client.name);
        return to.length ? `Отправлено ${to.length} игрок(ам).` : 'В мире никого: сообщение некому показать.';
      }
      case 'event':
        return worldEvent(a, b, client.name, c ?? '');
      case 'test':
        if (!allowTests) return 'Тест-режимы - только на тестовом сервере (allow_tests в server.cfg).';
        if (!client.inWorld) return 'Сначала войдите в мир.';
        if (!TEST_ACTION.test(a)) return `Нет такого тест-действия: ${a}`;
        adminEvent(client, 'test', a, client.name);
        return `Тест: ${a}.`;
      default:
        if (PLAYER_COMMANDS.has(cmd)) return playerCommand(cmd, a, b, c, client);
        return `Не знаю такой команды: ${cmd}`;
    }
  };
  const server = net.createServer((socket) => {
    socket.setNoDelay(true);
    const id = nextId++;
    const addr = `${socket.remoteAddress}:${socket.remotePort}`;
    const out = createOutbox(socket, { congestBytes: netCfg.congest_kb * 1024, inflightBytes: netCfg.inflight_kb * 1024, stats: netStats,
      stallMs: netCfg.ack_stall_ms, onBytes: (bytes) => (traffic.out += bytes),
      onStall: (behind) => log(`[${id}] '${client?.name}' says it is ${Math.round(behind / 1024)} KB behind for ${netCfg.ack_stall_ms} ms while its ACKs keep coming: its count is off, taken as caught up`) });
    const send = (type, payload, from = null) => out.send(type, payload, from);
    // the anti-cheat refused what this game sent: the admins hear of the first, kick_after of them drop the player
    const cheated = (why) => {
      const { kick, first, count } = anticheat.violation(id, client, why);
      if (first) events.emit('cheat', { name: client.name, why });
      if (!kick) return;
      log(`[anticheat] [${id}] '${client.name}' dropped after ${count} violations`);
      events.emit('cheat_kick', { name: client.name, count });
      link.drop();
    };
    // a world message the anti-cheat doesn't pass on (anticheat.js item)
    const refusedItem = (type, payload) => {
      const verdict = anticheat.item(client, type, payload);
      if (verdict?.why) cheated(verdict.why);
      return !!verdict;
    };
    let client = null; // set after HELLO
    let upload = null; // { files: Buffer[] } while this client sends the world
    // drop: off the server now, the others told at once (a dead connection's 'close' may be long in coming)
    const link = { id, heard: Date.now(), pending: () => socket.writableLength, drop: () => {
      gone();
      socket.destroy();
    } };
    links.add(link);

    const handle = (type, payload) => {
      if (anticheat && socket.destroyed) return; // dropped by the anti-cheat: the rest of what came goes nowhere
      countIn(netStats, type, payload.length + 6);
      if (!client && type !== M.HELLO) {
        log(`[${id}] message ${type} before HELLO, dropping`);
        socket.destroy();
        return;
      }
      switch (type) {
        case M.HELLO: {
          const version = payload.readUInt16LE(0);
          // refused with a reason the game can show, then closed once that is out
          const refuse = (reason, value) => {
            send(M.REFUSED, Buffer.concat([Buffer.from([reason]), u16(value)]));
            socket.end();
          };
          if (version !== PROTOCOL_VERSION) {
            log(`[${id}] protocol mismatch: client ${version}, server ${PROTOCOL_VERSION}`);
            return refuse(REFUSED.VERSION, PROTOCOL_VERSION);
          }
          const name = readStringZ(payload, 2);
          const buildAt = payload.indexOf(0, 2) + 1;
          const build = buildAt > 0 ? readStringZ(payload, buildAt) : '';
          if (!buildAllowed(build)) {
            log(`[${id}] '${name}' turned away: build '${build || 'none'}' is not let in`);
            return refuse(REFUSED.BUILD, 0);
          }
          const roleAt = buildAt > 0 ? payload.indexOf(0, buildAt) + 1 : 0;
          const isHost = roleAt > 0 && payload[roleAt] === 1;
          if (isHost && (!hostSecret || readStringZ(payload, roleAt + 1) !== hostSecret || hostId !== null)) {
            log(`[${id}] '${name}' says it is the host: ${hostId !== null ? 'there is one' : 'wrong secret'}, turned away`);
            return refuse(REFUSED.HOST, 0);
          }
          // the same player from the same address again: the session they had is stale (their game lost it, or was
          // started twice) and goes, so it holds no place against them and no second character walks the world
          if (!isHost) for (const [oldId, old] of players()) {
            if (old.name !== name || old.socket.remoteAddress !== socket.remoteAddress) continue;
            log(`[${oldId}] '${name}' comes in again from ${addr}: the session they had is dropped`);
            old.drop();
          }
          const max = storage.settings().rules.max_players;
          if (!isHost && players().length >= max) {
            log(`[${id}] '${name}' turned away: ${players().length} of ${max} online`);
            return refuse(REFUSED.FULL, max);
          }
          client = { send, out, name, state: null, host: isHost, socket, since: Date.now(), drop: link.drop,
            peerSent: new Map(), peerStrings: new Map(), npcView: new Map(), where: null, strings: null, stringsVersion: 0 };
          clients.set(id, client);
          names.set(id, name);
          storage.saveClientNames(names);
          log(`[${id}] '${client.name}' joined from ${addr} (${players().length} online${isHost ? ', the world host' : ''})`);
          send(M.WELCOME, u32(id));
          if (isHost) {
            hostId = id;
            announceHost();
            events.emit('host_up', { name });
          } else {
            send(M.HOST, hostPayload());
            events.emit('joined', { name });
          }
          // before WORLD_INFO: a client loading the world needs it to put its own character in
          const record = storage.character(client.name);
          if (record) send(M.CHARACTER, record);
          // no character of that name in the world (never was, or its record was taken out): the one made now starts
          // over, and what the world held against the old one goes: squads' grudges and the factions' goodwill lost
          // (gamedata/scripts/coop_relations.script)
          else if (!isHost) forgetPlayerFacts(client.name);
          // an exit save and another one: the player chooses which to go on from
          const own = isHost ? [] : storage.characterSaves(client.name);
          if (own.some((m) => m.exit) && own.some((m) => !m.exit)) send(M.SAVE_CHOICE, savesPayload(client.name));
          for (const [block, owner] of idLeases) if (owner === client.name) send(M.ID_BLOCK_GRANT, u16(block));
          announceRoles();
          send(M.SETTINGS, settingsPayload());
          send(M.GROUPS, groupsPayload());
          send(M.WORLD_INFO, worldInfo());
          if (pausedBy) send(M.PAUSED, pausedPayload());
          send(M.TIME, timePayload());
          if (levels.size) send(M.LEVELS, levelsPayload());
          // let the newcomer see players who are standing still
          for (const [otherId, other] of clients) {
            if (otherId === id || !other.state) continue;
            send(M.PEER_STATE, peerState(otherId, other));
            if (other.strings) client.peerStrings.set(otherId, { version: other.stringsVersion, at: Date.now() });
          }
          break;
        }
        case M.ACK:
          if (payload.length >= 4) out.ack(payload.readUInt32LE(0));
          break;
        case M.PING:
          if (payload.length >= 8) client.ping = payload.readUInt32LE(4);
          send(M.PONG, payload.subarray(0, 4));
          break;
        case M.ACTOR_STATE:
          // the host's state only says its game runs the world: it is on no level and nobody sees it
          if (client.host) {
            if (!client.inWorld) {
              client.inWorld = true;
              log(`[${id}] the host runs the world: the sim master now`);
              announceRoles();
              updateEmptyPause();
            }
            break;
          }
          { // its model, item and faction come only when they change (protocol 30): kept apart
            const { state, strings } = splitActorState(payload);
            client.state = state;
            if (strings && !strings.equals(client.strings ?? Buffer.alloc(0))) {
              client.strings = strings;
              client.stringsVersion = (client.stringsVersion ?? 0) + 1;
            }
          }
          { // where its player is, for the NPCs near it (replication.js)
            const at = payload.indexOf(0) + 1;
            client.where = at > 0 && payload.length >= at + 12 ?
              [payload.readFloatLE(at), payload.readFloatLE(at + 4), payload.readFloatLE(at + 8)] : null;
          }
          // before the state: a game that sees a player on its level knows by then who runs it
          if (moveToLevel(id, client, readStringZ(payload, 0))) {
            log(`[${id}] '${client.name}' is on ${client.level}, run by '${clients.get(levels.get(client.level)[0]).name}'`);
            announceLevels(id);
          }
          relayPeerState(id, client);
          if (!client.inWorld) {
            client.inWorld = true;
            announceRoles();
            updateEmptyPause();
          }
          break;
        case M.LEFT_WORLD: {
          if (!client.inWorld) break;
          leaving(client);
          client.inWorld = false;
          client.state = null;
          forgetStates(id);
          log(`[${id}] '${client.name}' went back to the menu`);
          announceRoles();
          if (moveToLevel(id, client, null)) announceLevels(id);
          updateEmptyPause();
          break;
        }
        case M.ID_BLOCK_REQUEST: {
          // a game's blocks: its [object_ids] limit; one that sends fewer than the payload holds is cut to it
          const count = payload.length >= 2 ? Math.min(payload.readUInt16LE(0), ID_BLOCK_MAX, (payload.length - 2) >> 1) : 0;
          const freeCounts = [];
          for (let block = 0; block < count; block++) freeCounts.push(payload.readUInt16LE(2 + block * 2));
          const block = leaseBlock(client.name, freeCounts);
          if (block === -1) log(`[${id}] '${client.name}' asked for an id block, none left`);
          else log(`[${id}] '${client.name}' leased id block ${block} (${freeCounts[block]} free)`);
          send(M.ID_BLOCK_GRANT, u16(block === -1 ? NO_BLOCK : block));
          break;
        }
        case M.CHARACTER:
          storage.saveCharacter(client.name, Buffer.from(payload));
          break;
        case M.FACT: {
          const [key, value] = readStringsZ(payload, 0, 2);
          // a news told to every player: for the journal, from the game speaking for the world only
          if (key === NEWS_FACT) {
            if (client.host || id === masterId()) {
              const entry = news.add(value, client.name);
              if (entry) log(`news (${entry.type}) from '${client.name}': ${entry.text.slice(0, 120)}`);
            } else log(`[${id}] '${client.name}' sent a news, but neither hosts nor runs the world: ignored`);
            break;
          }
          // who brought a mechanic his tools: the first one stays (two finishing the task at once)
          if (key.startsWith('tool:') && value && storage.facts()[key]) break;
          // a claim: the first stays, and the claimer learns whether it is theirs
          if (key.startsWith('once:')) {
            const kept = storage.facts()[key];
            if (!kept && value) {
              storage.setFact(key, value);
              broadcast(id, M.FACT, Buffer.from(payload));
            }
            send(M.FACT, Buffer.concat([stringZ(key), stringZ(kept || value)]));
            break;
          }
          const why = anticheat?.fact(client, key, value, storage.facts());
          if (why) {
            cheated(why);
            break;
          }
          if (key && storage.setFact(key, value)) {
            broadcast(id, M.FACT, Buffer.from(payload));
            if (ECHOED_FACTS.some((prefix) => key.startsWith(prefix))) send(M.FACT, Buffer.from(payload));
          }
          break;
        }
        case M.LOG: {
          const file = readStringZ(payload, 0);
          const at = payload.indexOf(0) + 1;
          const raw = payload.readUInt32LE(at);
          const total = payload.readUInt32LE(at + 4);
          const offset = payload.readUInt32LE(at + 8);
          client.logs ??= new Map();
          if (offset === 0) {
            if (Math.max(raw, total) > logMaxMb * 1024 * 1024) {
              client.logs.delete(file);
              log(`[${id}] '${client.name}' sends ${file} of ${raw} bytes: over log_max_mb, not taken`);
              break;
            }
            client.logs.set(file, { data: Buffer.alloc(total), got: 0 });
          }
          const upload = client.logs.get(file);
          if (!upload || upload.data.length !== total) break; // a piece of an upload we didn't see begin
          upload.got += payload.copy(upload.data, offset, at + 12);
          if (upload.got < total) break;
          client.logs.delete(file);
          try {
            const data = zlib.inflateSync(upload.data);
            if (data.length !== raw) throw new Error(`${data.length} bytes, ${raw} expected`);
            storage.saveLog(client.name, file, data);
            log(`[${id}] '${client.name}' sent ${file} (${raw} bytes)`);
            if (/\.mdmp$/i.test(file)) crashArrived(client.name, file);
          } catch (e) {
            log(`[${id}] '${client.name}' sent ${file}, unreadable: ${e.message}`);
          }
          break;
        }
        case M.PROGRESS: {
          const total = payload.readUInt32LE(0);
          const offset = payload.readUInt32LE(4);
          if (!total) break; // nothing to keep: what we have stays
          if (offset === 0) client.progress = { data: Buffer.alloc(total), got: 0 };
          if (!client.progress || client.progress.data.length !== total) break; // a piece of an upload we didn't see begin
          client.progress.got += payload.copy(client.progress.data, offset, 8);
          if (client.progress.got >= total) {
            storage.saveProgress(client.name, client.progress.data);
            log(`[${id}] '${client.name}' sent their progress (${total} bytes)`);
            client.progress = null;
          }
          break;
        }
        case M.WORLD_REQUEST:
          if (!storage.worldInfo()) send(M.WORLD_INFO, worldInfo());
          else {
            sendWorld(send, client.name);
            log(`[${id}] '${client.name}' got the world, revision ${storage.worldInfo().revision}, and ${journal.length} change(s) since`);
          }
          break;
        case M.SAVE_REQUEST: {
          const name = readStringZ(payload, 0);
          if (name === AUTO_SAVE_NAME) {
            // the character's autosave: its own, in a group too; the one before goes once the new one is in
            if (client.host || !client.inWorld) break;
            const meta = { id: storage.nextCharacterSaveId(), time: Date.now(), name, by: client.name, group: null, auto: true };
            snapshots.set(meta.id, { meta, waiting: new Set([client.name]) });
            setTimeout(() => snapshots.delete(meta.id), SNAPSHOT_WAIT_MS).unref();
            send(M.SNAPSHOT_REQUEST, u32(meta.id));
            break;
          }
          // a group's leader saves the group, its other members nothing
          const g = groupOf(client.name);
          if (g && g.members[0] !== client.name) break;
          const members = g ? [...g.members] : [client.name];
          const saving = players().filter(([, c]) => c.inWorld && members.includes(c.name));
          if (!saving.length) break;
          const meta = { id: storage.nextCharacterSaveId(), time: Date.now(), name, by: client.name, group: g ? members : null };
          snapshots.set(meta.id, { meta, waiting: new Set(saving.map(([, c]) => c.name)) });
          setTimeout(() => snapshots.delete(meta.id), SNAPSHOT_WAIT_MS).unref();
          for (const [, c] of saving) {
            c.send(M.SNAPSHOT_REQUEST, u32(meta.id));
            protectNear(c);
          }
          log(`[${id}] '${client.name}' saves ${g ? `the group (${saving.length} in the world)` : 'their character'}, save ${meta.id}`);
          break;
        }
        case M.SNAPSHOT: {
          const saveId = payload.readUInt32LE(0);
          const total = payload.readUInt32LE(4);
          const offset = payload.readUInt32LE(8);
          const pending = snapshots.get(saveId);
          if (!pending?.waiting.has(client.name)) break;
          if (offset === 0) client.snapshot = { saveId, data: Buffer.alloc(total), got: 0 };
          if (client.snapshot?.saveId !== saveId || client.snapshot.data.length !== total) break;
          client.snapshot.got += payload.copy(client.snapshot.data, offset, 12);
          if (client.snapshot.got < total) break;
          storage.saveCharacterSave(client.name, pending.meta, client.snapshot.data);
          if (pending.meta.auto)
            for (const old of storage.characterSaves(client.name)) if (old.auto && old.id !== saveId) storage.deleteCharacterSave(client.name, old.id);
          client.snapshot = null;
          pending.waiting.delete(client.name);
          if (!pending.waiting.size) snapshots.delete(saveId);
          log(`[${id}] '${client.name}' ${pending.meta.auto ? 'autosaved' : 'saved'}, save ${saveId} (${total} bytes)`);
          break;
        }
        case M.SAVES_REQUEST:
          send(M.SAVES, savesPayload(client.name));
          break;
        case M.TAKEN:
          if (!client.host) storage.appendTaken(client.name, { time: Date.now(), message: Buffer.from(payload) });
          break;
        case M.EXIT_THINGS: {
          const saveId = payload.readUInt32LE(0);
          const total = payload.readUInt32LE(4);
          const offset = payload.readUInt32LE(8);
          const pending = exits.get(saveId);
          if (!client.host || !pending) break;
          if (offset === 0) pending.data = Buffer.alloc(total);
          if (!pending.data || pending.data.length !== total) break;
          pending.got += payload.copy(pending.data, offset, 12);
          if (pending.got >= total) writeExitSave(saveId, pending.data);
          break;
        }
        case M.ADMIN_LOGIN: {
          const check = adminCheck(socket.remoteAddress, readStringZ(payload, 0));
          if (check.result !== 'ok') {
            log(`[${id}] '${client.name}' gave a wrong admin password${check.result === 'locked' ? ` (locked for ${check.seconds} s)` : ''}`);
            send(M.ADMIN_STATE, stringZ(authLine(check)));
            break;
          }
          if (!client.admin) log(`[${id}] '${client.name}' opened the admin window`);
          client.admin = true;
          askReports();
          send(M.ADMIN_STATE, adminStatePayload(client));
          break;
        }
        case M.ADMIN_COMMAND: {
          if (!client.admin) {
            send(M.ADMIN_STATE, stringZ(authLine({ result: 'need' })));
            break;
          }
          const fields = readStringZ(payload, 0).split('\t');
          const answer = adminCommand(fields, id, client);
          if (answer) {
            log(`[${id}] '${client.name}' (admin): ${fields.join(' ')} - ${answer}`);
            journalAdmin(client.name, `${fields.join(' ')} - ${answer}`);
            send(M.ADMIN_RESULT, stringZ(answer));
          }
          if (clients.has(id)) send(M.ADMIN_STATE, adminStatePayload(client)); // kicked themselves: gone
          break;
        }
        case M.LOAD_REQUEST: {
          const saveId = payload.readUInt32LE(0);
          const result = (code) => send(M.LOAD_RESULT, Buffer.concat([Buffer.from([code]), u32(saveId)]));
          if (saveId === 0) {
            // died with nobody to help: back to the newest of the character's own saves (its part of a group's, its
            // autosave)
            const newest = storage.characterSaves(client.name).find((m) => !m.exit);
            const back = newest && storage.characterSave(client.name, newest.id);
            if (!back) return result(LOAD.NO_SAVE);
            putBack(client.name, back.snapshot, back.meta.time);
            log(`[${id}] '${client.name}' died alone: back to save ${newest.id}`);
            return result(LOAD.DONE);
          }
          const save = storage.characterSave(client.name, saveId);
          if (!save) return result(LOAD.NO_SAVE);
          if (save.meta.group && save.meta.by !== client.name) return result(LOAD.LEADER_ONLY);
          const names = save.meta.group ?? [client.name];
          for (const name of names) {
            const own = name === client.name ? save : storage.characterSave(name, saveId);
            if (own) putBack(name, own.snapshot, save.meta.time);
          }
          log(`[${id}] '${client.name}' went back to save ${saveId}${save.meta.group ? ` with ${names.join(', ')}` : ''}`);
          result(LOAD.DONE);
          break;
        }
        case M.PAUSE_PROPOSE: {
          const pause = payload[0] === 1;
          if (pause === !!pausedBy) break; // so it is already
          if (vote) {
            send(M.PAUSE_RESULT, Buffer.concat([Buffer.from([ROLLBACK.BUSY]), stringZ(vote.proposer), Buffer.from([pause ? 1 : 0])]));
            break;
          }
          log(`[${id}] '${client.name}' asks to ${pause ? 'pause the world' : 'let the world go on'}`);
          startVote(pause ? 'pause' : 'resume', id, client, {}, M.PAUSE_VOTE,
            Buffer.concat([u32(id), stringZ(client.name), Buffer.from([pause ? 1 : 0])]));
          break;
        }
        case M.ROLLBACK_ANSWER:
          if (!vote?.waiting.has(id)) break;
          if (!payload[0]) {
            endVote(ROLLBACK.DECLINED, client.name);
            break;
          }
          vote.waiting.delete(id);
          if (!vote.waiting.size) endVote(ROLLBACK.ACCEPTED);
          break;
        case M.WORLD_CLAIM:
          if (payload[0] === 0) {
            if (creatorId !== id) break;
            creatorId = null;
            log(`[${id}] '${client.name}' gave up creating the world`);
            announceWorld();
          } else if (!storage.worldInfo() && creatorId === null) {
            creatorId = id;
            log(`[${id}] '${client.name}' is creating the world`);
            announceWorld();
          } else send(M.WORLD_INFO, worldInfo()); // too late: it tells them who
          break;
        case M.WORLD_UPLOAD: {
          const sizes = WORLD_FILES.length * 4;
          const base = payload.length >= sizes + 4 ? payload.readUInt32LE(sizes) : 0;
          const [name, reason, who] = readStringsZ(payload, sizes + 4, 3);
          let end = sizes + 4;
          for (let i = 0; i < 3 && end > 0; i++) end = payload.indexOf(0, end) + 1;
          const marks = end > 0 && payload.length >= end + 8 ? { handled: payload.readUInt32LE(end), sent: payload.readUInt32LE(end + 4) } : null;
          // the sim master's game is the world; on an empty server, the game of whoever claimed it; never a
          // game still running the world from before it was taken back to a save
          if (storage.worldInfo() ? id !== masterId() || base < storage.lastRollback() : creatorId !== null && creatorId !== id) {
            log(`[${id}] '${client.name}' may not upload the world now, ignored`);
            upload = null;
            break;
          }
          // the save was just made: the clock now is its time, near enough
          upload = { files: WORLD_FILES.map((_, i) => Buffer.alloc(payload.readUInt32LE(i * 4))),
            meta: { name, reason: reason || 'auto', who, clock: clock.isSet() ? clock.now() : undefined }, startedAt: Date.now(), marks };
          break;
        }
        case M.WORLD_CHUNK:
          if (upload) payload.copy(upload.files[payload[0]], payload.readUInt32LE(1), 5);
          break;
        case M.WORLD_DONE: {
          if (!upload) break;
          // a save in parts whose sizes or checksums do not fit never becomes the world (a broken upload or game)
          const damaged = splitSave(upload.files[0])?.error;
          if (damaged) {
            log(`[${id}] '${client.name}' uploaded a damaged world (${damaged}), not kept: the world stays revision ${storage.worldInfo()?.revision ?? 'none'}`);
            upload = null;
            break;
          }
          // an autosave of a world nobody is in (offline_sim): only the newest one of a run of them is kept
          const empty = upload.meta.reason === 'auto' && !players().some(([, c]) => c.inWorld);
          const before = storage.saves().at(-1);
          const revision = storage.writeWorld(client.name, upload.files, { ...upload.meta, empty });
          const w = storage.lastWrite();
          const kb = (n) => Math.round(n / 1024);
          log(`[${id}] '${client.name}' uploaded the world, revision ${revision} (${upload.meta.reason}${empty ? ', nobody in it' : ''})` +
            (w ? `: ${kb(w.bytes)} KB in ${w.parts} parts, ${w.newParts} new (${kb(w.newBytes)} KB kept)` : `: ${kb(upload.files[0].length)} KB in one piece`));
          if (empty && before?.empty && before.reason === 'auto' && storage.deleteSave(before.revision))
            log(`the autosave before it, revision ${before.revision}, also of the empty world, dropped`);
          const since = upload.startedAt - journalOverlapMs;
          const kept = journal.filter((entry) => !inSave(entry, id, upload.marks, since));
          if (upload.marks) log(`[${id}] the save has ${journal.length - kept.length} of the journal's ${journal.length} change(s), ${kept.length} kept`);
          setJournal(kept);
          upload = null;
          creatorId = null;
          announceWorld();
          if (saveWhileEmpty) {
            saveWhileEmpty = false;
            updateEmptyPause(); // still empty: it stands again
          }
          break;
        }
        case M.ENTITY_DEATH:
          record(type, payload, id, inBytes);
          broadcast(id, type, Buffer.from(payload));
          break;
        case M.GROUP:
          onGroup(id, client, payload);
          break;
        case M.TIME_SET:
          onTimeSet(id, client, payload);
          break;
        case M.ITEM_PARENT:
        case M.OBJECT_RELEASE:
        case M.OBJECT_SPAWN:
        case M.OBJECT_STATE:
        case M.SCRIPT_EVENT:
          if ((type === M.ITEM_PARENT || type === M.OBJECT_RELEASE) && payload.length >= 5) {
            const item = payload.readUInt32LE(0);
            const at = payload.indexOf(0, 4) + 1;
            const taken = takes.get(item);
            const take = type === M.ITEM_PARENT && at > 0 && payload[at] === PLACE_SENDER_ACTOR;
            const now = Date.now();
            if (take && taken && taken.by !== id && clients.has(taken.by) && now - taken.at < TAKE_RACE_MS) {
              log(`[${id}] '${client.name}' took item ${item} that '${clients.get(taken.by).name}' took ${now - taken.at} ms before: not passed on`);
              break;
            }
            // the anti-cheat's word after the race's (the second take of a race is no cheat), before the take counts
            if (anticheat && refusedItem(type, payload)) break;
            if (take) {
              takes.set(item, { by: id, at: now });
              if (takes.size > 4096) for (const [k, t] of takes) if (now - t.at >= TAKE_RACE_MS) takes.delete(k);
            } else takes.delete(item);
          } else if (anticheat && type !== M.SCRIPT_EVENT && refusedItem(type, payload)) break;
          if (type === M.SCRIPT_EVENT) {
            const name = readStringZ(payload, 0);
            if (name === ADMIN_EVENT) break; // the server's own: a game may not send it
            if (name === EVENTS_INFO) { // the world's game on its events, the server's only
              if (client.host || id === masterId()) onEventsReport(id, client, readStringZ(payload, payload.indexOf(0) + 1));
              break;
            }
            if (name === ADMIN_INFO) { // a game's state for the admin window, the server's only
              const [health, rank, god, money, lvid, gvid] = readStringZ(payload, payload.indexOf(0) + 1).split('\t').map(Number);
              client.info = { health, rank, god, money, lvid, gvid };
              break;
            }
            const why = anticheat?.event(client, name, readStringZ(payload, payload.indexOf(0) + 1));
            if (why) {
              cheated(why);
              break;
            }
          }
          if (type !== M.SCRIPT_EVENT || JOURNAL_EVENTS.has(readStringZ(payload, 0)))
            record(type, Buffer.concat([u32(id), payload]), id, inBytes);
          broadcast(id, type, Buffer.concat([u32(id), payload]));
          break;
        case M.NPC_STATES: {
          // a level's NPCs from its authority (one that was it a moment ago may still send): kept here, and passed on
          // to the players on that level as near and as changed they are, to the host once a host_npc_ms
          const msg = parseNpcStates(payload);
          if (!msg) {
            log(`[${id}] a bad NPC_STATES message, ignored`);
            break;
          }
          if (levels.get(msg.level)?.[0] !== id) {
            netStats.notAuthority = (netStats.notAuthority ?? 0) + 1;
            break;
          }
          if (!npcRepl.take(id, msg)) break;
          const now = Date.now();
          for (const [cid, c] of clients) {
            if (cid === id || !(c.host || c.level === msg.level)) continue;
            // a backed-up link: nothing this time, the next snapshot goes against what it really got
            if (c.out.backedUp()) {
              netStats.skipped++;
              continue;
            }
            for (const m of npcRepl.messages(msg.level, c.npcView, now, { where: c.where, host: c.host }))
              c.send(M.NPC_REPL, m);
          }
          break;
        }
        case M.ACTOR_ACTION:
        case M.COOP_HIT:
          // receivers need to know whose actor "the sender's actor" is
          if (payload.length) relayAction(id, client, type, payload);
          break;
        default:
          log(`[${id}] unknown message type ${type}`);
      }
    };

    let inBytes = 0; // what this connection sent, with the message being handled (u32 size + message, as the game counts)
    const decode = createDecoder((type, payload) => {
      inBytes = (inBytes + 6 + payload.length) >>> 0;
      handle(type, payload);
    });
    socket.on('data', (chunk) => {
      traffic.in += chunk.length;
      link.heard = Date.now();
      try {
        decode(chunk);
      } catch (e) {
        log(`[${id}] ${e.message}, dropping`);
        socket.destroy();
      }
    });
    socket.on('error', () => {}); // 'close' follows and reports
    socket.on('close', () => gone());
    // the connection is over: once, from 'close' or at once from drop()
    function gone() {
      links.delete(link);
      if (!clients.has(id)) return;
      clients.delete(id);
      forgetStates(id);
      anticheat?.left(id);
      if (!client.host && client.inWorld) leaving(client);
      if (client.host) {
        hostId = null;
        emptyPaused = false;
        log(`[${id}] the host left: the sim master is a player's game again`);
        announceHost();
        announceRoles();
        updateClock();
        return;
      }
      log(`[${id}] '${client.name}' left (${players().length} online)`);
      events.emit('left', { name: client.name });
      broadcast(id, M.PEER_LEFT, u32(id));
      announceRoles();
      if (moveToLevel(id, client, null)) announceLevels(id);
      if (creatorId === id) {
        creatorId = null;
        log(`[${id}] '${client.name}' left before the world was made: anyone may create it`);
        announceWorld();
      }
      if (vote?.proposerId === id) endVote(ROLLBACK.CANCELLED, client.name);
      else if (vote?.waiting.delete(id) && !vote.waiting.size) endVote(ROLLBACK.ACCEPTED);
      if (!players().length && pausedBy) setPaused(''); // nobody left to let it go on
      updateEmptyPause();
    }
  });

  let hostProcess = null; // host.js, when this server starts the host itself

  // what the admin page (admin.js) and the Telegram bot (telegram.js) see and do
  server.coop = {
    status() {
      const master = clients.size ? masterId() : null;
      const hostClient = hostId === null ? null : clients.get(hostId);
      const host = hostProcess || hostClient ? { ...hostProcess?.status(), connected: !!hostClient,
        in_world: !!hostClient?.inWorld, master: hostId !== null && hostId === master } : null;
      return {
        host,
        online: players().map(([cid, c]) =>
          ({ id: cid, name: c.name, level: c.state ? readStringZ(c.state, 0) : null, master: cid === master,
            authority: !!c.level && levels.get(c.level)[0] === cid, ping: c.ping ?? null })),
        world: storage.worldInfo(),
        paused: pausedBy || null,
        clock: clock.isSet() ? { game: clock.now(), factor: clock.factor(), running: clock.running() } : null,
        traffic: { ...traffic },
        saves: storage.saves().reverse().slice(0, MAX_SAVES_LISTED),
      };
    },
    // what anyone on the tunnel may see (admin.js GET /api/public/status): who is on, where and since when, the
    // host, and the news already told in the world. No addresses, ids, saves or timetables.
    publicStatus() {
      const hostClient = hostId === null ? null : clients.get(hostId);
      return {
        protocol: PROTOCOL_VERSION,
        time: Date.now(),
        language,
        max_players: storage.settings().rules?.max_players ?? null,
        host: hostProcess || hostClient ? { in_world: !!hostClient?.inWorld } : null,
        paused: !!pausedBy,
        players: players().map(([, c]) => ({ name: c.name, level: c.state ? readStringZ(c.state, 0) : null, since: c.since ?? null })),
        news: news.list().slice(-PUBLIC_NEWS).map(({ id, type, world, text, time }) => ({ id, type, world, text, time })),
      };
    },
    news: () => news.list(),
    // the world's pause, lifted without a vote (a vote nobody could answer...)
    resume() {
      if (!pausedBy) return false;
      if (vote) endVote(ROLLBACK.CANCELLED, 'admin');
      setPaused('');
      return true;
    },
    // no vote: whoever is in the game loads the world again
    rollback(revision) {
      if (revision === storage.worldInfo()?.revision) return 0; // the world as it is: nothing to go back to
      if (vote) endVote(ROLLBACK.CANCELLED, 'admin');
      return rollback(revision, 'admin page');
    },
    settings: () => storage.settings(),
    logs: () => storage.logs(),
    facts: () => storage.facts(),
    logFile: (player, file) => storage.logFile(player, file),
    // a crash or bug report from a launcher (admin.js): kept and logged
    saveCrash(report, files) {
      const id = storage.saveCrash(report.player, report, files);
      const what = report.kind === 'bug' ? 'bug report' : `crash report`;
      log(`${what} from '${report.player}': ${report.code || '-'}${report.meaning ? ` (${report.meaning})` : ''}, ${files.length} file(s)`
        + `${report.comment ? `: "${report.comment.slice(0, 120)}"` : ''}`);
      return id;
    },
    crashes: () => storage.crashes(),
    // the crashes grouped (crashes.js): a promise
    crashGroups: () => crashes.groups(),
    crashFile: (player, id, file) => storage.crashFile(player, id, file),
    adminPassword: () => storage.adminPassword(),
    saveSettings(settings) {
      storage.saveSettings(settings);
      log('settings changed on the admin page');
      const text = settingsPayload();
      for (const c of clients.values()) c.send(M.SETTINGS, text);
      updateEmptyPause(); // offline_sim may have changed
      return storage.settings();
    },
    // only with no player online: their games run the old world. The host's does too: it is sent off, comes
    // back (host.js) and waits for a new world.
    resetWorld() {
      if (players().length) return false;
      if (hostId !== null) clients.get(hostId).socket.destroy();
      storage.resetWorld();
      news.clear();
      clock.clear();
      journal = [];
      anticheat?.forgetWorld();
      idLeases.clear();
      groups.length = 0;
      log('world reset on the admin page');
      return true;
    },
    on: (event, handler) => events.on(event, handler),
    emitter: events, // host.js tells host_down through it (not 'events': that is the world's events below)
    // the master (the host, if it runs the world) saves it now
    saveWorld: () => requestSave('admin', 'admin'),
    // the world's events: what its game last said (a fresh report asked for), and one started or stopped by an admin
    // of the page or the bot (who), with the answer in the admins' journal
    events() {
      askReports();
      return { ...worldEvents, result: eventResult };
    },
    worldEvent(name, action, who, level = '') {
      const answer = worldEvent(name, action, who, level);
      const what = `event ${name} ${action}${level ? ` ${level}` : ''}`;
      log(`${who} (admin): ${what} - ${answer}`);
      journalAdmin(who, `${what} - ${answer}`);
      return answer;
    },
    // that player is off the server (their game says it lost the connection)
    kick(name) {
      const found = players().find(([, c]) => c.name === name);
      if (!found) return false;
      log(`[${found[0]}] '${name}' put off the server by an admin`);
      found[1].socket.destroy();
      return true;
    },
    setHostProcess(process) {
      hostProcess = process;
    },
    restartHost: () => hostProcess?.restart() ?? false,
    // what went out by message type, states held back and dropped for newer ones (replication.js)
    netStats: () => structuredClone(netStats),
  };

  server.on('close', () => {
    clearInterval(tick);
    clearInterval(idleCheck);
  });

  return new Promise((resolve) => {
    server.listen(port, host, () => {
      log(`coop server listening on ${host}:${server.address().port}`);
      resolve(server);
    });
  });
}
