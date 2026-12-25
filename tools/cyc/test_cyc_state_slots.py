#!/usr/bin/env python3
"""The save-state browser through the actual windowed host: F7 opens it, S
saves the selected slot, Enter loads it, a restart loads the same slot.

--appimage runs the program the way an AppImage does: the executable's folder
cannot be written and APPIMAGE names the outer file; the slots must land in
saves/ beside that file. The control in the same mode has no APPIMAGE and must
report that the slot could not be written, so the check cannot pass on a
folder that was writable after all."""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
spec = importlib.util.spec_from_file_location('test_cyc_replay', HERE / 'test_cyc_replay.py')
rt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rt)
check = rt.check


def press(w, key):
    w.cmd('key', name=key, frames=2)


def panel(w, want):
    while w.cmd('state').get('state_panel') != want:
        time.sleep(0.01)


def said(w, text):
    """The browser announces each result on stdout once; wait for a new one."""
    while True:
        lines = [l for l in (w.out / 'stdout.log').read_text(errors='replace').splitlines() if l.startswith('[cyc states]')]
        if len(lines) > w.heard:
            w.heard += 1
            check(lines[w.heard - 1].endswith(text), f'wanted "{text}", the browser said "{lines[w.heard - 1]}"')
            return
        check(w.proc.poll() is None, 'the window exited')
        time.sleep(0.01)


def ram(w, addr):
    return int(w.cmd('read_ram', addr=addr, len=1)['hex'], 16)


def window(exe, rom, out, tag, env):
    w = rt.Window(exe, rom, out, tag, env_extra=env)
    w.heard = 0
    return w


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--window', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--appimage', action='store_true')
    args = parser.parse_args()
    out = args.out.resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    # A host temporary folder: a mounted Windows drive ignores chmod.
    with tempfile.TemporaryDirectory(prefix='nesrecomp-states-') as scratch:
        app = Path(scratch) / 'app'
        app.mkdir()
        exe = app / args.window.name
        shutil.copy2(args.window, exe)
        for dll in args.window.parent.glob('*.dll'):
            shutil.copy2(dll, app / dll.name)
        rom = out / 'slots.nes'
        rt.make_nes_rom(rom)
        os.environ.pop('APPIMAGE', None)
        env, root = {}, app
        try:
            if args.appimage:
                assert os.name == 'posix' and os.geteuid() != 0, 'AppImage: a POSIX user other than root'
                app.chmod(0o555)
                assert not os.access(app, os.W_OK)
                root = out / 'AppImages with spaces'
                root.mkdir()
                (root / 'Game.AppImage').touch()
                w = window(exe, rom, out, 'control', {})
                w.wait_until_frame(20)
                press(w, 'F7'); panel(w, 'states'); said(w, 'Save-state browser opened')
                press(w, 'S'); said(w, 'Could not write this save slot')
                w.quit()
                env = {'APPIMAGE': str(root / 'Game.AppImage')}
            slot = root / 'saves' / 'slots.slot01.cycstate'
            w = window(exe, rom, out, 'save', env)
            w.wait_until_frame(20)
            w.cmd('write_ram', addr=0x20, val=0x5A)
            w.wait_frames(3)
            press(w, 'F7'); panel(w, 'states'); said(w, 'Save-state browser opened')
            press(w, 'S'); said(w, 'State saved')
            check(slot.is_file() and slot.stat().st_size, f'no save state at {slot}')
            check(Path(f'{slot}.thumb').is_file(), 'no preview beside the save state')
            press(w, 'Escape'); panel(w, 'closed'); said(w, 'Closed without loading a state')
            w.cmd('write_ram', addr=0x20, val=0xA5)
            w.wait_frames(3)
            check(ram(w, 0x20) == 0xA5, 'the poke before the load')
            press(w, 'F7'); panel(w, 'states'); said(w, 'Save-state browser opened')
            press(w, 'Return'); said(w, 'State loaded')
            check(ram(w, 0x20) == 0x5A, 'the load restores the saved RAM')
            w.quit()
            w = window(exe, rom, out, 'restart', env)
            w.wait_until_frame(20)
            check(ram(w, 0x20) not in (0x5A, 0xA5), 'a restart begins at power-on')
            press(w, 'F7'); panel(w, 'states'); said(w, 'Save-state browser opened')
            press(w, 'Return'); said(w, 'State loaded')
            check(ram(w, 0x20) == 0x5A, 'the slot loads after a restart')
            w.quit()
            if args.appimage:
                check(not (app / 'saves').exists(), 'a save escaped into the embedded folder')
        finally:
            app.chmod(0o755)
    print(f'PASS: save-state slots, {"beside the AppImage" if args.appimage else "beside the executable"} ({rt.checks} checks)')


if __name__ == '__main__':
    main()
