"""Exercise the installed CLI contract in a new fixture on the selected filesystem."""
import hashlib
import mmap
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile

EXE = str(Path(sys.argv[1]).resolve())

def run(*args, success=True):
    p = subprocess.run([EXE, *map(str, args)], capture_output=True)
    allowed = (0, 3) if success else (2,)
    if p.returncode not in allowed:
        raise AssertionError((args, p.returncode, p.stdout, p.stderr))
    return p

def roundtrip(base, page):
    src = base / "input"
    src.mkdir()
    (src / "empty").mkdir()
    (src / "sub").mkdir()
    a = bytes(i % 251 for i in range(page))
    b = bytes((i + 1) % 251 for i in range(page))
    original = a + b + bytes(page) + b"end"
    (src / "large").write_bytes(original)
    (src / "sub" / "equal").write_bytes(original)
    (src / "reversed").write_bytes(b + a + bytes(page))
    (src / "ignored.tmp").write_bytes(b"excluded")
    (src / "nothing").touch()
    with (src / "sparse").open("wb") as f:
        f.truncate(page * 4 + 5)
    os.link(src / "large", src / "hard")
    if os.name != "nt":
        (src / "symbol").symlink_to("large")
    arc = base / "one.cowar"
    created = run("-cvf", arc, "-C", base, "--page-size", str(page), "--exclude=*.tmp", "input")
    print("create", page, created.stderr.decode(errors="replace").splitlines()[0], flush=True)
    if os.environ.get("GYLDAN_FILES_EXPECT_FILESYSTEM") in ("xfs", "btrfs"):
        assert b"cloned_bytes=0 " not in created.stderr
    shutil.rmtree(src)
    copied = base / "copied.cowar"
    shutil.copyfile(arc, copied)
    arc.unlink()
    listed = run("-tvf", copied)
    assert b"empty/" in listed.stdout and b"ignored.tmp" not in listed.stdout
    assert f"page={page} units=3".encode() in listed.stderr, listed.stderr
    run("--verify", "-f", copied)
    raw = bytearray(copied.read_bytes())
    start = struct.unpack_from(">Q", raw, len(raw)-56)[0]
    payload_start = struct.unpack_from(">I", raw, 20)[0]
    assert start == payload_start + page * 2 + 3
    # This private, completed file is stable for the duration of the view.
    granule = mmap.ALLOCATIONGRANULARITY
    base_offset = payload_start // granule * granule
    delta = payload_start - base_offset
    with copied.open("rb") as f, mmap.mmap(f.fileno(), delta + page, access=mmap.ACCESS_READ, offset=base_offset) as window:
        assert window[delta:delta+page] in (a, b)
    assert raw[:8] == b"COWAR001" and struct.unpack_from(">I",raw,16)[0] == page
    out = base / "out"
    run("-xf", copied, "--max-output-bytes", str(page), base/"over-budget", success=False)
    assert not (base/"over-budget").exists()
    restored = run("-xvf", copied, "-C", base, "out")
    print("restore", page, restored.stderr.decode(errors="replace").splitlines()[0], flush=True)
    if os.environ.get("GYLDAN_FILES_EXPECT_FILESYSTEM") in ("xfs", "btrfs"):
        assert b"cloned_bytes=0 " not in restored.stderr
    assert (out/"large").read_bytes() == (out/"sub"/"equal").read_bytes() == original
    assert (out/"large").samefile(out/"hard") and not (out/"large").samefile(out/"sub"/"equal")
    assert (out/"reversed").read_bytes() == b+a+bytes(page)
    assert (out/"sparse").read_bytes() == bytes(page*4+5)
    assert (out/"empty").is_dir() and (out/"nothing").stat().st_size == 0
    if os.name != "nt":
        assert os.readlink(out/"symbol") == "large"
    run("-xf", copied, out, success=False)
    assert (out/"large").read_bytes() == original
    for offset in (payload_start, start, len(raw)-1):
        damaged = raw.copy()
        damaged[offset] ^= 1
        bad = base/"bad.cowar"
        bad.write_bytes(damaged)
        run("--verify", "-f", bad, success=False)
        run("-xf", bad, base/"bad-tree", success=False)
        assert not (base/"bad-tree").exists()
    # Recompute a valid envelope around a forbidden parent component.
    malicious = raw.copy()
    pattern = bytes.fromhex("00000005") + b"empty"
    pos = malicious.find(pattern, start, len(raw)-64)
    assert pos != -1
    malicious[pos+4:pos+9] = b"../xx"
    header = malicious[:32]
    footer = malicious[-64:-32] + bytes(32)
    malicious[-32:] = hashlib.sha256(header + malicious[start:-64] + footer).digest()
    (base/"unsafe").write_bytes(malicious)
    run("-xf",base/"unsafe",base/"escaped",success=False)
    assert not (base/"escaped").exists()

