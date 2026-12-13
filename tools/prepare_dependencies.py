# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later
"""Stage public source dependencies, with explicit owned inputs and pinned vendors.

This prepares source only. It does not configure, compile, connect to a board or
write removable media. No private repository or credential is required.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
import posixpath
from pathlib import Path, PurePosixPath
import subprocess
import stat
import tarfile
import tempfile

VENDORS = {
    "freertos-kernel": ("https://github.com/FreeRTOS/FreeRTOS-Kernel.git",
                        "89592801dd8b73329a7583719b7e3567b50910e5"),
    "tinyusb": ("https://github.com/hathach/tinyusb.git",
                "dae3f9a366bfcddbf9dcf1b48d7500286a849539"),
}
REQUIRED = {
    "modem-core-full": "modem/m141/link/link_station.cpp",
    "radio-control-full": "include/radio_control/radio.hpp",
    "os-frameworks": "include/osfw/task.hpp",
}
FORBIDDEN_PARTS = {".git", "__pycache__", "CMakeFiles", "build", "out"}
FORBIDDEN_SUFFIXES = {".pyc", ".pyo", ".o", ".obj", ".exe", ".dll", ".elf"}


def read_source(root: Path) -> dict[str, bytes]:
    """Read an explicit clean public source tree, rejecting generated files/links.

For a Git checkout, archive HEAD so dirty and untracked files are not consumed.
For an exported source tree, every regular file is included; caches are errors.
"""
    if not root.is_dir() or is_link(root):
        raise ValueError(f"Source must be a real directory: {root}")
    if (root / ".git").exists():
        archive = subprocess.check_output(["git", "-C", str(root), "archive", "HEAD"])
        return read_archive(archive)
    return read_files(root, clean_owned=True)


def is_link(path: Path) -> bool:
    """Reject symlinks and Windows junction/reparse points without following them."""
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0))


def read_files(root: Path, *, clean_owned: bool) -> dict[str, bytes]:
    """Read actual installed bytes, never substitute a Git index for the tree."""
    if not root.is_dir() or is_link(root) or (root / ".git").exists():
        raise ValueError(f"Staged dependency must be an ordinary source directory: {root}")
    files = {}
    for path in sorted(root.rglob("*")):
        if is_link(path):
            raise ValueError(f"Source links are not supported: {path}")
        if not path.is_file():
            continue
        name = path.relative_to(root).as_posix()
        if clean_owned:
            validate_name(name)
        files[name] = path.read_bytes()
    return files


def validate_name(name: str) -> None:
    path = PurePosixPath(name)
    if path.is_absolute() or ".." in path.parts or "\\" in name or ":" in name:
        raise ValueError(f"Unsafe source path: {name}")
    if FORBIDDEN_PARTS.intersection(path.parts) or path.suffix in FORBIDDEN_SUFFIXES:
        raise ValueError(f"Not a clean source tree: {name}")


def read_archive(data: bytes) -> dict[str, bytes]:
    files = {}
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        for member in archive:
            if member.isdir():
                continue
            validate_name(member.name)
            if not member.isfile():
                raise ValueError(f"Unsupported source member: {member.name}")
            files[member.name] = archive.extractfile(member).read()
    return files


def identity(files: dict[str, bytes]) -> str:
    """Hash path and content pairs in sorted order; no host path enters the ID."""
    digest = hashlib.sha256()
    for name, data in sorted(files.items()):
        digest.update(name.encode("utf-8") + b"\0" + hashlib.sha256(data).digest())
    return digest.hexdigest()


def install(files: dict[str, bytes], output: Path) -> dict:
    """Install a source tree once, or verify an identical existing installation."""
    expected = identity(files)
    if output.exists():
        if identity(read_files(output, clean_owned=True)) != expected:
            raise ValueError(f"Existing dependency differs: {output}")
    else:
        output.mkdir(parents=True)
        for name, data in files.items():
            validate_name(name)
            path = output / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    return {"tree_sha256": expected, "files": len(files)}


def vendor_source(name: str, cache: Path | None) -> dict[str, bytes]:
    url, revision = VENDORS[name]
    if cache is not None:
        repository = cache / name
        data = subprocess.check_output(["git", "-C", str(repository), "archive", revision])
    else:
        with tempfile.TemporaryDirectory(prefix="firmware-vendor-") as temporary:
            subprocess.run(["git", "init", "-q", temporary], check=True)
            subprocess.run(["git", "-C", temporary, "fetch", "--depth=1", url, revision], check=True)
            data = subprocess.check_output(["git", "-C", temporary, "archive", "FETCH_HEAD"])
    return read_vendor_archive(data)


def read_vendor_archive(data: bytes) -> dict[str, bytes]:
    """Preserve tracked vendor files, materializing only safe in-tree links.

