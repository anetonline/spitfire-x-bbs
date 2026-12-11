#!/usr/bin/env python3
"""Normal-user SFX installation from a verified Linux or FreeBSD package. Python 3.8+."""
import argparse
import fcntl
import gzip
import hashlib
import json
import os
import re
from pathlib import Path, PurePosixPath
import shutil
import shlex
import stat
import subprocess
import sys
import tarfile
import tempfile
import time
import uuid


LAYOUT_SCHEMA = 'linux-lowercase-v1'
LAYOUT_MARKER = 'config/linux-layout.v1'
STOCK_DISPLAY_CONFIGS = {'config/ansi-speed.ini', 'config/jxl.ini', 'config/door-catalog.json'}
OPTIONAL_DISPLAY_FILES = {'display/graphics-help.txt', 'display/sfx-stock-graphics-artwork.zip'}
LAYOUT_BYTES = b'SFX-LINUX-LAYOUT-1\nlinux-lowercase-v1\n'
OWNED_ROOTS = {'bin', 'web', 'docs', 'display', 'doors', 'botgate', 'config', 'data',
               'files', 'ftn', 'logs', 'backup', 'work', 'node', 'management', 'games', 'service'}
ROOT_FILES = {'spitfire-x', 'prepare-sfx', 'readme.txt', 'sfx-top'}
PAYLOAD_ROOTS = {'bin', 'web', 'docs', 'display', 'doors', 'botgate'}
# Program roots whose unmodified stock files may be retired when a newer
# package no longer ships them. Board content and help are never retired.
RETIRABLE_ROOTS = {'bin', 'web'}
# Installer snapshots live beside, never inside, the managed backup pools.
SNAPSHOT_FOLDER = 'backup/installer'
SNAPSHOT_KEEP = 3
SNAPSHOT_NAME = re.compile(r'pre-upgrade-[0-9a-z.]+-[0-9]{8}T[0-9]{6}Z\.tar\.gz')
# Never copied into a snapshot: other backups, scratch space, live locks,
# update transactions and re-downloadable ClamAV definitions.
SNAPSHOT_SKIP_TOP = {'backup', 'work', '.sfx-runtime.lock'}
SNAPSHOT_SKIP_PATHS = {'data/clamav'}
VERSION_FORMAT = re.compile(r'([0-9]+)\.([0-9]+)\.([0-9]+)(?:(a|b|rc)([0-9]+))?(?:-rc([0-9]+))?')
# Written into every snapshot's archive header so pruning can prove it is ours.
SNAPSHOT_MARK = 'SFX.installer-snapshot'


# Exact predecessor artwork, frozen before the rc10 corrections. Both members
# must match; customized or mixed pairs are preserved together.
RC10_STOCK_PAIRS = {'main': {'ans': 'e39de603a583bbb83d247de204e5e6d0b5b0fae8c10d578b7f0e4442c8ae22f5', 'asc': '90802c5a5c4952f2db68542c9ef70f158f8cb8bd012dfd9a3c85a57bfcb8fef3'}, 'main999': {'ans': '891219a9a83f25b1242ac8c7e290c7f9454f13fab7e4a1b05aa5348753f343f6', 'asc': '3110891784b05228637039191a00c9b5cf6439d8ef8070a3676f2d5107599a0a'}, 'your': {'ans': '9469aa64c8b98da19384141b3736afbe6df401f8717aeff6541af24d7e5fc8f0', 'asc': 'f86fdf230a54fc734d4a5cb1012d1e635b08e3499672e10c6d3761e4481c86b8'}, 'bulletin': {'ans': 'd13ba46ebaac9524e7164553e9281275e49347b8ac073e373e83e3a8d6bf6b1b', 'asc': '87d8495875e2ac2a5fb37a5da620bcc8497a60fa55cba8933fbba58b26f3c6f2'}, 'file': {'ans': '716207d9ed4d39941192a527c55c4b21ecbcb96039d1d19cd8182bdba945ade3', 'asc': 'c5841fb734ce00cf37abbc0b6c65f3b5b6e1737663ff8accf37f0c19df090b7e'}, 'sysop': {'ans': '6c975b2a24c480bf08eca89b32078f1cf3f1e7af2421337beec3a1398d8bd07a', 'asc': 'a6b90431a324776e6fe4fbfd1e81a6a9aefd47dce6980105f47d3f2a5f445d67'}}


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def installer_platform():
    if sys.platform == 'linux':
        return 'linux-amd64'
    if sys.platform.startswith('freebsd') and os.uname().machine == 'amd64':
        return 'freebsd-amd64'
    return None


def require_installer_account():
    require(installer_platform() and os.getuid() == os.geteuid() != 0,
            'Run this installer as a normal user on Linux or FreeBSD amd64, without sudo.')


def package_revision(value):
    revision = value.get('package_revision')
    require(type(revision) is int and revision >= 1, 'Invalid FreeBSD package revision.')
    return revision


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def relative(value):
    require(isinstance(value, str) and value and '\\' not in value and '\0' not in value,
            'Invalid package path.')
    path = PurePosixPath(value)
    require(not path.is_absolute() and path.as_posix() == value and
            all(x not in ('', '.', '..') for x in value.split('/')), 'Invalid package path.')
    return Path(*path.parts)


def checked_path(path, directory=False, owned=True):
    # Pinning the install lock excludes SFX; reject aliases before publication.
    # A malicious process with this same Unix identity is outside this boundary.
    for ancestor in [*reversed(path.parents), path]:
        if ancestor.exists() or ancestor.is_symlink():
            require(not ancestor.is_symlink(), 'A selected path uses a symbolic link: ' + str(ancestor))
    info = path.lstat()
    require(stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode),
            'Unexpected file type: ' + str(path))
    require(not owned or info.st_uid == os.geteuid(), 'File belongs to another account: ' + str(path))
    require(not info.st_mode & 0o022, 'Group or other users can write to: ' + str(path) +
            '. Choose a private SFX folder, or review permissions on this exact path and retry.')
    require(directory or info.st_nlink == 1, 'Hard-linked file refused: ' + str(path))
    return info


