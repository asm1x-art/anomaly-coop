#!/usr/bin/env python3
"""Bench suite report (tools/bench): Markdown tables from one run, or old against new.

    report.py <run dir> [--vs <old run dir>] [-o report.md]

A run dir is what tools/bench/run-bench.ps1 (PC) or run_stand.sh (server) left: parts (main, load_*, ...) each with
bench_results.jsonl (JSON lines from bench_run.script and the engine: prof_stats <s> <label>, bench_mem, bench_ifloor,
bench_shot), xray.log (log_timestamps 1) and t0.txt (wall clock at the launch); meta.json from the runner. A dir with
bench_results.jsonl in it is one part on its own.

Tables: FPS per place and settings set (avg, 1% / 0.1% low, p99, spikes; the change against the base set of the same
run and, with --vs, against the old run), engine marks of the profile windows (tree/detail draw calls, culling,
particles), Lua profile (lua_prof), memory, loading stages, iFloor/iCeil against floorf/ceilf, screenshots, errors.
"""
import json
import os
import re
import statistics
import sys

LINE = re.compile(r'^(?:(\S) )?\[(\d\d):(\d\d):(\d\d)\.(\d{3})\] ?(.*)$')

# engine marks shown for every profile window (task 13: trees, details, culling, particles), when present
KEY_MARKS = [
    'tree draw', 'detail draw', 'CDetailManager::Render', 'CRender::add_Geometry', 'r__mt_cull: task',
    'r__mt_cull: tasks', 'r__mt_cull: split', 'r__mt_cull: replay', 'r__mt_cull: few', 'CRender::render_main',
    'render_sun_cascade', 'CRender::Render', 'particles fill', 'r__mt_particles', 'ai_mt_paths: batch',
    'ai_mt_paths: search', 'CHOM::Render',
]


def secs(h, m, s, ms):
    return int(h) * 3600 + int(m) * 60 + int(s) + int(ms) / 1000.0


def parse_hms(text):
    h, m, rest = text.strip().split(':')
    return int(h) * 3600 + int(m) * 60 + float(rest)


# ---------------------------------------------------------------------------- reading

def read_part(path):
    part = {'name': os.path.basename(path.rstrip('/')), 'path': path, 'results': [], 'log': [], 't0': None,
            'meta': {}}
    f = os.path.join(path, 'bench_results.jsonl')
    if os.path.exists(f):
        for raw in open(f, encoding='utf-8-sig', errors='replace'):
            raw = raw.strip()
            if not raw:
                continue
            try:
                part['results'].append(json.loads(raw))
            except ValueError:
                part['results'].append({'type': 'error', 'error': 'bad JSON line: ' + raw[:120]})
    f = os.path.join(path, 'xray.log')
    if os.path.exists(f):
        last = None
        for raw in open(f, encoding='cp1251', errors='replace'):
            raw = raw.rstrip('\r\n')
            m = LINE.match(raw)
            if m:
                last = secs(*m.group(2, 3, 4, 5))
                part['log'].append((last, m.group(6).lstrip()))
            else:
                part['log'].append((last, raw))
    f = os.path.join(path, 't0.txt')
    if os.path.exists(f):
        try:
            part['t0'] = parse_hms(open(f).read())
        except ValueError:
            pass
    f = os.path.join(path, 'part.json')
    if os.path.exists(f):
        part['meta'] = json.load(open(f, encoding='utf-8-sig'))
    return part


def read_run(path):
    run = {'path': path, 'parts': [], 'meta': {}}
    if os.path.exists(os.path.join(path, 'meta.json')):
        run['meta'] = json.load(open(os.path.join(path, 'meta.json'), encoding='utf-8-sig'))
    if os.path.exists(os.path.join(path, 'bench_results.jsonl')) or os.path.exists(os.path.join(path, 'xray.log')):
        run['parts'].append(read_part(path))
    for d in sorted(os.listdir(path)):
        p = os.path.join(path, d)
        if os.path.isdir(p) and (os.path.exists(os.path.join(p, 'bench_results.jsonl')) or
                                 os.path.exists(os.path.join(p, 'xray.log'))):
            run['parts'].append(read_part(p))
    return run


