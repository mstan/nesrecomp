#!/usr/bin/env python3
"""CMake configure-time bridge; all generated files stay in the build tree."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tomllib
import zlib

# The one RAM Adapter BIOS with a recorded identity (common/nes_fds.h).
FDS_BIOS = {'size': 8192, 'crc32': 0x5E607DCF}


def is_fds_image(path):
    head = path.read_bytes()[:16]
    return head[:4] == b'FDS\x1a' or head[:15] == b'\x01*NINTENDO-HVC*' or path.suffix.lower() == '.qd'


def check_fds_bios(bios):
    """The BIOS must match the identity its <stem>.toml records (bios/disksys.toml:
    size, crc32, sha1), else the known disksys.rom. Returns the files it read."""
    data = bios.read_bytes()
    identity, used = dict(FDS_BIOS), [bios]
    toml = bios.with_suffix('.toml')
    if toml.exists():
        program = tomllib.loads(toml.read_text(encoding='utf-8')).get('program', {})
        identity = {'size': int(program.get('size', FDS_BIOS['size'])),
                    'crc32': int(str(program.get('crc32', FDS_BIOS['crc32'])), 0)}
        if 'sha1' in program:
            identity['sha1'] = str(program['sha1']).lower()
        used.append(toml)
    got = {'size': len(data), 'crc32': zlib.crc32(data), 'sha1': hashlib.sha1(data).hexdigest()}
    bad = [k for k, v in identity.items() if got[k] != v]
    if bad:
        raise RuntimeError(f'{bios} is not the expected FDS BIOS ({", ".join(bad)} differ: '
                           f'got {got}, expected {identity})')
    return used


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def launcher_digest(path):
    """SHA-256 as recomp-ui's launcher hashes a picked file: after a 16-byte
    iNES header, after a 512-byte copier header, else the whole file (an FDS
    image, headered or raw)."""
    data = path.read_bytes()
    skip = 512 if len(data) % 1024 == 512 else 0
    if len(data) > 16 and data[:4] == b'NES\x1a':
        skip = 16
    return hashlib.sha256(data[skip:]).hexdigest()


def mod_identity(path):
    """The image identity mod packages target (runner/src/mod_runtime.cpp
    crc32_file): CRC32 of a cartridge payload after its iNES header, of a disk
    image's side data after its fwNES header, or of a headerless disk image."""
    data = path.read_bytes()
    skip = 16 if len(data) > 16 and data[:4] in (b'NES\x1a', b'FDS\x1a') else 0
    return '%08x' % zlib.crc32(data[skip:])


def default_game_id(config):
    """The game id mod packages target when nesrecomp_add_cycle_game gives no
    GAME_ID: game.toml [game] output_prefix as a lower-case slug ('' when the
    title has none; project.cmake then uses the target's name)."""
    prefix = str(config.get('game', {}).get('output_prefix', ''))
    slug = ''.join(c if c.isascii() and c.isalnum() else '-' for c in prefix.lower())
    return '-'.join(part for part in slug.split('-') if part)


KNOWN_DEVICES = Path(__file__).resolve().parent / 'known_devices.tsv'


def input_device(path, fds):
    """The cartridge database's input device for this dump (tools/cyc/known_devices.tsv,
    from the pinned MesenNesDB.txt): the NES 2.0 default expansion device number, or ''
    when the database has none (standard controllers, an unknown dump, a disk image).
    Keyed by the CRC-32 of PRG+CHR: the payload after the iNES header and any trainer."""
    if fds:
        return ''
    data = path.read_bytes()
    if len(data) < 16 or data[:4] != b'NES\x1a':
        return ''
    payload = data[16 + (512 if data[6] & 4 else 0):]
    crc = '%08X' % zlib.crc32(payload)
    for line in KNOWN_DEVICES.read_text(encoding='utf-8').splitlines():
        if line.startswith(crc + '\t'):
            return line.split('\t')[1]
    return ''