def flush_folder(path):
    fd = os.open(str(path), os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def normalize_outer_directory(path):
    # Only the explicitly selected, owned outer folder may start group writable.
    # Pin its identity before changing mode; all internal checked_path guards stay.
    require(path.resolve() == path and not path.is_symlink(), 'Choose an SFX folder without links.')
    fd = os.open(str(path), os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        current = path.lstat()
        require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid() and
                (info.st_dev, info.st_ino) == (current.st_dev, current.st_ino),
                'Installation folder ownership or identity is unsafe.')
        if stat.S_IMODE(info.st_mode) != 0o700:
            os.fchmod(fd, 0o700)
        checked = checked_path(path, directory=True)
        require((info.st_dev, info.st_ino) == (checked.st_dev, checked.st_ino),
                'Installation folder changed.')
    finally:
        os.close(fd)


def stock_menu_refresh(root):
    selected = set()
    directory = root / 'display'
    if not directory.exists():
        return selected
    checked_path(directory, directory=True)
    names = [p.name for p in directory.iterdir()]
    previous_pairs = dict(RC10_STOCK_PAIRS, msg={
        'ans': '6cf06a76921da2c0f4f36418015970da9ece642fdf5e4613600bc0d9b7f27cc0',
        'asc': '18d6e5e6b46015a2bde44272bad5f259ceee5dcee9af02c663cbcc231d5e403a'}, qwk={
        'ans': '57a1cad9e90195bbfa7807a5c083834f8d2f28ea7c21ee9ac8fbbbc02927ade6',
        'asc': '0e950dd9edc83dcf474a99c3e5beeb545e4c347df9aead9c632d72b7fc6308cd'})
    alternate_pairs = {
        'main': {'ans': 'e39abb5d67f8cf1ad1ae9c5f18b38109c1ce31be00c342050494fa9e05afcba7', 'asc': '8c300fac36fcd8840beee19e7f2f75da0ce1a919287e1fc45b9ef2de92ffb096'},
        'main999': {'ans': '7b987e97cbeb016fffdbee6d2fb81cd2fd12077f9dfd390cb678b4a82c8c8c16', 'asc': '8b0abeb06161bdca3e6bd2442523fbbe63dea3b1d033ffd526c0eefcca35bfaf'},
        'bulletin': {
            'ans': '0eca8eca68e26bc65346e7d34ad3cad06df8507155add2acefdb36b18682f23f',
            'asc': '8043eb04f820eccf2f91057ae6b1a1ee42136576f0fe6c271e8a75260cb619e1'},
        'sysop': {
            'ans': 'f0f87e321942b52205b7e6e2af5588fe3787c0c720298497206acfeb6dc22b98',
            'asc': '72ce0251b9495c531fa1ade62d093d69686d1bb94dfb4e20d18f85e94db6fc3a'},
    }
    vault_rc2_pairs = {
        'main': {'ans': '438f4b250f1b8af194ba93fd38870f94eb1411a710b4d1a86e7874f840034b2f', 'asc': 'a3f965653faa3816c33e09d1cd09462dfbf1439c062fe2c231a4012d580fb697'},
        'main999': {'ans': '29ad04f8ad316a51c7b59a23c0d76322bfcd877e88bac34aa3aa30115645e084', 'asc': '6ef0b7a2ab1f690c1a6aaf55e6c07813896f1ec94513f45c67bf22858f51fb0e'},
    }
    for stem, hashes in previous_pairs.items():
        pair = [stem + '.' + ext for ext in ('ans', 'asc')]
        found = [name for name in names if name.lower() in pair]
        if not found:
            continue
        matched = sorted(found) == sorted(pair)
        if matched:
            try:
                actual = {}
                for ext in ('ans', 'asc'):
                    path = directory / (stem + '.' + ext)
                    checked_path(path)
                    actual[ext] = digest(path)
                matched = actual in (hashes, alternate_pairs.get(stem), vault_rc2_pairs.get(stem))
            except (OSError, RuntimeError):
                matched = False
        if matched:
            selected.update('display/' + name for name in pair)
            print('Refreshing unchanged stock menu pair: ' + stem)
        else:
            print('Keeping existing menu pair: ' + stem + ' (custom, mixed, or already current).')
    return selected


def write_new(path, data, mode=0o600):
    fd = os.open(str(path), os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, mode)
    with os.fdopen(fd, 'wb') as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())


def make_folders(path, root):
    current = root
    for part in path.relative_to(root).parts:
        current = current / part
        if not current.exists():
            current.mkdir(mode=0o700)
        checked_path(current, directory=True)


def valid_hash(value):
    return isinstance(value, str) and len(value) == 64 and all(c in '0123456789abcdef' for c in value)


def payload_path(name):
    rel = relative(name)
    require((rel.parts[0] in PAYLOAD_ROOTS and len(rel.parts) > 1) or
            (name in ROOT_FILES) or name == LAYOUT_MARKER or name in STOCK_DISPLAY_CONFIGS, 'Invalid package destination: ' + name)
    # These two upstream trees contain required original vendor/IANA spellings.
    # Integrated first-party help (including Door help) has lowercase aliases.
    vendor = name.startswith('bin/tzdata/') or name.startswith('docs/thirdparty/clamav/')
    require(name.isascii() and (name == name.lower() or vendor),
            'Non-lowercase SFX package destination: ' + name)
    return rel


def receipt_file(path):
    if not path.exists() and not path.is_symlink():
        return None
    require(not checked_path(path).st_mode & 0o077, 'Installed receipt is not private.')
    saved = json.loads(path.read_text(encoding='utf-8'))
    require(isinstance(saved, dict) and saved.get('format') == 1 and
            saved.get('layout_schema') == LAYOUT_SCHEMA, 'Installed receipt is not the current lowercase layout.')
    platform = saved.get('platform', 'linux-amd64')
    require(platform == installer_platform(), 'Installed receipt belongs to a different operating system.')
    if platform == 'freebsd-amd64':
        package_revision(saved)
    hashes = saved.get('stock_docs')
    require(isinstance(hashes, dict), 'Invalid installed documentation inventory.')
    seen = set()
    for name, value in hashes.items():
        require(payload_path(name).parts[0] == 'docs' and valid_hash(value) and name.casefold() not in seen,
                'Invalid installed documentation inventory.')
        seen.add(name.casefold())
    # Receipts written before b11 have no program inventory; that only means
    # nothing can be retired on this update.
    programs = saved.get('program_files', {})
    require(isinstance(programs, dict), 'Invalid installed program inventory.')
    seen = set()
    for name, value in programs.items():
        require(payload_path(name).parts[0] in RETIRABLE_ROOTS and valid_hash(value) and
                name.casefold() not in seen, 'Invalid installed program inventory.')
        seen.add(name.casefold())
    return saved


def installed_receipt(root):
    return receipt_file(root / '.sfx-installed.json')


def version_key(text):
    """Order 1.0.0a1 < 1.0.0b10 < 1.0.0b11-rc2 < 1.0.0b11 < 1.0.0rc1 < 1.0.0; None if unknown."""
    match = VERSION_FORMAT.fullmatch(text) if isinstance(text, str) else None
    if match is None:
        return None
    major, minor, patch, stage, number, candidate = match.groups()
    if stage == 'rc' and candidate is not None:
        return None
    if stage is None and candidate is not None:
        stage, number, candidate = 'rc', candidate, None  # 1.0.0-rc2 means 1.0.0rc2
    rank = {'a': 0, 'b': 1, 'rc': 2, None: 3}[stage]
    # A -rcN suffix is a candidate for that pre-release, so it sorts below it.
    return (int(major), int(minor), int(patch), rank, int(number or 0),
            0 if candidate is not None else 1, int(candidate or 0))


def version_decision(installed, offered, allow_downgrade=False):
    """Return a one-line note for the sysop, or refuse a downgrade."""
    old, new = version_key(installed), version_key(offered)
    if installed is None:
        return 'Installed version is not recorded; updating to ' + offered + '.'
    if old is None or new is None:
        return ('Installed ' + str(installed) + '; package ' + offered + ' (versions not comparable, so '
            'downgrade protection cannot check this update).')
    if new == old:
        return 'Version ' + offered + ' is already installed; program files will be repaired.'
    if new > old:
        return 'Updating ' + installed + ' to ' + offered + '.'
    require(allow_downgrade,
            'This package (' + offered + ') is older than the installed board (' + installed + '). '
            'Older programs may not understand newer board data. Use the matching or a newer '
            'package, or restore your pre-upgrade snapshot. To force it anyway, add --allow-downgrade.')
    return 'Downgrading ' + installed + ' to ' + offered + ' (--allow-downgrade).'


def update_decision(receipt, manifest, allow_downgrade=False):
    installed = receipt.get('version') if receipt else None
    offered = manifest['version']
    if (receipt and manifest['platform'] == 'freebsd-amd64' and
            version_key(installed) is not None and version_key(installed) == version_key(offered)):
        previous_revision = package_revision(receipt)
        next_revision = package_revision(manifest)
        if next_revision > previous_revision:
            return f'Updating {offered} from FreeBSD package revision {previous_revision} to {next_revision}.'
        if next_revision < previous_revision:
            require(allow_downgrade,
                    f'FreeBSD package revision {next_revision} is older than installed revision {previous_revision}. '
                    'Use the matching or a newer package, or explicitly allow a downgrade.')
            return f'Downgrading {offered} to FreeBSD package revision {next_revision} (--allow-downgrade).'
    return version_decision(installed, offered, allow_downgrade)


