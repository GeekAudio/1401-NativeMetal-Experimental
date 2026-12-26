import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import stat
import subprocess
import sys
import tempfile


sys.path.insert(0, str(Path(__file__).resolve().parent))
from frontend import compile_entry
from build_backend import MESA, PATCHSET


VERSION = 1
CONTRACT = '1401.native.compiler.v1'
NAMESPACE = '1401.native.air-nir-nak.v1'
MAX_FRAME = 64 * 1024 * 1024


def require(condition, message):
    if not condition:
        raise ValueError(message)


def pack(data):
    return plistlib.dumps(data, fmt=plistlib.FMT_BINARY, sort_keys=True)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_digest(path):
    context = hashlib.sha256()
    with path.open('rb') as stream:
        while block := stream.read(1 << 20):
            context.update(block)
    return context.hexdigest()


def validate_request(request):
    keys = {'version', 'air', 'stage', 'entrypoint', 'function_constants'}
    require(type(request) is dict and keys <= request.keys()
            and request.keys() <= keys | {'threads_per_group', 'cache_policy'}, 'invalid request fields')
    require(type(request['version']) is int and request['version'] == VERSION, 'unsupported compiler version')
    stage = request['stage']
    require(stage in ('compute', 'vertex', 'fragment'), 'unsupported stage')
    require(type(request['entrypoint']) is str and re.fullmatch(r'[-A-Za-z$._0-9]+', request['entrypoint']),
            'invalid entrypoint')
    require(type(request['air']) is bytes and 20 <= len(request['air']) <= MAX_FRAME, 'invalid AIR payload')
    require(request.get('cache_policy', 'cold') in ('cold', 'reuse'), 'unsupported cache policy')
    local = request.get('threads_per_group')
    if stage == 'compute':
        require(type(local) is list and len(local) == 3 and all(type(x) is int and x > 0 for x in local)
                and local[2] <= 64 and local[0] * local[1] * local[2] <= 1024,
                'invalid GA102 workgroup dimensions')
    else:
        require('threads_per_group' not in request, 'graphics stage cannot specify workgroup dimensions')
    constants = request['function_constants']
    require(type(constants) is list, 'invalid function constant array')
    indices = set()
    for c in constants:
        require(type(c) is dict and c.keys() == {'index', 'type', 'data'}, 'invalid function constant fields')
        i = c['index']
        require(type(i) is int and 0 <= i <= 65535 and i not in indices, 'invalid or duplicate constant index')
        require(c['type'] == 'uint' and type(c['data']) is bytes and len(c['data']) == 4,
                'unsupported function constant type or width')
        indices.add(i)
    descriptor = {k: request[k] for k in ('version', 'stage', 'entrypoint')}
    descriptor['air_sha256'] = digest(request['air'])
    descriptor['function_constants'] = sorted(constants, key=lambda c: c['index'])
    if stage == 'compute':
        descriptor['threads_per_group'] = local
    return descriptor


def tool_identity(backend, decoder):
    receipt_path = backend.parent / 'backend-build.json'
    receipt_data = receipt_path.read_bytes()
    receipt = json.loads(receipt_data)
    backend_hash = file_digest(backend)
    require(receipt['backend_sha256'] == backend_hash and receipt['assertions'] is True
            and receipt['validator_negative_status'] == 73 and receipt['mesa_commit'] == MESA
            and receipt['patchset_sha256'] == PATCHSET, 'backend build identity or NIR validator mismatch')
    directory = Path(__file__).resolve().parent
    runtime = decoder.parent / 'air-runtime'
    return {
        'contract': CONTRACT, 'backend': 'air-nir-nak', 'gpu': 'GA102', 'sm': 86,
        'mesa_commit': MESA, 'patchset_sha256': PATCHSET, 'backend_sha256': backend_hash,
        'backend_receipt_sha256': digest(receipt_data), 'worker_sha256': file_digest(Path(__file__)),
        'frontend_sha256': file_digest(directory / 'frontend.py'),
        'decoder_sha256': file_digest(decoder), 'llvm_sha256': file_digest(runtime / 'libLLVM.dylib'),
        'zstd_sha256': file_digest(runtime / 'libzstd.1.dylib'),
        'python': sys.version, 'python_executable_sha256': file_digest(Path(sys.executable)),
    }


