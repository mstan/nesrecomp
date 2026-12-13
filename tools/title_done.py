#!/usr/bin/env python3
"""Is an NES / FDS title done? The script-checkable definition of done.

Model: n64llr tools/port/title_done.py. Every check reads a local clone of the
title (at the ref it has checked out) and the remote; one `gh api` call per
title lists its open pull requests. Exit status 1 when any title fails.

  title_done.py --engine <nesrecomp clone> --fds <fdsrecomp clone> --ui <recomp-ui clone> TITLE_CLONE...
  title_done.py ... --tsv census.tsv          also write the table

The engine, fdsrecomp and recomp-ui clones must have their default branches
fetched (origin/master, origin/main, origin/master). Checks:
  branches   only the default branch and open-PR heads exist on the remote
  pin        the engine gitlink is on the engine default's lineage (FDS: fdsrecomp, never nesrecomp)
  ui         the recomp-ui gitlink is on recomp-ui master's lineage
  cmake      one nesrecomp_add_cycle_game / fdsrecomp_add_game call; no legacy backend,
             generated/ or per-title engine settings
  legacy     no legacy-only files tracked
  tools      no private packager or copied engine tools
  boxart     cover art tracked
  mods       no MODS keyword (the engine gives every windowed title the Mods page)
  widescreen no title-owned widescreen package (the engine's Widescreen mod)
  zapper     no ZAPPER_PORT (the engine decides it from the cartridge database)
  engine     no title-named code in the engine (runner/ recompiler/ common/ tools/ of nesrecomp
             at --engine-ref, and of fdsrecomp at --fds-ref for a disk title)
  generated  no committed top-level generated/ on the checked-out ref
Not checked here (needs release downloads): the latest release's pins and exe strings
(assessment scan_releases.py / release_pins.py).
"""
import argparse, json, re, subprocess, sys
from pathlib import Path

# The function/frame backend's per-title files, in any directory (src/extras.c too).
LEGACY = re.compile(r'(^|/)(extras\.[ch]|nes_snapshot\.[ch]|verify_mode\.[ch]|recomp_stack\.[ch]|watchdog\.[ch]|regression\.test\.ts)$')
PRIVATE = re.compile(r'^(tools/release\.py|tools/package\.ps1|routes/run_routes\.py|tools/verify_\w*rom\.py)$')
FORBIDDEN = re.compile(r'NESRECOMP_BACKEND|runner\.cmake|\bgenerated/|INTERPROCEDURAL|\w*_ENABLE_NETPLAY|\w*_QUALIFIED\b|'
                       r'NESRECOMP_(PPU_IMPL|APU_OPERATION|NATIVE_WAIT_LOOPS|ENABLE_TRACE)')


def git(repo, *a, check=False):
    r = subprocess.run(['git', '-C', str(repo), *a], capture_output=True, text=True)
    return r.stdout.strip() if (r.returncode == 0 or not check) else None


def ancestor(repo, commit, ref):
    if not commit:
        return False
    if subprocess.run(['git', '-C', str(repo), 'cat-file', '-e', commit + '^{commit}'], capture_output=True).returncode:
        subprocess.run(['git', '-C', str(repo), 'fetch', '-q', 'origin', commit], capture_output=True)
    return subprocess.run(['git', '-C', str(repo), 'merge-base', '--is-ancestor', commit, ref],
                          capture_output=True).returncode == 0


def gitlink(title, path):
    line = git(title, 'ls-tree', 'HEAD', path)
    m = re.match(r'160000 commit ([0-9a-f]{40})', line or '')
    return m.group(1) if m else None