def previous_stock_docs(package, root):
    # Older uppercase inventories must never be silently adopted as this layout.
    saved = installed_receipt(root)
    return dict(saved['stock_docs']) if saved else {}


def checked_target(root, rel):
    current = root
    for part in rel.parts:
        if current.exists():
            for entry in current.iterdir():
                require(entry.name.casefold() != part.casefold() or entry.name == part,
                        'Existing path has a different spelling: ' + str(entry))
        current = current / part
        if current.exists() or current.is_symlink():
            checked_path(current, directory=current != root / rel)


def refuse_mixed_layout(root):
    names = OWNED_ROOTS | ROOT_FILES | {'.sfx-installed.json', '.sfx-runtime.lock'}
    for entry in root.iterdir():
        folded = entry.name.lower()
        require(folded not in names or entry.name == folded,
                'Legacy or mixed-case SFX layout refused. Choose a new empty folder.')
        if entry.name in OWNED_ROOTS:
            checked_path(entry, directory=True)
    fixed = {
        'config': {'sfx.conf', 'sfxsecurity.conf', 'sfxscheduler.conf', 'sfxmessageretention.conf',
                   'sfxmessageintegrity.conf', 'sfxnodes.state', 'joker.dat', 'linux-layout.v1'},
        'data': {'sfx.db', 'sfxscheduler.state', 'sfxmessageretention.state', 'sfxmessageintegrity.state',
                 'fileintake', 'fileremoved', 'clamav'},
        'bin': {'sfxruntime', 'sfxweb', 'sfxhostlookup', 'sfxbinkd', 'tools', 'clamav', 'dosemu', 'tzdata'},
        'bin/tools': {'sfxfiletransfer', 'sfxqwktransfer'},
        'docs': {'sysop', 'doors', 'thirdparty'},
        'work': {'clamav'}, 'backup': {'scheduled', 'upgrades', 'recovery', 'restorefiles'},
        'files': {'general', 'uploads', 'uploadtosysop'},
        'ftn': {'inbound', 'outbound', 'partial', 'nonsecure', 'bad', 'processed', 'conflicts', 'external'},
        'ftn/external': {'inbound', 'temp', 'records', 'consumed', 'runs', 'tics'},
        'ftn/external/inbound': {'secure', 'nonsecure', 'links'},
        'logs': {'callers.log', 'heysysop.log', 'sfxruntime.log'}
    }
    for directory, expected in fixed.items():
        path = root / directory
        if not path.exists():
            continue
        checked_path(path, directory=True)
        for entry in path.iterdir():
            folded = entry.name.lower()
            generated = (directory == 'config' and folded.startswith('sfxnode') and folded.endswith('.state')) or (
                directory == 'data' and (folded.startswith('sfx.db-') or folded.startswith('sfx.db.'))) or (
                directory == 'logs' and re.fullmatch(
                    r'(callers|heysysop|sfxruntime)-[0-9]{8}t[0-9]{9}z-[0-9a-f]{32}\.log', folded) is not None)
            require((folded not in expected and not generated) or entry.name == folded,
                    'Mixed-case SFX-owned path refused: ' + str(entry))
            known_file = directory in ('config', 'logs') and (folded in expected or generated)
            known_file = known_file or (directory == 'data' and (generated or folded in {
                'sfx.db', 'sfxscheduler.state', 'sfxmessageretention.state', 'sfxmessageintegrity.state'}))
            if known_file:
                checked_path(entry)


def read_journal(root, stage):
    require(stage.parent == root and stage.name.startswith('.sfx-update-') and
            len(stage.name) == len('.sfx-update-') + 32 and
            all(c in '0123456789abcdef' for c in stage.name[len('.sfx-update-'):]), 'Unexpected update folder.')
    checked_path(stage, directory=True)
    journal = stage / 'journal.json'
    checked_path(journal)
    plan = json.loads(journal.read_text(encoding='utf-8'))
    require(isinstance(plan, dict) and plan.get('root') == str(root) and
            plan.get('layout_schema') == LAYOUT_SCHEMA and type(plan.get('fresh_install')) is bool and
            isinstance(plan.get('files'), list) and plan['files'], 'Update journal is not for this lowercase installation.')
    seen = set()
    for row in plan['files']:
        require(isinstance(row, dict) and set(row) == {'path', 'old', 'new'}, 'Invalid update journal entry.')
        name = row.get('path')
        rel = relative(name) if name == '.sfx-installed.json' else payload_path(name)
        # new=None retires an unmodified stock program file; only updates may.
        retired = (row.get('new') is None and not plan['fresh_install'] and
                   rel.parts[0] in RETIRABLE_ROOTS and len(rel.parts) > 1 and valid_hash(row.get('old')))
        require(name.casefold() not in seen and (retired or valid_hash(row.get('new'))) and
                (row.get('old') is None or valid_hash(row['old'])) and
                (not plan['fresh_install'] or row['old'] is None or
                 (name == LAYOUT_MARKER and row['old'] == hashlib.sha256(LAYOUT_BYTES).hexdigest())),
                'Invalid update journal entry.')
        seen.add(name.casefold())
    require('.sfx-installed.json' in seen and (not plan['fresh_install'] or LAYOUT_MARKER in seen),
            'Update journal is missing its layout publication entries.')
    for row in plan['files']:
        if row['path'] == LAYOUT_MARKER:
            require(row['new'] == hashlib.sha256(LAYOUT_BYTES).hexdigest(), 'Update journal layout marker is invalid.')
    return plan


def layout_preflight(root, upgrade=False, recovery=None, rows=()):
    # Read-only: eligibility is established before chmod, lock creation or any
    # lowercase directory creation, then repeated under the exclusive lock.
    require(root.resolve() == root and not root.is_symlink(), 'Choose an SFX folder without links.')
    info = root.lstat()
    require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid(), 'Installation folder ownership or type is unsafe.')
    refuse_mixed_layout(root)
    lock = root / '.sfx-runtime.lock'
    if lock.exists() or lock.is_symlink():
        require(not checked_path(lock).st_mode & 0o077, 'Installation ownership lock is unsafe.')
    marker = root / LAYOUT_MARKER
    marked = marker.exists() or marker.is_symlink()
    if marked:
        require(not checked_path(marker).st_mode & 0o077 and marker.read_bytes() == LAYOUT_BYTES,
                'Linux lowercase layout marker is invalid.')
    receipt = installed_receipt(root)
    pending = list(root.glob('.sfx-update-*'))
    if recovery is not None:
        require(pending == [recovery] or (len(pending) == 1 and pending[0] == recovery),
                'Choose the only retained update folder for rollback.')
        plan = read_journal(root, recovery)
        validate_rollback_files(root, recovery, plan)
        if plan['fresh_install']:
            # Before first publication the marker may not exist. Only journaled
            # fresh files and empty directories are eligible, never board state.
            allowed = {row['path'] for row in plan['files']} | {'.sfx-runtime.lock'}
            for directory, dirs, files in os.walk(str(root), followlinks=False):
                here = Path(directory)
                if here == root:
                    dirs[:] = [name for name in dirs if root / name != recovery]
                for name in dirs:
                    checked_path(here / name, directory=True)
                for name in files:
                    path = here / name
                    require(path.relative_to(root).as_posix() in allowed, 'Fresh rollback found unjournaled installation state.')
                    checked_path(path)
            return info
        retained_receipt = recovery / 'old/.sfx-installed.json'
        retained = receipt_file(retained_receipt)
        if retained is not None:
            require(any(row['path'] == '.sfx-installed.json' and row['old'] == digest(retained_receipt)
                        for row in plan['files']), 'Retained receipt does not match the update journal.')
        require(marked and (receipt is not None or retained is not None or (root / 'config/sfx.conf').is_file()),
                'Current layout marker and installed state are required for update rollback.')
        return info
    require(not pending, 'An earlier update is incomplete. Use --rollback-update with its exact folder name first.')
    if not marked:
        require(receipt is None, 'An established installation is missing its lowercase layout marker.')
        for name in ('config', 'data'):
            path = root / name
            require(not path.exists() or not list(path.iterdir()),
                    'Existing configuration or data has no lowercase layout marker. Choose a new empty folder.')
    files = []
    if not upgrade:
        for directory, dirs, leaves in os.walk(str(root), followlinks=False):
            here = Path(directory)
            for name in dirs:
                checked_path(here / name, directory=True)
            files.extend((here / name).relative_to(root).as_posix() for name in leaves)
        require(all(name in ('.sfx-runtime.lock', LAYOUT_MARKER) for name in files),
                'This folder is not empty. Use --upgrade only for an existing current-layout SFX board.')
    else:
        require(marked and (receipt is not None or (root / 'config/sfx.conf').is_file()),
                'No current lowercase SFX installation was found. Legacy uppercase upgrades are not supported.')
    for row in rows:
        if row['policy'] == 'always' or not upgrade or row['path'] == LAYOUT_MARKER:
            checked_target(root, relative(row['path']))
    return info


