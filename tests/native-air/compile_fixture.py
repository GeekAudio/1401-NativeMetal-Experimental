import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[2]
GOLDEN = ROOT / 'tests/native-metal-v1/fixture'
FRONTEND = ROOT / 'native/air/frontend.py'
MANIFEST_SHA = '5b4b668a29eaa3dbc2bb77dab57ea163135ca27c0bc49aba7ec809d933b045ca'
SOURCE_INPUTS_SHA = '131292b9e1768857ed3ed2cd94f14175e1d422521effc8d9601883cf1f5a5d8b'


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + '\n', encoding='utf-8')


def run_logged(argv, log, env):
    args = [str(arg) for arg in argv]
    print('$', shlex.join(args), file=log, flush=True)
    start = time.monotonic_ns()
    process = subprocess.run(args, stdout=log, stderr=subprocess.STDOUT, env=env)
    print(f'exit={process.returncode} elapsed_ns={time.monotonic_ns() - start}', file=log, flush=True)
    process.check_returncode()


def check_bindings(buffers, reflection, actual):
    resources = {buf['index']: buf for buf in buffers}
    arguments = [a for a in reflection['arguments'] if a['kind'] == 'buffer']
    if len(arguments) != len(buffers) or {a['index'] for a in arguments} != set(resources):
        raise ValueError('AIR resource slots differ from the fixture')
    for argument in arguments:
        expected = resources[argument['index']]
        if (argument['name'] != expected['resource'] or argument['used_access'] != expected['access']
                or argument['address_space'] != 1 or argument['type_align_size'] != expected['element_alignment']):
            raise ValueError(f"AIR resource mismatch for Metal slot {argument['index']}")
    if len(actual) != len(buffers) or {b['index'] for b in actual} != set(resources):
        raise ValueError('NAK binding set differs from AIR fixture')
    occupied = set()
    result = []
    for binding in actual:
        index = binding['index']
        cbuf = binding['cbuf']
        offset = binding['offset_bytes']
        if (binding['kind'] != 'global64' or binding['width_bytes'] != 8
                or type(cbuf) is not int or cbuf < 0 or type(offset) is not int
                or offset < 0 or offset % 8 or (cbuf, offset) in occupied):
            raise ValueError(f'invalid buffer binding for slot {index}')
        occupied.add((cbuf, offset))
        result.append(dict(binding, resource=resources[index]['resource']))
    return result


def git(*args):
    return subprocess.check_output(['git', '--no-optional-locks', '-C', ROOT, *args], text=True).strip()


