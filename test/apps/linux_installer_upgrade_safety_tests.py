"""Version guard, --check, pre-upgrade snapshot and program retirement; normal Linux user."""
import contextlib
import fcntl
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tarfile
from unittest import mock

checks = []


def check(value, message):
    assert value, message
    checks.append(message)


def tree(root, skip=()):
    """Relative path -> sha256 (files), link text (links) or None (folders)."""
    result = {}
    for directory, dirs, files in os.walk(str(root), followlinks=False):
        here = Path(directory)
        for name in dirs + files:
            path = here / name
            rel = path.relative_to(root).as_posix()
            if any(rel == s or rel.startswith(s + '/') for s in skip):
                continue
            if path.is_symlink():
                result[rel] = 'link:' + os.readlink(str(path))
            elif path.is_file():
                result[rel] = hashlib.sha256(path.read_bytes()).hexdigest()
            else:
                result[rel] = None
    return result


def refused(action, text=''):
    try:
        action()
    except RuntimeError as error:
        return text in str(error)
    return False


def main():
    os.umask(0o077)  # fixture folders must be private whatever the caller umask is
    source, case = Path(sys.argv[1]), Path(sys.argv[2])
    check(sys.platform == 'linux' and os.geteuid() != 0 and case.is_absolute() and not case.exists(), 'fresh normal-user fixture')
    case.mkdir(mode=0o700)
    spec = importlib.util.spec_from_file_location('sfx_install_safety', source)
    module = importlib.util.module_from_spec(spec); spec.loader.exec_module(module)
    quiet = contextlib.redirect_stdout(io.StringIO())

    # Version ordering follows the real release names.
    order = ['0.9.9', '1.0.0a1', '1.0.0b4', '1.0.0b5', '1.0.0b9', '1.0.0b10', '1.0.0b11-rc1', '1.0.0b11-rc2',
             '1.0.0b11-rc3', '1.0.0b11', '1.0.0rc1', '1.0.0-rc2', '1.0.0', '1.0.1b1', '1.1.0']
    keys = [module.version_key(v) for v in order]
    check(all(k is not None for k in keys) and keys == sorted(keys), 'beta numbers compare numerically (b10 after b9)')
    check(all(module.version_key(v) is None for v in ('test-r1', '1.0', '1.0.0beta1', '', None, '1.0.0b', '1.0.0rc2-rc1', '1.0.0b11-rc',
                                                   '1.0.0b11-rc2-rc3', 'b11-rc2', '1.0.0b11_rc2')),
          'unrecognized versions are not compared')
    check(module.version_key('1.0.0b11-rc2') < module.version_key('1.0.0b11') and
          module.version_key('1.0.0b10') < module.version_key('1.0.0b11-rc1'), 'bN-rcM sorts below bN and above the previous beta')
    check('Updating 1.0.0b11-rc3 to 1.0.0b11' in module.version_decision('1.0.0b11-rc3', '1.0.0b11'), 'release candidate updates to its release')
    check('Updating 1.0.0b10 to 1.0.0b11-rc2' in module.version_decision('1.0.0b10', '1.0.0b11-rc2'), 'beta updates to the next candidate')
    check(refused(lambda: module.version_decision('1.0.0b11-rc3', '1.0.0b11-rc2'), '--allow-downgrade'),
          'older release candidate is refused as a downgrade')
    check(refused(lambda: module.version_decision('1.0.0b11', '1.0.0b11-rc3'), '--allow-downgrade'),
          'a candidate cannot replace its own release')
    check('downgrade protection cannot check' in module.version_decision('custom-build', '1.0.0b10'),
          'incomparable versions warn that downgrade protection is off')
    check('Updating 1.0.0b5 to 1.0.0b10' in module.version_decision('1.0.0b5', '1.0.0b10'), 'newer package updates')
    check('repaired' in module.version_decision('1.0.0b10', '1.0.0b10'), 'same version is reported as a repair')
    check(refused(lambda: module.version_decision('1.0.0b10', '1.0.0b5'), '--allow-downgrade'), 'older package refused with guidance')
    check('Downgrading' in module.version_decision('1.0.0b10', '1.0.0b5', True), 'explicit downgrade permitted')
    check('not recorded' in module.version_decision(None, '1.0.0b10'), 'missing recorded version proceeds')
    check('not comparable' in module.version_decision('custom-build', '1.0.0b10'), 'non-release version proceeds')

    package = case / 'package'; package.mkdir(mode=0o700)
    names = {'bin/sfxweb': (b'program-b5', 'always', '0755'), 'spitfire-x': (b'launcher', 'always', '0755'),
             'prepare-sfx': (b'prepare', 'always', '0755'), 'readme.txt': (b'readme', 'always', '0644'),
             'config/linux-layout.v1': (module.LAYOUT_BYTES, 'fresh', '0600'),
             'docs/sysop/doors.html': (b'help-b5', 'always', '0644'),
             'web/app.js': (b'web-b5', 'always', '0644'),
             'bin/tools/old-helper': (b'old helper', 'always', '0755'),
             'web/old.js': (b'old web', 'always', '0644'),
             'bin/kept-helper': (b'kept helper', 'always', '0755'),
             'display/main.ans': (b'stock menu', 'fresh', '0644')}

    def payload(version):
        shutil.rmtree(str(package / 'payload'), ignore_errors=True)
        rows = []
        for name, (data, policy, mode) in names.items():
            p = package / 'payload' / name; p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(data); p.chmod(0o644)
            rows.append(dict(path=name, bytes=len(data), sha256=hashlib.sha256(data).hexdigest(), policy=policy, mode=mode))
        (package / 'package-manifest.json').write_text(json.dumps(dict(format=1, platform='linux-amd64',
                                                       layout_schema=module.LAYOUT_SCHEMA, version=version, files=rows)))
        (package / 'package-manifest.json').chmod(0o644)

    stamps = iter('2026120{}T{:06d}Z'.format(1 + i // 100, i) for i in range(1000))
    real_strftime = module.time.strftime
    module.time.strftime = lambda fmt, value=None: next(stamps) if fmt == '%Y%m%dT%H%M%SZ' else real_strftime(fmt, value)

    payload('1.0.0b5')
    root = case / 'board'
    with quiet:
        module.install(package, root)
    receipt = json.loads((root / '.sfx-installed.json').read_text())
    check(receipt['version'] == '1.0.0b5' and receipt['program_files']['bin/tools/old-helper'] ==
          hashlib.sha256(b'old helper').hexdigest() and 'docs/sysop/doors.html' not in receipt['program_files'] and
          'spitfire-x' not in receipt['program_files'], 'receipt inventories only bin/ and web/ program files')
    # Board state an older beta would hold, including content snapshots must skip.
    for rel, data in {'config/sfx.conf': b'board settings', 'data/sfx.db': b'caller database',
                      'data/sfx.db-wal': b'wal', 'files/general/upload.zip': b'user upload',
                      'data/clamav/main.cvd': b'definitions', 'work/scratch.tmp': b'scratch',
                      'backup/scheduled/old.zip': b'managed backup', 'doors/game/door.ini': b'door choices'}.items():
        p = root / rel; p.parent.mkdir(parents=True, exist_ok=True, mode=0o700); p.write_bytes(data); p.chmod(0o600)
    (root / 'files/general/latest').symlink_to('upload.zip')
    (root / 'web/old.js').write_bytes(b'sysop patched this')  # overwritten: still shipped by b10

    # Simulate a b4/b5 receipt that predates the program inventory.
    legacy = json.loads((root / '.sfx-installed.json').read_text()); legacy.pop('program_files')
    (root / '.sfx-installed.json').write_text(json.dumps(legacy))

    # --check is read-only and reports readiness.
    names['bin/sfxweb'] = (b'program-b10', 'always', '0755'); names.pop('bin/tools/old-helper'); payload('1.0.0b10')
    before = tree(root)
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        ready = module.check_board(package, root)
    text = out.getvalue()
    check(ready and 'Updating 1.0.0b5 to 1.0.0b10' in text and 'Ready to update' in text and 'No files were changed' in text,
          '--check reports a ready update with versions')
    check('2 to replace' in text and '0 to retire' in text, '--check counts changes; legacy receipt retires nothing')
    check(tree(root) == before, '--check changes no files')
    fd = os.open(str(root / '.sfx-runtime.lock'), os.O_RDWR); fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        check(module.management_running(root), 'held ownership lock is seen as running management')
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            check(not module.check_board(package, root) and '--stop-management' in out.getvalue(), '--check reports running management as not ready')
    finally:
        os.close(fd)
    check(not module.management_running(root), 'released lock is seen as stopped')

    # Upgrade b5 -> b10 with the snapshot.
    pre_upgrade = tree(root, skip=('backup', 'work', 'data/clamav', '.sfx-runtime.lock'))
    with quiet:
        module.install(package, root, True, backup=True)
    snaps = sorted((root / module.SNAPSHOT_FOLDER).iterdir())
    check(len(snaps) == 1 and module.SNAPSHOT_NAME.fullmatch(snaps[0].name) and '1.0.0b5' in snaps[0].name,
          'upgrade writes one named snapshot of the previous version')
    check(snaps[0].stat().st_mode & 0o777 == 0o600 and (root / module.SNAPSHOT_FOLDER).stat().st_mode & 0o777 == 0o700,
          'snapshot file and folder are private')
    check((root / 'bin/sfxweb').read_bytes() == b'program-b10', 'upgrade still replaces programs after the snapshot')
    check((root / 'bin/tools/old-helper').exists(), 'legacy receipt without inventory retires nothing')
    restored = case / 'restored'; restored.mkdir(mode=0o700)
    with tarfile.open(str(snaps[0])) as tar:
        members = tar.getnames()
        tar.extractall(str(restored))
    check(not any(m == s or m.startswith(s + '/') for m in members for s in ('backup', 'work', 'data/clamav')) and
          '.sfx-runtime.lock' not in members and not any(m.startswith('.sfx-update-') for m in members),
          'snapshot skips other backups, scratch, ClamAV definitions, lock and transactions')
    check(tree(restored) == pre_upgrade, 'extracting the snapshot reproduces the exact pre-upgrade board')
    check((restored / 'files/general/latest').is_symlink(), 'snapshot keeps links as links')
    receipt = json.loads((root / '.sfx-installed.json').read_text())
    check(receipt['version'] == '1.0.0b10' and 'bin/tools/old-helper' not in receipt['program_files'],
          'upgrade records the new version and inventory')

    # A downgrade is refused before any change, including the snapshot.
    payload('1.0.0b5')
    before = tree(root)
    with quiet:
        check(refused(lambda: module.install(package, root, True, backup=True), 'older than the installed board'),
              'downgrade refused')
    check(tree(root) == before, 'refused downgrade changes nothing and writes no snapshot')
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        check(not module.check_board(package, root) and 'NOT READY' in out.getvalue(), '--check flags a downgrade')

    # Retirement: next package drops two inventoried files; one was edited.
    names['bin/tools/old-helper'] = (b'old helper', 'always', '0755'); payload('1.0.0b11')
    with quiet:
        module.install(package, root, True)
    check((root / 'web/old.js').read_bytes() == b'old web', 'shipped program files are refreshed even if edited')
    (root / 'web/old.js').write_bytes(b'sysop patched this')
    names.pop('bin/tools/old-helper'); names.pop('web/old.js'); payload('1.0.0b12')
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        module.install(package, root, True)
    check(not (root / 'bin/tools/old-helper').exists() and 'Retiring' in out.getvalue(), 'unmodified dropped program file retired')
    check((root / 'web/old.js').read_bytes() == b'sysop patched this' and 'Keeping changed program file' in out.getvalue(),
          'edited dropped program file kept')
    check((root / 'bin/kept-helper').exists() and (root / 'config/sfx.conf').read_bytes() == b'board settings',
          'still-shipped programs and board data untouched by retirement')

    # A failed publication restores a retired file too.
    names['bin/tools/old-helper'] = (b'old helper', 'always', '0755'); payload('1.0.0b13')
    with quiet:
        module.install(package, root, True)
    names.pop('bin/tools/old-helper'); names['bin/sfxweb'] = (b'program-b14', 'always', '0755'); payload('1.0.0b14')
    before = tree(root)
    real_replace = module.os.replace
    def failing(src, dest):
        if '/new/' in src and dest.endswith('/bin/sfxweb'):
            raise OSError('injected failure after retirement')
        return real_replace(src, dest)
    module.os.replace = failing
    try:
        with quiet:
            module.install(package, root, True)
        raise AssertionError('injected failure not reached')
    except OSError:
        pass
    finally:
        module.os.replace = real_replace
    check(tree(root) == before, 'automatic rollback restores a retired file and the old programs')
    real_write = module.write_new
    def stage_failed(path, data, mode=0o600):
        if str(path).endswith('/new/bin/sfxweb'):
            raise OSError('injected staging failure')
        return real_write(path, data, mode)
    module.write_new = stage_failed
    try:
        with quiet:
            module.install(package, root, True)
        raise AssertionError('staging failure not reached')
    except OSError:
        pass
    finally:
        module.write_new = real_write
    pending = list(root.glob('.sfx-update-*'))
    journal = json.loads((pending[0] / 'journal.json').read_text())
    check(len(pending) == 1 and any(r['new'] is None and r['path'] == 'bin/tools/old-helper' for r in journal['files']),
          'journal records the retirement with no new file')
    with quiet:
        module.install(package, root, True, pending[0].name)
    check(tree(root) == before, 'explicit --rollback-update accepts and restores retirement entries')

    # Retention keeps the newest three snapshots the installer wrote. Files that only look like
    # snapshots (and sort as the oldest) are never counted and never deleted.
    folder = root / module.SNAPSHOT_FOLDER
    other = folder / 'my-notes.txt'; other.write_bytes(b'mine'); other.chmod(0o600)
    plain = folder / 'pre-upgrade-0.0.1-20200101T000000Z.tar.gz'; plain.write_bytes(b'my own file'); plain.chmod(0o600)
    unmarked = folder / 'pre-upgrade-0.0.2-20200102T000000Z.tar.gz'
    with tarfile.open(str(unmarked), 'w:gz', format=tarfile.PAX_FORMAT) as t:
        entry = tarfile.TarInfo('x'); entry.size = 4; t.addfile(entry, io.BytesIO(b'mine'))
    unmarked.chmod(0o600)
    alias = folder / 'pre-upgrade-0.0.3-20200103T000000Z.tar.gz'; alias.symlink_to(other)

    def ours():
        return sorted(q.name for q in folder.iterdir() if module.SNAPSHOT_NAME.fullmatch(q.name) and module.written_by_installer(q))
    for _ in range(4):
        with quiet:
            module.install(package, root, True, backup=True)
    check(len(ours()) == module.SNAPSHOT_KEEP and other.read_bytes() == b'mine', 'retention keeps newest three and ignores other files')
    check(plain.read_bytes() == b'my own file' and unmarked.exists() and alias.is_symlink(),
          'look-alike names (plain file, unmarked archive, link) are never deleted')
    check(not module.written_by_installer(plain) and not module.written_by_installer(unmarked) and not module.written_by_installer(alias),
          'only a private archive with the installer mark counts as ours')
    check(not list(folder.glob('.partial-*')), 'no partial snapshot left behind')

    # A failed update keeps every older snapshot; only a finished update prunes.
    kept = ours()
    names['bin/sfxweb'] = (b'program-b15', 'always', '0755'); payload('1.0.0b15')
    before = tree(root, skip=('backup',))
    real_replace = module.os.replace

    def failing_again(src, dest):
        if '/new/' in src and dest.endswith('/bin/sfxweb'):
            raise OSError('injected failure after the snapshot')
        return real_replace(src, dest)
    module.os.replace = failing_again
    try:
        with quiet:
            module.install(package, root, True, backup=True)
        raise AssertionError('injected failure not reached')
    except OSError:
        pass
    finally:
        module.os.replace = real_replace
    check(len(ours()) == module.SNAPSHOT_KEEP + 1 and set(kept) <= set(ours()), 'failed update keeps every older snapshot')
    check(tree(root, skip=('backup',)) == before, 'failed update still rolls back completely')
    with quiet:
        module.install(package, root, True, backup=True)
    check(len(ours()) == module.SNAPSHOT_KEEP and ours()[-1] > kept[-1], 'the next successful update prunes to the newest three')
    check(plain.exists() and unmarked.exists() and alias.is_symlink(), 'pruning after success still spares look-alikes')

    # Hard-linked board files: later paths are stored as links, and the snapshot still verifies.
    first = root / 'files/general/linked-a.bin'; second = root / 'files/general/linked-b.bin'
    first.write_bytes(b'one stored copy'); first.chmod(0o600); os.link(str(first), str(second))
    with quiet:
        module.install(package, root, True, backup=True)
    newest = sorted(p for p in (root / module.SNAPSHOT_FOLDER).iterdir() if module.SNAPSHOT_NAME.fullmatch(p.name))[-1]
    with tarfile.open(str(newest)) as tar:
        kinds = {m.name: m for m in tar}
    check(sorted(kinds[n].islnk() for n in ('files/general/linked-a.bin', 'files/general/linked-b.bin')) == [False, True],
          'hard-linked board files: one stored copy and one link member')
    again = case / 'restored-hard-links'; again.mkdir(mode=0o700)
    with tarfile.open(str(newest)) as tar:
        tar.extractall(str(again))
    a, b = again / 'files/general/linked-a.bin', again / 'files/general/linked-b.bin'
    check(a.read_bytes() == b.read_bytes() == b'one stored copy' and a.stat().st_ino == b.stat().st_ino,
          'restored hard links keep their contents and stay linked')
    second.unlink(); first.unlink()

    # Unreadable board data stops the update; it is never silently left out of the snapshot.
    locked = root / 'files/general/locked'; locked.mkdir(mode=0o700); (locked / 'x').write_bytes(b'private'); (locked / 'x').chmod(0o600)
    before = tree(root)
    locked.chmod(0)
    try:
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            check(not module.check_board(package, root) and 'NOT READY' in out.getvalue() and 'Cannot read' in out.getvalue(),
                  '--check reports an unreadable folder as NOT READY')
        with quiet:
            check(refused(lambda: module.install(package, root, True, backup=True), 'Cannot read'),
                  'unreadable folder stops the update with its path')
    finally:
        locked.chmod(0o700)
    check(tree(root) == before and not list((root / module.SNAPSHOT_FOLDER).glob('.partial-*')),
          'unreadable folder: no program change and no partial snapshot')
    (locked / 'x').chmod(0)
    try:
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            check(not module.check_board(package, root) and 'NOT READY' in out.getvalue() and 'Cannot read' in out.getvalue(),
                  '--check reports an unreadable file inside a readable folder as NOT READY')
        with quiet:
            check(refused(lambda: module.install(package, root, True, backup=True), 'Cannot read'),
                  'unreadable file stops the update with its path')
    finally:
        (locked / 'x').chmod(0o600)
    check(tree(root) == before and not list((root / module.SNAPSHOT_FOLDER).glob('.partial-*')),
          'unreadable file: no program change and no partial snapshot')
    (locked / 'x').unlink(); locked.rmdir()
    # An unwritable snapshot folder is found by --check as well, not only by the real run.
    before = tree(root)
    folder.chmod(0o500)
    try:
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            check(not module.check_board(package, root) and 'NOT READY' in out.getvalue() and 'Cannot write' in out.getvalue(),
                  '--check reports an unwritable snapshot folder as NOT READY')
        with quiet:
            check(refused(lambda: module.install(package, root, True, backup=True), 'Cannot write'),
                  'unwritable snapshot folder stops the update')
    finally:
        folder.chmod(0o700)
    check(tree(root) == before, 'unwritable snapshot folder: nothing changed')
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        check(module.check_board(package, root) and 'Ready to update' in out.getvalue(), '--check agrees once everything is readable and writable')

    # Not enough space: refused before any program change, no partial file.
    before = tree(root)
    full = mock.patch.object(module.shutil, 'disk_usage', return_value=shutil._ntuple_diskusage(1, 1, 0))
    with full, quiet:
        check(refused(lambda: module.install(package, root, True, backup=True), '--no-backup'), 'low disk space refused with guidance')
    check(tree(root) == before, 'low disk space changes nothing')

    # Destination filesystem, not the board's filesystem, determines readiness.
    roomy = shutil._ntuple_diskusage(10**12, 0, 10**12)
    empty = shutil._ntuple_diskusage(10**12, 10**12, 0)
    folder = root / module.SNAPSHOT_FOLDER
    before = tree(root)
    with mock.patch.object(module.shutil, 'disk_usage',
                           side_effect=lambda path: empty if Path(path) == folder else roomy), quiet:
        check(not module.check_board(package, root), '--check refuses a full backup filesystem even when the board has space')
        check(refused(lambda: module.install(package, root, True, backup=True), '--no-backup'),
              'upgrade agrees with --check on a full backup filesystem')
    check(tree(root) == before, 'full backup filesystem: check and upgrade change nothing')
    with mock.patch.object(module.shutil, 'disk_usage',
                           side_effect=lambda path: roomy if Path(path) == folder else empty), quiet:
        check(module.check_board(package, root), '--check uses backup free space even when the board filesystem is full')

    # Missing destination directories inherit the nearest existing ancestor's filesystem.
    saved_backup = case / 'saved-backup'
    (root / 'backup').rename(saved_backup)
    try:
        for target in (root, root / 'backup'):
            if target != root:
                target.mkdir(mode=0o700)
            before = tree(root)
            with mock.patch.object(module.shutil, 'disk_usage', return_value=roomy) as usage, quiet:
                check(module.check_board(package, root), '--check accepts missing snapshot directories')
                check(usage.call_args_list == [mock.call(str(target))],
                      '--check probes the existing snapshot ancestor: ' + target.name)
            check(tree(root) == before, '--check creates no missing snapshot directories')
        (root / 'backup').rmdir()
        (root / 'backup').mkdir(mode=0o700)
        (root / module.SNAPSHOT_FOLDER).symlink_to(case / 'missing-volume')
        before = tree(root)
        with quiet:
            check(not module.check_board(package, root), '--check reports a dangling backup link as not ready')
        check(tree(root) == before, 'invalid snapshot destination: --check changes nothing')
        (root / module.SNAPSHOT_FOLDER).unlink()
        (root / 'backup').rmdir()
    finally:
        saved_backup.rename(root / 'backup')
    before = tree(root)

    # A snapshot that cannot be verified stops the update.
    with mock.patch.object(module, 'verify_snapshot', side_effect=RuntimeError('The pre-upgrade snapshot did not verify.')), quiet:
        check(refused(lambda: module.install(package, root, True, backup=True), 'did not verify'), 'unverified snapshot stops the update')
    check(tree(root) == before, 'unverified snapshot leaves programs and leaves no partial file')

    # Tampered receipt inventory is refused, not trusted.
    saved = (root / '.sfx-installed.json').read_bytes()
    for name, reason in (('config/sfx.conf', 'Invalid package destination'), ('docs/sysop/doors.html', 'program inventory')):
        bad = json.loads(saved); bad['program_files'] = {name: '0' * 64}
        (root / '.sfx-installed.json').write_text(json.dumps(bad))
        with quiet:
            check(refused(lambda: module.install(package, root, True), reason), 'inventory entry refused: ' + name)
    (root / '.sfx-installed.json').write_bytes(saved)
    check((root / 'config/sfx.conf').read_bytes() == b'board settings', 'board settings never retired')

    module.time.strftime = real_strftime
    (case / 'checks.json').write_text(json.dumps(checks, indent=2)); print('PASS', len(checks), 'Linux upgrade safety checks')


if __name__ == '__main__':
    main()