def package_manifest(package):
    manifest_file = package / 'package-manifest.json'
    checked_path(manifest_file, owned=False)
    manifest = json.loads(manifest_file.read_text(encoding='utf-8'))
    platform = installer_platform()
    require(isinstance(manifest, dict) and manifest.get('format') == 1 and platform and
            manifest.get('platform') == platform and isinstance(manifest.get('version'), str) and
            manifest['version'] and manifest.get('layout_schema') == LAYOUT_SCHEMA and
            isinstance(manifest.get('files'), list), 'Package platform or lowercase layout does not match this host.')
    if platform == 'freebsd-amd64':
        package_revision(manifest)
    seen = set()
    by_name = {}
    for row in manifest['files']:
        require(isinstance(row, dict), 'Invalid package entry.')
        rel = payload_path(row.get('path'))
        require(row['path'].casefold() not in seen and row.get('policy') in ('always', 'fresh') and
                row.get('mode') in ('0600', '0700', '0644', '0755') and
                type(row.get('bytes')) is int and row['bytes'] >= 0 and valid_hash(row.get('sha256')),
                'Invalid package entry.')
        require(rel.parts[0] not in ('display', 'doors', 'botgate') or row['policy'] == 'fresh',
                'Board content may only be installed fresh.')
        require(row['path'] not in STOCK_DISPLAY_CONFIGS or (row['policy'] == 'fresh' and row['mode'] == '0600'),
                'Display settings must be private and may only be seeded when missing.')
        seen.add(row['path'].casefold())
        by_name[row['path']] = row
        source = package / 'payload' / rel
        info = checked_path(source, owned=False)
        require(info.st_size == row['bytes'] and digest(source) == row['sha256'],
                'Package checksum mismatch: ' + row['path'])
    require(all('/'.join(PurePosixPath(name).parts[:i]) not in by_name
                for name in by_name for i in range(1, len(PurePosixPath(name).parts))),
            'Package paths overlap a file and folder.')
    for name in ('bin/sfxweb', 'spitfire-x', 'prepare-sfx', 'readme.txt'):
        require(name in by_name and by_name[name]['policy'] == 'always', 'Package is missing its normal entry points.')
    for name in ('bin/sfxweb', 'spitfire-x', 'prepare-sfx'):
        require(int(by_name[name]['mode'], 8) & 0o111, 'Package entry point is not executable: ' + name)
    row = by_name.get(LAYOUT_MARKER)
    require(row is not None and row['policy'] == 'fresh' and row['mode'] == '0600' and
            (package / 'payload' / LAYOUT_MARKER).read_bytes() == LAYOUT_BYTES,
            'Package is missing the exact fresh lowercase layout marker.')
    return manifest_file, manifest


def validate_rollback_files(root, stage, plan):
    # Inspect every current path and retained original before changing any path.
    for row in plan['files']:
        path = root / relative(row['path'])
        old = stage / 'old' / relative(row['path'])
        checked_target(root, relative(row['path']))
        if path.exists() or path.is_symlink():
            checked_path(path)
            require(digest(path) in (row['new'], row['old']), 'A file changed after the update: ' + str(path))
        if old.exists() or old.is_symlink():
            checked_path(old)
            require(row['old'] and digest(old) == row['old'], 'The retained original changed: ' + str(old))
        elif row['old']:
            require(path.exists() and digest(path) == row['old'], 'Retained original is unavailable: ' + str(path))


def rollback(root, stage):
    plan = read_journal(root, stage)
    layout_preflight(root, recovery=stage)
    for row in reversed(plan['files']):
        path = root / relative(row['path'])
        old = stage / 'old' / relative(row['path'])
        if old.exists():
            os.replace(str(old), str(path))
        elif row['old'] is None and path.exists():
            path.unlink()
        if path.parent.exists():
            flush_folder(path.parent)
    # Exact owned transaction tree, already validated; no board-data traversal.
    require(stage.resolve() == stage and stage.parent.resolve() == root, 'Update folder moved.')
    shutil.rmtree(str(stage))
    flush_folder(root)


STOCK_GUESS = {
    "linux-amd64": {
        "587a201293285a4c9c2bc70ac841cd3371768ffb8f26e8a7efbb751849edceef",
        "de5927996cfb93d72db1336264db0d19628c61c1eab13670ee1faa9bf65aabbd",
    },
    "freebsd-amd64": {
        "427c728c2887c3bfa54f6b5ad4f0f2a7f27bebcb4e5721e52e98676499a80f26",
        "c23ac41f7cfb7f5ab89dfec92d3502dbe32e19baf046b329dd429407970c909a",
    },
}


def build_plan(package, root, manifest, manifest_file, upgrade):
    """Decide every file change. Reads the board; changes nothing."""
    plan = []
    receipt = installed_receipt(root) if upgrade else None
    stock_docs = previous_stock_docs(package, root) if upgrade else {}
    refresh_menus = stock_menu_refresh(root) if upgrade else set()
    for row in manifest['files']:
        rel = relative(row['path'])
        source = package / 'payload' / rel
        if upgrade and row['path'] == 'doors/sfxguess32/sfxguess32':
            target = root / rel
            if target.is_symlink() or not target.is_file():
                continue
            checked_target(root, rel)
            old_hash = digest(target)
            if old_hash in STOCK_GUESS[manifest['platform']] and old_hash != row['sha256']:
                plan.append(dict(path=row['path'], source=source, old=old_hash,
                                 new=row['sha256'], mode=0o700))
                print('Updating the stock SFX Guess executable. Scores and settings are preserved.')
            continue
        seed_when_missing = row['path'] in STOCK_DISPLAY_CONFIGS | OPTIONAL_DISPLAY_FILES or row['path'] == 'display/thoughts.zip'
        if manifest['platform'] == 'freebsd-amd64' and row['path'] in (
                'doors/newswire-x-rss/newswire-x-rss',
                'doors/newswire-x-rss/config/newsfeeds.json', 'doors/newswire-x-rss/config/cacert.pem'):
            seed_when_missing = True
        if upgrade and row['policy'] == 'fresh' and row['path'] not in refresh_menus and not seed_when_missing:
            continue
        target = root / rel
        if upgrade and row['path'] in OPTIONAL_DISPLAY_FILES and (
                target.parent.exists() or target.parent.is_symlink()):
            checked_path(target.parent, directory=True)
            existing = next((item for item in target.parent.iterdir()
                             if item.name.casefold() == target.name.casefold()), None)
            if existing is not None:
                checked_path(existing)
                continue
        checked_target(root, rel)
        if seed_when_missing and target.exists():
            continue
        if rel.parts[0] == 'docs':
            installed_hash = digest(target) if target.exists() else None
            if upgrade and installed_hash is not None and installed_hash not in (stock_docs.get(row['path']), row['sha256']):
                print('Keeping edited or unrecognized documentation: ' + row['path'])
                continue
            # A preserved edit never becomes its own stock baseline.
            stock_docs[row['path']] = row['sha256']
        plan.append(dict(path=row['path'], source=source,
                         old=digest(target) if not seed_when_missing and target.exists() else None,
                         new=row['sha256'], mode=0o700 if int(row['mode'], 8) & 0o111 else 0o600))
    require(refresh_menus <= {x['path'] for x in plan}, 'Package is missing a complete stock menu pair.')
    require(any(x['path'] == 'bin/sfxweb' for x in plan) and any(x['path'] == 'spitfire-x' for x in plan), 'Package is missing its normal entry points.')
    program_files = {row['path']: row['sha256'] for row in manifest['files']
                     if row['policy'] == 'always' and relative(row['path']).parts[0] in RETIRABLE_ROOTS}
    retired = retired_program_files(root, receipt, manifest) if receipt else []
    receipt_data = dict(format=1, layout_schema=LAYOUT_SCHEMA, version=manifest['version'],
                        package_sha256=digest(manifest_file), stock_docs=stock_docs,
                        program_files=program_files)
    if manifest['platform'] == 'freebsd-amd64':
        receipt_data.update(platform=manifest['platform'], package_revision=package_revision(manifest))
    marker = json.dumps(receipt_data, indent=2).encode('utf-8') + b'\n'
    marker_path = root / '.sfx-installed.json'
    if marker_path.exists() or marker_path.is_symlink():
        checked_path(marker_path)
    plan.append(dict(path='.sfx-installed.json', data=marker, old=digest(marker_path) if marker_path.exists() else None,
                     new=hashlib.sha256(marker).hexdigest(), mode=0o600))
    # Retire first, so an old file can never block a new folder of that name.
    return retired + plan


