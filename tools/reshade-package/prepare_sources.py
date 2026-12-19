"""Verify and unpack the pinned ReShade inputs under a fresh build directory."""

import argparse
import hashlib
import json
from pathlib import Path, PureWindowsPath
import shutil
import stat
import tarfile
import urllib.request
import zipfile


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest().upper()


def components(name):
    parts = name.rstrip("/").split("/")
    if any(part in ("", ".", "..") or part.endswith((" ", ".")) or PureWindowsPath(part).is_reserved()
           or any(ord(char) < 32 or char in '\\:*?"<>|' for char in part) for part in parts):
        raise ValueError(f"Unsafe Windows archive member name: {name!r}")
    return parts


def get_archive(pinned, archive_dir, caches=()):
    name, expected = pinned["filename"], pinned["sha256"]
    if components(name) != [name]:
        raise ValueError("Archive cache name must be a filename")
    for folder in (*caches, archive_dir):
        path = folder / name
        if path.is_file() and digest(path) == expected:
            return path
    if "url" not in pinned:
        return None
    path = archive_dir / name
    if path.exists():
        raise ValueError(f"Wrong SHA-256 for {path}; correct the cache before retrying")
    partial = archive_dir / (name + ".partial")
    try:
        with urllib.request.urlopen(pinned["url"], timeout=60) as response, partial.open("xb") as output:
            shutil.copyfileobj(response, output)
        if digest(partial) != expected:
            raise ValueError(f"Wrong SHA-256 for {pinned['url']}")
        partial.rename(path)
    finally:
        partial.unlink(missing_ok=True)
    return path


def unpack_tar(path, prefix, destination):
    destination.mkdir(parents=True, exist_ok=True)
    with tarfile.open(path, "r:*") as archive:
        for member in archive:
            parts = components(member.name)
            if prefix:
                if parts[0] != prefix:
                    raise ValueError(f"Archive member outside pinned root {member.name!r}")
                parts = parts[1:]
            target = destination.joinpath(*parts)
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            elif member.isfile() and parts:
                target.parent.mkdir(parents=True, exist_ok=True)
                with archive.extractfile(member) as incoming, target.open("xb") as output:
                    shutil.copyfileobj(incoming, output)
            else:
                raise ValueError(f"Archive member must be a directory or regular file: {member.name!r}")


def unpack_wheel(path, destination):
    with zipfile.ZipFile(path) as wheel:
        for member in wheel.infolist():
            target = destination.joinpath(*components(member.filename))
            mode = stat.S_IFMT(member.external_attr >> 16)
            if member.is_dir() and mode in (0, stat.S_IFDIR):
                target.mkdir(parents=True, exist_ok=True)
            elif not member.is_dir() and mode in (0, stat.S_IFREG):
                target.parent.mkdir(parents=True, exist_ok=True)
                with wheel.open(member) as incoming, target.open("xb") as output:
                    shutil.copyfileobj(incoming, output)
            else:
                raise ValueError(f"Unsupported wheel member type: {member.filename!r}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lock", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--archives", type=Path, required=True)
    parser.add_argument("--cache", type=Path, action="append", default=[])
    args = parser.parse_args()
    scratch = args.work.resolve(strict=True)
    run, archives = args.run.resolve(), args.archives.resolve()
    if any(path == scratch or not path.is_relative_to(scratch) for path in (run, archives)):
        raise ValueError("All writable paths must be inside the assigned ReShade work directory")
    if (run / "source").exists() or (run / "python-tools").exists():
        raise ValueError("A fresh build directory is required")
    archives.mkdir(parents=True, exist_ok=True)
    pins = json.loads(args.lock.read_text(encoding="utf-8-sig"))
    root = run / "source"
    selected = []
    source = pins["source"]["archive"]
    path = get_archive(source, archives, args.cache)
    unpack_tar(path, source["prefix"], root)
    selected.append({"name": "ReShade", "revision": pins["source"]["revision"], "filename": path.name,
                     "sha256": source["sha256"], "format": "codeload"})
    for dependency in pins["dependencies"]:
        archive = dependency["archive"]
        path = get_archive(archive, archives, args.cache)
        unpack_tar(path, archive["prefix"], root.joinpath(*components(dependency["path"])))
        selected.append({"name": dependency["name"], "revision": dependency["revision"], "filename": path.name,
                         "sha256": archive["sha256"], "format": "codeload"})
    # GLAD --reproducible resolves every XML via glad/files, including local file URLs.
    # The bundled vk.xml predates four extensions requested by ReShade 6.9.
    for registry in pins["generatorRegistries"]:
        path = get_archive(registry, archives, args.cache)
        if path.name not in ("gl.xml", "wgl.xml", "vk.xml"):
            raise ValueError(f"Unexpected GLAD registry: {path.name}")
        shutil.copyfile(path, root / "deps" / "glad" / "glad" / "files" / path.name)
        selected.append({"name": registry["name"], "revision": registry["revision"], "filename": path.name,
                         "sha256": registry["sha256"], "scope": "generator-only"})
    for wheel in pins["generatorWheels"]:
        path = get_archive(wheel, archives, args.cache)
        unpack_wheel(path, run / "python-tools")
        selected.append({"name": wheel["name"], "version": wheel["version"], "filename": path.name,
                         "sha256": wheel["sha256"], "scope": "generator-only"})
    (run / "source-inputs.json").write_text(json.dumps(selected, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
