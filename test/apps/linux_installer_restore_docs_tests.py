"""Execute the README and Wiki restore examples on disposable stopped boards."""
import html
import gzip
import io
import os
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile
import textwrap

ROOT = Path(__file__).resolve().parents[2]


def examples():
    readme = (ROOT / 'distribution/linux/README.txt').read_text()
    block = readme.split('                board="$HOME/sfx"', 1)
    assert len(block) == 2
    start = readme.rfind('            (', 0, readme.index('                board="$HOME/sfx"'))
    end = readme.index('            )', start) + len('            )')
    yield textwrap.dedent(readme[start:end])
    wiki = (ROOT / 'docs/sysop/linux-controls.html').read_text().split('id="update-undo"', 1)[1]
    yield html.unescape(re.search(r'<pre><code>(.*?)</code></pre>', wiki, re.S)[1])


def main():
    blocks = list(examples())
    assert blocks[0] == blocks[1], 'README and Wiki must use the same restore commands'
    checks = 0
    for block in blocks:
        for scenario in ('restore', 'no-definitions', 'existing-directory', 'existing-file', 'dangling-link',
                         'missing-snapshot', 'bad-gzip', 'bad-tar'):
            with tempfile.TemporaryDirectory(prefix='sfx-restore-docs-') as folder:
                home = Path(folder)
                board = home / 'sfx'; board.mkdir(mode=0o700)
                (board / 'data').mkdir(); (board / 'data/board.txt').write_text('updated board')
                backup = board / 'backup/installer'; backup.mkdir(parents=True)
                snapshot = backup / 'selected.tar.gz'
                with tarfile.open(snapshot, 'w:gz') as archive:
                    member = tarfile.TarInfo('data'); member.type = tarfile.DIRTYPE; member.mode = 0o700
                    archive.addfile(member)
                    body = b'original board'
                    member = tarfile.TarInfo('data/board.txt'); member.size = len(body); member.mode = 0o600
                    archive.addfile(member, io.BytesIO(body))
                (board / 'backup/managed.txt').write_text('keep backups')
                if scenario != 'no-definitions':
                    (board / 'data/clamav').mkdir(); (board / 'data/clamav/main.cvd').write_text('definitions')
                aside = home / 'sfx-after-update'
                if scenario == 'existing-directory':
                    (aside / 'backup/installer').mkdir(parents=True)
                    (aside / 'backup/installer/selected.tar.gz').write_bytes(b'older snapshot')
                elif scenario == 'existing-file':
                    aside.write_text('keep this file')
                elif scenario == 'dangling-link':
                    aside.symlink_to('missing')
                elif scenario == 'missing-snapshot':
                    snapshot.unlink()
                elif scenario == 'bad-gzip':
                    snapshot.write_bytes(snapshot.read_bytes()[:-8] + b'broken!!')
                elif scenario == 'bad-tar':
                    snapshot.write_bytes(gzip.compress(b'this is not tar' * 100))
                result = subprocess.run(['bash', '-c', block.replace("snapshot='SNAPSHOT'", "snapshot='selected.tar.gz'")],
                                        env=dict(os.environ, HOME=str(home)), capture_output=True, text=True)
                if scenario in ('restore', 'no-definitions'):
                    assert result.returncode == 0, result.stderr
                    assert (board / 'data/board.txt').read_text() == 'original board'
                    assert (aside / 'data/board.txt').read_text() == 'updated board'
                    assert (board / 'backup/managed.txt').read_text() == 'keep backups'
                    assert (board / 'backup/installer/selected.tar.gz').is_file()
                    if scenario == 'restore':
                        assert (board / 'data/clamav/main.cvd').read_text() == 'definitions'
                    assert board.stat().st_mode & 0o777 == 0o700
                else:
                    assert result.returncode != 0, scenario + ' must stop the restore'
                    assert (board / 'data/board.txt').read_text() == 'updated board', scenario
                    assert not (aside / 'sfx').exists(), 'must never nest the board in an old set-aside directory'
                    if scenario == 'existing-directory':
                        assert (aside / 'backup/installer/selected.tar.gz').read_bytes() == b'older snapshot'
                checks += 1
    print('PASS', checks, 'README/Wiki restore scenarios')


if __name__ == '__main__':
    main()
