"""The native picture service against the LLE dot machine (runner/cyc/tests/native_picture_probe.c).

Both builds of the probe run the same stimulus; every line (NMI edge cycles,
frame-end instruction boundaries, $2002 values, memory and picture hashes)
must be identical. The checks after the comparison make sure the stimulus
still reaches what it is there for.
"""
import argparse
import subprocess


def run(exe):
    result = subprocess.run([exe], capture_output=True, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    if result.returncode:
        raise AssertionError((exe, result.returncode, result.stderr.decode(errors='replace')))
    return result.stdout.decode().splitlines()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--candidate', required=True)
    parser.add_argument('--reference', required=True)
    args = parser.parse_args()
    reference, candidate = run(args.reference), run(args.candidate)
    # Each case restarts the machine, so its lines are compared on their own:
    # one divergence does not hide the next case's.
    def cases_of(lines):
        out, current = {}, None
        for line in lines:
            if line.startswith('case '):
                current = line
                out[current] = []
            elif current:
                out[current].append(line)
        return out
    want_cases, got_cases = cases_of(reference), cases_of(candidate)
    failures = []
    for case, want in want_cases.items():
        got = got_cases.get(case, [])
        for index, (a, b) in enumerate(zip(want, got)):
            if a != b:
                failures.append(f'{case}: first divergence at line {index}: reference {a!r} != native {b!r}')
                break
        else:
            if len(want) != len(got):
                failures.append(f'{case}: {len(want)} != {len(got)} lines')
    if failures:
        raise AssertionError(f'{len(failures)} of {len(want_cases)} cases differ:\n' + '\n'.join(failures))
    assert len(reference) == len(candidate), f'{len(reference)} != {len(candidate)} lines'
    cases = [line for line in reference if line.startswith('case ')]
    assert len(cases) == 30, len(cases)
    assert sum(' nmi ' in line for line in reference) > 1000, 'NMI edges observed'
    assert sum(' frame ' in line for line in reference) > 1000, 'frame ends observed'
    reads = {line.split()[3] for line in reference if line.startswith('st ') and ' read ' in line}
    assert any(int(r, 16) & 0x80 for r in reads) and any(not int(r, 16) & 0x80 for r in reads), \
        f'$2002 reads on both sides of the flag edge: {reads}'
    took = {line.split()[3] for line in reference if line.startswith('dm ') and ' took ' in line}
    assert len(took) > 1, f'sprite DMA lengths of both APU phases: {took}'
    pictures = {}
    current = ''
    for line in reference:
        if line.startswith('case '):
            current = line
        elif line.startswith('ct ') and ' picture ' in line:
            pictures.setdefault(current, set()).add(line.split()[3])
    assert pictures and all(len(p) > 1 for p in pictures.values()), \
        'every $2000 sweep includes a write whose window meets the horizontal copy'
    print(f'PASS: {len(cases)} cases, {len(reference)} observations identical to the LLE dot machine '
          '(NMI edges, frame ends, $2002 edge reads, $2000 nametable window at dot 257, '
          'sprite DMA phase after added lines, NTSC alignments and PAL, 0/1/128 extra scanlines, '
          'rendering on and off, native intervals)')


if __name__ == '__main__':
    main()
