import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

from check_compute_variation import linked_entry
from test_frontend import check, rejection

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'native/air'))
from frontend import compile_entry, lower_module


SOURCE = """#include <metal_stdlib>
using namespace metal;
constant uint scale [[function_constant(23)]];
constant uint colorOffset [[function_constant(76)]];
kernel void tint_samples(device uint *dst [[buffer(7)]],
                         device const uint *src [[buffer(11)]],
                         uint tid [[thread_position_in_grid]]) {
    dst[tid] = src[tid] * scale + colorOffset;
}
"""


def specialize(scratch, decoder, backend):
    scratch.mkdir()
    environment = dict(os.environ, TMPDIR=str(scratch), CLANG_MODULE_CACHE_PATH=str(scratch / 'module-cache'),
                       XDG_CACHE_HOME=str(scratch / 'cache'), PYTHONDONTWRITEBYTECODE='1')
    (scratch / 'colors.metal').write_text(SOURCE)
    for args in (['metal', '-std=metal3.0', '-O2', '-fno-fast-math', '-c', 'colors.metal', '-o', 'colors.air'],
                 ['metallib', 'colors.air', '-o', 'colors.metallib']):
        subprocess.run(['xcrun', '--no-cache', '-sdk', 'macosx', *args], env=environment, cwd=scratch, check=True)
    air = scratch / 'colors.entry.air'
    air.write_bytes(linked_entry(scratch / 'colors.metallib'))
    scale = {'index': 23, 'type': 'uint', 'data': b'\x01\x02\x03\x04'}
    bias = {'index': 76, 'type': 'uint', 'data': (12345).to_bytes(4, 'little')}
    for case, constants in [('first', [scale, bias]), ('reversed', [bias, scale]),
                            ('changed', [dict(scale, data=(314159).to_bytes(4, 'little')), bias])]:
        dest = scratch / case
        dest.mkdir()
        front = dest / 'frontend'
        compile_entry(air, 'compute', 'tint_samples', decoder, front, constants, env=environment)
        out = dest / 'nak'
        out.mkdir()
        with (dest / 'backend.log').open('x') as log:
            subprocess.run([backend, front / 'program.ir', out, '--local-size', '32', '1', '1'],
                           env=environment, check=True, stdout=log, stderr=subprocess.STDOUT)
    first, reversed_run, changed = (scratch / name for name in ('first', 'reversed', 'changed'))
    for name in ('frontend/reflection.json', 'frontend/program.ir', 'nak/backend.json',
                 'nak/nir.txt', 'nak/nak.asm', 'nak/code.bin'):
        check((first / name).read_bytes() == (reversed_run / name).read_bytes(), 'order-independent ' + name)
    for name in ('frontend/program.ir', 'nak/nir.txt', 'nak/nak.asm', 'nak/code.bin'):
        check((first / name).read_bytes() != (changed / name).read_bytes(), 'specialization changes ' + name)
    reflected = json.loads((first / 'frontend/reflection.json').read_text())['function_constants']
    check([(c['index'], c['name'], c['type'], c['required'], c['data_hex']) for c in reflected] ==
          [(23, 'scale', 'uint', True, '01020304'), (76, 'colorOffset', 'uint', True, '39300000')],
          'required declarations and supplied little-endian bytes')
    ir = (first / 'frontend/program.ir').read_text()
    check({int(line.split()[2]) for line in ir.splitlines() if line.startswith('imm32 ')} == {67305985, 12345},
          'AIR initializer dataflow produces the supplied uint32 values')
    text = (first / 'frontend/module.ll').read_text()
    for descriptors, diagnostic in [
            ([scale], 'missing required'), ([scale, bias, bias], 'duplicate function constant index'),
            ([scale, bias, dict(scale, index=0)], 'absent from AIR'),
            ([dict(scale, type='int'), bias], 'four little-endian bytes'),
            ([dict(scale, data=b'\x00'), bias], 'four little-endian bytes'),
            ([dict(scale, index=True), bias], 'invalid or duplicate')]:
        rejection(lambda: lower_module(text, 'compute', 'tint_samples', descriptors), diagnostic)
    for needle, replacement, diagnostic in [
            ('i32 76, i1 true}', 'i32 76, i1 false}', 'unsupported function constant declaration'),
            ('align 4, !tbaa', 'align 2, !tbaa', 'unsupported function constant constructor mapping'),
            ('ptr null }]', 'ptr @wrong }]', 'AIR function constant constructor')]:
        mutated = text.replace(needle, replacement, 1)
        check(mutated != text, 'test mutated ' + needle)
        rejection(lambda: lower_module(mutated, 'compute', 'tint_samples', [scale, bias]), diagnostic)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--scratch', type=Path, required=True)
    parser.add_argument('--decoder', type=Path, required=True)
    parser.add_argument('--backend', type=Path, required=True)
    args = parser.parse_args()
    specialize(args.scratch.resolve(), args.decoder.resolve(), args.backend.resolve())
