#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic archive and manifest helpers for TST Miner distribution."""
import hashlib
import io
import json
import os
import stat
import subprocess
import tarfile
import tempfile
import unicodedata
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZIP_STORED, BadZipFile, ZipFile, ZipInfo

DEFAULT_EPOCH = 1733961600
MAX_ARCHIVE_MEMBERS = 10000
MAX_MEMBER_BYTES = 64 * 1024 * 1024
MAX_TOTAL_BYTES = 256 * 1024 * 1024
MAX_DECOMPRESSED_TAR_BYTES = 256 * 1024 * 1024
WINDOWS_RESERVED_NAMES = frozenset(
    ["CON", "PRN", "AUX", "NUL", "CLOCK$", "CONIN$", "CONOUT$"]
    + ["COM%d" % i for i in range(1, 10)]
    + ["LPT%d" % i for i in range(1, 10)]
    + ["COM\u00b9", "COM\u00b2", "COM\u00b3"]
    + ["LPT\u00b9", "LPT\u00b2", "LPT\u00b3"]
)
HOST_POSIX = os.name == "posix"


def canonical_archive_path(name):
    """Validate and return a portable canonical relative archive member path."""
    if not isinstance(name, str) or not name:
        raise ValueError("empty archive member name")
    if "\x00" in name:
        raise ValueError("NUL byte in archive member name: %r" % name)
    if "\\" in name:
        raise ValueError("backslash in archive member name: %r" % name)
    if ":" in name:
        raise ValueError("drive-qualified/drive-relative or ADS path rejected: %r" % name)
    if name.startswith("/"):
        raise ValueError("absolute or UNC archive path rejected: %r" % name)
    if name.endswith("/"):
        raise ValueError("non-canonical trailing slash in archive member: %r" % name)
    parts = name.split("/")
    for part in parts:
        if part in ("", ".", ".."):
            raise ValueError("unsafe archive member path: %r" % name)
        if part.endswith(".") or part.endswith(" "):
            raise ValueError("trailing dot/space in archive member: %r" % name)
        for char in part:
            if ord(char) < 32 or char in '<>"|?*':
                raise ValueError("invalid character in archive member: %r" % name)
        stem = part.partition(".")[0].rstrip(" ").upper()
        if part.upper() in WINDOWS_RESERVED_NAMES or stem in WINDOWS_RESERVED_NAMES:
            raise ValueError("reserved Windows device name in archive member: %r" % name)
    return "/".join(parts)


def archive_path_key(name):
    return unicodedata.normalize("NFC", name).casefold()


class ArchivePathRegistry:
    """Detect duplicate, case/normalization and file/directory path collisions."""

    def __init__(self, max_members=MAX_ARCHIVE_MEMBERS):
        self.max_members = max_members
        self.explicit = set()
        self.entries = {}
        self.count = 0

    def add(self, name, is_dir=False):
        canonical = canonical_archive_path(name)
        self.count += 1
        if self.count > self.max_members:
            raise ValueError("archive member count exceeds limit %d" % self.max_members)
        if canonical in self.explicit:
            raise ValueError("duplicate archive member: %s" % canonical)
        parts = canonical.split("/")
        for index in range(1, len(parts)):
            prefix = "/".join(parts[:index])
            key = archive_path_key(prefix)
            if key in self.entries:
                existing, existing_is_dir = self.entries[key]
                if existing != prefix:
                    raise ValueError("normalization/case path collision: %r vs %r"
                                     % (existing, prefix))
                if not existing_is_dir:
                    raise ValueError("archive file path used as directory: %s" % prefix)
            else:
                self.entries[key] = (prefix, True)
        key = archive_path_key(canonical)
        if key in self.entries:
            existing, existing_is_dir = self.entries[key]
            if existing != canonical:
                raise ValueError("normalization/case path collision: %r vs %r"
                                 % (existing, canonical))
            if not is_dir:
                raise ValueError("archive member path conflict/duplicate: %s" % canonical)
            if not existing_is_dir:
                raise ValueError("archive file/directory conflict: %s" % canonical)
        else:
            self.entries[key] = (canonical, is_dir)
        self.explicit.add(canonical)
        return canonical


