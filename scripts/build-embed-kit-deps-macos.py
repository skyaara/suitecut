#!/usr/bin/env python3
"""Build the static OpenSSL the macOS embed kit links, for macOS 14.

The kit may link only system libraries (scripts/package-embed-kit-macos.py
checks it with otool), and Homebrew's builds target the host's macOS, so
OpenSSL is built here from the source pinned in
native/browser/macos-kit-deps.json, as static libraries only.

  python3 scripts/build-embed-kit-deps-macos.py fetch --work .suitecut/kit-deps
  python3 scripts/build-embed-kit-deps-macos.py build --work .suitecut/kit-deps

`fetch` downloads and checks each archive; `build` (run it in the build
slot) extracts each into its own folder and installs into WORK/prefix.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
PINS = json.loads((ROOT / 'native/browser/macos-kit-deps.json').read_text())
ORDER = ['openssl']
JOBS = '2'
# OpenSSL compiles its prefix in (ENGINESDIR, MODULESDIR, OPENSSLDIR). Give
# it a folder no user can create, never this build's path: the kit loads no
# engines or modules and reads no openssl.cnf.
OPENSSL_PREFIX = '/var/empty/suitecut-openssl'


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def archive(work, name):
    url = PINS['packages'][name]['url']
    return work / 'archives' / (name + '-' + url.rsplit('/', 1)[1])


def fetch(work):
    (work / 'archives').mkdir(parents=True, exist_ok=True)
    for name in ORDER:
        pin = PINS['packages'][name]
        target = archive(work, name)
        if not target.exists() or digest(target) != pin['sha256']:
            partial = target.with_name(target.name + '.partial')
            with urllib.request.urlopen(pin['url'], timeout=120) as response, partial.open('wb') as out:
                shutil.copyfileobj(response, out)
            if digest(partial) != pin['sha256']:
                partial.unlink()
                raise ValueError(f'{name}: sha256 differs from the pin')
            partial.rename(target)
        print(json.dumps({'package': name, 'archive': str(target), 'sha256': pin['sha256']}), flush=True)


def run(command, cwd, env):
    print('+', ' '.join(str(x) for x in command), flush=True)
    subprocess.run([str(x) for x in command], cwd=cwd, env=env, check=True)


def extract(work, name):
    target = work / 'src' / name
    if target.exists():
        shutil.rmtree(target)
    target.mkdir(parents=True)
    path = archive(work, name)
    if digest(path) != PINS['packages'][name]['sha256']:
        raise ValueError(f'{name}: sha256 differs from the pin; fetch again')
    with tarfile.open(path) as tar:
        tar.extractall(target, filter='data')
    (top,) = [p for p in target.iterdir() if p.is_dir()]
    return top


def build(work):
    prefix = work / 'prefix'
    if prefix.exists():
        shutil.rmtree(prefix)
    prefix.mkdir(parents=True)
    minimum = PINS['deploymentTarget']
    flags = f'-arch arm64 -mmacosx-version-min={minimum} -O2'
    env = {key: value for key, value in os.environ.items() if not key.startswith(('CFLAGS', 'LDFLAGS', 'CPPFLAGS'))}
    env.update({'MACOSX_DEPLOYMENT_TARGET': minimum, 'CFLAGS': flags, 'LDFLAGS': flags})
    source = extract(work, 'openssl')
    # OpenSSL compiles its whole compiler command line in (openssl version -f),
    # so nothing here may name WORK: it builds in-tree with relative names.
    run(['./Configure', 'darwin64-arm64-cc', 'no-shared', 'no-module', 'no-tests', 'no-docs',
         f'--prefix={OPENSSL_PREFIX}', '--libdir=lib', f'--openssldir={OPENSSL_PREFIX}',
         f'-mmacosx-version-min={minimum}'], source, env)
    run(['make', f'-j{JOBS}', 'build_libs'], source, env)
    # Install through DESTDIR, then point the pkg-config and CMake files at
    # the real prefix the engine and client builds use.
    stage = work / 'openssl-stage'
    shutil.rmtree(stage, ignore_errors=True)
    run(['make', 'install_dev', f'DESTDIR={stage}'], source, env)
    shutil.copytree(stage / OPENSSL_PREFIX.lstrip('/'), prefix, dirs_exist_ok=True, symlinks=True)
    shutil.rmtree(stage)
    for path in [*(prefix / 'lib/pkgconfig').glob('*.pc'), *(prefix / 'lib/cmake').rglob('*.cmake')]:
        path.write_text(path.read_text().replace(OPENSSL_PREFIX, str(prefix)))

    for path in sorted((prefix / 'lib').glob('*.dylib')):
        raise ValueError(f'A shared library was installed: {path}')
    for path in sorted((prefix / 'lib').glob('*.a')):
        if str(work).encode() in path.read_bytes():
            raise ValueError(f'{path.name} names this build\'s folder {work}')
    shutil.rmtree(work / 'src')
    manifest = {'deploymentTarget': minimum, 'packages': PINS['packages'],
                'libraries': {p.name: digest(p) for p in sorted((prefix / 'lib').glob('*.a'))}}
    (prefix / 'kit-deps.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps({'prefix': str(prefix), 'libraries': sorted(manifest['libraries'])}), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('step', choices=['fetch', 'build'])
    parser.add_argument('--work', type=Path, required=True)
    args = parser.parse_args()
    work = args.work.resolve()
    fetch(work) if args.step == 'fetch' else build(work)


if __name__ == '__main__':
    main()
