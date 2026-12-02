#!/usr/bin/env python3
"""Release check: which bytes of the original image a built program carries.

A recompiled program may carry the image's code: the bytes the compiler
decoded as instructions (opcode and operands), listed in the build's code map
(generated/<prefix>_cyc_code.txt, written by the recompiler). It must not
carry anything else from the image: graphics (CHR), tables, text, music, or
the FDS BIOS's data.

Code positions: PRG runs sit at their recorded offset (in the cartridge PRG,
or in the FDS BIOS for a disk title); RAM-view runs (code a disk loads into
RAM) sit at their CPU address inside every disk file loaded there that holds
the same bytes (fwNES or raw .fds sides); a cartridge's RAM-view runs are
located by their bytes (runs of MIN_RUN bytes or more). The program keeps each
RAM view's runs back to back (the bytes it checks RAM against), so a window
across two consecutive code map runs counts as code, as does one across a
run's end and the zero padding after the program's array.

Every WINDOW-byte run of each input that occurs verbatim in the program is
found. A found run is data when at least half of its bytes are not code
positions (a code run next to a padding byte stays code); its non-code bytes
are reported. Low-information runs (at most three distinct values, one value
in three quarters of the run, at most two arithmetic pieces such as zero fill
followed by a counting sequence, two such sequences interleaved byte by byte
or four interleaved, or a bit mask with at most four bit edges) are ignored: any program contains
them (code-position bitsets, integer constants, compression and font tables),
while a real copy of graphics, tables or text shows in its many other windows.
PE windows overlapping validated base-relocation pointers are ignored: their
linker-assigned address bytes are not image content. Only fully file-backed
PE32 HIGHLOW or PE32+ DIR64 slots pointing into mapped image headers or sections qualify.
Unknown or malformed PE metadata grants no exclusions. Another occurrence of
the same window outside those slots still counts normally.
The FDS disk-format structure every disk reader carries (the fwNES header and
the block-1 signature "*NINTENDO-HVC*") counts as code, not data.

The build machine's input paths (image, BIOS and their folders) must not
appear either (a windowed build carries none; a headless one needs
-DNESRECOMP_BUILD_INPUT_PATHS=OFF). Exit status 1
when any data byte or input path is found, 0 otherwise.

  check_embedded_data.py --exe Game.exe --build-dir build
  check_embedded_data.py --exe Game.exe --image game.nes --code-map game_cyc_code.txt [--bios disksys.rom]

--build-dir reads the image, BIOS and code map of every image the build
compiled from the cycle projects' sources.cmake files (runner/cyc/project.cmake,
tools/cyc/prepare_project.py): the primary image and each one added with
nesrecomp_add_cycle_image. The program holds every image's compiled code, so
code is the union of their code maps.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

WINDOW = 16
MIN_RUN = 4


def linear(run: bytes) -> bool:
    if len(run) < 3:
        return True
    step = (run[1] - run[0]) & 0xFF
    return all(((run[i + 1] - run[i]) & 0xFF) == step for i in range(len(run) - 1))


def two_pieces(run: bytes) -> bool:
    """At most two arithmetic pieces: zero fill then a counting sequence, etc."""
    return linear(run) or any(linear(run[:s]) and linear(run[s:]) for s in range(1, len(run)))


def bit_transitions(window: bytes) -> int:
    """Changes between neighbouring bits, read least significant bit first
    (the order of a per-byte bitset such as the generated PRG_CODE_BYTES)."""
    bits = int.from_bytes(window, 'little')
    return bin((bits ^ (bits >> 1)) & ((1 << (len(window) * 8 - 1)) - 1)).count('1')


def trivial(window: bytes) -> bool:
    if len(set(window)) <= 3 or max(window.count(b) for b in set(window)) * 4 >= len(window) * 3:
        return True
    if two_pieces(window):
        return True
    # Two interleaved counting sequences (16-bit counters, pairs of a counter
    # and a constant): compression tables and font data hold these.
    if two_pieces(window[0::2]) and two_pieces(window[1::2]):
        return True
    # Four interleaved counting sequences (32-bit counters, each value repeated
    # four times as in zlib's length and distance tables).
    if all(linear(window[k::4]) for k in range(4)):
        return True
    # A bit mask with at most four bit edges (a few solid runs of set and
    # clear bits): bitsets of code positions and integer constants such as
    # 1, -2 or $3FFFFFFFFF read this way, and so does a solid graphics fill.
    return bit_transitions(window) <= 4


# Disk-format structure every FDS reader carries as constants (the block 1
# signature and the fwNES file header), not game content.
FDS_SIGNATURE = b'\x01*NINTENDO-HVC*'


def mark_format(part: dict) -> None:
    data, code = part['data'], part['code']
    if data[:4] == b'FDS\x1a':
        code[:16] = b'\x01' * 16
    at = data.find(FDS_SIGNATURE)
    while at >= 0:
        code[at:at + len(FDS_SIGNATURE)] = b'\x01' * len(FDS_SIGNATURE)
        at = data.find(FDS_SIGNATURE, at + 1)


def read_sources_cmake(build: Path) -> list[dict[str, list[str]]]:
    """One entry per image the build compiled: cycle-<target>/ for the primary
    image and cycle-<target>-<name>/ for each nesrecomp_add_cycle_image."""
    found = sorted(build.glob('cycle-*/sources.cmake'))
    if not found:
        raise SystemExit(f'no cycle-*/sources.cmake under {build}')
    images = []
    for path in found:
        text = path.read_text(encoding='utf-8')
        values: dict[str, list[str]] = {}
        for name, body in re.findall(r'set\((\w+)\n(.*?)\)\n', text, re.S):
            values[name] = [v for _, v in re.findall(r'\[(=*)\[(.*?)\]\1\]', body, re.S)]
        images.append(values)
    return images


def fds_prg_files(disk: bytes) -> list[tuple[int, int, int]]:
    """(load address, size, data offset) of every PRG file on every side,
    hidden files included (fwNES-headered or raw 65500-byte sides)."""
    base = 16 if disk[:4] == b'FDS\x1a' else 0
    files = []
    side_at = base
    while side_at + 56 <= len(disk):
        side = disk[side_at:side_at + 65500]
        if side[:15] != FDS_SIGNATURE:
            break
        q = 56
        if q + 2 <= len(side) and side[q] == 2:
            q += 2
            while q + 17 <= len(side) and side[q] == 3:
                load = side[q + 11] | side[q + 12] << 8
                size = side[q + 13] | side[q + 14] << 8
                kind = side[q + 15]
                q += 16
                if side[q] != 4:
                    break
                if kind == 0 and size:
                    files.append((load, size, side_at + q + 1))
                q += 1 + size
        side_at += 65500
    return files


def read_code_map(path: Path) -> tuple[list[tuple[int, bytes]], list[tuple[int, bytes]]]:
    prg, ram = [], []
    for line in path.read_text(encoding='ascii').splitlines():
        if not line or line.startswith('#'):
            continue
        kind, where, data = line.split(' ', 2)
        if kind == 'prg':
            prg.append((int(where, 16), bytes.fromhex(data)))
        elif kind == 'ram':
            ram.append((int(where, 16), bytes.fromhex(data)))
        else:
            raise SystemExit(f'{path}: unknown code map line: {line[:40]}')
    return prg, ram


def inputs_for(image: Path, bios: Path | None) -> list[dict]:
    data = image.read_bytes()
    parts = []
    if data[:4] == b'NES\x1a':
        prg_size = data[4] * 16384
        chr_size = data[5] * 8192
        offset = 16 + (512 if data[6] & 4 else 0)
        parts.append({'name': 'PRG', 'data': data[offset:offset + prg_size], 'prg': True, 'ram': True})
        if chr_size:
            parts.append({'name': 'CHR', 'data': data[offset + prg_size:offset + prg_size + chr_size]})
    else:
        parts.append({'name': 'disk image', 'data': data, 'ram': True})
    if bios:
        parts.append({'name': 'FDS BIOS', 'data': bios.read_bytes(), 'prg': True})
    return parts


def mark_code(parts: list[dict], prg_runs, ram_runs) -> None:
    for part in parts:
        data = part['data']
        code = bytearray(len(data))
        if part.get('prg'):
            for offset, run in prg_runs:
                if data[offset:offset + len(run)] != run:
                    raise SystemExit(f"code map does not match {part['name']} at {offset:06X}: wrong image?")
                code[offset:offset + len(run)] = b'\x01' * len(run)
        if part.get('ram') and part['name'] == 'disk image':
            # Each run at its CPU address in every disk file loaded there that
            # holds exactly these bytes (files may overlay one another).
            files = fds_prg_files(data)
            for address, run in ram_runs:
                for load, size, offset in files:
                    if load <= address and address + len(run) <= load + size:
                        at = offset + address - load
                        if data[at:at + len(run)] == run:
                            code[at:at + len(run)] = b'\x01' * len(run)
        if part.get('ram'):
            # Code copied elsewhere in RAM (a cartridge's, or a disk file's
            # moved by the program): located by its bytes.
            for run in {r for _, r in ram_runs if len(r) >= MIN_RUN}:
                at = data.find(run)
                while at >= 0:
                    code[at:at + len(run)] = b'\x01' * len(run)
                    at = data.find(run, at + 1)
        part['code'] = code
        if part.get('ram') and part['name'] == 'disk image':
            mark_format(part)


def pe_relocation_bytes(blob: bytes) -> set[int]:
    """File offsets of validated PE base-relocation pointers, else no exclusions.

    Do not infer pointers from their values alone: require the relocation
    directory, a supported relocation type, and a mapped in-image target.
    """
    def uint(at: int, size: int) -> int:
        if at < 0 or at + size > len(blob):
            raise ValueError('truncated PE field')
        return int.from_bytes(blob[at:at + size], 'little')

    try:
        if blob[:2] != b'MZ':
            return set()
        pe = uint(0x3C, 4)
        if pe < 0x40 or blob[pe:pe + 4] != b'PE\0\0':
            return set()
        count, opt_size = uint(pe + 6, 2), uint(pe + 20, 2)
        opt = pe + 24
        table = opt + opt_size
        if not count or table + count * 40 > len(blob):
            return set()
        magic = uint(opt, 2)
        if magic == 0x10B:
            width, kind, dirs, base_at = 4, 3, 96, 28
        elif magic == 0x20B:
            width, kind, dirs, base_at = 8, 10, 112, 24
        else:
            return set()
        if opt_size < dirs:
            return set()
        directory_count = uint(opt + dirs - 4, 4)
        if directory_count <= 5 or dirs + directory_count * 8 > opt_size:
            return set()
        image_base, image_size = uint(opt + base_at, width), uint(opt + 56, 4)
        headers = uint(opt + 60, 4)
        if (not image_size or image_base + image_size > 1 << (width * 8) or
                not table + count * 40 <= headers <= len(blob)):
            return set()
        # Keep both virtual and raw ranges unambiguous. A zero-filled virtual
        # tail may be a pointer target, but a relocation slot must be on disk.
        sections: list[tuple[int, int, int, int]] = []
        for i in range(count):
            at = table + i * 40
            virtual, rva = uint(at + 8, 4), uint(at + 12, 4)
            size, raw = uint(at + 16, 4), uint(at + 20, 4)
            span = max(virtual, size)
            if (not span or rva < headers or rva + span > image_size or
                    (size and (raw < headers or raw + size > len(blob)))):
                return set()
            for old_rva, old_span, old_raw, old_size in sections:
                if (rva < old_rva + old_span and old_rva < rva + span or
                        size and old_size and raw < old_raw + old_size and old_raw < raw + size):
                    return set()
            sections.append((rva, span, raw, size))

        def file_offset(rva: int, size: int) -> int:
            for start, _, raw, raw_size in sections:
                if start <= rva and rva + size <= start + raw_size:
                    return raw + rva - start
            raise ValueError('PE RVA is not fully file-backed')

        reloc_rva, reloc_size = uint(opt + dirs + 5 * 8, 4), uint(opt + dirs + 5 * 8 + 4, 4)
        if not reloc_rva or not reloc_size:
            return set()
        cursor = file_offset(reloc_rva, reloc_size)
        end = cursor + reloc_size
        relocated: set[int] = set()
        while cursor < end:
            if cursor + 8 > end:
                return set()
            page, block_size = uint(cursor, 4), uint(cursor + 4, 4)
            if page & 0xFFF or block_size < 8 or block_size % 4 or cursor + block_size > end:
                return set()
            for at in range(cursor + 8, cursor + block_size, 2):
                entry = uint(at, 2)
                if entry >> 12 == 0:  # IMAGE_REL_BASED_ABSOLUTE padding
                    continue
                if entry >> 12 != kind:
                    return set()
                slot = file_offset(page + (entry & 0xFFF), width)
                target = uint(slot, width) - image_base
                if not (0 <= target < headers or
                        any(rva <= target < rva + span for rva, span, _, _ in sections)):
                    return set()
                relocated.update(range(slot, slot + width))
            cursor += block_size
        return relocated
    except ValueError:
        return set()


def classify(blob: bytes, parts: list[dict], runs: list[bytes], window: int) -> list[dict]:
    # Windows of compiled instruction runs, wherever the image holds them.
    content = {run[i:i + window] for run in runs for i in range(len(run) - window + 1)}
    wanted: dict[bytes, list[tuple[int, int]]] = {}
    for index, part in enumerate(parts):
        data = part['data']
        for i in range(len(data) - window + 1):
            w = data[i:i + window]
            if not trivial(w):
                wanted.setdefault(w, []).append((index, i))
    relocated = pe_relocation_bytes(blob)
    present = set()
    for j in range(len(blob) - window + 1):
        w = blob[j:j + window]
        if w in wanted and w not in present and not any(k in relocated for k in range(j, j + window)):
            present.add(w)
    explained = [bytearray(len(p['data'])) for p in parts]
    data_hit = [bytearray(len(p['data'])) for p in parts]
    for w in present:
        for index, i in wanted[w]:
            code = parts[index]['code']
            if w in content or (window - sum(code[i:i + window])) * 2 < window:
                # Compiled instruction bytes (here or at another copy of the
                # same instructions), or a code run next to a padding byte.
                for k in range(i, i + window):
                    if code[k] or w in content:
                        explained[index][k] = 1
            else:
                for k in range(i, i + window):
                    if not code[k]:
                        data_hit[index][k] = 1
    report = []
    for part, seen, bad in zip(parts, explained, data_hit):
        size = len(part['data'])
        bad = bytearray(1 if b and not e else 0 for b, e in zip(bad, seen))
        code_found = sum(seen)
        data_found = sum(bad)
        report.append({'input': part['name'], 'bytes': size, 'code_positions': sum(part['code']),
                       'code_bytes_found': code_found, 'data_bytes_found': data_found,
                       'code_percent': round(100.0 * code_found / max(size, 1), 2),
                       'data_percent': round(100.0 * data_found / max(size, 1), 2),
                       'first_data_offsets': [i for i, b in enumerate(bad) if b][:16]})
    return report


def path_hits(blob: bytes, paths: list[Path]) -> list[str]:
    lowered = blob.lower()
    hits = []
    for path in paths:
        for form in {str(path), str(path).replace('\\', '/'), str(path).replace('/', '\\')}:
            needle = form.lower()
            if len(needle) < 8:
                continue
            if needle.encode('utf-8', 'replace') in lowered or needle.encode('utf-16-le', 'replace') in lowered:
                hits.append(form)
    return sorted(set(hits))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--exe', required=True, type=Path, action='append', help='binary to scan (repeatable)')
    ap.add_argument('--build-dir', type=Path, help='every image the build compiled (multi-image builds too)')
    ap.add_argument('--image', type=Path, action='append', help='an image (repeatable, each with its --code-map)')
    ap.add_argument('--bios', type=Path)
    ap.add_argument('--code-map', type=Path, action='append')
    ap.add_argument('--window', type=int, default=WINDOW)
    ap.add_argument('--json', type=Path, help='write the report here')
    args = ap.parse_args()
    bios = args.bios
    if len(args.image or []) != len(args.code_map or []):
        raise SystemExit('give one --code-map for each --image')
    inputs: list[tuple[Path, Path]] = list(zip(args.image or [], args.code_map or []))
    if args.build_dir and not inputs:
        for values in read_sources_cmake(args.build_dir):
            if not bios and values.get('CYC_PROJECT_FDS_BIOS'):
                bios = Path(values['CYC_PROJECT_FDS_BIOS'][0])
            if not values.get('CYC_PROJECT_CODE_MAP'):
                raise SystemExit('the build has no code map; regenerate it with this recompiler')
            inputs.append((Path(values['CYC_PROJECT_ROM'][0]), Path(values['CYC_PROJECT_CODE_MAP'][0])))
    if not inputs:
        raise SystemExit('give --build-dir, or --image and --code-map')
    # Every image's compiled code is in the program, so code is the union of
    # every image's code map; each image's other bytes must be absent.
    pad = bytes(args.window - 1)
    code_content: list[bytes] = []
    parts: list[dict] = []
    for index, (image, code_map) in enumerate(inputs):
        image_parts = inputs_for(image, bios if index == 0 else None)
        prg_runs, ram_runs = read_code_map(code_map)
        if index and bios:
            # The FDS BIOS's code positions are in the first image's code map.
            image_parts = [part for part in image_parts if part['name'] != 'FDS BIOS']
        mark_code(image_parts, prg_runs, ram_runs)
        if len(inputs) > 1:
            for part in image_parts:
                part['name'] = f"{image.name} {part['name']}"
        parts += image_parts
        # A RAM view keeps its runs back to back (the bytes it checks RAM
        # against, in code map order), so a window across two consecutive runs
        # is code too, and so is one across a view's end and the zero padding
        # the compiler places after its array.
        code_content += ([run for _, run in prg_runs] + [b''.join(run for _, run in ram_runs)] +
                         [pad + run + pad for _, run in ram_runs])
    machine_paths = [p.resolve() for p in [image for image, _ in inputs] + ([bios] if bios else [])]
    machine_paths += [p.parent for p in machine_paths]
    failed = False
    full = []
    for exe in args.exe:
        blob = exe.read_bytes()
        report = classify(blob, parts, code_content, args.window)
        paths = path_hits(blob, machine_paths)
        full.append({'binary': exe.name, 'window': args.window, 'inputs': report, 'build_paths': paths})
        for path in paths:
            print(f'{exe.name}: carries the build input path {path}')
        failed |= bool(paths)
        for row in report:
            print(f"{exe.name}: {row['input']}: code {row['code_percent']}% ({row['code_bytes_found']} bytes), "
                  f"data {row['data_percent']}% ({row['data_bytes_found']} bytes) of {row['bytes']}")
            failed |= row['data_bytes_found'] > 0
    if args.json:
        args.json.write_text(json.dumps(full, indent=2) + '\n', encoding='utf-8')
    if failed:
        print('FAIL: the binary carries image bytes that were not compiled as code, or a build input path',
              file=sys.stderr)
        return 1
    print('PASS: only compiled code bytes of the image are present; no build input path')
    return 0


if __name__ == '__main__':
    sys.exit(main())
