"""Exercise the documented restore command on disposable, stopped boards."""
import argparse
import gzip
import html
import os
from pathlib import Path
import re
import runpy
import subprocess
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
INSTALLER = ROOT / 'distribution/linux/install.py'


def documented_command():
    example = re.compile(r'python3 install\.py --prefix "\$HOME/sfx" --restore-snapshot SNAPSHOT')
    readme = (ROOT / 'distribution/linux/README.txt').read_text()
    wiki = (ROOT / 'docs/sysop/linux-controls.html').read_text().split('id="update-undo"', 1)[1]
    [a], [b] = example.findall(readme), example.findall(html.unescape(wiki))
    assert a == b
    return a


def seed_board(home, installer, mount):
    board = home / 'sfx'
    board.mkdir(mode=0o700)
    (board / 'backup').mkdir(mode=0o700)
    if mount:
        subprocess.run(['mount', '-t', 'tmpfs', '-o', 'size=96m,mode=0700',
                        'tmpfs', str(board / 'backup')], check=True)
    return board


def snapshot_contents(board, installer, definitions):
    marker = board / installer['LAYOUT_MARKER']
    marker.parent.mkdir(mode=0o700)
    marker.write_bytes(installer['LAYOUT_BYTES'])
    marker.chmod(0o600)
    (marker.parent / 'sfx.conf').write_text('fixture settings')
    (board / 'data').mkdir(mode=0o700)
    (board / 'data/board.txt').write_text('original board')
    os.link(board / 'data/board.txt', board / 'data/linked.txt')
    (board / 'data/look.txt').symlink_to('board.txt')
    if definitions:
        (board / 'data/clamav').mkdir(mode=0o700)
        (board / 'data/clamav/main.cvd').write_text('definitions')
    (board / 'backup/managed.txt').write_text('keep backups')
    snapshot = installer['snapshot_board'](board, '1.0.0b12')
    # Replace the updated file independently of the old hard-linked paths.
    updated = board / 'data/updated.tmp'
    updated.write_text('updated board')
    updated.replace(board / 'data/board.txt')
    (board / 'data/after.txt').write_text('keep after restore')
    return snapshot


def scenario(name, example, installer):
    mounted = name == 'mounted-backup'
    with tempfile.TemporaryDirectory(prefix='sfx-restore-docs-') as folder:
        home = Path(folder)
        board = seed_board(home, installer, mounted)
        backup = board / 'backup'
        try:
            original = backup.stat()
            if mounted:
                assert backup.is_mount() and original.st_dev != board.stat().st_dev
            snapshot = snapshot_contents(board, installer, definitions=name != 'no-definitions')
            aside = home / 'sfx-after-update'
            if name == 'existing-directory':
                (aside / 'backup/installer').mkdir(parents=True)
                (aside / 'backup/installer' / snapshot.name).write_bytes(b'older snapshot')
            elif name == 'existing-file':
                aside.write_text('keep this file')
            elif name == 'dangling-link':
                aside.symlink_to('missing')
            elif name == 'missing-snapshot':
                snapshot.unlink()
            elif name == 'bad-gzip':
                snapshot.write_bytes(snapshot.read_bytes()[:-8] + b'broken!!')
            elif name == 'bad-tar':
                snapshot.write_bytes(gzip.compress(b'this is not tar' * 100))
            elif name == 'rename-error':
                rename = os.rename
                def fail_once(old, new):
                    if Path(old).parent.name.startswith('.sfx-restore-') and Path(new) == board / 'data':
                        raise OSError('injected move failure')
                    return rename(old, new)
                with patch.object(os, 'rename', fail_once):
                    try:
                        installer['restore_snapshot'](board, snapshot.name)
                    except OSError as error:
                        assert str(error) == 'injected move failure'
                    else:
                        raise AssertionError('The restore unexpectedly completed')
                assert (board / 'data/board.txt').read_text() == 'updated board'
                assert (board / 'data/after.txt').read_text() == 'keep after restore'
                assert not aside.exists()
                assert not list(home.glob('.sfx-restore-*'))
                assert (backup / 'managed.txt').read_text() == 'keep backups'
                return

            result = subprocess.run(['bash', '-c', example.replace('SNAPSHOT', snapshot.name)],
                                    cwd=INSTALLER.parent, env=dict(os.environ, HOME=str(home)),
                                    capture_output=True, text=True)
            current = backup.stat()
            assert (current.st_dev, current.st_ino) == (original.st_dev, original.st_ino)
            assert (backup / 'managed.txt').read_text() == 'keep backups'
            if name in ('restore', 'no-definitions', 'mounted-backup'):
                assert result.returncode == 0, result.stderr
                assert (board / 'data/board.txt').read_text() == 'original board'
                assert (board / 'data/board.txt').samefile(board / 'data/linked.txt')
                assert (board / 'data/look.txt').is_symlink()
                assert (aside / 'data/board.txt').read_text() == 'updated board'
                assert (aside / 'data/after.txt').read_text() == 'keep after restore'
                assert snapshot.is_file()
                if name != 'no-definitions':
                    assert (board / 'data/clamav/main.cvd').read_text() == 'definitions'
                if mounted:
                    assert backup.is_mount()
            else:
                assert result.returncode != 0, name + ' must stop the restore'
                assert (board / 'data/board.txt').read_text() == 'updated board', name
                if name == 'existing-directory':
                    assert (aside / 'backup/installer' / snapshot.name).read_bytes() == b'older snapshot'
        finally:
            if mounted:
                subprocess.run(['umount', str(backup)], check=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--mounted-backup', action='store_true', help='Run in a private user/mount namespace')
    args = parser.parse_args()
    installer = runpy.run_path(str(INSTALLER))
    example = documented_command()
    cases = ['restore', 'no-definitions', 'existing-directory', 'existing-file', 'dangling-link',
             'missing-snapshot', 'bad-gzip', 'bad-tar', 'rename-error']
    if args.mounted_backup:
        cases.append('mounted-backup')
    for name in cases:
        scenario(name, example, installer)
        print('PASS snapshot restore:', name)


if __name__ == '__main__':
    main()
