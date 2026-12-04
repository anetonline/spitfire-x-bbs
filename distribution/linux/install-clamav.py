#!/usr/bin/env python3
"""Install the optional, pinned SFX Linux ClamAV engine as the board owner."""
import fcntl
import hashlib
import os
from pathlib import Path
import shutil
import stat
import sys
import tarfile
import tempfile
import time
import urllib.request


ARCHIVE = 'spitfire-x-1.0.0b15-linux-x86_64'
URL = 'https://github.com/xbit44/spitfire-x-bbs/releases/download/v1.0.0b15/' + ARCHIVE + '.tar.gz'
ARCHIVE_BYTES = 47760690
ARCHIVE_SHA256 = 'd9eaaffe60b3b35122a23d21ac4c30779bce67b6fa63c158ea2e982b73b40ccc'
TOOLS = ('clamscan', 'freshclam', 'sigtool')
LIBRARIES = ('libclamav.so.12', 'libclammspack.so.0', 'libclamunrar.so.12',
             'libclamunrar_iface.so', 'libfreshclam.so.3')


def download(destination):
    digest = hashlib.sha256()
    count = 0
    start = time.monotonic()
    tick = 0
    with urllib.request.urlopen(URL, timeout=20) as response, destination.open('xb') as output:
        while True:
            block = response.read(256 * 1024)
            if not block:
                break
            count += len(block)
            if count > ARCHIVE_BYTES or time.monotonic() - start > 300:
                raise ValueError('Download exceeded the expected size or deadline.')
            output.write(block)
            digest.update(block)
            while count * 40 // ARCHIVE_BYTES > tick:
                print('#', end='', flush=True)
                tick += 1
    print(flush=True)
    if count != ARCHIVE_BYTES or digest.hexdigest() != ARCHIVE_SHA256:
        raise ValueError('Download was incomplete or the SHA-256 did not match.')


def install(root):
    if sys.platform != 'linux' or os.uname().machine != 'x86_64' or os.geteuid() == 0:
        raise ValueError('Run as the board owner on Linux x86-64.')
    for folder in (root, root / 'bin'):
        info = folder.lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o022:
            raise ValueError('The SFX folder and bin must be private directories you own.')
    bin_dir = root / 'bin'
    target = bin_dir / 'clamav'
    fd = os.open(bin_dir, os.O_RDONLY | os.O_NOFOLLOW | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if target.exists() or target.is_symlink():
            raise ValueError('A ClamAV folder already exists. Check its status in SFXConfig.')
        with tempfile.TemporaryDirectory(prefix='.clamav-install-', dir=bin_dir) as work:
            stage = Path(work) / 'component'
            stage.mkdir(mode=0o700)
            archive = Path(work) / 'component.tar.gz'
            print('Downloading the verified Linux ClamAV component from SFX b15...', flush=True)
            download(archive)
            with tarfile.open(archive, 'r:gz') as source:
                for name in (*TOOLS, *LIBRARIES):
                    member = source.getmember(f'{ARCHIVE}/payload/bin/clamav/{name}')
                    if not member.isfile() or not member.size:
                        raise ValueError('Unexpected scanner archive member: ' + name)
                    with source.extractfile(member) as data, (stage / name).open('xb') as output:
                        shutil.copyfileobj(data, output)
                    (stage / name).chmod(0o700 if name in TOOLS else 0o600)
            if target.exists() or target.is_symlink():
                raise ValueError('The ClamAV folder appeared during the download.')
            stage.rename(target)
        os.fsync(fd)
    finally:
        os.close(fd)
    print('ClamAV engine installed. SFX verifies the engine and definitions before using it.', flush=True)


if __name__ == '__main__':
    try:
        install(Path(__file__).resolve(strict=True).parents[2])
    except (OSError, ValueError, KeyError, tarfile.TarError) as error:
        print('ClamAV installation could not finish: ' + str(error), file=sys.stderr)
        sys.exit(1)
