import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tests/native-metal-v1/fixture'
sys.path.insert(0, str(ROOT / 'native/air'))
from frontend import UnsupportedAir, compile_entry, lower_module


def check(condition, what):
    if not condition:
        raise AssertionError(what)
    print('PASS', what)


def rejection(fn, diagnostic):
    try:
        fn()
    except UnsupportedAir as error:
        check(diagnostic in str(error), f'refusal: {diagnostic}')
    else:
        raise AssertionError('accepted unsupported input: ' + diagnostic)


def read_json(path):
    return json.loads(path.read_text())


def compile_mutation(scratch, decoder):
    source = (FIXTURE / 'compute.metal').read_text()
    changes = {'c_main(': 'different_entry(', 'buffer(0)': 'buffer(11)',
               'buffer(1)': 'buffer(7)', '1664525u': '4099u', '1013904223u': '12345u'}
    for original, replacement in changes.items():
        if source.count(original) != 1:
            raise ValueError('fixture source changed: ' + original)
        source = source.replace(original, replacement)
    (scratch / 'edited.metal').write_text(source)
    env = dict(os.environ, TMPDIR=str(scratch), CLANG_MODULE_CACHE_PATH=str(scratch / 'modules'),
               XDG_CACHE_HOME=str(scratch / 'cache'))
    for args in (['metal', '-std=metal3.0', '-O2', '-fno-fast-math', '-c', 'edited.metal', '-o', 'edited.air'],
                 ['metallib', 'edited.air', '-o', 'edited.metallib']):
        subprocess.run(['xcrun', '--no-cache', '-sdk', 'macosx', *args], env=env, cwd=scratch, check=True)
    library = (scratch / 'edited.metallib').read_bytes()
    wrapper = bytes.fromhex('dec0170b')
    check(library[:4] == b'MTLB' and library.count(wrapper) == 1, 'one linked mutated AIR entry')
    start = library.index(wrapper)
    offset, size = struct.unpack_from('<II', library, start + 8)
    extracted = scratch / 'edited.entry.air'
    extracted.write_bytes(library[start:start + offset + size])
    output = scratch / 'changed'
    compile_entry(extracted, 'compute', 'different_entry', decoder, output)
    ir = (output / 'program.ir').read_text().splitlines()
    records = [line.split() for line in ir]
    check([int(op[2]) for op in records if op[0] == 'buffer'] == [11, 7], 'sparse Metal slots survive lowering')
    check({int(op[2]) for op in records if op[0] == 'imm32'} == {4099, 12345}, 'changed AIR immediates survive lowering')
    args = read_json(output / 'reflection.json')['arguments']
    check([(arg['argument'], arg['index'], arg['used_access']) for arg in args if arg['kind'] == 'buffer'] ==
          [(0, 11, 'read'), (1, 7, 'write')], 'argument ordinal, binding slot and effective access stay distinct')


def test_frontend(scratch, decoder):
    scratch.mkdir(exist_ok=False)
    manifest = read_json(FIXTURE / 'fixture.json')
    for row in manifest['stages']:
        stage, entry, air = row['stage'], row['entrypoint'], row['air']
        output = scratch / stage
        compile_entry(FIXTURE / air, stage, entry, decoder, output)
        reflection = read_json(output / 'reflection.json')
        check(reflection['air_sha256'] == manifest['sha256'][air], stage + ' input identity')
        expected = [(b['resource'], b['index'], b['access'], b['element_alignment']) for b in row['buffers']]
        observed = [(a['name'], a['index'], a['used_access'], a['type_align_size'])
                    for a in reflection['arguments'] if a['kind'] == 'buffer']
        check(expected == observed, stage + ' reflected resource ABI')
    src = (scratch / 'compute/module.ll').read_text()
    rejection(lambda: lower_module(src, 'fragment', 'c_main'), '!air.fragment')
    rejection(lambda: lower_module(src, 'compute', 'missing_entry'), 'AIR entry')
    rejection(lambda: lower_module(src.replace(' mul i32 ', ' udiv i32 '), 'compute', 'c_main'),
              'unsupported AIR instruction')
    rejection(lambda: lower_module(src.replace('!"air.location_index", i32 1,', '!"air.location_index", i32 0,'),
                                   'compute', 'c_main'), 'duplicate global buffer')
    rejection(lambda: lower_module(src.replace('!"air.read_write"', '!"air.read"'), 'compute', 'c_main'),
              'violates AIR declaration')
    rejection(lambda: lower_module(src + '\n!air.function_constants = !{}\n', 'compute', 'c_main'),
              'function constant specialization')
    vs = (scratch / 'vertex/module.ll').read_text()
    rejection(lambda: lower_module(vs.replace('ret <4 x float> %7', 'ret <4 x float> %6'), 'vertex', 'v_main'),
              'undefined operand of position_out')
    damaged = scratch / 'damaged.entry.air'
    damaged.write_bytes((FIXTURE / 'compute.entry.air').read_bytes()[:-1])
    rejection(lambda: compile_entry(damaged, 'compute', 'c_main', decoder, scratch / 'invalid'),
              'invalid or untrimmed')
    compile_mutation(scratch, decoder)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Exercise the native AIR frontend on linked Metal entries.')
    parser.add_argument('--scratch', type=Path, required=True)
    parser.add_argument('--decoder', type=Path, required=True)
    args = parser.parse_args()
    test_frontend(args.scratch.resolve(), args.decoder.resolve())