def results(run, typ):
    for part in run['parts']:
        for r in part['results']:
            if r.get('type') == typ:
                yield part, r


# ---------------------------------------------------------------------------- tables

def table(head, rows):
    out = ['| ' + ' | '.join(head) + ' |', '|' + '|'.join('---' for _ in head) + '|']
    for r in rows:
        out.append('| ' + ' | '.join(str(c) for c in r) + ' |')
    return '\n'.join(out)


def fmt(v, nd=1):
    if v is None:
        return '-'
    return ('%.' + str(nd) + 'f') % v


def pct(new, old):
    if new is None or old is None or old == 0:
        return '-'
    return '%+.1f%%' % ((new - old) / old * 100.0)


def frame_groups(run):
    """{(route, set): [frames result...]} for frame-only passes (label route.set.rN)"""
    groups = {}
    order = []
    for _, r in results(run, 'frames'):
        if r.get('marks'):
            continue
        m = re.match(r'^(.*)\.([^.]+)\.r(\d+)$', r.get('label', ''))
        if not m:
            continue
        key = (m.group(1), m.group(2))
        if key not in groups:
            groups[key] = []
            order.append(key)
        groups[key].append(r)
    return groups, order


def agg(rs, key, how=statistics.mean):
    vals = [r[key] for r in rs if r.get(key) is not None]
    return how(vals) if vals else None


def fps_section(run, old):
    groups, order = frame_groups(run)
    if not groups:
        return '## FPS\n\nNo frame passes.\n'
    old_groups = frame_groups(old)[0] if old else {}
    head = ['place', 'set', 'passes', 'avg FPS', '1% low', '0.1% low', 'p99 ms', 'max ms', '>33 ms', '>50 ms',
            'FPS vs base', '1% low vs base']
    if old:
        head += ['old avg FPS', 'old 1% low', 'FPS vs old', '1% low vs old']
    rows = []
    for route, s in order:
        rs = groups[(route, s)]
        base = groups.get((route, 'base'))
        fps, low1 = agg(rs, 'fps'), agg(rs, 'low1_fps')
        row = [route, s, len(rs), fmt(fps), fmt(low1), fmt(agg(rs, 'low01_fps')), fmt(agg(rs, 'ms_p99'), 2),
               fmt(agg(rs, 'ms_max', max), 1), int(sum(r.get('over_33ms', 0) for r in rs)),
               int(sum(r.get('over_50ms', 0) for r in rs)),
               pct(fps, agg(base, 'fps')) if base and s != 'base' else '',
               pct(low1, agg(base, 'low1_fps')) if base and s != 'base' else '']
        if old:
            ors = old_groups.get((route, s))
            ofps, olow = (agg(ors, 'fps'), agg(ors, 'low1_fps')) if ors else (None, None)
            row += [fmt(ofps), fmt(olow), pct(fps, ofps), pct(low1, olow)]
        rows.append(row)
    # spread between repeats of the base set: how much a difference has to be before it means something
    spread = []
    for (route, s), rs in groups.items():
        if s == 'base' and len(rs) > 1:
            f = [r['fps'] for r in rs]
            spread.append('%s %.1f%%' % (route, (max(f) - min(f)) / statistics.mean(f) * 100.0))
    text = '## FPS (frame times only, prof_stats ... frames)\n\n' + table(head, rows) + '\n'
    if spread:
        text += '\nSpread of the base set between repeats (noise level): ' + ', '.join(spread) + '\n'
    return text


