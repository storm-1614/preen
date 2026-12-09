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


def run(binary, frontend):
    with tempfile.TemporaryDirectory() as directory:
        home = Path(directory) / "home"
        home.mkdir()
        delete_me = home / "delete-me.bin"
        keep_me = home / "keep-me.bin"
        delete_me.write_bytes(b"x" * (24 * 1024 * 1024))
        keep_me.write_bytes(b"y" * (20 * 1024 * 1024))
        (home / "small.txt").write_text("small")
        environment = {
            **os.environ,
            "TERM": "xterm",
            "LC_ALL": "C.UTF-8",
            "PREEN_LANG": "zh-CN",
            "HOME": str(home),
            "XDG_CACHE_HOME": str(home / ".cache"),
        }
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
        process = subprocess.Popen(
            [binary, "--ui=" + frontend],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=environment,
        )
        os.close(slave)
        try:
            expect_output(master, "理羽".encode())
            # The large-file finder is the last row in the overview, after the
            # storage sources and Home trash. G works in FTXUI; the repeated j
            # keys clamp at the last row in both frontends.
            os.write(master, b"G" + b"j" * 64 + b"\r")
            expect_output(master, "大文件".encode())
            expect_output(master, "67.11".encode())
            os.write(master, b"[")
            expect_output(master, "33.55".encode())
            os.write(master, b"[")
            # The 20 MiB file only appears after lowering the threshold to
            # 16 MiB. The row may share a read chunk with the summary line.
            expect_output(master, b"delete-me.bin")
            os.write(master, b"/")
            expect_output(master, "路径筛选".encode())
            os.write(master, b"*.bin\r")
            expect_output(master, "筛选".encode())
            # Force a cursor redraw so the retained rows reappear in the pty
            # output after the filter was applied.
            os.write(master, b"j")
            expect_output(master, b"delete-me.bin")
            os.write(master, b"k\r")
            expect_output(master, "文件详情".encode())
            os.write(master, b"h")
            expect_output(master, b"delete-me.bin")
            os.write(master, b"q")
            expect_output(master, "理羽".encode())
            # Reopening Large files must use the saved SQLite index instead of
            # scanning the home directory again.
            os.write(master, b"G" + b"j" * 64 + b"\r")
            expect_output(master, "索引".encode())
            os.write(master, b"[")
            expect_output(master, "33.55".encode())
            os.write(master, b"[")
            expect_output(master, b"delete-me.bin")
            os.write(master, b"q")
            expect_output(master, "理羽".encode())
            os.write(master, b"q")
            assert process.wait(timeout=5) == 0
        finally:
            if process.poll() is None:
                process.kill()
            os.close(master)


def main():
    run(sys.argv[1], sys.argv[2])


if __name__ == "__main__":
    main()