def native_interval_board(path, fds):
    """Build native device intervals in for every board, region and medium.

    Eligibility is a runtime contract, not a board list: each board states its
    next CPU-visible event (hw_cart_native_deadline) or names why it cannot
    yet, and stays on the full clock, counted (HR_board, HR_full_reason).
    """
    del path, fds
    return '1'


# The symbols a generated program defines for the host (runner/cyc/cyc_recomp.h)
# and between its own files. A multi-image build (nesrecomp_add_cycle_image)
# compiles every program under its own prefix; the host reaches the one the
# loaded image selects through cyc_native_program.
PROGRAM_API = ('cyc_native_program_name', 'cyc_native_display_name', 'cyc_native_prg_hash',
               'cyc_native_cart_hash', 'cyc_native_fds_bios_crc32', 'cyc_native_observed_reads',
               'cyc_native_observed_read_count', 'cyc_native_fds_bios_path', 'cyc_native_fds_image_path',
               'cyc_native_fds_hle', 'cyc_native_console', 'cyc_native_has', 'cyc_native_prg_guard_available',
               'cyc_native_prg_code_byte', 'cyc_native_run', 'cyc_native_ram_views', 'cyc_native_ram_view_count',
               'cyc_native_hook_sites', 'cyc_native_hook_site_count')
PROGRAM_SYMBOL = re.compile(rb'\bcyc_(?:bits|chunks|rv)\w*')


def write_if_changed(path, text):
    if not path.exists() or path.read_text(encoding='utf-8') != text:
        path.write_text(text, encoding='utf-8', newline='\n')


def prefix_program(folder, sources, prefix):
    """Wrap each generated file so its symbols carry `prefix`; return the wrappers."""
    names = set(PROGRAM_API)
    for source in sources:
        names.update(m.decode() for m in PROGRAM_SYMBOL.findall(source.read_bytes()))
    wrap = folder / 'program'
    wrap.mkdir(exist_ok=True)
    header = wrap / 'cyc_program_prefix.h'
    lines = ['/* Generated by tools/cyc/prepare_project.py: this program\'s symbols under '
             + prefix + ' (multi-image build). */', '#pragma once', '#define CYC_PROGRAM_UNIT 1']
    lines += [f'#define {n} {prefix}{n[4:]}' for n in sorted(names)]
    write_if_changed(header, '\n'.join(lines) + '\n')
    wrappers = []
    for source in sources:
        wrapper = wrap / source.name
        write_if_changed(wrapper, f'#include "{header.as_posix()}"\n#include "{source.as_posix()}"\n')
        wrappers.append(wrapper)
    return wrappers