def marks_section(run, old):
    out = ['## Engine marks (prof_stats with marks: ms per frame on the main thread / calls per frame)\n']
    old_by = {r['label']: r for _, r in results(old, 'frames') if r.get('marks')} if old else {}
    any_ = False
    for _, r in results(run, 'frames'):
        if not r.get('marks'):
            continue
        any_ = True
        label = r['label']
        main = {m[0]: m for m in r.get('main', [])}
        other = {m[0]: m for m in r.get('other', [])}
        o = old_by.get(label)
        omain = {m[0]: m for m in o.get('main', [])} if o else {}
        out.append('### %s: %.1f FPS, 1%% low %.1f, %d frames\n' % (label, r.get('fps', 0), r.get('low1_fps', 0),
                                                                    r.get('frames', 0)))
        head = ['mark', 'ms/frame', 'calls/frame', 'longest ms', 'other threads ms/frame']
        if o:
            head += ['old ms/frame', 'old calls/frame']
        rows = []
        # mark names come from __FUNCTION__ ("virtual CRender::Render" with clang, "CRender::Render" with MSVC)
        names = []
        for k in KEY_MARKS:
            for n in list(main) + list(other):
                if k in n and n not in names:
                    names.append(n)
        names += [m[0] for m in r.get('main', [])[:12] if m[0] not in names]
        for n in names:
            m = main.get(n)
            ot = other.get(n)
            row = [n, fmt(m[1], 3) if m else '-', fmt(m[2], 1) if m else '-', fmt(m[3], 2) if m else '-',
                   fmt(ot[1], 3) if ot else '-']
            if o:
                om = omain.get(n)
                row += [fmt(om[1], 3) if om else '-', fmt(om[2], 1) if om else '-']
            rows.append(row)
        out.append(table(head, rows) + '\n')
    if not any_:
        out.append('No profile windows.\n')
    return '\n'.join(out)


def luaprof_blocks(part):
    """[(label, header line, [listener lines])] from the log: "[bench] luaprof <label>" then the "[luaprof]" block"""
    blocks = []
    label = None
    cur = None
    for _, s in part['log']:
        m = re.search(r'\[bench\] luaprof (\S+)', s)
        if m:
            label = m.group(1)
            continue
        if '[luaprof]' not in s:
            continue
        body = s.split('[luaprof]', 1)[1].strip()
        if re.match(r'[\d.]+ s, \d+ frames', body):
            cur = [label or '?', body, [], []]
            blocks.append(cur)
            label = None
        elif cur is not None and body.startswith('by callback'):
            cur.append('cb')
        elif cur is not None and body.startswith('top listeners'):
            cur.append('top')
        elif cur is not None and re.match(r'^-?[\d.]+', body):
            (cur[3] if cur[-1] == 'top' else cur[2]).append(body)
    return blocks


def luaprof_section(run):
    out = ['## Lua profile (lua_prof: callback listeners)\n']
    n = 0
    for part in run['parts']:
        for b in luaprof_blocks(part):
            n += 1
            out.append('### %s — %s\n' % (b[0], b[1]))
            out.append('By callback (ms/frame, calls/frame):\n\n```\n' + '\n'.join(b[2][:12]) + '\n```\n')
            out.append('Top listeners (ms/frame, share, calls/frame, avg us, max us, callback, function):\n\n```\n' +
                       '\n'.join(b[3][:20]) + '\n```\n')
    if not n:
        out.append('No lua_prof output in the logs.\n')
    return '\n'.join(out)


def stat_memory(part):
    """{label: "textures ... heap ..." } from the "[bench] mem <label>" line and the stat_memory lines after it"""
    out = {}
    label = None
    for _, s in part['log']:
        m = re.search(r'\[bench\] mem (\S+)', s)
        if m:
            label = m.group(1)
            out[label] = {}
            continue
        if label is None:
            continue
        m = re.search(r'textures\[(\d+) K\]', s)
        if m:
            out[label]['textures_mb'] = int(m.group(1)) / 1024.0
        m = re.search(r'process heap\[(\d+) K\], game lua\[(\d+) K\], render\[(\d+) K\]', s)
        if m:
            out[label]['heap_mb'] = int(m.group(1)) / 1024.0
            out[label]['render_mb'] = int(m.group(3)) / 1024.0
    return out


