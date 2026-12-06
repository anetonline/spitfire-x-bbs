#!/usr/bin/env python3
"""Stage a native FreeBSD package with the checked SFX assets and starter doors."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import tarfile


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def path(value):
    value = PurePosixPath(value)
    if value.is_absolute() or not value.parts or ".." in value.parts:
        raise ValueError(f"Unsafe package path: {value}")
    return value


def member(tar, name):
    row = tar.getmember(name)
    if not row.isfile():
        raise ValueError(f"Expected a regular archive member: {name}")
    with tar.extractfile(row) as stream:
        return stream.read()


def native_executable(source):
    program = source.read_bytes()
    if program[:6] != b"\x7fELF\x02\x01" or program[7] != 9 or program[18:20] != b"\x3e\x00":
        raise ValueError(f"Expected FreeBSD amd64 executable: {source}")
    return program


def want_stock(name):
    if name in ("spitfire-x", "prepare-sfx", "sfx-top", "bin/sfx-top"):
        return True
    if name.startswith(("bin/tzdata/", "config/", "display/", "web/")):
        return True
    return name.startswith("docs/") and not name.startswith("docs/thirdparty/clamav/")


def stage(project, build, starters, starter_source, asset_tar, output, revision, dos=None):
    mapping = json.loads((project / "distribution/linux/package-inputs.json").read_text())
    version = mapping["version"]
    if not re.fullmatch(r"1\.0\.0b\d+(?:-rc\d+)?", version):
        raise ValueError(f"Invalid package version: {version}")
    base = output / f"spitfire-x-{version}-freebsd-amd64"
    filename = output / (base.name + ".tar.gz")
    if base.exists() or filename.exists():
        raise FileExistsError("Staging output already exists")
    payload = {}
    with tarfile.open(asset_tar) as tar:
        manifests = [item.name for item in tar if item.isfile() and item.name.count("/") == 1
                     and item.name.endswith("/package-manifest.json")]
        if len(manifests) != 1:
            raise ValueError("Expected exactly one Linux asset package manifest")
        source_root = manifests[0].split("/", 1)[0]
        origins = json.loads(member(tar, manifests[0]))
        if origins["platform"] != "linux-amd64" or origins["layout_schema"] != mapping["layout_schema"]:
            raise ValueError("Linux asset package format mismatch")
        for row in mapping["files"]:
            name = row["path"]
            kind = row["kind"]
            if not want_stock(name) or kind == "build":
                continue
            if kind == "source":
                data = (project / path(row["input"])).read_bytes()
                if row.get("transform") == "ascii-crlf":
                    data = data.decode("ascii").replace("\r\n", "\n").replace("\n", "\r\n").encode("ascii")
            elif kind == "asset":
                data = member(tar, f"{source_root}/payload/{path(name)}")
                if len(data) != row["bytes"] or sha256(data) != row["sha256"]:
                    raise ValueError(f"Stock asset checksum mismatch: {name}")
            else:
                raise ValueError(f"Invalid stock asset kind: {kind}")
            payload[name] = (data, row["policy"], row["mode"])

    for name in ("sfxruntime", "sfxweb"):
        payload[f"bin/{name}"] = (native_executable(build / name), "always", "0700")
    if dos is not None:
        for name in ("sfx-dos-door", "libdosbox.so.2"):
            payload[f"bin/tools/{name}"] = (native_executable(dos / name), "always", "0700")
        payload["docs/thirdparty/libdosbox/copying"] = ((dos / "COPYING").read_bytes(), "always", "0600")
    for name, directory, digest_header in (
        ("sfxfiletransfer", "freebsd-file-transfer", "sfx_file_helper_hash.hpp"),
        ("sfxqwktransfer", "freebsd-qwk-transfer", "sfx_qwk_helper_hash.hpp"),
    ):
        binary = native_executable(build / name)
        header = (build / "generated" / directory / digest_header).read_text()
        if f'"{sha256(binary)}"' not in header:
            raise ValueError(f"{name} checksum differs from the runtime binding")
        payload[f"bin/tools/{name}"] = (binary, "always", "0700")
    for name in ("sfxguess32", "newswire-x-rss"):
        payload[f"doors/{name}/{name}"] = (native_executable(starters / name), "fresh", "0700")
    for name in ("newsfeeds.json", "cacert.pem"):
        data = (starter_source / "newswire-x-rss" / "config" / name).read_bytes()
        payload[f"doors/newswire-x-rss/config/{name}"] = (data, "fresh", "0600")

    readme = (project / "distribution/freebsd/README.txt").read_text().replace("@VERSION@", version).encode()
    payload["readme.txt"] = (readme, "always", "0600")
    base.mkdir(mode=0o700)
    manifest = dict(format=1, platform="freebsd-amd64", version=version,
                    package_revision=revision, layout_schema=mapping["layout_schema"], files=[])
    for name, (data, policy, mode) in sorted(payload.items()):
        target = base / "payload" / path(name)
        target.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
        with target.open("xb") as stream:
            stream.write(data)
        manifest["files"].append(dict(path=name, bytes=len(data), sha256=sha256(data), policy=policy, mode=mode))
    for name in ("install.py", "legacy-docs-rc12.json"):
        (base / name).write_bytes((project / "distribution/linux" / name).read_bytes())
    (base / "README.txt").write_bytes(readme)
    (base / "package-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    with tarfile.open(filename, "w:gz", compresslevel=5) as tar:
        tar.add(base, arcname=base.name)
    print(f"Staged {len(payload)} checked files in {filename}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--starter-dir", required=True, type=Path)
    parser.add_argument("--starter-source", required=True, type=Path)
    parser.add_argument("--linux-asset-tar", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--revision", default=1, type=int)
    parser.add_argument("--dos-dir", type=Path, help="Built FreeBSD DOS bridge, libdosbox.so.2, and corresponding COPYING")
    args = parser.parse_args()
    if args.revision < 1:
        parser.error("revision must be positive")
    stage(Path(__file__).resolve().parents[2], args.build_dir, args.starter_dir,
          args.starter_source, args.linux_asset_tar, args.output, args.revision, args.dos_dir)


if __name__ == "__main__":
    main()
