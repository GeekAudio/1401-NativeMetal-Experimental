import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys

from check_compute_variation import linked_entry


ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tests/native-metal-v1/fixture'


def digest(data):
    return hashlib.sha256(data).hexdigest()


def required(condition, name):
    if not condition:
        raise AssertionError(name)


def make_air(directory, factor, bias, specialized):
    directory.mkdir()
    constants = ''
    if specialized:
        constants = ('constant uint laneFactor [[function_constant(13)]];\n'
                     'constant uint laneBias [[function_constant(4)]];\n')
        expression = 'source[i] * laneFactor + laneBias'
    else:
        expression = f'source[i] * {factor}u + {bias}u'
    source = f'''#include <metal_stdlib>
using namespace metal;
{constants}
kernel void shifted_slots(device const uint *source [[buffer(3)]],
                          device uint *target [[buffer(9)]],
                          uint i [[thread_position_in_grid]]) {{
    target[i] = {expression};
}}
'''
    (directory / 'variant.metal').write_text(source)
    env = dict(os.environ, TMPDIR=str(directory), CLANG_MODULE_CACHE_PATH=str(directory / 'cache'),
               XDG_CACHE_HOME=str(directory / 'xdg-cache'))
    commands = (['metal', '-std=metal3.0', '-O2', '-fno-fast-math', '-c', 'variant.metal', '-o', 'variant.air'],
                ['metallib', 'variant.air', '-o', 'variant.metallib'])
    with (directory / 'apple.log').open('xb') as log:
        for args in commands:
            subprocess.run(['xcrun', '--no-cache', '-sdk', 'macosx', *args], cwd=directory,
                           env=env, check=True, stdout=log, stderr=subprocess.STDOUT)
    air = linked_entry(directory / 'variant.metallib')
    (directory / 'linked.entry.air').write_bytes(air)
    return air


def uint_constant(index, value):
    return {'index': index, 'type': 'uint', 'data': value.to_bytes(4, 'little')}


