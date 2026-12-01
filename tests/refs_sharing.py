"""Compare retrieval pointers on a Windows ReFS fixture and check COW divergence.

Run with the installed cowar.exe and a writable directory on the ReFS volume.
Requires fsutil file queryextents with English CSV headings.
"""
import csv
import ctypes
from ctypes import wintypes
import io
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def physical_clusters(path):
    output = subprocess.check_output(
        ["fsutil", "file", "queryextents", str(path), "csv"], text=True
    )
    clusters = {}
    for row in csv.DictReader(io.StringIO(output.strip())):
        first = int(row["VCN"], 0)
        physical = int(row["LCN"], 0)
        for delta in range(int(row["Clusters"], 0)):
            clusters[first + delta] = physical + delta
    return clusters


def cluster_size(path):
    sectors, size, available, total = (wintypes.DWORD() for _ in range(4))
    values = [ctypes.byref(x) for x in (sectors, size, available, total)]
    if not ctypes.windll.kernel32.GetDiskFreeSpaceW(str(path.anchor), *values):
        raise ctypes.WinError()
    return sectors.value * size.value


def command(exe, *args):
    result = subprocess.run([exe, *map(str, args)], capture_output=True, text=True)
    if result.returncode not in (0, 3):
        raise RuntimeError(result.stderr)
    return result.stderr


def overwrite(path, offset, data):
    with path.open("r+b") as output:
        output.seek(offset)
        output.write(data)
        output.flush()
        os.fsync(output.fileno())


def main(exe, volume_directory):
    with tempfile.TemporaryDirectory(dir=volume_directory) as temporary:
        root = Path(temporary).resolve()
        size = cluster_size(root)
        source_dir = root / "input"
        source_dir.mkdir()
        sources = [source_dir / "first", source_dir / "second"]
        data = b"".join(bytes([i]) * size for i in range(1, 33))
        half = len(data) // 2
        for source, chunk in zip(sources, (data[:half], data[half:])):
            source.write_bytes(chunk)
        archive = root / "copy.cowar"
        restored_dir = root / "restored"
        restored = [restored_dir / source.name for source in sources]
        for stats in (command(exe, "-cvf", archive, "--page-size", size, source_dir),
                      command(exe, "-xvf", archive, restored_dir)):
            assert f"cloned_bytes={len(data)} copied_payload_bytes=0" in stats, stats
        with archive.open("rb") as f:
            payload_offset = struct.unpack_from(">I", f.read(32), 20)[0]
        assert payload_offset % size == 0
        payload = payload_offset // size
        archive_clusters = physical_clusters(archive)
        for part, (src, dst) in enumerate(zip(sources, restored)):
            a, c = map(physical_clusters, (src, dst))
            for i in range(16):
                assert a[i] == archive_clusters[payload + part * 16 + i] == c[i]
        overwrite(sources[0], 0, b"z" * size)
        assert restored[0].read_bytes() == data[:half]
        overwrite(restored[1], size, b"q" * size)
        assert sources[1].read_bytes() == data[half:]
        with archive.open("rb") as f:
            f.seek(payload_offset)
            assert f.read(len(data)) == data
        command(exe, "--verify", "-f", archive)
        print(f"Matched all 32 {size}-byte physical clusters from two sources into one archive and back.")
        print("Divergent writes preserved the independently verified archive payload.")


if __name__ == "__main__":
    main(*sys.argv[1:])