def cmake_quote(value):
    value = str(value)
    equals = '='
    while ']' + equals + ']' in value:
        equals += '='
    return '[' + equals + '[' + value + ']' + equals + ']'


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    for flag in ('rom', 'recompiler', 'out'):
        ap.add_argument('--' + flag, type=Path, required=True)
    for flag in ('game', 'seeds', 'captures', 'fds_bios'):
        ap.add_argument('--' + flag.replace('_', '-'), dest=flag, type=Path)
    ap.add_argument('--program-prefix', help='compile this program under a symbol prefix (multi-image builds)')
    args = ap.parse_args()
    rom, compiler, out = (p.resolve() for p in (args.rom, args.recompiler, args.out))
    dependencies = [rom, compiler]
    game = args.game.resolve() if args.game else None
    seeds = args.seeds.resolve() if args.seeds else None
    captures = args.captures.resolve() if args.captures else None
    config = {}
    if game:
        dependencies.append(game)
        config = tomllib.loads(game.read_text(encoding='utf-8'))
        configured_seed = config.get('game', {}).get('cycle_seed_file')
        if seeds is None and configured_seed:
            seeds = (game.parent / configured_seed).resolve()
        configured_captures = config.get('game', {}).get('cycle_capture_file')
        if captures is None and configured_captures:
            captures = (game.parent / configured_captures).resolve()
    if seeds:
        # A typo must not silently turn a profiled build into interpreter-only.
        dependencies.append(seeds)
    if captures:
        # The RAM capture file (the host's --capture-log) is a build input
        # like the seed file: its content decides which RAM views compile.
        dependencies.append(captures)
    # A Famicom Disk System title compiles the RAM Adapter BIOS; the image is
    # the disk. The BIOS comes from --fds-bios, game.toml [fds] bios, or
    # bios/disksys.rom beside the image, and must match its identity.
    bios = args.fds_bios.resolve() if args.fds_bios else None
    fds = is_fds_image(rom) or bool(game and config.get('game', {}).get('fds'))
    if fds and bios is None:
        configured = config.get('fds', {}).get('bios') if game else None
        bios = (game.parent / configured).resolve() if configured else rom.parent / 'bios' / 'disksys.rom'
    if fds:
        if not bios.exists():
            raise RuntimeError(f'FDS title without its BIOS: {bios} does not exist')
        dependencies += check_fds_bios(bios)
    identity = {p.as_posix(): digest(p) for p in dependencies}
    identity['bridge'] = digest(Path(__file__))
    key = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()[:20]
    folder = out / key
    folder.mkdir(parents=True, exist_ok=True)
    stamp = folder / 'complete.json'
    sources = sorted((folder / 'generated').glob('game_cyc*.c'))
    if not stamp.exists() or not sources or json.loads(stamp.read_text()) != {p.name: digest(p) for p in sources}:
        # Always pass a configuration to suppress unrelated ./game.toml lookup.
        config_path = game or folder / 'game.toml'
        if not game:
            config_path.write_text('[game]\n', encoding='utf-8', newline='\n')
        command = [str(compiler), str(rom), '--game', str(config_path),
                   '--cycle-accurate', '--output-prefix', 'game']
        if seeds:
            command += ['--cycle-seed-file', str(seeds)]
        if captures:
            command += ['--cycle-capture-file', str(captures)]
        if fds:
            command += ['--fds-bios', str(bios)]
        run = subprocess.run(command, cwd=folder, capture_output=True, text=True,
                             creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        log = folder / 'codegen.log'
        log.write_text(run.stdout + run.stderr, encoding='utf-8', newline='\n')
        if run.returncode:
            raise RuntimeError(f'NESRecomp exited {run.returncode}; see {log}')
        sources = sorted((folder / 'generated').glob('game_cyc*.c'))
        if not sources:
            raise RuntimeError(f'NESRecomp produced no cycle sources; see {log}')
        stamp.write_text(json.dumps({p.name: digest(p) for p in sources}), encoding='utf-8', newline='\n')
    if args.program_prefix:
        sources = prefix_program(folder, sources, args.program_prefix)
    manifest = ''
    for name, values in [('CYC_PROJECT_SOURCES', sources), ('CYC_PROJECT_DEPENDS', dependencies + [KNOWN_DEVICES]),
                         ('CYC_PROJECT_ROM', [rom]), ('CYC_PROJECT_ROM_SHA256', [digest(rom)]),
                         ('CYC_PROJECT_LAUNCHER_SHA256', [launcher_digest(rom)]),
                         ('CYC_PROJECT_NATIVE_INTERVALS', [native_interval_board(rom, fds)]),
                         ('CYC_PROJECT_MOD_CRC32', [mod_identity(rom)]),
                         # The game id mod packages target when the title names none.
                         ('CYC_PROJECT_GAME_ID', [default_game_id(config)]),
                         # Accessories decided at build time (project.cmake).
                         ('CYC_PROJECT_INPUT_DEVICE', [input_device(rom, fds)]),
                         # Release checks (tools/check_embedded_data.py) read these.
                         ('CYC_PROJECT_FDS_BIOS', [bios] if fds else []),
                         ('CYC_PROJECT_CODE_MAP', sorted((folder / 'generated').glob('game_cyc_code.txt')))]:
        manifest += 'set(' + name + '\n' + ''.join('  ' + cmake_quote(p.as_posix() if isinstance(p, Path) else p) + '\n' for p in values) + ')\n'
    (out / 'sources.cmake').write_text(manifest, encoding='utf-8', newline='\n')


if __name__ == '__main__':
    main()
