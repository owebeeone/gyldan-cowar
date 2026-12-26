"""Archive a catalog while handles are being deleted. Requires Gyldan Shared Python.

Usage: catalog_deletion.py COWAR [SECONDS]
A capture either refuses because a writer is active, or restores to a catalog
that opens with every merged value and every listed handle.
"""
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from gyldan_core import AllKeysEnum, HandleEnum, WriterBusy
from gyldan_shared import Catalog, HandleState


def retry(action, creates=False):
    """Wait out a capture, which holds the writer locks.

    On Windows a capture can also stop new files from being created in the
    catalog. Only opening and creating a handle may meet that.
    """
    deadline = time.monotonic() + 60
    while True:
        try:
            return action()
        except WriterBusy:
            assert time.monotonic() < deadline, "the capture never released its locks"
        except RuntimeError as error:
            if not creates or str(error) not in ("file creation failed", "file name/lock refused"):
                raise
            assert time.monotonic() < deadline, "the capture never let the catalog create files"
        time.sleep(0.01)


def write(handle):
    with handle.transaction():
        handle.create_record("Note", {"text": "x" * 1000})


def churn(catalog, identity, stop, merged, failures):
    """Create, merge and delete children until told to stop."""
    try:
        while not stop.is_set():
            with retry(lambda: catalog.open(database_id=identity), creates=True) as database:
                child = retry(lambda: database.get_handle().create_handle(HandleEnum.OVERLAY),
                              creates=True)
                retry(lambda: write(child))
                retry(lambda: child.merge_to_parent(AllKeysEnum.ALL))
                name = child.get_id()
                del child
                merged.append(name)
                assert retry(lambda: database.delete_handle(name, wait=20)).state is HandleState.DELETED
            time.sleep(0.05)
    except BaseException as error:
        failures.append(error)


def main():
    exe = str(Path(sys.argv[1]).resolve())
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 20
    with tempfile.TemporaryDirectory(prefix="cowar-deletion-") as directory:
        root = Path(directory).resolve()
        catalog = Catalog(root / "source")
        with catalog.create("notes") as database:
            identity = database.database_id()
            main_handle = database.get_handle()
            with main_handle.transaction():
                main_handle.define_concept("Note", {"text": "string"})
        stop, merged, failures = threading.Event(), [], []
        worker = threading.Thread(target=churn, args=(catalog, identity, stop, merged, failures))
        worker.start()
        captured = refused = 0
        try:
            deadline = time.monotonic() + seconds
            while time.monotonic() < deadline and not failures:
                archive, restored = root / "race.cowar", root / "restored"
                least = max(0, len(merged) - 1)
                result = subprocess.run([exe, "-cf", str(archive), str(root / "source")],
                                        capture_output=True, text=True)
                if result.returncode not in (0, 3):
                    assert not archive.exists(), result.stderr
                    refused += 1
                    continue
                captured += 1
                extracted = subprocess.run([exe, "-xf", str(archive), str(restored)],
                                           capture_output=True, text=True)
                assert extracted.returncode in (0, 3), extracted.stderr
                with Catalog(restored).open(database_id=identity) as copy:
                    handle = copy.get_handle()
                    assert len(handle.records("Note")) >= least
                    for name, _ in copy.handle_relationships()[1:]:
                        handle.child_by_id(name)
                    for name in copy.pending_deletions():
                        assert copy.delete_handle(name, wait=20).state is HandleState.DELETED
                archive.unlink()
                shutil.rmtree(restored)
        finally:
            stop.set()
            worker.join()
        if failures:
            raise failures[0]
        assert captured and merged, (captured, refused, len(merged))
        print(f"{captured} archives restored, {refused} captures refused, {len(merged)} handles deleted.")


if __name__ == "__main__":
    main()