def mem_section(run, old):
    def collect(r):
        rows = {}
        if not r:
            return rows
        for part in r['parts']:
            sm = stat_memory(part)
            lua = {x['label']: x for x in part['results'] if x.get('type') == 'lua_mem'}
            for x in part['results']:
                if x.get('type') != 'mem':
                    continue
                key = (part['name'], x['label'])
                lm = lua.get(x['label'], {})
                rows[key] = dict(x, lua_mb=lm.get('lua_mb'), texture_lod=lm.get('texture_lod'),
                                 **sm.get(x['label'], {}))
        return rows
    rows = collect(run)
    if not rows:
        return '## Memory\n\nNo bench_mem lines.\n'
    orows = collect(old)
    head = ['part', 'place', 'texture_lod', 'private MB', 'peak private MB', 'working set MB', 'textures MB',
            'Lua MB', 'free commit MB']
    if old:
        head += ['old private MB', 'private vs old']
    t = []
    for key, x in rows.items():
        row = [key[0], key[1], x.get('texture_lod', '-'), fmt(x.get('private_mb'), 0), fmt(x.get('peak_private_mb'), 0),
               fmt(x.get('working_set_mb'), 0), fmt(x.get('textures_mb'), 0), fmt(x.get('lua_mb'), 0),
               fmt(x.get('sys_commit_free_mb'), 0)]
        if old:
            o = orows.get(key)
            row += [fmt(o.get('private_mb'), 0) if o else '-', pct(x.get('private_mb'), o.get('private_mb')) if o else '-']
        t.append(row)
    return '## Memory (bench_mem, stat_memory)\n\n' + table(head, t) + '\n'


def load_stages(part):
    """[(stage, seconds)] from the log time stamps: start, the save load, each level change"""
    lines = [(t, s) for t, s in part['log'] if t is not None]
    if not lines:
        return []
    first = lines[0][0]
    stages = []
    if part['t0'] is not None:
        stages.append(('launch -> first log line', first - part['t0']))
    load_start = None
    for t, s in lines:
        if s.startswith('phase time') or 'Loading objects' in s:
            load_start = t
            break
    if load_start is not None:
        stages.append(('start -> save load begins (engine, menu, scripts)', load_start - first))
    travel = None
    seen_world = False
    for t, s in lines:
        if '[bench] in the world' in s:
            if not seen_world:
                seen_world = True
                if load_start is not None:
                    stages.append(('save load', t - load_start))
            elif travel:
                stages.append(('level change -> ' + travel[1], t - travel[0]))
                travel = None
        m = re.search(r'\[bench\] travel to (\S+)', s)
        if m:
            travel = (t, m.group(1))
    return stages


def load_section(run, old):
    def collect(r):
        by = {}
        if not r:
            return by
        for part in r['parts']:
            variant = part['meta'].get('variant') or re.sub(r'_\d+$', '', part['name'])
            for name, v in load_stages(part):
                by.setdefault((variant, name), []).append(v)
        return by
    by = collect(run)
    if not by:
        return '## Loading\n\nNo time stamps in the logs.\n'
    ob = collect(old)
    head = ['variant', 'stage', 'runs', 'seconds (last run)', 'all runs']
    if old:
        head += ['old (last run)', 'vs old']
    rows = []
    for (variant, name), vals in by.items():
        row = [variant, name, len(vals), fmt(vals[-1], 2), ' '.join('%.2f' % v for v in vals)]
        if old:
            o = ob.get((variant, name))
            row += [fmt(o[-1], 2) if o else '-', pct(vals[-1], o[-1]) if o else '-']
        rows.append(row)
    return ('## Loading (log time stamps; with -cdb_cache the first run builds the cache, the last run is the one '
            'to compare)\n\n' + table(head, rows) + '\n')


