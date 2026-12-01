"""Exercise whole-file sharing and fallback on a real APFS volume."""

import fcntl
import hashlib
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

PAGE = 4096
GROUP = 16384
LOG2PHYS_EXT = 65
PUNCHHOLE = 99
EXE = Path(sys.argv[1]).resolve()


def run(*args):
    result = subprocess.run([EXE, *map(str, args)], capture_output=True, text=True)
    assert result.returncode in (0, 3), (args, result.returncode, result.stderr)
    return {key: int(value) for key, value in re.findall(r"(\w+_bytes)=(\d+)", result.stderr)}


def bytes_for(seed, start, count):
    return b"".join(
        hashlib.sha256(f"{seed}-{page}".encode()).digest() * (PAGE // 32)
        for page in range(start, start + count)
    )


def fork(path):
    return path / "..namedfork" / "rsrc"


def read_fork(path):
    try:
        return fork(path).read_bytes()
    except FileNotFoundError:
        return b""


def physical_offset(path, offset):
    with path.open("rb") as file:
        request = struct.pack("=Iqq", 0, PAGE, offset)
        _, count, physical = struct.unpack("=Iqq", fcntl.fcntl(file, LOG2PHYS_EXT, request))
        assert count >= PAGE and physical >= 0, (path, offset, count, physical)
        return physical


def chain(root):
    source = root / "source"
    source.mkdir()
    a = bytes_for("a", 0, 32)
    b = bytes_for("b", 0, 12) + a[3 * GROUP :]
    c = b[: 3 * GROUP] + bytes_for("c", 12, 12) + b[6 * GROUP :]
    expected = {"a": a, "b": b, "c": c}
    for name, value in expected.items():
        (source / name).write_bytes(value)
    fork(source / "a").write_bytes(b"fork for a")
    fork(source / "c").write_bytes(b"fork for c")
    (source / "a").chmod(0o444)

    archive = root / "seeded.cowar"
    stats = run("-cvf", archive, "--page-size", "4K", "--apfs-seed", source)
    assert stats["seeded_bytes"] == len(a) - PAGE, stats
    witness = 6 * GROUP
    assert physical_offset(source / "a", witness) == physical_offset(archive, witness)
    fork(archive).write_bytes(b"external fork on the archive container")
    run("--verify", "-f", archive)

    output = root / "out"
    stats = run("-xvf", archive, "--allow-native-streams", output)
    assert stats["clone_back_bytes"] == len(a) - PAGE, stats
    assert stats["peer_cloned_bytes"] == 10 * GROUP, stats
    for name, value in expected.items():
        assert (output / name).read_bytes() == value
    assert physical_offset(output / "a", witness) == physical_offset(archive, witness)
    assert physical_offset(output / "a", 4 * GROUP) == physical_offset(output / "b", 4 * GROUP)
    assert physical_offset(output / "b", GROUP) == physical_offset(output / "c", GROUP)
    assert physical_offset(output / "a", GROUP) != physical_offset(output / "c", GROUP)
    assert read_fork(output / "a") == b"fork for a"
    assert read_fork(output / "b") == b""
    assert read_fork(output / "c") == b"fork for c"
    assert read_fork(archive) == b"external fork on the archive container"
    print("APFS physical offsets proved seed, clone-back, and distinct A -> B -> C sharing.")

    omitted = root / "omitted"
    run("-xvf", archive, "--omit-streams", omitted)
    assert all(read_fork(omitted / name) == b"" for name in expected)
    with (output / "b").open("r+b") as file:
        file.seek(GROUP)
        file.write(b"changed")
    assert (output / "c").read_bytes() == c
    (source / "a").chmod(0o600)
    with (source / "a").open("r+b") as file:
        file.seek(witness)
        file.write(b"changed")
    assert (output / "a").read_bytes() == a

    shutil.rmtree(source)
    transported = root / "transported.cowar"
    shutil.copyfile(archive, transported)
    archive.unlink()
    roundtrip = root / "transported"
    run("--verify", "-f", transported)
    run("-xf", transported, "--allow-native-streams", roundtrip)
    assert all((roundtrip / name).read_bytes() == value for name, value in expected.items())


def fallback(root):
    source = root / "ineligible"
    source.mkdir()
    archive = root / "fallback.cowar"
    content = bytes_for("dense", 0, 128)
    cases = {
        "partial": content + b"!",
        "zero_page": bytes(PAGE) + content[PAGE:],
        "duplicate": content[:PAGE] + content,
        "partial_hole": content,
    }
    for label, value in cases.items():
        file = source / label
        file.write_bytes(value)
        if label == "partial_hole":
            with file.open("r+b", buffering=0) as handle:
                range_start = 5 * GROUP
                fcntl.fcntl(handle, PUNCHHOLE, struct.pack("=IIqq", 0, 0, range_start, GROUP))
                assert os.lseek(handle.fileno(), range_start, os.SEEK_HOLE) == range_start
            value = file.read_bytes()
        page = "64K" if label == "partial_hole" else "4K"
        stats = run("-cvf", archive, "--apfs-seed", "--page-size", page, source)
        assert stats["seeded_bytes"] == 0, (label, stats)
        output = root / ("restore-" + label)
        run("-xf", archive, output)
        assert (output / label).read_bytes() == value
        file.unlink()
        archive.unlink()


def sparse_peer(root):
    source = root / "sparse-peer"
    source.mkdir()
    dense = bytes_for("anchor", 0, 48)
    start = 5 * GROUP
    end = start + GROUP
    (source / "anchor").write_bytes(dense)
    with (source / "sparse").open("wb") as file:
        file.write(dense[:start])
        file.seek(end)
        file.write(dense[end:])
    archive = root / "sparse-peer.cowar"
    assert run("-cvf", archive, "--apfs-seed", source)["seeded_bytes"] > 0
    output = root / "sparse-peer-restored"
    assert run("-xvf", archive, output)["peer_cloned_bytes"] == len(dense) - GROUP
    child = output / "sparse"
    assert child.read_bytes() == dense[:start] + bytes(GROUP) + dense[end:]
    with child.open("rb") as file:
        assert os.lseek(file.fileno(), start, os.SEEK_HOLE) == start
        assert os.lseek(file.fileno(), start, os.SEEK_DATA) == end
    assert physical_offset(child, start - PAGE) == physical_offset(output / "anchor", start - PAGE)


def main():
    directory = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else Path(tempfile.gettempdir())
    rows = subprocess.check_output(["/bin/df", "-P", directory], text=True).splitlines()
    volume = rows[1].split(maxsplit=1)[0]
    info = plistlib.loads(subprocess.check_output(["/usr/sbin/diskutil", "info", "-plist", volume]))
    if info.get("FilesystemType") != "apfs":
        return 77
    with tempfile.TemporaryDirectory(dir=directory, prefix="cowar-apfs-") as temp:
        root = Path(temp)
        chain(root)
        fallback(root)
        sparse_peer(root)
    return 0


if __name__ == "__main__":
    sys.exit(main())
