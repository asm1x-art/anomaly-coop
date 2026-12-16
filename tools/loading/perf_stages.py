#!/usr/bin/env python3
"""Where the game's time goes in a window of a bench run (tools/loading/bench.sh with PERF=1).

    perf_stages.py <run dir> <exe.map> <from HH:MM:SS.mmm> <to HH:MM:SS.mmm> [top=25] [--all-threads]

Samples of AnomalyDX11.exe in that wall-clock window (UTC, the log's time stamps), the busiest thread unless
--all-threads, grouped by function: the exe's own through its lld .map, Wine's DLLs by DLL name only.
"""
import bisect
import collections
import datetime
import os
import subprocess
import sys


def load_map(path):
    syms = []
    for line in open(path, errors='replace'):
        p = line.split()
        # lld /map: "Address  Size  Align Out In Symbol" or the MSVC-style table "0001:xxxx  name  rva+base  obj"
        if len(p) >= 3 and ':' in p[0]:
            try:
                syms.append((int(p[2], 16), p[1]))
            except ValueError:
                pass
    syms.sort()
    return [s[0] for s in syms], [s[1] for s in syms]


NM = '/usr/lib/llvm-22/bin/llvm-nm'
_dll_syms = {}


def dll_syms(path):
    """A Wine PE DLL's own symbols (Wine ships them): sorted (address, name) at its preferred image base."""
    if path not in _dll_syms:
        syms = []
        try:
            out = subprocess.run([NM, path], capture_output=True, text=True).stdout
            for line in out.splitlines():
                p = line.split()
                if len(p) == 3 and p[1] in 'tTwW':
                    syms.append((int(p[0], 16), p[2]))
        except OSError:
            pass
        syms.sort()
        base = syms[0][0] & ~0xffffff if syms else 0
        _dll_syms[path] = (base, [a for a, _ in syms], [n for _, n in syms])
    return _dll_syms[path]


def dll_bases(run):
    """Load addresses of the DLLs in the game process: perf's mmap events of each DLL's first page."""
    out = subprocess.run(['perf', 'script', '-i', run + '/perf.data', '--show-mmap-events', '--comms',
                          'AnomalyDX11.exe'], capture_output=True, text=True).stdout
    bases = {}
    for line in out.splitlines():
        if 'PERF_RECORD_MMAP' not in line or '.dll' not in line:
            continue
        try:
            rng = line.split('[', 2)[2].split(']')[0]  # "0x6fff...(0x1000) @ 0 08:01 ..."
            addr = int(rng.split('(')[0], 16)
            off = rng.split('@ ')[1].split()[0]
            path = line.rsplit(' ', 1)[1]
        except (IndexError, ValueError):
            continue
        if off in ('0', '0x0') and path not in bases:
            bases[path] = addr
    return bases


def to_epoch(run, hms):
    day = open(run + '/t0.txt').read().strip()  # only the time of day is in the logs: the run's date is today's
    today = datetime.datetime.now(datetime.timezone.utc).date()
    h, m, s = hms.split(':')
    t = datetime.datetime(today.year, today.month, today.day, int(h), int(m), 0, tzinfo=datetime.timezone.utc)
    return t.timestamp() + float(s)


def main():
    run, mp, a, b = sys.argv[1:5]
    top = int(sys.argv[5]) if len(sys.argv) > 5 and sys.argv[5].isdigit() else 25
    allthr = '--all-threads' in sys.argv
    t_a, t_b = to_epoch(run, a), to_epoch(run, b)
    try:  # PERF=2 runs: perf's clock is the monotonic one
        off = float(open(run + '/clock_offset.txt').read())
        t_a, t_b = t_a + off, t_b + off
    except OSError:
        pass
    addrs, names = load_map(mp)
    fields = ['-F', 'tid,time,ip,dso']
    if os.path.exists(run + '/clock_offset.txt'):  # PERF=2: the system calls are other events, left out here
        fields = ['-F', 'cpu-clock:tid,time,ip,dso', '-F', 'raw_syscalls:sys_enter:']
    out = subprocess.run(['perf', 'script', '-i', run + '/perf.data', '--comms', 'AnomalyDX11.exe'] + fields,
                         capture_output=True, text=True).stdout
    per_tid = collections.Counter()
    samples = []
    for line in out.splitlines():
        p = line.split()
        if len(p) < 4:
            continue
        tid = int(p[0]); t = float(p[1].rstrip(':'))
        if not (t_a <= t <= t_b):
            continue
        ip = int(p[2], 16); dso = p[-1].strip('()')
        per_tid[tid] += 1
        samples.append((tid, ip, dso))
    if not samples:
        print('no samples in the window')
        return
    main_tid = per_tid.most_common(1)[0][0]
    bases = dll_bases(run)
    cnt = collections.Counter()
    for tid, ip, dso in samples:
        if not allthr and tid != main_tid:
            continue
        if dso.startswith('/tmp/perf-') and addrs:
            i = bisect.bisect_right(addrs, ip) - 1
            key = names[i] if i >= 0 and ip - addrs[i] < 1 << 20 else hex(ip)
        elif dso in bases:
            ib, a2, n2 = dll_syms(dso)
            va = ip - bases[dso] + ib
            i = bisect.bisect_right(a2, va) - 1
            key = dso.rsplit('/', 1)[-1] + '!' + (n2[i] if i >= 0 else hex(va))
        else:
            key = dso.rsplit('/', 1)[-1]
        cnt[key] += 1
    total = sum(cnt.values())
    print('window %.2f s, samples per thread: %s' % (t_b - t_a, ', '.join('%d:%d' % kv for kv in per_tid.most_common(6))))
    print('thread %s: %d samples (%.2f s CPU at 250 Hz)' % ('all' if allthr else main_tid, total, total / 250.0))
    for k, v in cnt.most_common(top):
        print('%5.1f%%  %5d  %s' % (100.0 * v / total, v, k))


if __name__ == '__main__':
    main()
