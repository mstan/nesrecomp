"""Save link-time build facts and add a path-free BUILD.json to player packages.

Old trees without a POST_BUILD snapshot report source identity as unavailable;
the packager's checkout is never substituted for the compiled engine.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess


def cache_values(build):
    return dict(re.findall(r'^([^:#=\r\n]+):[^=\r\n]+=([^\r\n]*)$',
                           (Path(build) / 'CMakeCache.txt').read_text(encoding='utf-8'), re.MULTILINE))


def prepare(build):
    query = Path(build) / '.cmake/api/v1/query/client-nesrecomp-build-record'
    query.mkdir(parents=True, exist_ok=True)
    (query / 'codemodel-v2').touch()


def source_identity(root):
    if not root:
        return {'commit': None, 'dirty': None}
    def git(*args):
        result = subprocess.run(['git', '-C', str(root), *args], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        return result.stdout.strip() if result.returncode == 0 else None
    try:
        commit = git('rev-parse', 'HEAD')
        if not commit or not re.fullmatch(r'[0-9a-f]{40,64}', commit):
            return {'commit': None, 'dirty': None}
        status = git('status', '--porcelain', '--untracked-files=no')
        return {'commit': commit, 'dirty': bool(status) if status is not None else None}
    except OSError:
        return {'commit': None, 'dirty': None}


def sanitize_flags(text, roots):
    # Preserve switches (including MSVC /O2) while removing machine locations.
    for root in sorted(filter(None, roots), key=len, reverse=True):
        for spelling in {root, root.replace('\\', '/'), root.replace('/', '\\')}:
            text = re.sub(re.escape(spelling), '<path>', text, flags=re.IGNORECASE)
    text = re.sub(r'''(["'])(?:[A-Za-z]:[/\\]|\\\\|/)[^"']*\1''', '"<path>"', text)
    text = re.sub(r'(?:[A-Za-z]:[/\\]|\\\\)[^\s"\';]*', '<path>', text)
    # Unix absolute paths with multiple components, and single-component paths
    # in path-taking options. A bare MSVC slash switch is not a path.
    text = re.sub(r'(?<![\w<>])/(?:[^\s/"\';]+/)+[^\s"\';]*', '<path>', text)
    text = re.sub(r'((?:=|^-I|^-L|^-F|\s-I|\s-L|\s-F|--sysroot\s+|-isysroot\s+|-isystem\s+))/'
                  r'[^\s"\';]+', r'\1<path>', text)
    return text


def compile_facts(build, target, configuration, roots):
    """Read generated target flags, not nominal CMAKE_*_FLAGS_RELEASE values."""
    reply = Path(build) / '.cmake/api/v1/reply'
    indexes = sorted(reply.glob('index-*.json'), reverse=True)
    try:
        if indexes:
            index = json.loads(indexes[0].read_text())
            obj = next(x for x in index['objects'] if x['kind'] == 'codemodel' and x['version']['major'] == 2)
            model = json.loads((reply / obj['jsonFile']).read_text())
            config = next(x for x in model['configurations'] if x['name'] == configuration)
            entry = next(x for x in config['targets'] if x['name'] == target)
            data = json.loads((reply / entry['jsonFile']).read_text())
            groups, debug = [], {}
            for group in data.get('compileGroups', []):
                flags = ' '.join(x['fragment'] for x in group.get('compileCommandFragments', []))
                item = {'language': group['language'], 'flags': sanitize_flags(flags, roots)}
                if item not in groups:
                    groups.append(item)
                for define in group.get('defines', []):
                    key, _, value = define['define'].partition('=')
                    if key in ('NESRECOMP_DEBUG_TCP', 'NESRECOMP_DEBUG_RINGS'):
                        debug[key] = value
            return {'origin': 'CMake file API target compile groups', 'groups': groups,
                    'debug_definitions': debug}
    except (OSError, ValueError, KeyError, StopIteration):
        pass
    return {'origin': 'unavailable (no matching CMake file API reply)', 'groups': [],
            'debug_definitions': {}}


def record_path(build, target, configuration):
    if not re.fullmatch(r'[\w.+-]+', target) or not re.fullmatch(r'[\w.+-]*', configuration):
        raise ValueError('Invalid target or configuration')
    return Path(build) / 'nesrecomp-build-records' / (target + '-' + (configuration or 'default') + '.json')


def build_facts(build, target, configuration, cache):
    roots = [str(Path(build).resolve())] + [value for key, value in cache.items()
             if (key.endswith(('_DIR', '_ROOT')) or key == 'CMAKE_HOME_DIRECTORY') and value]
    return {'schema': 1, 'target': target, 'configuration': configuration,
            'profile': cache.get('NESRECOMP_BUILD_PROFILE') if cache.get('NESRECOMP_BUILD_PROFILE') in ('quick', 'release') else None,
            'compiler_flags': compile_facts(build, target, configuration, roots)}


def capture(args):
    cache = cache_values(args.build)
    record = build_facts(args.build, args.target, args.configuration, cache)
    record['identity'] = 'captured after target link; dirty marks tracked source changes'
    record['sources'] = {name: source_identity(root) for name, root in (
        ('title', args.project), ('engine', args.engine), ('launcher', args.launcher))}
    path = record_path(args.build, args.target, args.configuration)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')


def require_player_build(cache):
    for key in ('NESRECOMP_DEBUG_RINGS', 'NESRECOMP_DEBUG_TCP'):
        if cache.get(key, '').upper() in ('ON', 'TRUE', '1', 'YES'):
            raise RuntimeError(f'Refusing to package a developer build ({key}=ON).')


def stage(build, directory, target, configuration='Release', purpose='player'):
    cache = cache_values(build)
    if purpose == 'player':
        require_player_build(cache)
    path = record_path(build, target, configuration)
    if path.is_file():
        record = json.loads(path.read_text(encoding='utf-8'))
        if record['profile'] != 'release' or record['configuration'] != 'Release':
            raise RuntimeError('Refusing to package a saved non-release build record.')
        for key, value in record['compiler_flags']['debug_definitions'].items():
            if purpose == 'player' and value == '1':
                raise RuntimeError(f'Refusing to package a saved developer build ({key}=1).')
    else:
        record = build_facts(build, target, configuration, cache)
        record['identity'] = 'unavailable: legacy build has no link-time snapshot; profile/flags describe configuration only'
        record['sources'] = {name: {'commit': None, 'dirty': None} for name in ('title', 'engine', 'launcher')}
    if purpose == 'private-review':
        groups = record['compiler_flags']['groups']
        if not path.is_file() or not groups:
            raise RuntimeError('Private review requires captured link-time optimized build facts.')
        for group in groups:
            flags = group['flags']
            options = re.findall(r'(?:^|\s)(-O(?:[0-3sg]|fast)|/O[12dx])(?=\s|$)', flags)
            if not options or options[-1] not in ('-O2', '-O3', '-Ofast', '/O1', '/O2', '/Ox') or not re.search(r'(?:^|\s)[-/]DNDEBUG(?:\s|$)', flags):
                raise RuntimeError('Private review requires optimized Release target flags and NDEBUG.')
    record['package_purpose'] = purpose
    # Only controlled metadata and sanitized compiler flags are serialized;
    # source/build directories and original input paths never enter BUILD.json.
    (Path(directory) / 'BUILD.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    query = sub.add_parser('prepare')
    query.add_argument('--build', required=True, type=Path)
    save = sub.add_parser('capture')
    for name in ('build', 'project', 'engine', 'target', 'configuration', 'launcher'):
        save.add_argument('--' + name, required=True)
    write = sub.add_parser('stage')
    for name in ('build', 'stage', 'target'):
        write.add_argument('--' + name, required=True)
    write.add_argument('--configuration', default='Release')
    write.add_argument('--purpose', choices=('player', 'private-review'), default='player')
    args = parser.parse_args()
    if args.command == 'prepare':
        prepare(args.build)
    elif args.command == 'capture':
        capture(args)
    else:
        stage(args.build, args.stage, args.target, args.configuration, args.purpose)


if __name__ == '__main__':
    main()