def retired_program_files(root, receipt, manifest):
    """Stock bin/ and web/ files the previous package installed and this one dropped."""
    shipped = {row['path'].casefold() for row in manifest['files']}
    retired = []
    for name, value in sorted(receipt.get('program_files', {}).items()):
        if name.casefold() in shipped or name.casefold().startswith('bin/clamav/'):
            continue
        rel = relative(name)
        target = root / rel
        if not target.exists() and not target.is_symlink():
            continue
        try:
            checked_target(root, rel)
            unchanged = digest(target) == value
        except (OSError, RuntimeError):
            unchanged = False
        if not unchanged:
            print('Keeping changed program file that this package no longer ships: ' + name)
            continue
        print('Retiring program file that this package no longer ships: ' + name)
        retired.append(dict(path=name, old=value, new=None))
    return retired


class _HashingReader:
    def __init__(self, stream):
        self.stream = stream
        self.hash = hashlib.sha256()

    def read(self, size=-1):
        block = self.stream.read(size)
        self.hash.update(block)
        return block


def cannot_read(path, reason):
    return RuntimeError('Cannot read ' + str(path) + ' for the pre-upgrade snapshot (' + str(reason) +
                        '). Fix its permissions, or make your own whole-board backup and rerun with '
                        '--no-backup. No program files were changed.')


def snapshot_entries(root):
    """Every path a pre-upgrade snapshot holds, as (relative name, lstat)."""
    entries = []

    def unreadable(error):
        # os.walk skips what it cannot list; a snapshot must never do that.
        raise cannot_read(error.filename, error.strerror)
    for directory, dirs, files in os.walk(str(root), followlinks=False, onerror=unreadable):
        here = Path(directory)
        base = here.relative_to(root)
        keep = []
        for name in sorted(dirs + files):
            rel = (base / name).as_posix()
            if here == root and (name in SNAPSHOT_SKIP_TOP or name.startswith('.sfx-update-')):
                continue
            if rel in SNAPSHOT_SKIP_PATHS:
                continue
            info = os.lstat(str(here / name))
            entries.append((rel, info))
            if name in dirs:
                keep.append(name)
        dirs[:] = keep
    return entries


def snapshot_storage(root):
    """Existing destination ancestor on the filesystem that will hold the snapshot."""
    folder = root / SNAPSHOT_FOLDER
    target = folder
    if not (folder.exists() or folder.is_symlink()):
        target = root / 'backup'
        if not (target.exists() or target.is_symlink()):
            target = root
    return target


def snapshot_preflight(root):
    """Everything the snapshot needs to succeed, checked without writing anything.

    Listing a folder or reading a file's size does not prove the file can be
    read, so every regular file is opened (not read) the way the snapshot will.
    """
    entries = snapshot_entries(root)
    for rel, info in entries:
        if stat.S_ISREG(info.st_mode):
            try:
                os.close(os.open(str(root / rel), os.O_RDONLY | os.O_NOFOLLOW))
            except OSError as error:
                raise cannot_read(root / rel, error.strerror)
    target = snapshot_storage(root)
    checked_path(target, directory=True)
    require(os.access(str(target), os.W_OK | os.X_OK),
            'Cannot write the pre-upgrade snapshot into ' + str(target) + '. Fix its permissions, or make '
            'your own whole-board backup and rerun with --no-backup. No program files were changed.')
    return entries


def snapshot_bytes(entries):
    return sum(info.st_size for _, info in entries if stat.S_ISREG(info.st_mode))


def megabytes(value):
    return '{:,.1f} MB'.format(value / (1024 * 1024))


def verify_snapshot(path, recorded):
    found = {}
    with tarfile.open(str(path), 'r:gz') as tar:
        for member in tar:
            if member.isfile():
                h = hashlib.sha256()
                stream = tar.extractfile(member)
                for block in iter(lambda: stream.read(1024 * 1024), b''):
                    h.update(block)
                found[member.name] = h.hexdigest()
            elif member.islnk():
                found[member.name] = 'link:' + member.linkname
            else:
                found[member.name] = None
    require(found == recorded, 'The pre-upgrade snapshot did not verify. No program files were changed.')


def written_by_installer(path):
    """True only for a private regular file whose archive header carries our mark."""
    try:
        checked_path(path)
        with tarfile.open(str(path), 'r:gz') as tar:
            return tar.pax_headers.get(SNAPSHOT_MARK) == '1'
    except (OSError, RuntimeError, EOFError, tarfile.TarError):
        return False


def prune_snapshots(folder, keep):
    """Remove the oldest snapshots this installer wrote. Every other file stays.

    A file is only ever removed after its own header proves the installer
    wrote it, so a look-alike name, link or archive of yours is never touched.
    """
    ours = []
    for name in sorted(os.listdir(str(folder)), key=lambda name: name[-23:-7]):
        if not SNAPSHOT_NAME.fullmatch(name):
            continue
        if written_by_installer(folder / name):
            ours.append(name)
        else:
            print('Keeping ' + name + ': it was not written by this installer.')
    for name in ours[:-keep]:
        (folder / name).unlink()
        print('Removed older installer snapshot: ' + name)
    flush_folder(folder)


