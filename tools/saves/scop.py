#!/usr/bin/env python3
"""Look into .scop saves (task 8, src/xrGame/save_file.h): layout, sizes, parts, and how many parts of each save the
one before it already had (what the co-op server stores anew per save). Needs python3-lzo (apt) only for --check.

    tools/saves/scop.py a.scop b.scop ...        # in order: each compared with the one before
    tools/saves/scop.py --check a.scop           # also decompress every part and check the checksums
"""
import hashlib, struct, sys, zlib

MAGIC, LEGACY = 0x32535258, 0xFFFFFFFF


def parse(data):
    magic = struct.unpack_from('<I', data, 0)[0]
    if magic == LEGACY:
        version, stream = struct.unpack_from('<II', data, 4)
        return {'layout': 'legacy', 'alife': version, 'stream': stream, 'parts': [(stream, data[12:], None)]}
    if magic != MAGIC:
        return {'layout': 'unknown'}
    fv, alife, stream, count, tcrc = struct.unpack_from('<5I', data, 4)
    at, parts = 24 + 12 * count, []
    for i in range(count):
        raw, packed, crc = struct.unpack_from('<3I', data, 24 + 12 * i)
        parts.append((raw, data[at:at + packed], crc))
        at += packed
    return {'layout': 'parts', 'file_version': fv, 'alife': alife, 'stream': stream, 'parts': parts,
            'table_ok': zlib.crc32(data[24:24 + 12 * count]) == tcrc}


def main(args):
    check = '--check' in args
    known = set()
    for name in [a for a in args if not a.startswith('--')]:
        data = open(name, 'rb').read()
        s = parse(data)
        if s['layout'] == 'unknown':
            print(f'{name}: not a save'); continue
        hashes = [hashlib.sha256(p).digest() for _, p, _ in s['parts']]
        new = [i for i, h in enumerate(hashes) if h not in known]
        new_bytes = sum(len(s['parts'][i][1]) for i in new)
        line = (f"{name}: {s['layout']}, ALIFE_VERSION {s['alife']}, {len(data)} bytes, stream {s['stream']}, "
                f"{len(s['parts'])} part(s)")
        if known:
            line += f", new vs the one before: {len(new)} part(s), {new_bytes} bytes ({100 * new_bytes / len(data):.1f}%)"
        if check:
            import lzo
            bad = 0
            for raw, packed, crc in s['parts']:
                if crc is not None and zlib.crc32(packed) != crc:
                    bad += 1; continue
                if len(lzo.decompress(packed, False, raw)) != raw:
                    bad += 1
            line += f", check: {'ok' if not bad and s.get('table_ok', True) else f'{bad} bad part(s)'}"
        print(line)
        known = set(hashes)


if __name__ == '__main__':
    main(sys.argv[1:])
