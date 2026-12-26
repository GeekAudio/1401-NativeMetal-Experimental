import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tests/native-metal-v1/fixture'
FRONT = ROOT / 'native/air/frontend.py'


def linked_entry(library):
    data = library.read_bytes()
    cursor = 0
    entries = []
    while (pos := data.find(b'\xde\xc0\x17\x0b', cursor)) >= 0:
        version, offset, size = struct.unpack_from('<III', data, pos + 4)
        end = pos + offset + size
        if version or offset < 20 or end > len(data) or data[pos + offset:pos + offset + 4] != b'BC\xc0\xde':
            raise ValueError('invalid single-entry test metallib')
        entries.append(data[pos:end])
        cursor = end
    if len(entries) != 1:
        raise ValueError('expected one AIR module in test metallib')
    return entries[0]


def build_apple(directory, env, multiplier):
    directory.mkdir()
    source = (FIXTURE / 'compute.metal').read_text().replace('1664525u', str(multiplier) + 'u')
    (directory / 'compute.metal').write_text(source)
    tool = ['xcrun', '-sdk', 'macosx']
    subprocess.run(tool + ['metal', '-std=metal3.0', '-O2', '-fno-fast-math', '-c',
                           'compute.metal', '-o', 'object.air'], cwd=directory, env=env, check=True)
    subprocess.run(tool + ['metallib', 'object.air', '-o', 'test.metallib'],
                   cwd=directory, env=env, check=True)
    air = directory / 'compute.entry.air'
    air.write_bytes(linked_entry(directory / 'test.metallib'))
    return air


def compile_air(directory, air, decoder, backend, env, entry='c_main', stage='compute', reject=False):
    front = directory / 'decoded'
    args = [sys.executable, '-B', FRONT, air, '--stage', stage, '--entry', entry,
            '--decoder', decoder, '--output', front]
    result = subprocess.run(args, capture_output=True, env=env)
    (directory / 'frontend.log').write_bytes(result.stdout + result.stderr)
    if reject:
        if result.returncode == 0:
            raise RuntimeError('unexpectedly accepted invalid AIR request')
        return
    result.check_returncode()
    compiled = directory / 'compiled'
    compiled.mkdir()
    with (directory / 'nak.log').open('xb') as log:
        subprocess.run([backend, front / 'program.ir', compiled, '--local-size', '32', '1', '1'], stdout=log,
                       stderr=subprocess.STDOUT, check=True, env=env)
    return {n: hashlib.sha256(p.read_bytes()).hexdigest()
            for n, p in [('air', air), ('program', front / 'program.ir'),
                         ('nir', compiled / 'nir.txt'), ('code', compiled / 'code.bin')]}


def check(args):
    out = args.output.resolve()
    out.mkdir()
    env = dict(os.environ, TMPDIR=str(out), CLANG_MODULE_CACHE_PATH=str(out / 'module-cache'),
               XDG_CACHE_HOME=str(out / 'cache'), PYTHONDONTWRITEBYTECODE='1')
    hashes = []
    for multiplier in (1664525, 1664527):
        path = out / str(multiplier)
        entry = build_apple(path, env, multiplier)
        hashes.append(compile_air(path, entry, args.decoder, args.backend, env))
    if any(hashes[0][k] == hashes[1][k] for k in hashes[0]):
        raise RuntimeError('changing only the Metal arithmetic constant did not propagate to every representation')
    air = FIXTURE / 'compute.entry.air'
    for name, stage, symbol in [('bad-entry', 'compute', 'no_such_kernel'),
                                ('bad-stage', 'vertex', 'c_main'),
                                ('damaged-wrapper', 'compute', 'c_main')]:
        directory = out / name
        directory.mkdir()
        payload = air
        if name == 'damaged-wrapper':
            payload = directory / 'invalid.air'
            payload.write_bytes(air.read_bytes()[:23])
        compile_air(directory, payload, args.decoder, args.backend, env, symbol, stage, reject=True)
    print(json.dumps({'changed_multiplier': hashes, 'rejected_inputs': 3}, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--backend', type=Path, required=True)
    parser.add_argument('--decoder', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    check(parser.parse_args())