def ifloor_section(run, old):
    rs = [r for _, r in results(run, 'ifloor')]
    if not rs:
        return ''
    ors = [r for _, r in results(old, 'ifloor')] if old else []
    rows = []
    for r in rs + ors:
        rows.append(['new' if r in rs else 'old', fmt(r['ns_ifloor'], 3), fmt(r['ns_floorf'], 3), fmt(r['ns_iceil'], 3),
                     fmt(r['ns_ceilf'], 3), r['diff_floor'], r['diff_ceil']])
    return ('## iFloor / iCeil against floorf / ceilf (task 4: ns per call, results that differ of %d)\n\n' %
            rs[0].get('values', 0) + table(['run', 'iFloor', 'floorf', 'iCeil', 'ceilf', 'floor diffs', 'ceil diffs'],
                                           rows) + '\n')


def misc_section(run):
    out = []
    shots = [(p['name'], r['label'], r.get('taken', True)) for p, r in results(run, 'shot')]
    if shots:
        out.append('## Screenshots\n\n' + '\n'.join(
            '- %s: `%s/shots/%s.*`%s' % (n, n, l, '' if t else ' (not taken: null render)') for n, l, t in shots) + '\n')
    probs = [(p['name'], r) for p, r in results(run, 'error')] + [(p['name'], r) for p, r in results(run, 'skip')]
    surges = [(p['name'], r) for p, r in results(run, 'surge')]
    if surges:
        out.append('## Emission\n\n' + '\n'.join('- %s: surge %s, started %s' % (n, r.get('action'), r.get('started'))
                                                 for n, r in surges) + '\n')
    if probs:
        out.append('## Errors and skipped steps\n\n' + '\n'.join(
            '- %s: %s' % (n, r.get('error') or ('skipped %s: %s' % (r.get('label'), r.get('reason')))) for n, r in probs)
            + '\n')
    for part in run['parts']:
        status = os.path.join(part['path'], 'bench_status.txt')
        if os.path.exists(status):
            lines = open(status, encoding='cp1251', errors='replace').read().splitlines()
            if lines and 'quit' not in lines[-1] and 'suite done' not in lines[-1]:
                out.append('- %s: the suite did not finish, last status: `%s`\n' % (part['name'], lines[-1]))
    return '\n'.join(out)


# marks that wrap the whole frame or most of it: not a cause by themselves
FRAME_MARKS = {'CRenderDevice::on_idle', 'CRenderDevice::FrameMove', 'CRenderDevice::FrameMove: Process seqFrame',
               'CRenderDevice::on_idle: Process seqRender', 'class pureFrame: CGamePersistent', 'class pureFrame: CLevel',
               'class pureRender: CLevel', 'CSheduler::Update: Scheduler', 'virtual CLevel::OnFrame: CLevel::OnFrame()',
               'virtual IGame_Level::OnFrame: IGame_Level::OnFrame()', 'CRender::Render_scene'}


def hitch_cause(r):
    """The likeliest cause of one long frame: the event kind that took most of it (resources, spawns, Lua listeners,
    Lua GC...), else the main thread waiting for the second one (then its marks), else the longest marks below the
    frame-wide ones, else time outside the marks (OS, window messages, the log)."""
    ms = r.get('ms', 0)
    kinds = sorted(r.get('kinds') or [], key=lambda k: -k[2])
    if kinds and kinds[0][2] >= 0.3 * ms:
        k = kinds[0]
        ev = [e for e in (r.get('events') or []) if e[0] == k[0]]
        top = ', '.join('%s %.0f ms' % (e[1], e[2]) for e in ev[:3])
        return '%s x%d (%.0f ms): %s' % (k[0], k[1], k[2], top)
    marks = r.get('marks') or []
    outer = max((m[1] for m in marks if m[0] == 'CRenderDevice::on_idle'), default=0)
    if ms - outer > 0.5 * ms:
        return 'outside the marks (%.0f ms): OS, window messages, the log, a Present wait' % (ms - outer)
    wait = max((m[1] for m in marks if m[0] == 'CRenderDevice::on_idle: Suspend threads'), default=0)
    other = [m for m in (r.get('other') or []) if m[0] not in ('mt_Thread', 'mt_Thread: Wait for device') and not m[0].startswith('mt_FreezeThread')]
    if wait >= 0.5 * ms:
        return 'main thread waits for the second thread (%.0f ms): %s' % (
            wait, ', '.join('%s %.0f ms' % (m[0], m[1]) for m in other[:2]) or '?')
    inner = [m for m in marks if m[0] not in FRAME_MARKS and m[1] >= 0.25 * ms]
    if inner:
        return 'marks: ' + ' > '.join('%s %.0f ms' % (m[0], m[1]) for m in inner[:3])
    return 'frame-wide marks only: %s' % (', '.join('%s %.0f' % (m[0], m[1]) for m in marks[:2]) or '-')


