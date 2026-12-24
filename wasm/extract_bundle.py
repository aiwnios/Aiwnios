#!/usr/bin/env python3
"""Check a WASM image's single bundle and optionally extract or export a function."""

import argparse
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile


BIN_HEADER = struct.Struct('<4x4sqqq')
BUNDLE_HEADER = struct.Struct('<QQQQQ')
WASM_HEADER = b'\x00asm\x01\x00\x00\x00'


def read_image(image, check_hcrt):
    signature, _, pos, file_size = BIN_HEADER.unpack_from(image)
    if signature != b'WASM' or not BIN_HEADER.size <= pos < file_size == len(image):
        raise ValueError('invalid WASM image header')

    bundle = None
    functions = []
    while image[pos]:
        kind, value = struct.unpack_from('<BI', image, pos)
        pos += 5
        if 2 <= kind <= 12:
            pos += 4
        name_end = image.index(0, pos)
        name = image[pos:name_end]
        pos = name_end + 1
        if kind == 31:  # IET_WASM_BUNDLE
            if bundle is not None:
                raise ValueError('image contains more than one WASM bundle')
            base, count, data_len, data_base, module_len = BUNDLE_HEADER.unpack_from(image, pos)
            pos += BUNDLE_HEADER.size
            bundle = image[pos:pos + module_len]
            pos += module_len
            if not count or not bundle.startswith(WASM_HEADER):
                raise ValueError('invalid WASM bundle header')
        elif kind in (29, 30):
            raise ValueError('image contains a legacy per-function WASM record')
        elif kind in (25, 33):  # IET_MAIN, IET_WASM_FUNC
            functions.append((value, name))
        elif kind in (23, 24):  # data heaps
            data_size, = struct.unpack_from('<Q', image, pos)
            pos += 8 + data_size + 8 * value
        elif kind in (21, 22):  # code heaps
            pos += 4 + 4 * value
        elif kind == 20:  # absolute addresses
            pos += 4 * value

    if bundle is None:
        raise ValueError('image has no WASM bundle')
    for index, name in functions:
        if not base <= index < base + count:
            raise ValueError(f'function index {index} is outside the WASM bundle')
        if check_hcrt and name in (b'BlazeItFgt', b'Talons', b'Varoom'):
            raise ValueError(f'game {name.decode()} was compiled into the HCRT image')
    return bundle, base, count, data_base, data_len


def read_leb(buf, pos=0, signed=False):
    value = 0
    for shift in range(0, 70, 7):
        byte = buf[pos]
        pos += 1
        value |= (byte & 0x7f) << shift
        if byte < 0x80:
            if signed and byte & 0x40:
                value -= 1 << (shift + 7)
            return value, pos
    raise ValueError('overlong LEB128 integer')


def uleb(value):
    out = bytearray()
    while value >= 0x80:
        out.append((value & 0x7f) | 0x80)
        value >>= 7
    out.append(value)
    return out


def sections(bundle):
    pos = len(WASM_HEADER)
    while pos < len(bundle):
        kind = bundle[pos]
        size, start = read_leb(bundle, pos + 1)
        pos = start + size
        if pos > len(bundle):
            raise ValueError('truncated WASM section')
        yield kind, memoryview(bundle)[start:pos]


def active_segment(body):
    count, pos = read_leb(body)
    flags, pos = read_leb(body, pos)
    if count != 1 or flags != 0 or body[pos] not in (0x41, 0x42):
        raise ValueError('expected one active segment with a constant offset')
    offset, pos = read_leb(body, pos + 1, signed=True)
    if body[pos] != 0x0b:
        raise ValueError('invalid segment initializer')
    length, pos = read_leb(body, pos + 1)
    return offset, length, pos


def passive_segment(body):
    count, pos = read_leb(body)
    flags, pos = read_leb(body, pos)
    if count != 1 or flags != 1:
        raise ValueError('expected one passive data segment')
    length, pos = read_leb(body, pos)
    return length, pos