def snapshot_board(root, installed_version):
    """Write and verify a restorable .tar.gz of the stopped board."""
    folder = root / SNAPSHOT_FOLDER
    entries = snapshot_preflight(root)
    needed = snapshot_bytes(entries)
    make_folders(folder, root)
    free = shutil.disk_usage(str(folder)).free
    require(free > needed + 64 * 1024 * 1024,
            'Not enough free space for the pre-upgrade snapshot: it needs up to ' + megabytes(needed) +
            ' and ' + megabytes(free) + ' is free. Free some space, or make your own whole-board '
            'backup and rerun with --no-backup. No program files were changed.')
    label = re.sub(r'[^0-9a-z.]', '', str(installed_version or 'unknown').lower()) or 'unknown'
    final = folder / ('pre-upgrade-' + label + '-' + time.strftime('%Y%m%dT%H%M%SZ', time.gmtime()) + '.tar.gz')
    require(not final.exists() and not final.is_symlink(), 'A snapshot with this name already exists; retry in a moment.')
    partial = folder / ('.partial-' + uuid.uuid4().hex)
    recorded = {}
    print('Creating pre-upgrade snapshot (' + megabytes(needed) + ' before compression)...')
    try:
        fd = os.open(str(partial), os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
        with os.fdopen(fd, 'wb') as raw:
            with tarfile.open(fileobj=raw, mode='w:gz', format=tarfile.PAX_FORMAT,
                              pax_headers={SNAPSHOT_MARK: '1', 'SFX.from-version': label}) as tar:
                for rel, info in entries:
                    path = root / rel
                    if stat.S_ISREG(info.st_mode):
                        try:
                            stream = os.fdopen(os.open(str(path), os.O_RDONLY | os.O_NOFOLLOW), 'rb')
                        except OSError as error:
                            raise cannot_read(path, error.strerror)
                        with stream:
                            member = tar.gettarinfo(arcname=rel, fileobj=stream)
                            if member.islnk():
                                # A later path of an already stored file: tar keeps only the link,
                                # so there is nothing to read. Its target's contents are hashed.
                                tar.addfile(member)
                                recorded[rel] = 'link:' + member.linkname
                            else:
                                reader = _HashingReader(stream)
                                tar.addfile(member, reader)
                                recorded[rel] = reader.hash.hexdigest()
                    elif stat.S_ISDIR(info.st_mode) or stat.S_ISLNK(info.st_mode):
                        tar.add(str(path), arcname=rel, recursive=False)
                        recorded[rel] = None
                    # Sockets and FIFOs are runtime-only and are not copied.
            raw.flush()
            os.fsync(raw.fileno())
        verify_snapshot(partial, recorded)
        os.replace(str(partial), str(final))
        flush_folder(folder)
    except BaseException:
        if partial.exists():
            partial.unlink()
        raise
    return final


def lock_board(root, operation):
    path = root / '.sfx-runtime.lock'
    fd = os.open(str(path), os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600)
    try:
        info = os.fstat(fd)
        require(stat.S_ISREG(info.st_mode) and info.st_uid == os.geteuid() and
                info.st_nlink == 1 and not info.st_mode & 0o077, 'Installation ownership lock is unsafe.')
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError('Stop the BBS, then run ' +
                               shlex.join([str(root / 'spitfire-x'), '--stop-management']) +
                               ' before ' + operation + '. Closing the browser is not enough. '
                               'The BBS and web host were left unchanged.')
        current = path.lstat()
        require((info.st_dev, info.st_ino) == (current.st_dev, current.st_ino),
                'Installation ownership lock changed.')
        return fd
    except BaseException:
        os.close(fd)
        raise


def stage_snapshot(path, stage):
    # Validate the complete compressed stream, then inspect the member tree.
    # Symlinks may be restored as leaves, and hard links may refer to earlier
    # regular members. Neither can redirect extraction outside the stage.
    with os.fdopen(os.open(str(path), os.O_RDONLY | os.O_NOFOLLOW), 'rb') as raw:
        with gzip.GzipFile(fileobj=raw, mode='rb') as compressed:
            while compressed.read(1024 * 1024):
                pass
        raw.seek(0)
        with tarfile.open(fileobj=raw, mode='r:gz') as archive:
            require(archive.pax_headers.get(SNAPSHOT_MARK) == '1',
                    'Choose a pre-upgrade snapshot created by the SFX installer.')
            members = {}
            for member in archive.getmembers():
                name = PurePosixPath(member.name)
                require(name.parts and not name.is_absolute() and name.as_posix() == member.name and
                        '..' not in name.parts and member.name not in members,
                        'Invalid or duplicate snapshot path: ' + member.name)
                require(name.parts[0] not in SNAPSHOT_SKIP_TOP and
                        not name.parts[0].startswith('.sfx-update-') and
                        name.as_posix() not in SNAPSHOT_SKIP_PATHS,
                        'Unexpected path in the snapshot: ' + member.name)
                require(member.isdir() or member.isfile() or member.issym() or member.islnk(),
                        'Unsupported snapshot member: ' + member.name)
                if member.islnk():
                    target = members.get(member.linkname)
                    require(target is not None and target.isfile(), 'Invalid snapshot hard link: ' + member.name)
                member.mode &= 0o777
                members[member.name] = member
            for name in members:
                for parent in PurePosixPath(name).parents:
                    if parent == PurePosixPath('.'):
                        break
                    entry = members.get(parent.as_posix())
                    require(entry is not None and entry.isdir(), 'Invalid snapshot parent: ' + name)
            # The tree above is validated before any member is extracted.
            options = {'filter': 'fully_trusted'} if hasattr(tarfile, 'fully_trusted_filter') else {}
            archive.extractall(stage, members=members.values(), **options)


def restore_snapshot(root, snapshot, aside=None):
    require_installer_account()
    root = Path(os.path.abspath(os.path.expanduser(str(root))))
    require(root != Path('/') and root != Path.home(), 'Choose a separate SFX folder, such as ~/sfx.')
    require(SNAPSHOT_NAME.fullmatch(snapshot), 'Use the exact pre-upgrade snapshot file name.')
    aside = (Path(os.path.abspath(os.path.expanduser(str(aside)))) if aside is not None
             else root.with_name(root.name + '-after-update'))
    require(aside.parent == root.parent and aside != root,
            'Choose an unused set-aside folder beside the board.')
    checked_path(root, directory=True)
    before = layout_preflight(root, True)
    fd = lock_board(root, 'restoring')
    stage = None
    retain_stage = False
    try:
        after = layout_preflight(root, True)
        require((before.st_dev, before.st_ino) == (after.st_dev, after.st_ino), 'Installation folder changed.')
        require(root.parent.stat().st_dev == after.st_dev,
                'The board and its set-aside folder must be on the same filesystem.')
        require(not aside.exists() and not aside.is_symlink(), 'Set-aside path already exists: ' + str(aside))
        archive = root / SNAPSHOT_FOLDER / snapshot
        checked_path(archive)
        stage = Path(tempfile.mkdtemp(prefix='.sfx-restore-', dir=str(root.parent)))
        stage_snapshot(archive, stage)
        layout_preflight(stage, True)
        definitions = root / 'data/clamav'
        if definitions.is_symlink():
            checked_path(stage / 'data', directory=True)
            shutil.copy2(definitions, stage / 'data/clamav', follow_symlinks=False)
        elif definitions.is_dir():
            checked_path(stage / 'data', directory=True)
            shutil.copytree(definitions, stage / 'data/clamav', symlinks=True)

        # Keep the board directory, its lock, and the entire backup tree in
        # place. In particular, none of these renames touches a backup mount.
        aside.mkdir(mode=0o700)
        print('Restore staging: ' + str(stage) + '\nSet-aside folder: ' + str(aside), flush=True)
        saved = []
        restored = []
        try:
            for path in sorted(root.iterdir()):
                if path.name in ('backup', '.sfx-runtime.lock'):
                    continue
                saved.append(path.name)
                os.rename(path, aside / path.name)
            for path in sorted(stage.iterdir()):
                restored.append(path.name)
                os.rename(path, root / path.name)
            flush_folder(aside)
            flush_folder(root)
            flush_folder(root.parent)
        except BaseException:
            # Record the intended rename before making it, so an interruption
            # just after the rename can still be reversed.
            try:
                for name in reversed(restored):
                    path = root / name
                    if path.exists() or path.is_symlink():
                        os.rename(path, stage / name)
                for name in reversed(saved):
                    path = aside / name
                    if path.exists() or path.is_symlink():
                        os.rename(path, root / name)
                aside.rmdir()
                flush_folder(root)
                flush_folder(root.parent)
            except BaseException as error:
                retain_stage = True
                raise RuntimeError('Restore recovery is incomplete. Keep the BBS stopped and preserve ' +
                                   str(aside) + ' and ' + str(stage) + '.') from error
            raise
        return aside
    finally:
        os.close(fd)
        if stage is not None and not retain_stage:
            shutil.rmtree(stage)



def management_running(root):
    """True when SFX management holds the board's ownership lock."""
    lock = root / '.sfx-runtime.lock'
    if not lock.exists():
        return False
    fd = os.open(str(lock), os.O_RDONLY | os.O_NOFOLLOW)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_SH | fcntl.LOCK_NB)
        except BlockingIOError:
            return True
        fcntl.flock(fd, fcntl.LOCK_UN)
        return False
    finally:
        os.close(fd)