Git archives may contain documentation links. Materializing their exact target
bytes permits Windows use without symlink privileges. Escapes, missing targets,
cycles and non-file entries fail; no link is followed on the host filesystem.
"""
    regular, links = {}, {}
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        for member in archive:
            if member.isdir():
                continue
            name = PurePosixPath(member.name)
            if name.is_absolute() or ".." in name.parts or ":" in member.name or "\\" in member.name:
                raise ValueError(f"Unsafe vendor member: {member.name}")
            if member.isfile():
                regular[member.name] = archive.extractfile(member).read()
            elif member.issym():
                target = posixpath.normpath(posixpath.join(str(name.parent), member.linkname))
                target_path = PurePosixPath(target)
                if target_path.is_absolute() or ".." in target_path.parts or ":" in target or "\\" in target:
                    raise ValueError(f"Unsafe vendor link: {member.name}")
                links[member.name] = target
            else:
                raise ValueError(f"Unsupported vendor member: {member.name}")
    for name in links:
        target, seen = name, set()
        while target in links:
            if target in seen:
                raise ValueError(f"Cyclic vendor link: {name}")
            seen.add(target)
            target = links[target]
        if target not in regular:
            raise ValueError(f"Missing vendor link target: {name}")
        regular[name] = regular[target]
    return regular


def validate_core_scope(files: dict[str, bytes]) -> None:
    """Accept the released core API/common/M110 serial-tone/2G source families."""
    for name in files:
        parts = PurePosixPath(name).parts
        if len(parts) > 2 and parts[0] == "modem" and parts[1] not in {"api", "common", "m110a", "m141"}:
            raise ValueError("Core contains families outside the released public source scope")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--core", type=Path, required=True)
    parser.add_argument("--radio", type=Path, required=True)
    parser.add_argument("--framework", type=Path, required=True)
    parser.add_argument("--vendor-cache", type=Path,
                        help="Optional directory containing the two pinned vendor Git checkouts")
    args = parser.parse_args()
    manifest = {"schema": 1, "owned": {}, "vendors": {}}
    for name, root in (("modem-core-full", args.core), ("radio-control-full", args.radio),
                       ("os-frameworks", args.framework)):
        files = read_source(root)
        if REQUIRED[name] not in files or "COPYING" not in files:
            raise ValueError(f"Incomplete public dependency: {name}")
        if name == "modem-core-full":
            validate_core_scope(files)
        manifest["owned"][name] = install(files, args.firmware / "externals" / name)
    for name, (url, revision) in VENDORS.items():
        files = vendor_source(name, args.vendor_cache)
        target = args.firmware / "third_party" / name
        # Pinned vendor source is stored without Git metadata.
        if target.exists():
            actual = read_files(target, clean_owned=False)
            if identity(actual) != identity(files):
                raise ValueError(f"Existing vendor tree differs: {target}")
        else:
            target.mkdir(parents=True)
            for path, data in files.items():
                destination = target / path
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(data)
        manifest["vendors"][name] = {"url": url, "revision": revision,
                                    "tree_sha256": identity(files), "files": len(files)}
    (args.firmware / "dependency-sources.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print("Prepared public source dependencies; see dependency-sources.json")


if __name__ == "__main__":
    main()
