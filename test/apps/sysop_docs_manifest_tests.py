"""Linux-side copy of the Windows Setup rule for the bundled sysop documentation.

cmake/GenerateSysopDocs.cmake stops the Windows Setup build with "Starter
documentation binding changed" when any file named in
distribution/windows/sysop-docs-manifest.json differs from its pinned SHA-256,
or when a file under docs/sysop is not listed. The Windows job does not run on
every change, so this applies the same rule on Linux.

Run from anywhere:  python3 -B test/apps/sysop_docs_manifest_tests.py
"""
import hashlib
import json
from pathlib import Path
import re
import sys
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
README = 'distribution/windows/README.txt'


def main():
    manifest = json.loads((ROOT / 'distribution/windows/sysop-docs-manifest.json').read_text(encoding='utf-8'))
    bound = []
    stale = []
    for row in manifest['files']:
        path = row['path']
        if not (re.fullmatch(r'docs/sysop/[A-Za-z0-9_./-]+', path) or path == README):
            continue  # Reference and authoring material is never shipped.
        assert path not in bound, 'Duplicate starter documentation entry: ' + path
        bound.append(path)
        actual = hashlib.sha256((ROOT / path).read_bytes()).hexdigest().upper()
        if actual != row['sha256'].upper():
            stale.append(path)
    assert not stale, ('Starter documentation binding changed (update distribution/windows/'
                       'sysop-docs-manifest.json with the new SHA-256, uppercase): ' + ', '.join(stale))
    required = sorted([p.relative_to(ROOT).as_posix() for p in (ROOT / 'docs/sysop').rglob('*') if p.is_file()] + [README])
    assert sorted(bound) == required, ('Every docs/sysop file and the Windows README must be bound by the manifest. '
                                       'Unbound: ' + ', '.join(sorted(set(required) - set(bound))) +
                                       '; listed but missing: ' + ', '.join(sorted(set(bound) - set(required))))
    print('PASS', len(bound), 'bundled documentation files match the Windows manifest')

    # Setup includes the generator from a standalone cmake -P invocation.
    # Do not set cmake_minimum_required here: that would mask missing policy
    # setup in the production include (notably CMP0057 for IN_LIST).
    with tempfile.TemporaryDirectory(prefix='sfx-setup-docs-') as folder:
        output = Path(folder)
        wrapper = output / 'generate.cmake'
        wrapper.write_text(
            'set(STOCK_MENU_ROOT [==[' + (ROOT / 'distribution').as_posix() + ']==])\n'
            'set(OUTPUT_DIRECTORY [==[' + output.as_posix() + ']==])\n'
            'file(WRITE "${OUTPUT_DIRECTORY}/payload.rc" "")\n'
            'set(STARTER_DOC_FILES 0)\n'
            'include([==[' + (ROOT / 'cmake/GenerateSysopDocs.cmake').as_posix() + ']==])\n',
            encoding='utf-8')
        generated = subprocess.run(['cmake', '-P', str(wrapper)], capture_output=True, text=True)
        assert generated.returncode == 0, generated.stdout + generated.stderr
        inventory = (output / 'sysop_docs_payload.inc').read_text(encoding='utf-8')
        for row in manifest['files']:
            if row['path'].startswith('docs/sysop/'):
                destination = 'Docs/Sysop/' + row['path'][len('docs/sysop/'):]
                assert 'L"' + destination + '"' in inventory, destination
                assert row['sha256'].upper() in inventory, row['path']
        print('PASS standalone Setup documentation generator and embedded Wiki inventory')


if __name__ == '__main__':
    sys.exit(main())
