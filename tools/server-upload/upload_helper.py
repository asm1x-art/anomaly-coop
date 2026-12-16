#!/usr/bin/env python3
# Server side of upload-to-dev.ps1 (copied next to the upload as <target>/.upload/upload_helper.py and run over ssh).
# The PC sends <target>/.upload/manifest.tsv: one line per file, "size<TAB>sha256<TAB>path under the target" (UTF-8).
# Files arrive in <target>/.upload/in/ under their own names and go to their place only when size and sha256 match,
# so a file at its final path is always whole. Answers are manifest line numbers (ASCII, nothing to decode on the PC).
#
#   upload_helper.py check <target>            numbers of the files already in place (clears in/, manifest.sha256)
#   upload_helper.py finalize <target> N...    moves arrived files N... into place: "ok N" / "bad N <why>"
#   upload_helper.py done <target>             writes manifest.sha256 (sha256sum -c format) for finish-on-server.sh
import hashlib, json, os, shutil, sys

def load(target):
    up = os.path.join(target, '.upload')
    entries = []
    with open(os.path.join(up, 'manifest.tsv'), encoding='utf-8-sig') as f:
        for line in f:
            line = line.rstrip('\r\n')
            if not line:
                continue
            size, sha, rel = line.split('\t', 2)
            parts = rel.split('/')
            if rel.startswith('/') or '..' in parts or '' in parts:
                sys.exit(f'bad path in manifest: {rel!r}')
            entries.append((int(size), sha.lower(), rel))
    return up, entries

def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                return h.hexdigest()
            h.update(b)

class Cache:  # path -> [size, mtime_ns, sha256]: files that did not change are not read again
    def __init__(self, up):
        self.file = os.path.join(up, 'hashcache.json')
        try:
            with open(self.file, encoding='utf-8') as f:
                self.data = json.load(f)
        except (OSError, ValueError):
            self.data = {}

    def sha(self, path, rel):
        st = os.stat(path)
        hit = self.data.get(rel)
        if hit and hit[0] == st.st_size and hit[1] == st.st_mtime_ns:
            return hit[2]
        digest = sha256(path)
        self.data[rel] = [st.st_size, st.st_mtime_ns, digest]
        return digest

    def save(self):
        tmp = self.file + '.tmp'
        with open(tmp, 'w', encoding='utf-8') as f:
            json.dump(self.data, f)
        os.replace(tmp, self.file)

def main():
    cmd, target = sys.argv[1], sys.argv[2]
    up, entries = load(target)
    cache = Cache(up)
    incoming = os.path.join(up, 'in')
    if cmd == 'check':
        shutil.rmtree(incoming, ignore_errors=True)
        os.makedirs(incoming)
        try:  # an upload is under way: finish-on-server.sh waits for the new manifest.sha256 from 'done'
            os.remove(os.path.join(up, 'manifest.sha256'))
        except FileNotFoundError:
            pass
        for n, (size, sha, rel) in enumerate(entries, 1):
            path = os.path.join(target, rel)
            if os.path.isfile(path) and os.path.getsize(path) == size and cache.sha(path, rel) == sha:
                print(n, flush=True)
        cache.save()
    elif cmd == 'finalize':
        for n in map(int, sys.argv[3:]):
            size, sha, rel = entries[n - 1]
            src = os.path.join(incoming, os.path.basename(rel))
            if not os.path.isfile(src):
                print(f'bad {n} not arrived')
                continue
            if os.path.getsize(src) != size:
                print(f'bad {n} size {os.path.getsize(src)} != {size}')
                os.remove(src)
                continue
            got = sha256(src)
            if got != sha:
                print(f'bad {n} sha256 differs')
                os.remove(src)
                continue
            dst = os.path.join(target, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            os.replace(src, dst)
            st = os.stat(dst)
            cache.data[rel] = [st.st_size, st.st_mtime_ns, got]
            print(f'ok {n}')
        cache.save()
    elif cmd == 'done':
        tmp = os.path.join(up, 'manifest.sha256.tmp')
        with open(tmp, 'w', encoding='utf-8') as f:
            for size, sha, rel in entries:
                f.write(f'{sha}  {rel}\n')
        os.replace(tmp, os.path.join(up, 'manifest.sha256'))
        print(f'manifest: {len(entries)} files')
    else:
        sys.exit(f'unknown command {cmd}')

main()