def parse_mode(value, label="mode"):
    """Parse and validate a canonical POSIX permission mode (0000..0777)."""
    if isinstance(value, bool):
        raise ValueError("invalid %s: %r" % (label, value))
    if isinstance(value, str):
        if not value or any(char not in "01234567" for char in value):
            raise ValueError("invalid octal %s: %r" % (label, value))
        mode = int(value, 8)
    elif isinstance(value, int):
        mode = value
    else:
        raise ValueError("invalid %s: %r" % (label, value))
    if mode < 0 or mode > 0o777:
        raise ValueError("non-canonical %s outside 0000..0777: %r" % (label, value))
    return mode


def _bounded_zstd_decompress(archive, tar_path, max_bytes):
    with open(tar_path, "wb") as out:
        process = subprocess.Popen(
            ["zstd", "-dc", str(archive)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        total = 0
        try:
            while True:
                chunk = process.stdout.read(1 << 20)
                if not chunk:
                    break
                total += len(chunk)
                if total > max_bytes:
                    process.kill()
                    process.wait()
                    raise ValueError("decompressed tar exceeds resource limit %d bytes" % max_bytes)
                out.write(chunk)
        finally:
            if process.poll() is None:
                process.stdout.close()
        stderr = process.stderr.read()
        returncode = process.wait()
        if returncode:
            raise ValueError("zstd decompression failed: " + stderr.decode(errors="replace"))


def safe_extract_tar_zst(archive, destination, *, allow_dirs=True,
                         max_members=MAX_ARCHIVE_MEMBERS,
                         max_member_bytes=MAX_MEMBER_BYTES,
                         max_total_bytes=MAX_TOTAL_BYTES,
                         max_tar_bytes=MAX_DECOMPRESSED_TAR_BYTES):
    """Validate every TAR member before writing extracted files; return canonical modes."""
    archive = Path(archive)
    destination = Path(destination)
    if not archive.is_file():
        raise ValueError("missing TAR archive: %s" % archive)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(
            dir=destination.parent, prefix=destination.name + ".", suffix=".tar",
            delete=False) as handle:
        tar_path = Path(handle.name)
    modes = {}
    try:
        _bounded_zstd_decompress(archive, tar_path, max_tar_bytes)
        with tarfile.open(tar_path, "r:") as bundle:
            registry = ArchivePathRegistry(max_members)
            planned = []
            total = 0
            for member in bundle.getmembers():
                if member.isdir():
                    if not allow_dirs:
                        raise ValueError("unexpected directory member: %s" % member.name)
                    is_dir = True
                elif member.isfile():
                    is_dir = False
                else:
                    kind = ("link" if (member.issym() or member.islnk())
                            else "special file")
                    raise ValueError("unsupported %s archive member: %s"
                                     % (kind, member.name))
                raw_name = member.name
                if is_dir and raw_name.endswith("/"):
                    raw_name = raw_name[:-1]
                canonical = registry.add(raw_name, is_dir=is_dir)
                raw_mode = member.mode
                if raw_mode & ~0o777:
                    raise ValueError("reserved permission metadata in TAR member: %s (mode %04o)"
                                     % (canonical, raw_mode))
                mode = parse_mode(raw_mode, "tar member mode")
                if mode == 0:
                    raise ValueError("non-canonical zero mode for archive member: %s"
                                     % canonical)
                if is_dir:
                    if member.size:
                        raise ValueError("directory member has nonzero size: %s" % canonical)
                else:
                    if member.size is None or member.size < 0:
                        raise ValueError("invalid member size: %s" % canonical)
                    if member.size > max_member_bytes:
                        raise ValueError("archive member exceeds size limit: %s" % canonical)
                    total += member.size
                    if total > max_total_bytes:
                        raise ValueError("archive total size exceeds limit %d bytes" % max_total_bytes)
                    modes[canonical] = mode
                planned.append((member, canonical, is_dir, mode))
            destination.mkdir(parents=True)
            root = destination.resolve()
            for member, canonical, is_dir, mode in planned:
                path = destination / canonical
                resolved = path.resolve()
                try:
                    resolved.relative_to(root)
                except ValueError:
                    raise ValueError("archive member escapes destination: %s" % canonical)
                if is_dir:
                    path.mkdir(parents=True, exist_ok=True)
                    continue
                path.parent.mkdir(parents=True, exist_ok=True)
                stream = bundle.extractfile(member)
                if stream is None:
                    raise ValueError("archive member has no file data: %s" % canonical)
                data = stream.read(member.size + 1)
                if len(data) != member.size:
                    raise ValueError("archive member size mismatch: %s" % canonical)
                path.write_bytes(data)
                if HOST_POSIX:
                    os.chmod(path, mode)
    finally:
        tar_path.unlink(missing_ok=True)
    return modes


def safe_extract_zip(archive, destination, *, allow_dirs=False,
                     max_members=MAX_ARCHIVE_MEMBERS,
                     max_member_bytes=MAX_MEMBER_BYTES,
                     max_total_bytes=MAX_TOTAL_BYTES):
    """Validate every ZIP member before writing extracted files."""
    archive = Path(archive)
    destination = Path(destination)
    if not archive.is_file():
        raise ValueError("missing ZIP archive: %s" % archive)
    with ZipFile(archive) as zipped:
        registry = ArchivePathRegistry(max_members)
        planned = []
        total = 0
        for info in zipped.infolist():
            if info.flag_bits & 0x1:
                raise ValueError("encrypted ZIP member rejected: %s" % info.filename)
            if info.compress_type not in (ZIP_STORED, ZIP_DEFLATED):
                raise ValueError("unsupported ZIP compression method: %s" % info.filename)
            raw_name = getattr(info, "orig_filename", info.filename)
            is_dir = raw_name.endswith("/")
            if is_dir and not allow_dirs:
                raise ValueError("unexpected directory member: %s" % raw_name)
            unix_mode = info.external_attr >> 16
            file_type = stat.S_IFMT(unix_mode)
            if unix_mode & 0o7000:
                raise ValueError("reserved permission metadata in ZIP member: %s (mode %04o)"
                                 % (raw_name, unix_mode))
            if file_type == stat.S_IFLNK:
                raise ValueError("link ZIP member rejected: %s" % raw_name)
            if file_type not in (0, stat.S_IFREG, stat.S_IFDIR):
                raise ValueError("special ZIP member rejected: %s" % raw_name)
            if file_type == stat.S_IFDIR and not is_dir:
                raise ValueError("directory-mode ZIP member rejected: %s" % raw_name)
            if is_dir:
                canonical_source = raw_name[:-1] if raw_name.endswith("/") else raw_name
            else:
                canonical_source = raw_name
            canonical = registry.add(canonical_source, is_dir=is_dir)
            if is_dir:
                if info.file_size:
                    raise ValueError("directory member has nonzero size: %s" % canonical)
            else:
                if info.file_size < 0 or info.file_size > max_member_bytes:
                    raise ValueError("archive member exceeds size limit: %s" % canonical)
                total += info.file_size
                if total > max_total_bytes:
                    raise ValueError("archive total size exceeds limit %d bytes" % max_total_bytes)
            planned.append((info, canonical, is_dir))
        destination.mkdir(parents=True)
        root = destination.resolve()
        for info, canonical, is_dir in planned:
            path = destination / canonical
            resolved = path.resolve()
            try:
                resolved.relative_to(root)
            except ValueError:
                raise ValueError("archive member escapes destination: %s" % canonical)
            if is_dir:
                path.mkdir(parents=True, exist_ok=True)
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            with zipped.open(info) as stream:
                data = stream.read(info.file_size + 1)
            if len(data) != info.file_size:
                raise ValueError("archive member size mismatch: %s" % canonical)
            path.write_bytes(data)
    return destination


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def sha256sums_lines(entries, exclude=()):
    excluded = set(exclude)
    lines = []
    for name in sorted(entries):
        if name in excluded or name == "SHA256SUMS":
            continue
        data = entries[name]
        digest = sha_bytes(data) if isinstance(data, (bytes, bytearray)) else sha_file(data)
        lines.append("%s  %s\n" % (digest, name))
    return "".join(lines)


def write_sha256sums(directory, exclude=()):
    directory = Path(directory)
    entries = {path.name: path for path in directory.iterdir() if path.is_file()}
    lines = sha256sums_lines(entries, exclude)
    (directory / "SHA256SUMS").write_text(lines, encoding="utf-8")
    return lines


def deterministic_tar_zst(destination, entries, source_date_epoch=DEFAULT_EPOCH, zstd_level=19):
    """Write a deterministic PAX tar stream compressed by single-thread zstd.

    *entries* maps archive member names to bytes or filesystem paths. Only regular
    files are emitted, in sorted order, with fixed mtime/uid/gid/uname/gname.
    """
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    files = {}
    for name, source in sorted(entries.items()):
        if isinstance(source, dict):
            files[name] = {"data": bytes(source["data"]), "mode": source.get("mode")}
        elif isinstance(source, (bytes, bytearray)):
            files[name] = {"data": bytes(source), "mode": None}
        else:
            files[name] = {"data": Path(source).read_bytes(), "mode": None}
    with tempfile.NamedTemporaryFile(dir=destination.parent, suffix=".tar", delete=False) as handle:
        tar_path = Path(handle.name)
    try:
        with tarfile.open(tar_path, "w", format=tarfile.PAX_FORMAT) as archive:
            for name in sorted(files):
                record = files[name]
                data = record["data"]
                info = tarfile.TarInfo(name=name)
                info.size = len(data)
                info.mtime = int(source_date_epoch)
                info.uid = info.gid = 0
                info.uname = info.gname = "root"
                if record["mode"] is not None:
                    info.mode = parse_mode(record["mode"],
                                           "canonical archive mode for %s" % name)
                else:
                    info.mode = 0o755 if name.lower().endswith((".exe", ".sh", ".py")) else 0o644
                archive.addfile(info, io.BytesIO(data))
        with open(tar_path, "rb") as source, open(destination, "wb") as out:
            completed = subprocess.run(
                ["zstd", "-19", "--no-progress", "-T1", "-q", "-c"],
                stdin=source, stdout=out, stderr=subprocess.PIPE)
        if completed.returncode:
            raise RuntimeError(completed.stderr.decode(errors="replace"))
    finally:
        tar_path.unlink(missing_ok=True)
    return sha_file(destination)


def deterministic_zip(destination, entries, compresslevel=9):
    destination = Path(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    files = {}
    for name, source in sorted(entries.items()):
        files[name] = bytes(source) if isinstance(source, (bytes, bytearray)) else Path(source).read_bytes()
    with ZipFile(destination, "w", compression=ZIP_DEFLATED, compresslevel=compresslevel) as archive:
        for name in sorted(files):
            info = ZipInfo(filename=name, date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = ZIP_DEFLATED
            info.create_system = 3
            mode = 0o100755 if name.lower().endswith(".exe") else 0o100644
            info.external_attr = mode << 16
            archive.writestr(info, files[name], compress_type=ZIP_DEFLATED, compresslevel=compresslevel)
    return sha_file(destination)


def canonical_json(data):
    return (json.dumps(data, indent=2, sort_keys=True) + "\n").encode("utf-8")
