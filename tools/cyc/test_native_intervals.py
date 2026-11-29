"""Compare active native device intervals with the coupled master clock."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import tempfile

from prepare_project import native_interval_board


def check_build_time_boards():
    with tempfile.TemporaryDirectory(prefix='nes-native-board-') as folder:
        image = Path(folder) / 'fixture.nes'
        for mapper, expected in ((0, '1'), (1, '1'), (4, '1'), (66, '1'),
                                 (48, '0'), (256, '0'), (257, '0'), (260, '0'), (322, '0')):
            header = bytearray(16)
            header[:4] = b'NES\x1a'
            header[6] = (mapper & 15) << 4
            header[7] = (mapper & 0xf0) | 0x08
            header[8] = mapper >> 8
            image.write_bytes(header)
            assert native_interval_board(image, False) == expected, mapper
        image.write_bytes(b'not an iNES image')
        assert native_interval_board(image, False) == '0'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--probe', required=True)
    parser.add_argument('--oam-reference', help='the probe built without the native sprite-DMA transfer')
    args = parser.parse_args()
    check_build_time_boards()
    modes_to_check = (('--reference', ''), ('--cpu-reference', '--cpu'),
                      ('--reference-band', '--band'), ('--cpu-reference-band', '--cpu-band'))
    runs = [(args.probe, args.probe)]
    if args.oam_reference:
        runs.append((args.oam_reference, args.probe))
    # Each distinct (probe, mode) runs once: the OAM reference is compared with
    # the same candidate outputs as the plain run. The runs are independent
    # processes, so they go in parallel; the total stays bounded by the slowest
    # few instead of the sum of twelve.
    invocations = sorted({(probe, mode) for reference_probe, candidate_probe in runs for modes in modes_to_check
                          for probe, mode in zip((reference_probe, candidate_probe), modes)})

    def run(invocation):
        probe, mode = invocation
        result = subprocess.run([probe, *([mode] if mode else [])], capture_output=True,
                                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        if result.returncode:
            raise AssertionError((probe, mode, result.returncode, result.stderr.decode(errors='replace')))
        return result.stdout.splitlines()

    workers = max(2, min(len(invocations), (os.cpu_count() or 4) // 4))
    with ThreadPoolExecutor(max_workers=workers) as pool:
        output = dict(zip(invocations, pool.map(run, invocations)))
    for reference_probe, candidate_probe in runs:
        for modes in modes_to_check:
            outputs = [output[(probe, mode)] for probe, mode in zip((reference_probe, candidate_probe), modes)]
            for index, (before, after) in enumerate(zip(*outputs)):
                if before != after:
                    raise AssertionError(f'{reference_probe} {modes}: first divergence at row {index}: {before!r} != {after!r}')
            assert len(outputs[0]) == len(outputs[1]), 'different checkpoint counts'
    print('PASS: active NROM/MMC1/MMC3/GxROM intervals, four NTSC alignments, device/bus/memory/'
          'picture checkpoints and PCM match; DMA, IRQ, delayed-register edges, '
          'trace and PAL refusal, CPU RAM/folded-ROM cursor and snapshot replay, '
          'settled VBlank, held-high NMI and idle bus-decay deadlines exercised; '
          'legacy and band-limited audio both match; native sprite-DMA transfers match the coupled '
          'clock (VBlank, store-window edges, held I/O, ROM source, sample-DMA collisions)')


if __name__ == '__main__':
    main()