def check_exports(body):
    count, pos = read_leb(body)
    exports = {}
    for _ in range(count):
        nlen, pos = read_leb(body, pos)
        name = bytes(body[pos:pos + nlen]).decode('utf-8')
        pos += nlen
        kind = body[pos]
        pos += 1
        index, pos = read_leb(body, pos)
        exports[name] = (kind, index)
    return exports


def check_bundle(bundle, base, count, data_base, data_len):
    wasm_sections = dict(sections(bundle))
    exports = check_exports(wasm_sections[7])
    has_init = '__aiwn_init_data' in exports
    elem = wasm_sections[9]
    offset, length, pos = active_segment(elem)
    if offset != base or length != count:
        raise ValueError('element segment does not match the recorded table range')
    first_function, _ = read_leb(elem, pos)
    if first_function < 5:
        raise ValueError('invalid first_function in element segment')
    expected_funcs = count + (first_function - 5) + (1 if has_init else 0)
    if any(read_leb(wasm_sections[kind])[0] != expected_funcs for kind in (3, 10)):
        raise ValueError('function count differs from the WASM bundle header')
    for ordinal in range(count):
        index, pos = read_leb(elem, pos)
        if index != first_function + ordinal:
            raise ValueError('bundle table entries are out of definition order')
    if not has_init or exports['__aiwn_init_data'] != (0, first_function + count):
        raise ValueError('missing or invalid __aiwn_init_data export')
    if data_len:
        if 12 not in wasm_sections or read_leb(wasm_sections[12])[0] != 1:
            raise ValueError('missing or invalid DataCount section for passive data')
        data = wasm_sections[11]
        length, pos = passive_segment(data)
        if length != data_len or len(data) != pos + length:
            raise ValueError('passive data segment does not match the recorded data range')
    return first_function


def add_hot_export(bundle, index):
    entry = b'\x03hot\x00' + uleb(index)
    out = bytearray(WASM_HEADER)
    for kind, body in sections(bundle):
        if kind == 7:
            count, pos = read_leb(body)
            body = uleb(count + 1) + body[pos:].tobytes() + entry
        out.append(kind)
        out += uleb(len(body))
        out += body
    return out


def check_air_ownership(path, base, count):
    owned = set()
    for line in path.read_bytes().splitlines():
        if line.startswith(b'air-wasm-aot fallback '):
            raise ValueError(f'AOT fallback in {path}: {line.decode(errors="replace")}')
        if not line.startswith(b'air-wasm-aot owned '):
            continue
        match = re.search(rb' index=(\d+) bytes=\d+$', line)
        if not match:
            raise ValueError(f'invalid AOT ownership record in {path}')
        index = int(match[1])
        if index in owned or not base <= index < base + count:
            raise ValueError(f'duplicate or out-of-range AIR entry {index}')
        owned.add(index)
    if len(owned) != count:
        raise ValueError(f'AIR emitted {len(owned)} of {count} HCRT entries')



WASM_OPT_FEATURES = (
    '--enable-sign-ext', '--enable-threads', '--enable-mutable-globals',
    '--enable-nontrapping-float-to-int', '--enable-simd', '--enable-bulk-memory',
    '--enable-bulk-memory-opt', '--enable-exception-handling', '--enable-tail-call',
    '--enable-reference-types', '--enable-multivalue', '--enable-memory64',
    '--enable-relaxed-simd', '--enable-extended-const', '--enable-multimemory',
)
# Intra-function passes only: preserve exact function numbering, element table
# order, passive data segment, and custom name section (-g) for CallerRep/Prof.
# Note V8 Liftoff's kMaxTrackedLoopLocals (29): --coalesce-locals-learning +
# --reorder-locals pack hot locals into indices < 29 so loop pinning fires.
WASM_OPT_SAFE_PASSES = (
    '-g',
    '--dce', '--remove-unused-names', '--remove-unused-brs', '--merge-blocks',
    '--local-cse', '--const-hoisting', '--licm', '--precompute-propagate',
    '--optimize-casts',
    '--optimize-instructions', '--simplify-locals', '--coalesce-locals-learning',
    '--rse', '--pick-load-signs', '--code-folding', '--reorder-locals',
    '--vacuum', '--converge',
)