def check(title, args):
    res, notes = {}, {}
    files = git(title, 'ls-files').splitlines()
    remote = git(title, 'remote', 'get-url', 'origin')
    slug = re.search(r'[:/]([^/:]+/[^/]+?)(\.git)?$', remote).group(1)
    default = (git(title, 'symbolic-ref', '--short', 'refs/remotes/origin/HEAD') or 'origin/master').split('/', 1)[1]
    heads = [l.split('refs/heads/', 1)[1] for l in git(title, 'ls-remote', '--heads', 'origin').splitlines() if 'refs/heads/' in l]
    prs = subprocess.run(['gh', 'api', f'repos/{slug}/pulls?state=open&per_page=100', '--jq', '.[].head.ref'],
                         capture_output=True, text=True).stdout.split()
    extra = sorted(set(heads) - {default} - set(prs))
    res['branches'] = not extra
    if extra:
        notes['branches'] = ' '.join(extra)
    fds = 'fdsrecomp' in [Path(f).name for f in files] or gitlink(title, 'fdsrecomp') is not None
    if fds:
        pin = gitlink(title, 'fdsrecomp')
        res['pin'] = bool(pin) and gitlink(title, 'nesrecomp') is None and ancestor(args.fds, pin, args.fds_ref)
    else:
        pin = gitlink(title, 'nesrecomp')
        res['pin'] = ancestor(args.engine, pin, args.engine_ref)
    notes['pin'] = (pin or '-')[:7]
    ui = gitlink(title, 'recomp-ui')
    res['ui'] = ancestor(args.ui, ui, 'origin/master')
    notes['ui'] = (ui or '-')[:7]
    cm = (title / 'CMakeLists.txt').read_text(encoding='utf-8', errors='replace') if (title / 'CMakeLists.txt').exists() else ''
    calls = len(re.findall(r'^\s*(nesrecomp_add_cycle_game|fdsrecomp_add_game)\(', cm, re.M))
    bad = sorted({m.group(0) for m in FORBIDDEN.finditer(cm)})
    res['cmake'] = calls == 1 and not bad
    if not res['cmake']:
        notes['cmake'] = f'{calls} add calls; ' + ' '.join(bad)
    legacy = [f for f in files if LEGACY.match(f)]
    res['legacy'] = not legacy
    if legacy:
        notes['legacy'] = ' '.join(legacy)
    private = [f for f in files if PRIVATE.match(f)]
    mr = title / 'tools' / 'make_release.ps1'
    if mr.exists() and 'package_cycle_windows.ps1' not in mr.read_text(encoding='utf-8', errors='replace'):
        private.append('tools/make_release.ps1')
    res['tools'] = not private
    if private:
        notes['tools'] = ' '.join(private)
    res['boxart'] = any(re.match(r'^(assets/)?boxart\.(png|tga)$', f) for f in files)
    call = re.search(r'(nesrecomp_add_cycle_game|fdsrecomp_add_game)\((.*?)\)\s*$', cm, re.S | re.M)
    body = call.group(2) if call else ''
    res['mods'] = not re.search(r'(?<![\w"$])MODS(?=[\s)])', body)
    ws_pkgs = [f for f in files if re.search(r'mods/preloaded/packages/[^/]*\.enhancement\.widescreen/', f)]
    res['widescreen'] = not ws_pkgs
    if ws_pkgs:
        notes['widescreen'] = ws_pkgs[0].split('/')[3]
    elif 'WIDESCREEN' in body:
        notes['widescreen'] = 'engine'
    res['zapper'] = 'ZAPPER_PORT' not in cm
    prefix = ''
    for toml in ('game.toml', 'game-cycle.toml'):
        t = title / toml
        if t.exists():
            m = re.search(r'^output_prefix\s*=\s*"([^"]+)"', t.read_text(encoding='utf-8', errors='replace'), re.M)
            if m:
                prefix = m.group(1)
                break
    hits = []
    if prefix and len(prefix) > 3:
        # The engine at the lineage pins are checked against, and for a disk
        # title fdsrecomp too (both are engine code the title builds on).
        repos = [(args.engine, args.engine_ref, 'nesrecomp')] + ([(args.fds, args.fds_ref, 'fdsrecomp')] if fds else [])
        for repo, ref, name in repos:
            out = git(repo, 'grep', '-il', '-F', prefix, ref, '--', 'runner', 'recompiler', 'common', 'tools')
            hits += [f'{name}/' + h.split(':', 1)[1] for h in (out or '').splitlines()
                     if not re.search(r'\.(md|txt|toml|json|tsv)$', h)]
    res['engine'] = not hits
    if hits:
        notes['engine'] = f'{len(hits)} files name "{prefix}": ' + ' '.join(hits[:3])
    res['generated'] = not any(f.startswith('generated/') and f.endswith(('.c', '.h')) for f in files)
    return slug, res, notes


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--engine', type=Path, required=True)
    ap.add_argument('--fds', type=Path, required=True)
    ap.add_argument('--ui', type=Path, required=True)
    ap.add_argument('--engine-ref', default='origin/master', help='the lineage engine pins must be on (default origin/master)')
    ap.add_argument('--fds-ref', default='origin/main', help='the lineage fdsrecomp pins must be on (default origin/main)')
    ap.add_argument('--tsv', type=Path)
    ap.add_argument('titles', nargs='+', type=Path)
    args = ap.parse_args()
    keys = ['branches', 'pin', 'ui', 'cmake', 'legacy', 'tools', 'boxart', 'mods', 'widescreen', 'zapper', 'engine', 'generated']
    rows, failed = [], 0
    for t in args.titles:
        slug, res, notes = check(t, args)
        done = all(res.values())
        failed += not done
        rows.append([slug.split('/')[1], 'DONE' if done else 'open'] +
                    [('ok' if res[k] else 'FAIL') + (f' ({notes[k]})' if k in notes else '') for k in keys])
    head = ['title', 'state'] + keys
    print('| ' + ' | '.join(head) + ' |\n|' + '---|' * len(head))
    for r in rows:
        print('| ' + ' | '.join(r) + ' |')
    if args.tsv:
        args.tsv.write_text('\n'.join('\t'.join(r) for r in [head] + rows) + '\n', encoding='utf-8')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
