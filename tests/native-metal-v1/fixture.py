import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent / 'fixture'
STAGES = [('compute','c_main'), ('vertex','v_main'), ('fragment','f_main')]
FLAGS = ['-std=metal3.0', '-O2', '-fno-fast-math']
SEEDS = (0, 0xfffffff0)
CLEAR = bytes([29, 61, 113, 255])

def digest(data):
    return hashlib.sha256(data).hexdigest()

def vectors():
    for shape, x, y in [('full',3,-3), ('inset',0.875,-0.875)]:
        yield shape + '.xy', struct.pack('<6f', -1, 1, x, 1, -1, y)
    for seed in SEEDS:
        prefix = '%08x' % seed
        inputs = [(seed + i) & 0xffffffff for i in range(64)]
        outputs = [(1664525 * x + 1013904223) & 0xffffffff for x in inputs]
        yield prefix + '.x', struct.pack('<64I', *inputs)
        yield prefix + '.y', struct.pack('<64I', *outputs)
        colors = [v.to_bytes(4, 'little')[:3] + b'\xff' for v in outputs]
        for shape in ('full','inset'):
            yield prefix + '.' + shape + '.rgba', b''.join(
                rgba if shape == 'full' or i % 8 + i // 8 <= 6 else CLEAR
                for i, rgba in enumerate(colors))

def rebuild(output):
    env = dict(os.environ, TMPDIR=str(output), CLANG_MODULE_CACHE_PATH=str(output / 'cache'))
    def run(*args):
        subprocess.run(['xcrun','-sdk','macosx',*args], cwd=ROOT, env=env, check=True)
    for stage, _ in STAGES:
        run('metal', *FLAGS, '-c', stage + '.metal', '-o', str(output / (stage + '.air')))
    run('metallib', *(str(output / (stage + '.air')) for stage, _ in STAGES),
        '-o', str(output / 'golden.metallib'))

def library_entries(lib):
    for stage, entry in STAGES:
        matches = []
        for i in range(len(lib) - 19):
            if lib[i:i+4] != bytes.fromhex('dec0170b'):
                continue
            offset, size = struct.unpack_from('<II', lib, i + 8)
            if offset < 20 or i + offset + size > len(lib):
                raise ValueError('invalid wrapper range')
            body = lib[i+offset:i+offset+size]
            if body[:4] == b'BC\xc0\xde' and entry.encode() in body:
                matches.append((i, lib[i:i+offset+size]))
        if len(matches) != 1:
            raise ValueError('unexpected metallib entry ' + entry)
        yield stage, matches[0]

def verify(output=None):
    manifest = (ROOT / 'fixture.json').read_bytes()
    if digest(manifest) != '5b4b668a29eaa3dbc2bb77dab57ea163135ca27c0bc49aba7ec809d933b045ca':
        raise ValueError('contract metadata mismatch')
    data = json.loads(manifest)
    expected = dict(vectors())
    for stage, _ in STAGES:
        name = stage + '.metal'
        expected[name] = (ROOT / name).read_bytes()
    if output is not None:
        rebuild(output)
        linked = (output / 'golden.metallib').read_bytes()
        expected['golden.metallib'] = linked
        for stage, (offset, air) in library_entries(linked):
            record = next(s for s in data['stages'] if s['stage'] == stage)
            name = stage + '.entry.air'
            if record['metallib_offset'] != offset or record['air'] != name:
                raise ValueError('stage metadata mismatch')
            expected[name] = air
    for name, blob in expected.items():
        if data['sha256'][name] != digest(blob):
            raise ValueError('toolchain or fixture mismatch: ' + name)
        path = ROOT / name
        if path.is_symlink() or (path.exists() and path.read_bytes() != blob):
            raise ValueError('refusing to replace ' + name)
    if output is not None:
        for name, blob in expected.items():
            if not (ROOT / name).exists():
                with (ROOT / name).open('xb') as stream:
                    stream.write(blob)
    print('PASS', len(expected), 'fixture digests, linked AIR', output is not None, 'GPU untested')

if __name__ == '__main__':
    if len(sys.argv) == 1:
        verify()
    elif sys.argv[1:] == ['--metal']:
        with tempfile.TemporaryDirectory() as directory:
            verify(Path(directory))
    else:
        raise SystemExit('usage: fixture.py [--metal]')