def compile_fixture(args):
    manifest = GOLDEN / 'fixture.json'
    if sha(manifest) != MANIFEST_SHA or sha(args.source_inputs) != SOURCE_INPUTS_SHA:
        raise ValueError('unexpected fixture manifest or Mesa patch order')
    record = json.loads(manifest.read_text())
    stage = next(s for s in record['stages'] if s['stage'] == args.stage)
    air = GOLDEN / stage['air']
    air_sha = sha(air)
    if air_sha != record['sha256'][air.name]:
        raise ValueError('linked entry AIR digest mismatch')
    compiler_commit = git('rev-parse', 'HEAD')
    if git('status', '--porcelain', '--untracked-files=all', '--', 'native/air', 'tests/native-air'):
        raise ValueError('commit the compiler and fixture harness before producing handoff artifacts')
    receipt_path = args.backend.resolve().parent / 'backend-build.json'
    receipt = json.loads(receipt_path.read_text())
    mesa_commit = (ROOT / 'nvk/MESA_BASE').read_text().strip()
    if (receipt['backend_sha256'] != sha(args.backend)
            or receipt['backend_source_sha256'] != sha(ROOT / 'native/air/backend.c')
            or receipt['mesa_commit'] != mesa_commit or receipt['patchset_sha256'] != SOURCE_INPUTS_SHA):
        raise ValueError('backend binary, source or Mesa build receipt mismatch')
    if receipt['assertions'] is not True or receipt['validator_negative_status'] != 73:
        raise ValueError('missing live NIR validator control')
    out = args.output.resolve() / args.stage
    out.mkdir(parents=True, exist_ok=False)
    work = Path(tempfile.mkdtemp(prefix=f'.{args.stage}-compile-', dir=out.parent))
    env = {
        'PATH': os.defpath, 'LC_ALL': 'C', 'TMPDIR': str(work),
        'XDG_CACHE_HOME': str(work / 'cache'), 'PYTHONDONTWRITEBYTECODE': '1',
        'PYTHONNOUSERSITE': '1', 'DYLD_PRINT_LIBRARIES': '1',
    }
    frontend = work / 'frontend'
    backend = work / 'backend'
    backend.mkdir()
    options = {
        'gpu': 'GA102', 'sm': 86, 'mode': 'offline-native-only', 'stage': args.stage,
        'entrypoint': stage['entrypoint'], 'threads_per_group': stage.get('threads_per_group'),
        'backend_sha256': sha(args.backend), 'frontend_sha256': sha(FRONTEND),
        'decoder_sha256': sha(args.decoder),
        'decoder_llvm_sha256': sha(args.decoder.resolve().parent / 'air-runtime/libLLVM.dylib'),
        'compiler_commit': compiler_commit, 'cache': 'cold',
        'backend_receipt_sha256': sha(receipt_path),
    }
    write_json(out / 'options.json', options)
    with (out / 'compile.log').open('x') as log:
        run_logged([sys.executable, '-B', FRONTEND, air, '--stage', args.stage, '--entry',
                    stage['entrypoint'], '--decoder', args.decoder, '--output', frontend], log, env)
        compile_args = [args.backend, frontend / 'program.ir', backend]
        if args.stage == 'compute':
            compile_args.extend(['--local-size', *stage['threads_per_group']])
        run_logged(compile_args, log, env)
    for name in ('reflection.json', 'module.ll', 'program.ir'):
        shutil.copyfile(frontend / name, out / name)
    for name in ('backend.json', 'nir.txt', 'code.bin', 'nak.asm'):
        shutil.copyfile(backend / name, out / name)
    measured = json.loads((out / 'backend.json').read_text())
    reflection = json.loads((out / 'reflection.json').read_text())
    if (reflection['stage'], reflection['entrypoint'], reflection['air_sha256']) != (args.stage, stage['entrypoint'], air_sha):
        raise ValueError('AIR reflection disagrees with selected entry')
    if measured['nir_validated'] is not True:
        raise ValueError('backend did not validate NIR')
    if measured['stage'] != args.stage or measured['sm'] != options['sm']:
        raise ValueError('compiled shader stage or SM mismatch')
    if args.stage == 'compute' and measured['nak_info']['local_size'] != stage['threads_per_group']:
        raise ValueError('compiled workgroup dimensions differ from the dispatch contract')
    code = out / 'code.bin'
    nir = out / 'nir.txt'
    if not code.stat().st_size or not nir.stat().st_size:
        raise ValueError('empty native shader output')
    header = backend / 'header.bin'
    if header.exists():
        shutil.copyfile(header, out / 'header.bin')
    if args.stage != 'compute' and not header.exists():
        raise ValueError('missing graphics shader program header')
    fields = ('registers', 'barriers', 'shared_bytes', 'local_bytes', 'scratch_bytes',
              'code_alignment', 'entry_offset', 'io', 'nak_info')
    meta = {key: measured[key] for key in fields}
    numeric = ('registers', 'barriers', 'shared_bytes', 'local_bytes', 'scratch_bytes',
               'code_alignment', 'entry_offset')
    if any(type(meta[k]) is not int or meta[k] < 0 for k in numeric):
        raise ValueError('invalid NAK resource or code layout')
    alignment = meta['code_alignment']
    if not alignment or alignment & (alignment - 1) or meta['entry_offset'] % alignment:
        raise ValueError('invalid native code alignment')
    meta.update(
        contract=record['contract'], fixture_sha256=MANIFEST_SHA, stage=args.stage,
        entrypoint=stage['entrypoint'], air_sha256=air_sha, backend='air-nir-nak',
        gpu='GA102', sm=86, compiler_commit=compiler_commit,
        mesa_commit=mesa_commit,
        patchset_sha256=SOURCE_INPUTS_SHA, options_sha256=sha(out / 'options.json'),
        nir_validated=True, nir_sha256=sha(nir), code_sha256=sha(code),
        code_bytes=code.stat().st_size, header_sha256=sha(header) if header.exists() else None,
        header_bytes=header.stat().st_size if header.exists() else 0,
        threads_per_group=stage.get('threads_per_group'), buffers=stage['buffers'],
        bindings=check_bindings(stage['buffers'], reflection, measured['bindings']),
        relocations=measured['relocations'],
    )
    if meta['relocations'] or meta['entry_offset'] >= meta['code_bytes']:
        raise ValueError('unsupported relocation or entry offset')
    shutil.copyfile(args.source_inputs, out / 'source-inputs.txt')
    shutil.copyfile(receipt_path, out / 'backend-build.json')
    write_json(out / 'meta.json', meta)
    names = sorted(p for p in out.iterdir() if p.is_file())
    (out / 'SHA256SUMS').write_text(''.join(f'{sha(p)}  {p.name}\n' for p in names))
    print(f"{stage['stage']} {stage['entrypoint']} {meta['code_bytes']} code bytes {meta['code_sha256']}")


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--stage', choices=['compute', 'vertex', 'fragment'], required=True)
    parser.add_argument('--backend', type=Path, required=True)
    parser.add_argument('--decoder', type=Path, required=True)
    parser.add_argument('--source-inputs', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    compile_fixture(parser.parse_args())