def find_bundle_span(image):
    signature, _, pos, file_size = BIN_HEADER.unpack_from(image)
    if signature != b'WASM' or not BIN_HEADER.size <= pos < file_size == len(image):
        raise ValueError('invalid WASM image header')
    while image[pos]:
        kind, value = struct.unpack_from('<BI', image, pos)
        pos += 5
        if 2 <= kind <= 12:
            pos += 4
        pos = image.index(0, pos) + 1
        if kind == 31:
            hdr_pos = pos
            base, count, data_len, data_base, module_len = BUNDLE_HEADER.unpack_from(image, pos)
            data_pos = pos + BUNDLE_HEADER.size
            return hdr_pos, data_pos, data_pos + module_len, base, count, data_len, data_base
        if kind in (23, 24):
            data_size, = struct.unpack_from('<Q', image, pos)
            pos += 8 + data_size + 8 * value
        elif kind in (21, 22):
            pos += 4 + 4 * value
        elif kind == 20:
            pos += 4 * value
    raise ValueError('image has no WASM bundle')


def optimize_hcrt(image_path, check_hcrt):
    wasm_opt = shutil.which('wasm-opt')
    if not wasm_opt:
        return None
    raw_image = image_path.read_bytes()
    hdr_pos, start, end, base, count, data_len, data_base = find_bundle_span(raw_image)
    raw_bundle = raw_image[start:end]
    with tempfile.TemporaryDirectory(prefix='aiwn-wasm-opt-') as tmp:
        inp = Path(tmp) / 'in.wasm'
        out = Path(tmp) / 'out.wasm'
        inp.write_bytes(raw_bundle)
        subprocess.run(
            [wasm_opt, *WASM_OPT_FEATURES, *WASM_OPT_SAFE_PASSES, str(inp), '-o', str(out)],
            check=True,
        )
        opt_bundle = out.read_bytes()
    check_bundle(opt_bundle, base, count, data_base, data_len)
    patched = (
        bytearray(raw_image[:hdr_pos])
        + BUNDLE_HEADER.pack(base, count, data_len, data_base, len(opt_bundle))
        + opt_bundle
        + raw_image[end:]
    )
    struct.pack_into('<q', patched, 24, len(patched))
    image_path.write_bytes(patched)
    return len(raw_bundle), len(opt_bundle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('output', type=Path, nargs='?')
    parser.add_argument('hot_ordinal', type=int, nargs='?', default=-1)
    parser.add_argument('--check-hcrt', action='store_true')
    parser.add_argument('--optimize-hcrt', action='store_true',
                        help='run verified intra-function wasm-opt passes on the bundled module in-place')
    parser.add_argument('--require-air-log', type=Path,
                        help='require AIR ownership of every bundled function')
    args = parser.parse_args()
    try:
        if args.optimize_hcrt:
            res = optimize_hcrt(args.image, args.check_hcrt)
            if res is not None:
                before, after = res
                print(f'{args.image}: wasm-opt bundle {before:,} -> {after:,} bytes ({(1 - after / before) * 100:.1f}% smaller)')
        bundle, base, count, data_base, data_len = read_image(args.image.read_bytes(), args.check_hcrt)
        first_function = check_bundle(bundle, base, count, data_base, data_len)
        if args.require_air_log:
            check_air_ownership(args.require_air_log, base, count)
        if args.hot_ordinal >= 0:
            if args.hot_ordinal >= count:
                raise ValueError('hot function ordinal is outside the WASM bundle')
            bundle = add_hot_export(bundle, first_function + args.hot_ordinal)
        if args.output:
            args.output.write_bytes(bundle)
    except (IndexError, KeyError, OSError, ValueError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f'{args.image}: {error}\n')
    print(f'{args.image}: one WASM bundle, {len(bundle):,} bytes, {count:,} functions at {base:#x}')


if __name__ == '__main__':
    main()