def windows_inventory(root):
    # Some supported Windows hosts lack permission to create symbolic links.
    tree = root / "inventory"
    tree.mkdir()
    (tree / "file").write_bytes(b"local bytes")
    outside = root / "outside"
    outside.mkdir()
    (outside / "keep").write_bytes(b"unrelated")
    junction = tree / "redirect"
    # Pass fixed command text, with the fixture paths supplied through the environment.
    env = dict(os.environ, COWAR_TEST_JUNCTION=str(junction), COWAR_TEST_OUTSIDE=str(outside))
    subprocess.run(["powershell", "-NoProfile", "-Command",
                    "New-Item -ItemType Junction -Path $env:COWAR_TEST_JUNCTION -Target $env:COWAR_TEST_OUTSIDE | Out-Null"],
                   env=env, check=True)
    try:
        run("-cf", root/"refused-reparse", tree, success=False)
        omitted = run("--create", "--omit-reparse", "-f", root/"omitted", tree)
        assert omitted.returncode == 3 and b"reparse tag" in omitted.stderr
        run("-xf", root/"omitted", root/"without-reparse")
        assert not (root/"without-reparse"/"redirect").exists()
    finally:
        junction.rmdir()
    assert (outside/"keep").read_bytes() == b"unrelated"
    with open(str(tree)+":root-note","wb") as stream:
        stream.write(b"directory data")
    run("-cf",root/"unknown-directory-stream",tree,success=False)
    partial = run("-cf",root/"partial-streams","--omit-streams",tree)
    assert partial.returncode == 3 and b"root-note" in partial.stderr
    os.remove(str(tree)+":root-note")
    try:
        (tree/"link").symlink_to("file")
    except OSError as error:
        if error.winerror != 1314:
            raise
        print("Windows symbolic-link fixture unavailable to this account", flush=True)
    else:
        run("-cf",root/"link.cowar",tree)
        run("-xf",root/"link.cowar",root/"with-link")
        assert stat.S_ISLNK((root/"with-link"/"link").lstat().st_mode)
        assert (root/"with-link"/"link").read_bytes() == b"local bytes"

def metadata_fixture(root):
    src = root / "metadata"
    src.mkdir()
    file = src / "record"
    file.write_bytes(b"main")
    archive = root / "metadata.cowar"
    stamp = 1672531200000000000
    if sys.platform == "win32":
        with open(str(file) + ":notes", "wb") as stream:
            stream.write(b"named stream")
    elif sys.platform == "darwin":
        (file / "..namedfork" / "rsrc").write_bytes(b"resource fork")
        subprocess.run(["/usr/bin/xattr", "-w", "org.gyldan.cowar.test", "metadata value", file], check=True)
    else:
        os.setxattr(file, "user.cowar.test", b"metadata value")
    os.utime(file, ns=(stamp, stamp))
    run("-cf", archive, src)
    raw = archive.read_bytes()
    if os.name == "nt":
        assert b"win.security" in raw and b"O:" in raw
    else:
        assert b"posix.uid" in raw and b"posix.gid" in raw and b"metadata value" in raw
    if sys.platform in ("win32", "darwin"):
        run("-xf", archive, root/"unauthorized-stream", success=False)
        assert not (root/"unauthorized-stream").exists()
    out = root / "metadata-out"
    run("-xf", archive, "--allow-native-streams", out)
    assert (out / "record").stat().st_mtime_ns == stamp
    if sys.platform == "win32":
        with open(str(out / "record") + ":notes", "rb") as stream:
            assert stream.read() == b"named stream"
    elif sys.platform == "darwin":
        assert (out / "record" / "..namedfork" / "rsrc").read_bytes() == b"resource fork"
    else:
        assert ((out / "record").stat().st_mode & 0o077) == 0
    run("-xf", archive, "--exact", root/"exact", success=False)
    assert not (root/"exact").exists()

def main():
    with tempfile.TemporaryDirectory(prefix="cowar-test-") as tmp:
        root = Path(tmp).resolve()
        header = b"COWAR001" + struct.pack(">6I", 1, 0, 4096, 4096, 0, 0)
        manifest = struct.pack(">11I", 1,0,1,1,0,0,0,0,0,0,0)
        footer = b"COWEND01" + struct.pack(">3Q", 4096, len(manifest), 4204)
        commitment = hashlib.sha256(header + manifest + footer + bytes(32)).digest()
        golden = header + bytes(4096-len(header)) + manifest + footer + commitment
        assert hashlib.sha256(golden).hexdigest() == "fb6e34ba85cc246e11de3fd61bb6e84efb5e6e86e1c569678621abd1fc7aaa71"
        (root/"golden").write_bytes(golden)
        run("--verify","-f",root/"golden")
        run("-xf",root/"golden",root/"golden-out")
        assert list((root/"golden-out").iterdir()) == []
        if os.name=="nt":
            windows_inventory(root)
        metadata_fixture(root)
        for page in (4096,65536):
            path = root / str(page)
            path.mkdir()
            roundtrip(path,page)
        empty = root/"empty"
        empty.mkdir()
        arc = root/"empty.cowar"
        run("-cf",arc,empty)
        run("-xf",arc,root/"back")
        assert list((root/"back").iterdir()) == []
        for opts in (("-cf","-",empty),("-czf",root/"compressed",empty),("-cf",root/"bad","--page-size","5000",empty)):
            run(*opts,success=False)
        run("-cf",empty/"self.cowar",empty,success=False)
if __name__ == "__main__":
    main()