def check_board(package, root):
    """Read-only report of what --upgrade would do. Returns True when ready."""
    require_installer_account()
    root = Path(os.path.abspath(os.path.expanduser(str(root))))
    package = Path(package).resolve()
    manifest_file, manifest = package_manifest(package)
    print('Package: Spitfire-X ' + manifest['version'] + ' (every file checksum verified)')
    print('Board:   ' + str(root))
    require(root.is_dir() and not root.is_symlink(), 'No existing SFX installation was found at ' + str(root) + '.')
    layout_preflight(root, True, None, manifest['files'])
    receipt = installed_receipt(root)
    installed = receipt.get('version') if receipt else None
    print('Installed version: ' + str(installed or 'not recorded'))
    problems = []
    try:
        print(update_decision(receipt, manifest))
    except RuntimeError as error:
        problems.append(str(error))
    if management_running(root):
        problems.append('SFX management is running. Stop the BBS, then run ' +
                        shlex.join([str(root / 'spitfire-x'), '--stop-management']) + ' before updating.')
    plan = build_plan(package, root, manifest, manifest_file, True)
    files = [row for row in plan if row['path'] != '.sfx-installed.json']
    retired = [row for row in files if row['new'] is None]
    added = [row for row in files if row['old'] is None]
    replaced = [row for row in files if row['old'] is not None and row['new'] is not None and row['old'] != row['new']]
    same = [row for row in files if row['old'] == row['new']]
    print('Program and help files: ' + str(len(replaced)) + ' to replace, ' + str(len(added)) + ' to add, ' +
          str(len(same)) + ' already current, ' + str(len(retired)) + ' to retire.')
    try:
        entries = snapshot_preflight(root)
        needed = snapshot_bytes(entries)
        free = shutil.disk_usage(str(snapshot_storage(root))).free
        print('Pre-upgrade snapshot: up to ' + megabytes(needed) + ' into ' + str(root / SNAPSHOT_FOLDER) +
              ' (' + megabytes(free) + ' free).')
        if free <= needed + 64 * 1024 * 1024:
            problems.append('Not enough free space for the pre-upgrade snapshot.')
    except (OSError, RuntimeError) as error:
        problems.append(str(error))
    for problem in problems:
        print('NOT READY: ' + problem)
    if not problems:
        print('Ready to update. Run the same command with --upgrade instead of --check.')
    print('No files were changed.')
    return not problems


def install(package, root, upgrade=False, recover=None, backup=False, allow_downgrade=False):
    require_installer_account()
    root = Path(os.path.abspath(os.path.expanduser(str(root))))
    require(root != Path('/') and root != Path.home(), 'Choose a separate SFX folder, such as ~/sfx.')
    require(root.parent.is_dir() and root.parent.resolve() == root.parent, 'Choose an existing parent folder without links.')
    if not upgrade and recover is None:
        staging = Path(package).resolve()
        require(staging != root and root not in staging.parents,
                'The extracted package is inside the chosen installation folder. '
                'Keep the archive and extracted package in a separate staging folder, '
                'then choose a new or empty SFX folder.')
        if root.is_dir() and not root.is_symlink() and root.resolve() == root:
            entries = {path.name for path in root.iterdir()}
            layout_marker = root / LAYOUT_MARKER
            if (not entries.intersection({'.sfx-runtime.lock', '.sfx-installed.json'})
                    and not (layout_marker.exists() or layout_marker.is_symlink())
                    and not any(name.startswith('.sfx-update-') for name in entries)):
                require(not entries, 'The chosen installation folder is not empty: ' + str(root) +
                        '. Move the archive and extracted package to a separate staging folder, '
                        'or choose a new empty folder. Use --upgrade for an existing current-layout SFX board.')
    # Validate every package byte before creating or normalizing a destination.
    # Recovery uses its retained journal, not a possibly unavailable package.
    if recover is None:
        package = Path(package).resolve()
        manifest_file, manifest = package_manifest(package)
    stage_to_recover = root / relative(recover) if recover is not None else None
    require(stage_to_recover is None or stage_to_recover.parent == root, 'Choose the update folder name only.')
    if root.exists() or root.is_symlink():
        before = layout_preflight(root, upgrade, stage_to_recover,
                                  manifest['files'] if recover is None else ())
    else:
        require(recover is None and not upgrade, 'No existing current-layout SFX installation was found.')
        root.mkdir(mode=0o700)
        before = layout_preflight(root, rows=manifest['files'])
    normalize_outer_directory(root)
    lock_fd = lock_board(root, 'updating')
    try:
        after = layout_preflight(root, upgrade, stage_to_recover,
                                 manifest['files'] if recover is None else ())
        require((before.st_dev, before.st_ino) == (after.st_dev, after.st_ino), 'Installation folder changed.')
        if recover is not None:
            rollback(root, stage_to_recover)
            return root
        if upgrade:
            receipt = installed_receipt(root)
            print(update_decision(receipt, manifest, allow_downgrade))
        # ftn is an owned data role, not a packaged seed file. Provision it
        # through explicit install/update; never chmod or follow an old role.
        ftn = root / 'ftn'
        if ftn.exists() or ftn.is_symlink():
            checked_path(ftn, directory=True)
        plan = build_plan(package, root, manifest, manifest_file, upgrade)
        snapshot = None
        if upgrade and backup:
            # Taken under the exclusive lock, before any program file moves.
            snapshot = snapshot_board(root, receipt.get('version') if receipt else None)
            print('Pre-upgrade snapshot verified: ' + str(snapshot))
        stage = root / ('.sfx-update-' + uuid.uuid4().hex)
        stage.mkdir(mode=0o700)
        write_new(stage / 'journal.json', json.dumps(dict(root=str(root), layout_schema=LAYOUT_SCHEMA,
                  fresh_install=not upgrade, files=[{k: row[k] for k in ('path', 'old', 'new')} for row in plan]), indent=2).encode('utf-8'))
        flush_folder(stage)
        for row in plan:
            rel = relative(row['path'])
            if row['new'] is None:
                make_folders(stage / 'old' / rel.parent, root)
                continue
            for folder in (stage / 'new' / rel.parent, stage / 'old' / rel.parent, root / rel.parent):
                make_folders(folder, root)
            data = row['data'] if 'data' in row else row['source'].read_bytes()
            require(hashlib.sha256(data).hexdigest() == row['new'], 'Package input changed during staging.')
            write_new(stage / 'new' / rel, data, row['mode'])
        flush_folder(stage)
        try:
            for row in plan:
                rel = relative(row['path']); target = root / rel
                if row['old']:
                    require(digest(target) == row['old'], 'Installed input changed during update.')
                    os.replace(str(target), str(stage / 'old' / rel))
                else:
                    require(not target.exists() and not target.is_symlink(), 'A destination appeared during update.')
                if row['new'] is not None:
                    os.replace(str(stage / 'new' / rel), str(target))
                flush_folder(target.parent)
            for row in plan:
                target = root / relative(row['path'])
                if row['new'] is None:
                    require(not target.exists() and not target.is_symlink(), 'A retired program file reappeared.')
                else:
                    require(digest(target) == row['new'], 'Installed checksum verification failed.')
            make_folders(root / "display" / "libraryvault", root)
            make_folders(ftn, root)
            flush_folder(root)
        except Exception:
            rollback(root, stage)
            raise
        require(stage.resolve() == stage and stage.parent == root, 'Update folder moved.')
        shutil.rmtree(str(stage)); flush_folder(root)
        if snapshot is not None:
            # Only now that the update is complete may older snapshots go.
            try:
                prune_snapshots(root / SNAPSHOT_FOLDER, SNAPSHOT_KEEP)
            except (OSError, RuntimeError) as error:
                print('Could not remove older installer snapshots (the update itself succeeded): ' + str(error))
        return root
    finally:
        os.close(lock_fd)


