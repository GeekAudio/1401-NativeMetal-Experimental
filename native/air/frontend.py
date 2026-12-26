import argparse
import hashlib
import json
import math
import re
import struct
import subprocess
from dataclasses import dataclass
from pathlib import Path


class UnsupportedAir(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise UnsupportedAir(message)


SYMBOL = r'[-A-Za-z$._0-9]+'
SSA = r'%' + SYMBOL
TYPE = r'(?:ptr addrspace\(1\)|i32|i64|float|<[24] x (?:float|i32)>)'
POINTER = 'ptr addrspace(1)'
STAGE_TAG = {'compute': 'kernel', 'vertex': 'vertex', 'fragment': 'fragment'}


def split_fields(text):
    if not text:
        return []
    fields = []
    begin = depth = 0
    quoted = False
    for pos, ch in enumerate(text):
        if ch == '"':
            quoted = not quoted
        elif not quoted:
            if ch in '<({[':
                depth += 1
            elif ch in '>)}]':
                depth -= 1
                require(depth >= 0, 'unbalanced operand delimiters')
            elif ch == ',' and depth == 0:
                fields.append(text[begin:pos].strip())
                begin = pos + 1
    require(not quoted and depth == 0, 'unterminated operand')
    fields.append(text[begin:].strip())
    return fields


def scalar_type(ty):
    vector = re.fullmatch(r'<([24]) x (float|i32)>', ty)
    return (vector[2], int(vector[1])) if vector else (ty, 1)


def typed(text):
    match = re.fullmatch(rf'({TYPE}) (.+)', text)
    require(match, 'unsupported typed operand: ' + text)
    return match.groups()


def single_match(pattern, text, label):
    values = re.findall(pattern, text, re.MULTILINE)
    require(len(values) == 1, 'missing or ambiguous ' + label)
    return values[0]


def positive_alignment(value):
    return value > 0 and value & (value - 1) == 0 and value <= 2**31


def constant_bindings(text, nodes, supplied):
    require(isinstance(supplied, (tuple, list)), 'expected a function constant sequence')
    values = {}
    for item in supplied:
        require(isinstance(item, dict) and set(item) == {'index', 'type', 'data'},
                'invalid function constant descriptor')
        index = item['index']
        require(type(index) is int and 0 <= index <= 65535 and index not in values,
                'invalid or duplicate function constant index')
        require(item['type'] == 'uint' and type(item['data']) is bytes and len(item['data']) == 4,
                'expected four little-endian bytes for uint function constant')
        values[index] = item['data']
    tables = {key for key in nodes if key.startswith('!air.function_constant')}
    if not tables:
        require(not values, 'supplied function constant is absent from AIR')
        require('@llvm.global_ctors =' not in text, 'unsupported static initializer')
        return {}, []
    require(tables == {'!air.function_constants'} and nodes['!air.function_constants'],
            'unsupported function constant specialization metadata')
    initializers = {}
    declared = {}
    for ref in split_fields(nodes['!air.function_constants']):
        row = re.fullmatch(rf'ptr addrspace\(2\) (@{SYMBOL}), !"uint", !"([A-Za-z_]\w*)", i32 (\d+), i1 true',
                           nodes.get(ref, ''))
        require(row, 'unsupported function constant declaration')
        src, name, index = row[1], row[2], int(row[3])
        require(index not in declared and src not in initializers, 'duplicate AIR function constant')
        require(index in values, f'missing required uint function constant {index}')
        single_match(rf'^{re.escape(src)} = internal unnamed_addr addrspace\(2\) externally_initialized '
                     r'constant i32 undef, section "air\.fc_initializer", align 4$', text, 'AIR initializer ' + src)
        initializers[src] = int.from_bytes(values[index], 'little')
        declared[index] = {'index': index, 'name': name, 'type': 'uint', 'required': True,
                           'data_hex': values[index].hex()}
    require(values.keys() == declared.keys(), 'supplied function constant is absent from AIR')
    ctor = single_match(r'^@llvm\.global_ctors = appending global \[1 x \{ i32, ptr, ptr \}\] '
                        rf'\[\{{ i32, ptr, ptr \}} \{{ i32 65535, ptr (@{SYMBOL}), ptr null \}}]$',
                        text, 'AIR function constant constructor')
    body = single_match(rf'^define internal void {re.escape(ctor)}\(\) (?:#\d+ )?'
                        r'section "air\.static_init" \{\n([^}]*)^\}$', text, 'AIR static initializer')
    lines = [line.strip() for line in body.splitlines() if line.strip()]
    require(len(lines) == 2 * len(declared) + 1 and lines[-1] == 'ret void',
            'unsupported function constant constructor instructions')
    aliases = {}
    for load, store in zip(lines[0:-1:2], lines[1:-1:2]):
        read = re.fullmatch(rf'({SSA}) = load i32, ptr addrspace\(2\) (@{SYMBOL}), align 4(?:, !tbaa !\d+)?', load)
        write = re.fullmatch(rf'store i32 ({SSA}), ptr addrspace\(2\) (@{SYMBOL}), align 4(?:, !tbaa !\d+)?', store)
        require(read and write and read[1] == write[1] and read[2] in initializers
                and write[2] not in aliases, 'unsupported function constant constructor mapping')
        single_match(rf'^{re.escape(write[2])} = internal unnamed_addr addrspace\(2\) global i32 undef, align 4$',
                     text, 'AIR specialized global ' + write[2])
        aliases[write[2]] = initializers.pop(read[2])
    return aliases, [declared[k] for k in sorted(declared)]


def metadata(text, stage, entry, constants):
    nodes = {}
    for key, body in re.findall(r'^(![A-Za-z0-9._]+) = !\{(.*)\}$', text, re.MULTILINE):
        require(key not in nodes, 'duplicate metadata ' + key)
        nodes[key] = body

    def fields(ref):
        require(ref in nodes, 'missing metadata ' + ref)
        return split_fields(nodes[ref])

    def number(token):
        result = re.fullmatch(r'i32 (\d+)', token)
        require(result, 'unsupported metadata integer ' + token)
        return int(result[1])

    def name(token):
        result = re.fullmatch(r'!"([A-Za-z_][A-Za-z_0-9.]*)"', token)
        require(result, 'unsupported metadata string ' + token)
        return result[1]

    triple = single_match(r'^target triple = "([^"]+)"$', text, 'target triple')
    require(re.fullmatch(r'air64_v28-apple-macosx\d+\.\d+\.\d+', triple), 'unsupported triple ' + triple)
    layout = single_match(r'^target datalayout = "([^"]+)"$', text, 'data layout')
    parts = layout.split('-')
    require(parts[0] == 'e' and 'p:64:64:64' in parts and 'i32:32:32' in parts
            and 'v64:64:64' in parts and not any(p.startswith('p1:') for p in parts),
            'unsupported AIR data layout ' + layout)
    versions = fields('!air.version')
    require(len(versions) == 1 and fields(versions[0]) == ['i32 2', 'i32 8', 'i32 0'],
            'unsupported AIR version')
    language = fields('!air.language_version')
    require(len(language) == 1 and fields(language[0]) == ['!"Metal"', 'i32 3', 'i32 0', 'i32 0'],
            'unsupported AIR language version')
    constant_values, declarations = constant_bindings(text, nodes, constants)
    entries = [fields(ref) for ref in fields('!air.' + STAGE_TAG[stage])]
    selected = [record for record in entries if record and record[0] == 'ptr @' + entry]
    require(len(selected) == 1 and len(selected[0]) == 3, 'missing or unsupported AIR entry ' + entry)
    output_rows = [fields(ref) for ref in fields(selected[0][1])]
    outputs = []
    if stage == 'compute':
        require(not output_rows, 'unsupported compute outputs')
    else:
        require(len(output_rows) == 1, 'unsupported stage output count')
        row = output_rows[0]
        if stage == 'vertex':
            require(row == ['!"air.position"', '!"air.arg_type_name"', '!"float4"'],
                    'unsupported vertex output')
            outputs.append({'kind': 'position'})
        else:
            require(len(row) == 5 and row[0] == '!"air.render_target"' and row[2:] ==
                    ['i32 0', '!"air.arg_type_name"', '!"float4"'], 'unsupported fragment output')
            index = number(row[1])
            require(index <= 7, 'unsupported color attachment')
            outputs.append({'kind': 'color', 'index': index})
    args = {}
    slots = set()
    for ref in fields(selected[0][2]):
        row = fields(ref)
        require(len(row) >= 2, 'malformed AIR argument')
        arg_no, kind = number(row[0]), name(row[1])
        require(arg_no not in args, 'duplicate AIR argument index')
        arg = {'argument': arg_no, 'kind': kind.removeprefix('air.')}
        pos = 2
        while pos < len(row):
            tag = name(row[pos])
            pos += 1
            if tag in ('air.read', 'air.read_write', 'air.write'):
                key, value = 'air_access', tag.removeprefix('air.')
            elif tag in ('air.center', 'air.no_perspective'):
                key, value = tag.removeprefix('air.'), True
            elif tag == 'air.location_index':
                require(pos + 1 < len(row) and row[pos + 1] == 'i32 1', 'unsupported resource array')
                key, value = 'index', number(row[pos])
                pos += 2
            elif tag in ('air.arg_name', 'air.arg_type_name', 'air.arg_type_size',
                         'air.arg_type_align_size', 'air.address_space'):
                require(pos < len(row), 'missing ' + tag)
                key = tag.removeprefix('air.').removeprefix('arg_')
                value = name(row[pos]) if tag.endswith('name') else number(row[pos])
                pos += 1
            else:
                raise UnsupportedAir('unsupported AIR argument metadata ' + tag)
            require(key not in arg, 'duplicate AIR argument metadata ' + tag)
            arg[key] = value
        require('name' in arg and 'type_name' in arg, 'missing AIR argument name or type')
        if kind == 'air.buffer':
            require(set(arg) == {'kind', 'argument', 'name', 'type_name', 'index', 'address_space',
                                 'air_access', 'type_size', 'type_align_size'},
                    'incomplete buffer reflection')
            require(arg['address_space'] == 1 and 0 <= arg['index'] < 31 and arg['index'] not in slots
                    and arg['type_size'] > 0 and positive_alignment(arg['type_align_size']),
                    'unsupported or duplicate global buffer binding')
            slots.add(arg['index'])
        else:
            builtin_kind = {'compute': 'air.thread_position_in_grid', 'vertex': 'air.vertex_id',
                            'fragment': 'air.position'}[stage]
            require(kind == builtin_kind, 'unsupported stage builtin ' + kind)
            attrs = {'kind', 'argument', 'name', 'type_name'}
            if stage == 'fragment':
                attrs.update(('center', 'no_perspective'))
            require(set(arg) == attrs, 'unsupported builtin attributes')
        args[arg_no] = arg
    reflection = {'triple': triple, 'data_layout': layout, 'stage': stage, 'entrypoint': entry,
                  'arguments': [args[k] for k in sorted(args)], 'outputs': outputs}
    if declarations:
        reflection['function_constants'] = declarations
    return reflection, constant_values


@dataclass
class Value:
    ty: str
    ids: tuple
    origin: int = None


class Lowering:
    def __init__(self, reflection, constant_values):
        self.reflection = reflection
        self.constant_values = constant_values
        self.lines = ['stage ' + reflection['stage']]
        self.ssa = {}
        self.next_id = 1
        self.constants = {}
        self.accesses = {}
        self.returned = False

    def new(self, op, *args):
        dst = self.next_id
        self.next_id += 1
        self.emit(op, dst, *args)
        return dst

    def emit(self, op, *args):
        require(all(isinstance(x, int) and x >= 0 for x in args), 'undefined operand of ' + op)
        self.lines.append(' '.join([op, *(str(x) for x in args)]))

    def imm32(self, value):
        if value not in self.constants:
            self.constants[value] = self.new('imm32', value)
        return self.constants[value]

    def bind(self, name, value):
        require(name not in self.ssa, 'duplicate SSA definition ' + name)
        self.ssa[name] = value

    def operand(self, ty, token):
        if re.fullmatch(SSA, token):
            value = self.ssa.get(token)
            require(value and value.ty == ty, 'unknown SSA value or type mismatch ' + token)
            return value
        elem, count = scalar_type(ty)
        if token == 'poison':
            return Value(ty, (None,) * count)
        if count > 1:
            if token.startswith('splat (') and token.endswith(')'):
                members = [token[7:-1]] * count
            else:
                require(token.startswith('<') and token.endswith('>'), 'unsupported vector literal')
                members = split_fields(token[1:-1])
            require(len(members) == count, 'vector width mismatch')
            ids = []
            for member in members:
                mt, mv = typed(member)
                require(mt == elem, 'vector element type mismatch')
                ids.extend(self.operand(elem, mv).ids)
            return Value(ty, tuple(ids))
        if ty == 'i32':
            require(re.fullmatch(r'-?\d+', token), 'unsupported i32 literal ' + token)
            val = int(token)
            require(-(1 << 31) <= val < 1 << 32, 'i32 literal outside its type')
            bits = val & 0xffffffff
        elif ty == 'float':
            require(re.fullmatch(r'[-+]?\d+\.\d+[eE][-+]\d+', token), 'unsupported float literal ' + token)
            bits, = struct.unpack('<I', struct.pack('<f', float(token)))
        else:
            raise UnsupportedAir('unsupported literal ' + ty + ' ' + token)
        return Value(ty, (self.imm32(bits),))

    def arguments(self, params):
        params = split_fields(params)
        args = self.reflection['arguments']
        require([a['argument'] for a in args] == list(range(len(params))), 'argument count or index mismatch')
        for formal, arg in zip(params, args):
            mt = re.fullmatch(rf'({TYPE}) (.*?)({SSA})', formal)
            require(mt, 'unsupported formal ' + formal)
            ty, attrs, name = mt.groups()
            if arg['kind'] == 'buffer':
                require(ty == POINTER, 'buffer formal is not a device pointer')
                qualifiers = attrs.split()
                allowed = {'readonly', 'writeonly', 'captures(none)', '"air-buffer-no-alias"', 'nocapture'}
                require(set(qualifiers) <= allowed, 'unsupported buffer qualifier ' + attrs)
                arg['formal_access'] = ('read' if 'readonly' in qualifiers else
                                        'write' if 'writeonly' in qualifiers else 'read_write')
                self.accesses[arg['index']] = set()
                self.bind(name, Value(ty, (self.new('buffer', arg['index']),), arg['index']))
            elif arg['kind'] == 'position':
                require(not attrs and ty == '<4 x float>' and arg['type_name'] == 'float4',
                        'unsupported fragment position type')
                self.bind(name, Value(ty, tuple(self.new('fragcoord', c) for c in range(4))))
            else:
                require(not attrs and ty == 'i32' and arg['type_name'] == 'uint', 'unsupported builtin type')
                op = 'grid_x' if arg['kind'] == 'thread_position_in_grid' else 'vertex_id'
                self.bind(name, Value(ty, (self.new(op),)))

    def access(self, ptr, action):
        require(ptr.origin in self.accesses, 'unknown global pointer origin')
        self.accesses[ptr.origin].add(action)

    def instruction(self, line):
        require(not self.returned, 'instruction after return')
        line = re.sub(r'(?:, !(?:tbaa|alias\.scope|noalias) !\d+)+$', '', line)
        dst = None
        assign = re.fullmatch(rf'({SSA}) = (.+)', line)
        if assign:
            dst, line = assign.groups()
        op, sep, args = line.partition(' ')
        require(sep, 'unsupported instruction ' + line)
        fields = split_fields(args)
        val = None
        if op in ('mul', 'add', 'and', 'shl', 'lshr', 'fdiv'):
            require(len(fields) == 2, 'malformed ' + op)
            ty, lhs = typed(fields[0])
            elem, count = scalar_type(ty)
            require(elem == ('float' if op == 'fdiv' else 'i32'), 'unsupported ' + op + ' type')
            left, right = self.operand(ty, lhs), self.operand(ty, fields[1])
            val = Value(ty, tuple(self.new(op, a, b) for a, b in zip(left.ids, right.ids)))
        elif op == 'zext':
            cast = re.fullmatch(r'i32 (.+) to i64', args)
            require(cast, 'unsupported extension')
            val = Value('i64', (self.new('zext', *self.operand('i32', cast[1]).ids),))
        elif op == 'getelementptr':
            require(len(fields) == 3, 'unsupported aggregate GEP')
            ty = fields[0].removeprefix('inbounds ')
            elem, count = scalar_type(ty)
            require(elem in ('float', 'i32') and count <= 4, 'unsupported indexed element ' + ty)
            pt, pi = typed(fields[1])
            it, iv = typed(fields[2])
            require(pt == POINTER and it == 'i64', 'unsupported GEP address or index type')
            ptr, index = self.operand(pt, pi), self.operand(it, iv)
            val = Value(POINTER, (self.new('gep', *ptr.ids, *index.ids, count * 4),), ptr.origin)
        elif op == 'load' and len(fields) == 3 and fields[1].startswith('ptr addrspace(2) '):
            symbol = fields[1].removeprefix('ptr addrspace(2) ')
            require(fields[0] == 'i32' and fields[2] == 'align 4' and symbol in self.constant_values,
                    'unsupported address-space-2 load')
            val = Value('i32', (self.imm32(self.constant_values[symbol]),))
        elif op in ('load', 'store'):
            require(len(fields) == 3 and re.fullmatch(r'align \d+', fields[2]), 'unsupported memory operation')
            align = int(fields[2].split()[1])
            require(positive_alignment(align), 'invalid memory alignment')
            pt, ptrname = typed(fields[1])
            require(pt == POINTER, 'unsupported memory address space')
            ptr = self.operand(pt, ptrname)
            if op == 'store':
                ty, v = typed(fields[0])
                require(ty in ('i32', 'float') and dst is None, 'unsupported store type or assignment')
                self.emit('store', *ptr.ids, *self.operand(ty, v).ids, align)
                self.access(ptr, 'write')
            else:
                ty = fields[0]
                elem, count = scalar_type(ty)
                require(elem in ('float', 'i32') and count <= 4, 'unsupported load type')
                val = Value(ty, tuple(self.new('load', *ptr.ids, 4 * i, math.gcd(align, 4*i))
                                      for i in range(count)))
                self.access(ptr, 'read')
        elif op in ('extractelement', 'insertelement'):
            require(len(fields) == (2 if op == 'extractelement' else 3), 'invalid vector element instruction')
            ty, v = typed(fields[0])
            elem, count = scalar_type(ty)
            idx = re.fullmatch(r'i(?:32|64) (\d+)', fields[-1])
            require(idx and count > 1 and int(idx[1]) < count, 'unsupported vector element index')
            i = int(idx[1])
            ids = list(self.operand(ty, v).ids)
            if op == 'extractelement':
                val = Value(elem, (ids[i],))
            else:
                st, sv = typed(fields[1])
                require(st == elem, 'insertelement type mismatch')
                ids[i], = self.operand(st, sv).ids
                val = Value(ty, tuple(ids))
        elif op == 'shufflevector':
            require(len(fields) == 3, 'invalid shufflevector')
            at, av = typed(fields[0])
            bt, bv = typed(fields[1])
            mt, mask = typed(fields[2])
            elem, count = scalar_type(at)
            mask_elem, mask_size = scalar_type(mt)
            require(at == bt and count > 1 and mask_elem == 'i32' and mask_size > 1
                    and mask.startswith('<') and mask.endswith('>'), 'invalid shufflevector types')
            lanes = self.operand(at, av).ids + self.operand(bt, bv).ids
            indices = split_fields(mask[1:-1])
            require(len(indices) == mask_size, 'invalid shuffle width')
            out = []
            for lane in indices:
                if lane == 'i32 poison':
                    out.append(None)
                else:
                    mi = re.fullmatch(r'i32 (\d+)', lane)
                    require(mi and int(mi[1]) < len(lanes), 'invalid shuffle lane')
                    out.append(lanes[int(mi[1])])
            val = Value(f'<{mask_size} x {elem}>', tuple(out))
        elif op in ('tail', 'call'):
            call = args.removeprefix('call ') if op == 'tail' else args
            match = re.fullmatch(rf'(float|i32) @(air\.convert\.[\w.]+)\((float|i32) ({SSA})\)(?: #\d+)?', call)
            require(match, 'unsupported AIR call ' + call)
            ret, intrinsic, ty, operand = match.groups()
            intrinsics = {('i32', 'air.convert.u.i32.f.f32', 'float'): 'f2u',
                          ('float', 'air.convert.f.f32.u.i32', 'i32'): 'u2f'}
            convert = intrinsics.get((ret, intrinsic, ty))
            require(convert, 'unsupported AIR intrinsic ' + intrinsic)
            val = Value(ret, (self.new(convert, *self.operand(ty, operand).ids),))
        elif op == 'ret':
            require(dst is None, 'assigned return')
            outs = self.reflection['outputs']
            if outs:
                ty, operand = typed(args)
                require(ty == '<4 x float>', 'unsupported return type')
                values = self.operand(ty, operand).ids
                if outs[0]['kind'] == 'position':
                    self.emit('position_out', *values)
                else:
                    self.emit('color_out', outs[0]['index'], *values)
            else:
                require(args == 'void', 'compute entry must return void')
            self.emit('end')
            self.returned = True
        else:
            raise UnsupportedAir('unsupported AIR instruction ' + op)
        if val is not None:
            require(dst is not None, 'unassigned AIR result')
            self.bind(dst, val)

    def finish(self):
        require(self.returned, 'missing terminating return')
        for arg in self.reflection['arguments']:
            if arg['kind'] != 'buffer':
                continue
            used = self.accesses[arg['index']]
            for declared in (arg['air_access'], arg['formal_access']):
                require(used <= set(declared.split('_')), 'resource access violates AIR declaration')
            arg['used_access'] = '_'.join(x for x in ('read', 'write') if x in used) or 'unused'
        return '\n'.join(self.lines) + '\n'


def lower_module(text, stage, entry, constants=()):
    require(re.fullmatch(SYMBOL, entry), 'unsupported entry symbol')
    reflection, constant_values = metadata(text, stage, entry, constants)
    pattern = rf'^define (void|<4 x float>) @{re.escape(entry)}\((.*)\) (?:local_unnamed_addr )?(?:#\d+ )?\{{\n([^}}]*)^\}}$'
    matches = re.findall(pattern, text, re.MULTILINE)
    require(len(matches) == 1, 'unsupported function signature or missing definition ' + entry)
    return_type, params, body = matches[0]
    require(return_type == ('void' if stage == 'compute' else '<4 x float>'), 'entry stage return mismatch')
    lowering = Lowering(reflection, constant_values)
    lowering.arguments(params)
    for line in body.splitlines():
        if line.strip():
            lowering.instruction(line.strip())
    return lowering.finish(), reflection


def compile_entry(air, stage, entry, decoder, output, constants=(), *, env=None):
    data = air.read_bytes()
    require(len(data) >= 20, 'truncated AIR wrapper')
    magic, version, offset, size, _ = struct.unpack_from('<5I', data)
    require((magic, version) == (0x0b17c0de, 0) and offset >= 20 and size >= 4
            and offset + size == len(data) and data[offset:offset+4] == b'BC\xc0\xde',
            'invalid or untrimmed entry AIR wrapper')
    if not entry or stage not in STAGE_TAG:
        raise UnsupportedAir('invalid pipeline stage or entry')
    output.mkdir(exist_ok=False)
    snapshot = output / 'input.air'
    snapshot.write_bytes(data)
    assembly = output / 'module.ll'
    try:
        subprocess.run([str(decoder), '-S', str(snapshot), '-o', str(assembly)], check=True,
                       env=env, timeout=60)
    except subprocess.TimeoutExpired as error:
        raise UnsupportedAir('AIR decoding timed out') from error
    program, reflection = lower_module(assembly.read_text('utf-8'), stage, entry, constants)
    reflection['air_sha256'] = hashlib.sha256(data).hexdigest()
    (output / 'reflection.json').write_text(json.dumps(reflection, indent=2) + '\n', encoding='utf-8')
    (output / 'program.ir').write_text(program, encoding='ascii')


def main():
    parser = argparse.ArgumentParser(description='Lower a selected Metal AIR entry to scalar SSA.')
    parser.add_argument('air', type=Path)
    parser.add_argument('--stage', required=True, choices=STAGE_TAG)
    parser.add_argument('--entry', required=True)
    parser.add_argument('--decoder', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    try:
        compile_entry(args.air, args.stage, args.entry, args.decoder, args.output)
    except (UnsupportedAir, OSError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f'AIR frontend failed: {exc}\n')


if __name__ == '__main__':
    main()
