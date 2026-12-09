import fcntl
import os
from pathlib import Path
import pty
import struct
import subprocess
import sys
import tempfile
import termios

from tui_smoke import expect_output


def run_case(approve):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        master, slave = pty.openpty()
        try:
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
            environment = {**os.environ, "TERM": "xterm", "LC_ALL": "C.UTF-8",
                           "PREEN_LANG": "en"}
            with subprocess.Popen(
                [sys.argv[1], directory],
                stdin=slave,
                stdout=slave,
                stderr=slave,
                env=environment,
            ) as process:
                os.close(slave)
                slave = -1
                try:
                    expect_output(master, b"Installed software")
                    os.write(master, b" ")
                    expect_output(master, b"4.1 KB")
                    os.write(master, b"d")
                    expect_output(master, b"Remove 1")
                    os.write(master, b"y")
                    expect_output(master, b"mock-authentication>")
                    os.write(master, b"approve\n" if approve else b"deny\n")
                    if not approve:
                        expect_output(master, b"Press Enter to return to removal results")
                        os.write(master, b"\n")
                    expect_output(master, b"Removal results")
                    assert (root / "db" / "old-app-1.0-1").exists() != approve
                    assert (root / "old-app").exists() != approve
                    os.write(master, b"q")
                    assert process.wait(timeout=4) == 0
                finally:
                    if process.poll() is None:
                        process.kill()
        finally:
            if slave != -1:
                os.close(slave)
            os.close(master)


if __name__ == "__main__":
    run_case(approve=True)
    run_case(approve=False)