def hitch_section(run):
    hs = list(results(run, 'hitch'))
    if not hs:
        return ''
    out = ['## Hitches (prof_spikes: frames over the threshold, with what ran in them)\n']
    by_where = {}
    rows = []
    for part, r in hs:
        label = r.get('label') or ''
        if r.get('hidden'):
            where = 'under the loading screen (not seen by the player)'
        elif not label:
            where = 'bench, between passes (after %s)' % (r.get('after') or 'the load')
        elif label.startswith(('ui_', 'save_')):
            where = 'scripted ' + label.split('.')[0]
        else:
            where = label.split('.')[0]
        by_where.setdefault(where, []).append(r.get('ms', 0))
        rows.append((r.get('ms', 0), part['name'], ('[loading screen] ' if r.get('hidden') else '') +
                     (label or '(between: after %s)' % (r.get('after') or 'load')),
                     r.get('at_s', 0), hitch_cause(r)))
    out.append(table(['where', 'hitches', 'worst ms', 'summed ms'],
                     [[w, len(v), fmt(max(v)), fmt(sum(v), 0)] for w, v in sorted(by_where.items(), key=lambda x: -sum(x[1]))]))
    out.append('\nLongest frames (at most 60):\n')
    rows.sort(key=lambda x: -x[0])
    out.append(table(['ms', 'part', 'pass', 'at s', 'likely cause'],
                     [[fmt(a), b, c, fmt(d), e] for a, b, c, d, e in rows[:60]]))
    return '\n'.join(out) + '\n'


def header(run, old):
    m = run['meta']
    out = ['# Bench report: %s\n' % (m.get('tag') or os.path.basename(run['path'].rstrip('/')))]
    keys = ['date', 'exe', 'exe_sha256', 'branch', 'suite', 'game', 'cpu', 'gpu', 'ram_gb', 'resolution', 'notes']
    rows = [[k, m[k]] for k in keys if m.get(k)]
    for _, r in results(run, 'run'):
        rows.append(['in game', 'suite %s, %s, weather %s, hour %s' % (r.get('suite'), r.get('level'), r.get('weather'),
                                                                     r.get('hour'))])
        break
    if old:
        om = old['meta']
        rows.append(['compared with', '%s (%s)' % (om.get('tag') or old['path'], om.get('exe_sha256', '')[:12])])
    if rows:
        out.append(table(['', ''], rows) + '\n')
    if m.get('null_render'):
        out.append('**Null render (server stand): the frame times mean nothing, only that the suite works.**\n')
    return '\n'.join(out)


def main():
    args = sys.argv[1:]
    if not args or args[0] in ('-h', '--help'):
        sys.exit(__doc__)
    old = None
    out_file = None
    if '--vs' in args:
        i = args.index('--vs')
        old = read_run(args[i + 1])
        del args[i:i + 2]
    if '-o' in args:
        i = args.index('-o')
        out_file = args[i + 1]
        del args[i:i + 2]
    run = read_run(args[0])
    if not run['parts']:
        sys.exit('no parts with bench_results.jsonl or xray.log in ' + args[0])
    text = '\n'.join(s for s in [header(run, old), fps_section(run, old), marks_section(run, old),
                                 luaprof_section(run), mem_section(run, old), load_section(run, old),
                                 ifloor_section(run, old), hitch_section(run), misc_section(run)] if s)
    if out_file:
        with open(out_file, 'w', encoding='utf-8') as f:
            f.write(text)
    print(text)


if __name__ == '__main__':
    main()
