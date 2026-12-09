import fcntl
import os
import pty
import struct
import subprocess
import sys
import tempfile
import termios

from tui_smoke import expect_output


def main():
    binary = sys.argv[1]
    with tempfile.TemporaryDirectory() as directory:
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
        environment = {
            **os.environ,
            "TERM": "xterm",
            "LC_ALL": "C.UTF-8",
            "PREEN_LANG": "en",
        }
        process = subprocess.Popen(
            [binary, directory],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=environment,
        )
        os.close(slave)
        try:
            expect_output(master, b"System log cleanup")
            os.write(master, b"j")
            os.write(master, b"\r")
            expect_output(master, b"Log file cleanup")
            os.write(master, b"d")
            expect_output(master, b"Truncate 1 files")
            os.write(master, b"y")
            expect_output(master, b"Log file cleanup results")
            os.write(master, b"q")
            expect_output(master, b"System log cleanup")
            os.write(master, b"q")
            assert process.wait(timeout=4) == 0
        finally:
            if process.poll() is None:
                process.kill()
            os.close(master)


if __name__ == "__main__":
    main()
