"""Run with cowar and two writable directories on distinct volumes."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

def main(exe, a, b):
    with tempfile.TemporaryDirectory(dir=a) as first, tempfile.TemporaryDirectory(dir=b) as second:
        first, second = Path(first), Path(second)
        assert first.stat().st_dev != second.stat().st_dev, "fixture requires different volumes"
        src = first/"source"
        src.mkdir()
        page = b"payload!" * 8192
        (src/"data").write_bytes(page + page + bytes(len(page)) + b"tail")
        archive = second/"out.cowar"
        restored = first/"restored"
        for args in (["-cvf",archive,"--page-size","64K",src],["-xvf",archive,restored]):
            result=subprocess.run([exe,*map(str,args)],capture_output=True,text=True)
            assert result.returncode in (0,3), result.stderr
            assert "cloned_bytes=0 copied_payload_bytes=" in result.stderr, result.stderr
            print(next(line for line in result.stderr.splitlines() if line.startswith("cloned_bytes")))
        assert (restored/"data").read_bytes()==(src/"data").read_bytes()
if __name__=="__main__":
    main(*sys.argv[1:])