def choose_prefix(explicit, updating=False):
    """Ask before changing files; --prefix remains suitable for automation."""
    if explicit is not None:
        return Path(explicit)
    if not sys.stdin.isatty():
        raise ValueError('No interactive terminal. Specify the installation folder with --prefix /full/path/to/sfx.')
    default = Path.home() / 'sfx'
    print('Spitfire-X installation folder')
    if updating:
        print('Choose the folder of the existing SFX installation.')
    else:
        print('Choose a new or empty folder owned by your normal account.')
    print('Keep the archive and extracted package in a separate staging folder.')
    print('The installer does not start the BBS or open a browser.')
    try:
        answer = input('Install folder [' + str(default) + ']: ').strip()
        chosen = Path(os.path.expanduser(answer)) if answer else default
        if not chosen.is_absolute():
            raise ValueError('Use a full, absolute installation path, for example ' + str(default) + '.')
        print('Install in: ' + str(chosen))
        confirm = input('Continue? [Y/n]: ').strip().lower()
        if confirm not in ('', 'y', 'yes'):
            print('Installation cancelled. No files were changed.')
            return None
        return chosen
    except (EOFError, KeyboardInterrupt):
        print('\nInstallation cancelled. No files were changed.')
        return None


def show_freebsd_setup(root, fresh):
    command = [str(root / 'spitfire-x'), '--print-url']
    if fresh:
        print('Starting the private SFX Control Panel...', flush=True)
        try:
            result = subprocess.run(command, stdout=subprocess.PIPE, timeout=30, check=False)
            url = result.stdout.strip()
            match = re.fullmatch(rb'http://127\.0\.0\.1:([0-9]{4,5})/#launch=[0-9a-f]{64}', url)
            if result.returncode == 0 and match and 1024 <= int(match[1]) <= 65535:
                print('Open this one-time Set Up Your BBS link in your browser:')
                print(url.decode('ascii'))
            else:
                print('The setup link is unavailable.')
        except (OSError, subprocess.TimeoutExpired):
            print('The setup link is unavailable.')
    print('To get a new private Control Panel link on FreeBSD, run:')
    print('  ' + shlex.join(command))
    print('For a browser on another computer, forward the same port over SSH before opening the link.')


def main():
    parser = argparse.ArgumentParser(description='Install Spitfire-X as your normal account.')
    parser.add_argument('--prefix', help='Full SFX folder; omit to choose interactively (default: ~/sfx)')
    parser.add_argument('--upgrade', action='store_true', help='Update program files; keep existing board data and fresh-install seeds')
    parser.add_argument('--check', action='store_true', help='Report what --upgrade would do for an existing board; change nothing')
    parser.add_argument('--clamav', action='store_true', help='Opt in to downloading ClamAV on a fresh Linux install')
    parser.add_argument('--no-backup', action='store_true', help='Skip the automatic pre-upgrade snapshot (only if you have your own backup)')
    parser.add_argument('--allow-downgrade', action='store_true', help='Permit installing an older package over a newer board')
    parser.add_argument('--rollback-update', metavar='FOLDER', help='Restore a retained incomplete update in the chosen SFX folder')
    parser.add_argument('--restore-snapshot', metavar='NAME',
                        help='Restore a pre-upgrade snapshot from the board backup folder')
    parser.add_argument('--set-aside', metavar='FOLDER', help='Unused sibling folder for the board contents before restore')
    args = parser.parse_args()
    if args.clamav and (installer_platform() != 'linux-amd64' or args.upgrade or args.check or args.rollback_update or args.restore_snapshot):
        parser.error('--clamav applies only to fresh Linux x86-64 installs')
    if args.restore_snapshot is not None and (args.upgrade or args.check or args.rollback_update is not None):
        parser.error('--restore-snapshot cannot be combined with --upgrade, --check or --rollback-update')
    if args.set_aside is not None and args.restore_snapshot is None:
        parser.error('--set-aside applies only to --restore-snapshot')
    if args.check and (args.upgrade or args.rollback_update is not None):
        parser.error('--check cannot be combined with --upgrade or --rollback-update')
    if (args.no_backup or args.allow_downgrade) and not args.upgrade:
        parser.error('--no-backup and --allow-downgrade apply only to --upgrade')
    try:
        prefix = choose_prefix(args.prefix, args.upgrade or args.check or args.rollback_update is not None or args.restore_snapshot is not None)
        if prefix is None:
            return 0
        if args.restore_snapshot is not None:
            aside = restore_snapshot(prefix, args.restore_snapshot, args.set_aside)
            print('Snapshot restored. The backup folder stayed in place.')
            print('Previous board contents are in: ' + str(aside))
            return 0
        if args.check:
            return 0 if check_board(Path(__file__).resolve().parent, prefix) else 1
        if args.upgrade and args.no_backup:
            print('Skipping the pre-upgrade snapshot (--no-backup). Make sure you have your own whole-board backup.')
        root = install(Path(__file__).resolve().parent, prefix, args.upgrade, args.rollback_update,
                       backup=args.upgrade and not args.no_backup, allow_downgrade=args.allow_downgrade)
        print('Update rolled back.' if args.rollback_update else
              ('Spitfire-X updated in ' if args.upgrade else 'Spitfire-X installed in ') + str(root))
        clamav_installer = root / 'bin/tools/install-clamav'
        fresh_linux = (not args.upgrade and not args.rollback_update and installer_platform() == 'linux-amd64'
                       and clamav_installer.is_file() and (root / 'spitfire-x').is_file())
        if fresh_linux:
            try:
                opt_in = args.clamav or (sys.stdin.isatty() and input('Install ClamAV for caller uploads now? [y/N] ').strip().lower() in ('y', 'yes'))
                if opt_in and subprocess.run([sys.executable, str(clamav_installer)], check=False).returncode:
                    print('ClamAV could not be installed. You can retry later from SFXConfig.')
            except (EOFError, KeyboardInterrupt, OSError):
                print('\nClamAV setup did not finish. You can retry later from SFXConfig.')
        if (root / 'spitfire-x').is_file():
            if installer_platform() == 'freebsd-amd64':
                show_freebsd_setup(root, fresh=not args.upgrade and not args.rollback_update)
            else:
                print('Next: open your SFX Control Panel on the Linux desktop.')
                print('Run this exact command in a terminal on that desktop:')
                print('  ' + shlex.join([str(root / 'spitfire-x')]))
                print('It opens the local controls in your desktop browser.')
            print('For a new board, finish Set Up Your BBS and choose Create My BBS.')
            print('For an existing board, keep your saved setup and review your settings.')
            if args.upgrade and not args.no_backup:
                print('If anything looks wrong, the pre-upgrade snapshot is in:')
                print('  ' + str(root / SNAPSHOT_FOLDER))
                print('See "Undoing an update" in readme.txt for how to restore it.')
            print('Choose Start BBS when ready. Installing or opening the controls does not start it.')
            print('Using SSH from another computer? Follow the separate SSH access steps in:')
            print('  ' + str(root / 'readme.txt'))
        else:
            print('Run the installer again to finish the fresh installation. The BBS was not started.')
        return 0
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, EOFError, tarfile.TarError) as error:
        print('Install stopped: ' + str(error), file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