def compile_native(air, descriptor, identity, key, decoder, backend, scratch):
    with tempfile.TemporaryDirectory(prefix='air-request-', dir=scratch) as work:
        work = Path(work)
        source = work / 'request.air'
        source.write_bytes(air)
        front = work / 'front'
        out = work / 'nak'
        out.mkdir()
        env = {'PATH': os.defpath, 'LC_ALL': 'C', 'TMPDIR': str(work),
               'XDG_CACHE_HOME': str(work / 'cache')}
        compile_entry(source, descriptor['stage'], descriptor['entrypoint'], decoder, front,
                      descriptor['function_constants'], env=env)
        args = [backend, front / 'program.ir', out]
        local = descriptor.get('threads_per_group')
        if local:
            args.extend(['--local-size', *(str(x) for x in local)])
        proc = subprocess.run(args, capture_output=True, env=env, timeout=60)
        if proc.returncode:
            raise ValueError('NAK rejected shader: ' + proc.stderr[-2048:].decode(errors='replace'))
        reflection = json.loads((front / 'reflection.json').read_text())
        layout = json.loads((out / 'backend.json').read_text())
        require((reflection['air_sha256'], reflection['entrypoint'], reflection['stage'])
                == (descriptor['air_sha256'], descriptor['entrypoint'], descriptor['stage']),
                'AIR reflection mismatch')
        require(layout['nir_validated'] is True and layout['sm'] == 86
                and layout['stage'] == descriptor['stage'] and layout['relocations'] == [],
                'unexpected NAK stage, target or relocation')
        require(not local or layout['nak_info']['local_size'] == local, 'compiled local size mismatch')
        resources = {a['index']: a for a in reflection['arguments'] if a['kind'] == 'buffer'}
        bindings = layout['bindings']
        require(len(bindings) == len(resources) and {b['index'] for b in bindings} == set(resources),
                'shader binding and AIR reflection disagree')
        for b in bindings:
            b['resource'] = resources[b['index']]['name']
            b['access'] = resources[b['index']]['used_access']
        nir = (out / 'nir.txt').read_bytes()
        code = (out / 'code.bin').read_bytes()
        header_file = out / 'header.bin'
        header = header_file.read_bytes() if header_file.exists() else b''
        require(nir and code and 0 <= layout['entry_offset'] < len(code)
                and len(header) == (0 if local else 128), 'invalid shader artifact')
        blobs = {'code': code, 'header': header, 'nir': nir}
        return dict(ok=True, contract=CONTRACT, version=VERSION, gpu='GA102', sm=86, backend='air-nir-nak',
                    cache_key=key, stage=descriptor['stage'], entrypoint=descriptor['entrypoint'],
                    air_sha256=descriptor['air_sha256'], input=descriptor, toolchain=identity,
                    blob_sha256={k: digest(v) for k, v in blobs.items()}, reflection=reflection,
                    layout=layout, **blobs)


def load_cached(path, key, descriptor, identity):
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except FileNotFoundError:
        return None
    with os.fdopen(fd, 'rb') as cached:
        st = os.fstat(cached.fileno())
        require(stat.S_ISREG(st.st_mode) and st.st_uid == os.getuid() and not st.st_mode & 0o077
                and 32 < st.st_size <= MAX_FRAME, 'invalid native compiler cache record')
        data = cached.read(MAX_FRAME + 1)
    require(32 < len(data) <= MAX_FRAME and hashlib.sha256(data[32:]).digest() == data[:32],
            'native compiler cache checksum mismatch')
    result = plistlib.loads(data[32:], fmt=plistlib.FMT_BINARY)
    require(result['ok'] is True and result['contract'] == CONTRACT and result['cache_key'] == key
            and result['input'] == descriptor and result['toolchain'] == identity,
            'native compiler cache identity mismatch')
    require(all(digest(result[name]) == result['blob_sha256'][name] for name in ('code', 'nir', 'header')),
            'native compiler cache artifact mismatch')
    return result


def publish_cached(path, result):
    payload = pack(result)
    require(len(payload) + 32 <= MAX_FRAME, 'compiler output exceeds cache record limit')
    with tempfile.NamedTemporaryFile(dir=path.parent) as tmp:
        tmp.write(hashlib.sha256(payload).digest())
        tmp.write(payload)
        tmp.flush()
        try:
            os.link(tmp.name, path)
        except FileExistsError:
            winner = load_cached(path, result['cache_key'], result['input'], result['toolchain'])
            require(winner == result, 'conflicting native compilation results')


def execute(request, decoder, backend, scratch):
    descriptor = validate_request(request)
    identity = tool_identity(backend, decoder)
    key_hash = digest(pack({'namespace': NAMESPACE, 'input': descriptor, 'toolchain': identity}))
    key = NAMESPACE + '.' + key_hash
    cache = None
    if request.get('cache_policy') == 'reuse':
        folder = scratch / NAMESPACE
        folder.mkdir(mode=0o700, exist_ok=True)
        st = folder.lstat()
        require(stat.S_ISDIR(st.st_mode) and st.st_uid == os.getuid() and not st.st_mode & 0o077,
                'expected a private native compiler cache directory')
        cache = folder / (key_hash + '.plist')
        cached = load_cached(cache, key, descriptor, identity)
        if cached is not None:
            return dict(cached, cache_status='hit')
    result = compile_native(request['air'], descriptor, identity, key, decoder, backend, scratch)
    if cache is not None:
        publish_cached(cache, result)
    return dict(result, cache_status='miss' if cache is not None else 'cold')


def main():
    parser = argparse.ArgumentParser()
    for field in ('backend', 'decoder', 'scratch'):
        parser.add_argument('--' + field, type=Path, required=True)
    args = parser.parse_args()
    try:
        frame = sys.stdin.buffer.read(MAX_FRAME + 1)
        require(len(frame) <= MAX_FRAME, 'compiler request exceeds frame limit')
        request = plistlib.loads(frame, fmt=plistlib.FMT_BINARY)
        result = execute(request, args.decoder.resolve(strict=True), args.backend.resolve(strict=True),
                         args.scratch.resolve(strict=True))
        reply = pack(result)
        require(len(reply) <= MAX_FRAME, 'compiler reply exceeds frame limit')
    except (ValueError, KeyError, TypeError, OverflowError, RecursionError, OSError,
            plistlib.InvalidFileException, subprocess.SubprocessError) as exc:
        reply = pack({'ok': False, 'version': VERSION, 'error': str(exc) or type(exc).__name__})
        sys.stdout.buffer.write(reply)
        return 1
    sys.stdout.buffer.write(reply)
    return 0


if __name__ == '__main__':
    sys.exit(main())
