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


english = len(sys.argv) > 2 and sys.argv[2] == "english"

def text(en, zh):
    return (en if english else zh).encode()


def test(approve):
    with tempfile.TemporaryDirectory() as directory:
        archive = Path(directory) / "package-1-1-x86_64.pkg.tar.zst"
        master, slave = pty.openpty()
        try:
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
            environment = {**os.environ, "TERM": "xterm", "LC_ALL": "C.UTF-8"}
            if english:
                environment.pop("PREEN_LANG", None)
            else:
                environment["PREEN_LANG"] = "zh-CN"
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
                    expect_output(master, text("Space select", "空格 勾选"))
                    os.write(master, b"[\r")
                    expect_output(master, b"package-1-1")
                    os.write(master, b"h")
                    expect_output(master, text("Space select", "空格 勾选"))
                    os.write(master, b" d")
                    expect_output(master, text("Apply this cleanup rule?", "确认按此规则"))
                    assert archive.exists()
                    os.write(master, b"y")
                    expect_output(master, b"mock-authentication>")
                    assert archive.exists()
                    os.write(master, b"approve\n" if approve else b"deny\n")
                    if not approve:
                        expect_output(master, text("Press Enter to return to cleanup results", "按 Enter 返回清理结果"))
                        os.write(master, b"\n")
                    expect_output(master, text("Cleanup results", "清理结果"))
                    assert archive.exists() != approve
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
    test(approve=True)
    test(approve=False)
