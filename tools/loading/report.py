#!/usr/bin/env python3
"""Loading bench report (tools/loading/bench.sh): stage times from a game log written with log_timestamps 1.

    report.py <run dir> [--gaps N]     # run dir: xray.log, t0.txt (wall clock UTC at the wine start)

Prints: start -> first log line, -> main menu (or the first load), the save load, each level change (from the bot's
"travel to" to its next "in the world"), the "[load]" timers of each segment and its N longest silent gaps in the
log (time spent between two lines: where no timer looks).
"""
import re
import sys

LINE = re.compile(r'^(?:(\S) )?\[(\d\d):(\d\d):(\d\d)\.(\d{3})\] ?(.*)$')


def secs(h, m, s, ms):
    return int(h) * 3600 + int(m) * 60 + int(s) + int(ms) / 1000.0


def parse_hms(text):
    h, m, rest = text.strip().split(':')
    return int(h) * 3600 + int(m) * 60 + float(rest)


def main():
    run = sys.argv[1]
    gaps_n = int(sys.argv[sys.argv.index('--gaps') + 1]) if '--gaps' in sys.argv else 8
    try:
        t0 = parse_hms(open(run + '/t0.txt').read())
    except OSError:
        t0 = None
    lines = []
    last = None
    for raw in open(run + '/xray.log', encoding='cp1251', errors='replace'):
        raw = raw.rstrip('\r\n')
        m = LINE.match(raw)
        if m:
            last = secs(*m.group(2, 3, 4, 5))
            lines.append((last, m.group(6).lstrip()))
        elif last is not None:
            lines.append((last, raw))
    if not lines:
        print('no timestamped lines')
        return

    # segment marks
    first = lines[0][0]
    menu = None
    segs = []  # (name, start, end, i0, i1)
    load_start = None
    load_i = None
    for i, (t, s) in enumerate(lines):
        if menu is None and ('main menu' in s.lower() and 'loaded' in s.lower() or s.startswith('phase time') or
                             'loading objects' in s.lower()):
            menu = t
        if load_start is None and ('[coop bot]' not in s) and (s.startswith('phase time') or 'Loading objects' in s):
            load_start, load_i = t, i
        if '[coop bot] in the world' in s:
            if not segs:
                segs.append(('save load (to the first update)', load_start if load_start is not None else first, t, load_i or 0, i))
            else:
                name, st, _, i0, _ = segs[-1]
                if name.startswith('level change') and segs[-1][2] is None:
                    segs[-1] = (name, st, t, i0, i)
        m = re.search(r'\[coop bot\] travel to (\S+)', s)
        if m:
            segs.append(('level change -> ' + m.group(1), t, None, i, None))

    def fmt(x):
        return '%.2f s' % x

    print('== %s' % run)
    if t0 is not None:
        print('wine start -> first log line: %s' % fmt(first - t0))
    print('first log line -> load starts: %s' % fmt((load_start or first) - first))
    end = lines[-1][0]
    if t0 is not None:
        print('wine start -> last log line: %s' % fmt(end - t0))
    for name, st, en, i0, i1 in segs:
        if en is None:
            print('%s: not finished' % name)
            continue
        print('%s: %s' % (name, fmt(en - st)))
        timers = [(lines[k][0], lines[k][1]) for k in range(i0, i1 + 1)
                  if lines[k][1].startswith('[load]') or lines[k][1].startswith('[prefetch] time') or
                  lines[k][1].startswith('texture loading time')]
        for t, s in timers:
            print('    +%6.2f  %s' % (t - st, s))
        gaps = []
        for k in range(i0 + 1, i1 + 1):
            d = lines[k][0] - lines[k - 1][0]
            if d > 0.05:
                gaps.append((d, lines[k - 1][1][:90], lines[k][1][:90]))
        gaps.sort(reverse=True)
        for d, a, b in gaps[:gaps_n]:
            print('    gap %5.2f s  after: %s\n                 before: %s' % (d, a, b))


if __name__ == '__main__':
    main()
