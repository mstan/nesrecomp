#!/usr/bin/env python3
"""Release check: which bytes of the original image a built program carries.

A recompiled program may carry the image's code: the bytes the compiler
decoded as instructions (opcode and operands), listed in the build's code map
(generated/<prefix>_cyc_code.txt, written by the recompiler). It must not
carry anything else from the image: graphics (CHR), tables, text, music, or
the FDS BIOS's data.

Every WINDOW-byte run of each input image that occurs verbatim in the program
is classified: code when the same run occurs inside a compiled code run, data
otherwise. Runs of at most two distinct byte values and arithmetic
progressions (zero fill, identity tables) are ignored: any program contains
them. The build machine's input paths (image, BIOS and their folders) must
not appear either (build with -DNESRECOMP_BUILD_INPUT_PATHS=OFF). Exit status
1 when any data byte or input path is found, 0 otherwise.

  check_embedded_data.py --exe Game.exe --build-dir build
  check_embedded_data.py --exe Game.exe --image game.nes --code-map game_cyc_code.txt [--bios disksys.rom]

--build-dir reads the image, BIOS and code map from the cycle project's
sources.cmake (runner/cyc/project.cmake, tools/cyc/prepare_project.py).
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

WINDOW = 16


def trivial(window: bytes) -> bool:
    if len(set(window)) <= 2:
        return True
    step = (window[1] - window[0]) & 0xFF
    return all(((window[i + 1] - window[i]) & 0xFF) == step for i in range(len(window) - 1))


def read_sources_cmake(build: Path) -> dict[str, list[str]]:
    found = sorted(build.glob('cycle-*/sources.cmake'))
    if len(found) != 1:
        raise SystemExit(f'expected one cycle-*/sources.cmake under {build}, found {len(found)}')
    text = found[0].read_text(encoding='utf-8')
    values: dict[str, list[str]] = {}
    for name, body in re.findall(r'set\((\w+)\n(.*?)\)\n', text, re.S):
        values[name] = re.findall(r'\[(=*)\[(.*?)\]\1\]', body, re.S)
        values[name] = [v for _, v in values[name]]
    return values


def code_runs(path: Path, prg: bytes | None) -> list[bytes]:
    runs = []
    for line in path.read_text(encoding='ascii').splitlines():
        if not line or line.startswith('#'):
            continue
        kind, _, data = line.split(' ', 2)
        if kind not in ('prg', 'ram'):
            raise SystemExit(f'{path}: unknown code map line: {line[:40]}')
        runs.append(bytes.fromhex(data))
    return runs


def inputs_for(image: Path, bios: Path | None) -> list[tuple[str, bytes]]:
    data = image.read_bytes()
    parts = []
    if data[:4] == b'NES\x1a':
        prg_size = data[4] * 16384
        chr_size = data[5] * 8192
        offset = 16 + (512 if data[6] & 4 else 0)
        parts.append(('PRG', data[offset:offset + prg_size]))
        if chr_size:
            parts.append(('CHR', data[offset + prg_size:offset + prg_size + chr_size]))
    else:
        parts.append(('disk image', data))
    if bios:
        parts.append(('FDS BIOS', bios.read_bytes()))
    return parts


def classify(blob: bytes, parts, runs, window: int):
    code_windows = set()
    for run in runs:
        for i in range(len(run) - window + 1):
            code_windows.add(run[i:i + window])
    wanted: dict[bytes, list[tuple[int, int]]] = {}
    for index, (_, data) in enumerate(parts):
        for i in range(len(data) - window + 1):
            w = data[i:i + window]
            if not trivial(w):
                wanted.setdefault(w, []).append((index, i))
    present = set()
    for j in range(len(blob) - window + 1):
        w = blob[j:j + window]
        if w in wanted:
            present.add(w)
    marks = [(bytearray(len(d)), bytearray(len(d))) for _, d in parts]  # code, data
    for w in present:
        which = 0 if w in code_windows else 1
        for index, i in wanted[w]:
            marks[index][which][i:i + window] = b'\x01' * window
    report = []
    for (name, data), (code, other) in zip(parts, marks):
        data_only = sum(1 for c, o in zip(code, other) if o and not c)
        report.append({'input': name, 'bytes': len(data), 'code_bytes_found': sum(code),
                       'data_bytes_found': data_only,
                       'code_percent': round(100.0 * sum(code) / max(len(data), 1), 2),
                       'data_percent': round(100.0 * data_only / max(len(data), 1), 2),
                       'first_data_offsets': [i for i, (c, o) in enumerate(zip(code, other)) if o and not c][:8]})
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
    ap.add_argument('--build-dir', type=Path)
    ap.add_argument('--image', type=Path)
    ap.add_argument('--bios', type=Path)
    ap.add_argument('--code-map', type=Path)
    ap.add_argument('--window', type=int, default=WINDOW)
    ap.add_argument('--json', type=Path, help='write the report here')
    args = ap.parse_args()
    image, bios, code_map = args.image, args.bios, args.code_map
    if args.build_dir:
        values = read_sources_cmake(args.build_dir)
        image = image or Path(values['CYC_PROJECT_ROM'][0])
        if not bios and values.get('CYC_PROJECT_FDS_BIOS'):
            bios = Path(values['CYC_PROJECT_FDS_BIOS'][0])
        if not code_map:
            if not values.get('CYC_PROJECT_CODE_MAP'):
                raise SystemExit('the build has no code map; regenerate it with this recompiler')
            code_map = Path(values['CYC_PROJECT_CODE_MAP'][0])
    if not image or not code_map:
        raise SystemExit('give --build-dir, or --image and --code-map')
    parts = inputs_for(image, bios)
    machine_paths = [p.resolve() for p in (image, bios) if p]
    machine_paths += [p.parent for p in machine_paths]
    runs = code_runs(code_map, None)
    failed = False
    full = []
    for exe in args.exe:
        blob = exe.read_bytes()
        report = classify(blob, parts, runs, args.window)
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
        print('FAIL: the binary carries image bytes that were not compiled as code, or a build input path', file=sys.stderr)
        return 1
    print('PASS: only compiled code bytes of the image are present; no build input path')
    return 0


if __name__ == '__main__':
    sys.exit(main())