def test(args):
    scratch = args.scratch.resolve()
    scratch.mkdir()
    work = scratch / 'service'
    work.mkdir()
    command = [sys.executable, '-B', ROOT / 'native/air/compile_request.py', '--scratch', work,
               '--backend', args.backend.resolve(), '--decoder', args.decoder.resolve()]
    results = {}

    def invoke(name, request, expect_ok=True):
        case = scratch / name
        case.mkdir()
        payload = plistlib.dumps(request, fmt=plistlib.FMT_BINARY)
        (case / 'request.plist').write_bytes(payload)
        proc = subprocess.run(command, input=payload, capture_output=True, cwd=case, timeout=90)
        (case / 'response.plist').write_bytes(proc.stdout)
        (case / 'stderr.log').write_bytes(proc.stderr)
        required(proc.stdout.startswith(b'bplist00'), name + ' binary plist response')
        response = plistlib.loads(proc.stdout)
        required(response.get('version') == 1 and response.get('ok') is expect_ok, name + ' ' + str(response.get('error')))
        required((proc.returncode == 0) == expect_ok, name + ' exit status')
        if expect_ok:
            required(response['contract'] == '1401.native.compiler.v1', name + ' caller contract')
            required((response['backend'], response['gpu'], response['sm']) == ('air-nir-nak', 'GA102', 86), name + ' target')
            required(isinstance(response['cache_key'], str)
                     and response['cache_key'].startswith('1401.native.air-nir-nak.v1.'), name + ' native cache identity')
            required(all(type(response[k]) is bytes for k in ('nir', 'code', 'header')), name + ' output byte types')
            required(response['code'] and response['nir'], name + ' nonempty shader payloads')
            required(response['blob_sha256'] == {k: digest(response[k]) for k in ('nir', 'code', 'header')},
                     name + ' output digests')
            required((response['stage'], response['entrypoint'], response['air_sha256']) ==
                     (request['stage'], request['entrypoint'], digest(request['air'])), name + ' selected AIR identity')
            results[name] = {k + '_sha256': digest(response[k]) for k in ('nir', 'code', 'header')}
            results[name]['cache_key'] = response['cache_key']
        else:
            required(type(response.get('error')) is str and response['error'], name + ' explicit diagnostic')
            required('code' not in response and 'cache_key' not in response, name + ' partial result')
            results[name] = {'exit_status': proc.returncode, 'error': response['error']}
        return response

    manifest = json.loads((FIXTURE / 'fixture.json').read_text())
    for row in manifest['stages']:
        stage = row['stage']
        request = dict(version=1, stage=stage, entrypoint=row['entrypoint'], function_constants=[],
                       air=(FIXTURE / row['air']).read_bytes())
        if stage == 'compute':
            request['threads_per_group'] = row['threads_per_group']
        result = invoke('replay-' + stage, request)
        reference = args.prior / stage
        for key, filename in [('nir', 'nir.txt'), ('code', 'code.bin'), ('header', 'header.bin')]:
            path = reference / filename
            expected = b'' if stage == 'compute' and key == 'header' else path.read_bytes()
            required(result[key] == expected, f'{stage} {key} differs from accepted compiler')
        old_layout = json.loads((reference / 'backend.json').read_text())
        layout = result['layout']
        for key in ('registers', 'barriers', 'shared_bytes', 'local_bytes', 'scratch_bytes',
                    'entry_offset', 'code_alignment', 'relocations', 'io', 'nak_info'):
            required(layout[key] == old_layout[key], f'{stage} {key} differs from accepted layout')
        old_bindings = old_layout['bindings']
        required(len(layout['bindings']) == len(old_bindings), stage + ' reflected buffer count')
        for actual, expected in zip(layout['bindings'], old_bindings):
            required(all(actual[k] == v for k, v in expected.items()), stage + ' reflected buffer binding')

    factor, bias = 4099, 23
    literal = make_air(scratch / 'metal-literal', factor, bias, False)
    parameterized = make_air(scratch / 'metal-constants', factor, bias, True)
    req = dict(version=1, stage='compute', entrypoint='shifted_slots', air=literal,
               function_constants=[], threads_per_group=[32, 1, 1])
    reference = invoke('literal', req)
    binding = [(b['index'], b['cbuf'], b['offset_bytes'], b['width_bytes']) for b in reference['layout']['bindings']]
    required(sorted(binding) == [(3, 1, 24, 8), (9, 1, 72, 8)], 'real caller buffer slots')
    constants = [uint_constant(13, factor), uint_constant(4, bias)]
    specialized = dict(req, air=parameterized, function_constants=constants)
    base = invoke('specialized', specialized)
    required(base['code'] == reference['code'], 'uint specialization differs from literal shader')
    reflected = [(c['index'], c['type'], c['data_hex']) for c in base['reflection']['function_constants']]
    required(sorted(reflected) == [(4, 'uint', '17000000'), (13, 'uint', '03100000')], 'applied function constants')
    required(base['cache_key'] != reference['cache_key'], 'different linked AIR shares cache identity')
    reverse = invoke('reordered-constants', dict(specialized, function_constants=list(reversed(constants))))
    repeat = invoke('fresh-process', specialized)
    for key in ('cache_key', 'nir', 'code', 'header', 'layout'):
        required(reverse[key] == base[key], 'canonical constant ordering changed ' + key)
        required(repeat[key] == base[key], 'identical request changed ' + key)
    changed = invoke('changed-value', dict(specialized, function_constants=[uint_constant(13, 4103), constants[1]]))
    required(changed['code'] != base['code'] and changed['cache_key'] != base['cache_key'], 'changed constant ignored')
    other_shape = invoke('changed-group', dict(req, threads_per_group=[16, 1, 1]))
    required(other_shape['code'] != reference['code'] and other_shape['cache_key'] != reference['cache_key'],
             'changed workgroup ignored')
    reuse = dict(specialized, cache_policy='reuse')
    namespace, suffix = base['cache_key'].rsplit('.', 1)
    stored = work / namespace / (suffix + '.plist')
    required(not stored.exists(), 'cold request wrote a cache record')
    legacy_folder = work / 'spvcache'
    legacy_folder.mkdir()
    legacy = legacy_folder / (suffix + '.kernel.sha256-' + '0' * 64 + '-u2-p5.c3.spv')
    legacy_bytes = b'\x03\x02\x23\x07legacy-cache-sentinel'
    legacy.write_bytes(legacy_bytes)
    legacy_stat = legacy.stat()
    miss = invoke('native-cache-store', reuse)
    hit = invoke('native-cache-reuse', reuse)
    required((base['cache_status'], miss['cache_status'], hit['cache_status']) == ('cold', 'miss', 'hit'),
             'unexpected native cache sequence')
    for artifact in ('cache_key', 'code', 'nir', 'header', 'layout'):
        required(base[artifact] == miss[artifact] == hit[artifact], 'native cache changed ' + artifact)
    required(legacy.read_bytes() == legacy_bytes and legacy.stat().st_mtime_ns == legacy_stat.st_mtime_ns,
             'legacy cache sentinel was modified')
    (scratch / 'healthy-cache.plist').write_bytes(stored.read_bytes())
    stored.write_bytes(b'truncated native cache')
    negatives = {
        'corrupt-native-cache': reuse,
        'unknown-version': dict(req, version=2),
        'wrong-stage': dict(req, stage='fragment'),
        'wrong-entry': dict(req, entrypoint='c_main'),
        'truncated-air': dict(req, air=literal[:20]),
        'missing-constant': dict(specialized, function_constants=[constants[0]]),
        'unexpected-constant': dict(req, function_constants=constants),
        'constant-type': dict(specialized, function_constants=[dict(constants[0], type='float'), constants[1]]),
        'duplicate-index': dict(specialized, function_constants=constants + [constants[1]]),
        'wrong-width': dict(specialized, function_constants=[dict(constants[0], data=b'\0'), constants[1]]),
    }
    for name, invalid in negatives.items():
        invoke(name, invalid, False)
    (scratch / 'results.json').write_text(json.dumps(results, indent=2, sort_keys=True) + '\n')
    print(f'PASS {len(results)} caller cases, including {len(negatives)} rejected requests and three accepted reference replays')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    for name in ('backend', 'decoder', 'scratch', 'prior'):
        parser.add_argument('--' + name, type=Path, required=True)
    test(parser.parse_args())
