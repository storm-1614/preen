import fcntl
import os
import pty
import struct
import subprocess
import sys
import tempfile
import termios

from tui_smoke import expect_output


def open_terminal(arguments, environment):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
    process = subprocess.Popen(
        arguments,
        stdin=slave,
        stdout=slave,
        stderr=slave,
        env=environment,
    )
    os.close(slave)
    return master, process


def run_case(binary, approve):
    with tempfile.TemporaryDirectory() as directory:
        environment = {
            **os.environ,
            "TERM": "xterm",
            "LC_ALL": "C.UTF-8",
            "PREEN_LANG": "en",
        }
        master, process = open_terminal([binary, directory], environment)
        try:
            expect_output(master, b"old.journal")
            os.write(master, b"]")
            os.write(master, b"d")
            expect_output(master, b"Remove 1 archived files")
            os.write(master, b"y")
            expect_output(master, b"mock-authentication>")
            os.write(master, b"approve\n" if approve else b"deny\n")
            if approve:
                expect_output(master, b"805.31 MB")
            else:
                expect_output(master, b"Press Enter to return to cleanup results")
                os.write(master, b"\n")
                expect_output(master, b"Journal cleanup failed")
            os.write(master, b"q")
            assert process.wait(timeout=4) == 0
        finally:
            if process.poll() is None:
                process.kill()
            os.close(master)


def main():
    binary = sys.argv[1]
    run_case(binary, True)
    run_case(binary, False)


if __name__ == "__main__":
    main()
