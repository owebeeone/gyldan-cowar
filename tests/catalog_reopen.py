"""Optional application-level fixture. Requires the Gyldan Shared Python installation."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from gyldan import ObjectHandle, instance_id
from gyldan_shared import Catalog

def invoke(exe, *args):
    result = subprocess.run([exe, *map(str, args)], capture_output=True, text=True)
    if result.returncode not in (0, 3):
        raise RuntimeError(result.stderr)

def main():
    exe = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="cowar-catalog-") as directory:
        root = Path(directory).resolve()
        source = root / "source"
        with Catalog(source).create("books") as database:
            identity = database.database_id()
            objects = ObjectHandle(database.get_handle("main"))
            class Book:
                title: str
            with objects.transaction():
                objects.define(Book)
            with objects.transaction():
                record = instance_id(objects.create("Book", title="The Amber Spyglass"))
        archive = root / "catalog.cowar"
        invoke(exe, "-cf", archive, source)
        moved = root / "transport.cowar"
        shutil.copyfile(archive, moved)
        archive.unlink()
        shutil.rmtree(source)
        invoke(exe, "--verify", "-f", moved)
        restored = root / "restored"
        invoke(exe, "-xf", moved, restored)
        with Catalog(restored).open(database_id=identity, read_only=True) as database:
            assert ObjectHandle(database.get_handle("main")).get(record).title == "The Amber Spyglass"
        print("Closed catalog reopened by database ID; record ID and value matched after source removal.")
if __name__ == "__main__":
    main()
