import errno
import fcntl
import os
from pathlib import Path
import pty
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time


def expect_output(fd, label, timeout=6):
    output = bytearray()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not select.select([fd], [], [], max(0, deadline - time.monotonic()))[0]:
            break
        try:
            output.extend(os.read(fd, 65536))
        except OSError as error:
            if error.errno != errno.EIO:
                raise
            break
        if label in output:
            return
    raise AssertionError(f"missing {label!r}: {bytes(output[-1200:])!r}")


def expect_all(fd, labels, timeout=6):
    output = bytearray()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not select.select([fd], [], [], max(0, deadline - time.monotonic()))[0]:
            break
        try:
            output.extend(os.read(fd, 65536))
        except OSError as error:
            if error.errno != errno.EIO:
                raise
            break
        if all(label in output for label in labels):
            return
    raise AssertionError(f"missing all {labels!r}: {bytes(output[-1200:])!r}")


def main():
    binary = sys.argv[1]
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        home = root / "home"
        rules = root / "rules"
        (rules / "apps").mkdir(parents=True)
        (rules / "pacman.toml").write_text('version = 1\ntype = "pacman"\nkeep = 2\n')
        (rules / "apps" / "qq.toml").write_text(
            'version = 1\n'
            'id = "qq"\n'
            'name = "QQ"\n'
            '[[targets]]\n'
            'kind = "chat_history"\n'
            'paths = ["~/.config/QQ/nt_qq_*/nt_db"]\n'
            '[[targets]]\n'
            'kind = "chat_media"\n'
            'paths = ["~/.config/QQ/nt_qq_*/nt_data/Pic"]\n'
            '[[targets]]\n'
            'kind = "cache"\n'
            'paths = ["~/.config/QQ/Cache"]\n'
        )
        database = home / ".config/QQ/nt_qq_test/nt_db"
        picture = home / ".config/QQ/nt_qq_test/nt_data/Pic"
        cache = home / ".config/QQ/Cache"
        for path in (database, picture, cache):
            path.mkdir(parents=True)
        (database / "message.db").write_bytes(b"x" * 8192)
        (picture / "photo.jpg").write_bytes(b"x" * 8192)
        (cache / "cache.bin").write_bytes(b"x" * 8192)
        recent = picture / "recent.txt"
        recent.write_text("recent preview line\n")
        old = picture / "old.txt"
        old.write_text("half year old text\n")
        now = time.time()
        os.utime(picture / "photo.jpg", (now - 3 * 86400, now - 3 * 86400))
        os.utime(recent, (now - 86400, now - 86400))
        os.utime(old, (now - 200 * 86400, now - 200 * 86400))

        environment = {
            **os.environ,
            "TERM": "xterm",
            "LC_ALL": "C.UTF-8",
            "PREEN_LANG": "en",
            "HOME": str(home),
            "XDG_CACHE_HOME": str(home / ".cache"),
            "XDG_CONFIG_HOME": str(home / ".config"),
            "XDG_DATA_HOME": str(home / ".local/share"),
            "PREEN_RULES_DIR": str(rules),
        }
        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
        process = subprocess.Popen(
            [binary, "--ui=ncurses"],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=environment,
        )
        os.close(slave)
        try:
            expect_output(master, b"Storage overview")
            # Move to the bottom, then back past Large files and Installed
            # software to the Specific software row.
            os.write(master, b"j" * 20)
            time.sleep(0.2)
            os.write(master, b"kk\r")
            expect_output(master, b"Specific software cleanup")
            expect_output(master, b"Chat history")
            os.write(master, b"j")
            time.sleep(0.2)
            os.write(master, b"l")
            expect_all(master, [b"Files by time", b"recent preview line", b">6m"])
            os.write(master, b"]")
            expect_output(master, b"Older than 6 months")
            os.write(master, b"q")
            expect_output(master, b"Specific software cleanup")
            os.write(master, b"k")
            time.sleep(0.2)
            os.write(master, b" ")
            os.write(master, b"d")
            expect_output(master, b"Permanently delete")
            os.write(master, b"y")
            expect_output(master, b"Removed 1 of 1")
            assert not database.exists(), "chat history should be removed"
            assert (picture / "photo.jpg").exists(), "chat media should be preserved"
            os.write(master, b"q")
            expect_output(master, b"Storage overview")
            os.write(master, b"q")
            assert process.wait(timeout=4) == 0
        finally:
            if process.poll() is None:
                process.kill()
            os.close(master)


if __name__ == "__main__":
    main()
