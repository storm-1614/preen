import datetime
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
import time
import termios

from tui_smoke import expect_output


def expect_any(fd, labels):
    output = bytearray()
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        if not select.select([fd], [], [], max(0, deadline - time.monotonic()))[0]:
            break
        try:
            output.extend(os.read(fd, 65536))
        except OSError as error:
            if error.errno != errno.EIO:
                raise
            break
        for label in labels:
            if label in output:
                return label
    raise AssertionError(f"missing any of {labels!r}: {bytes(output[-900:])!r}")


with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    trash = root / "Trash"
    (trash / "files").mkdir(parents=True)
    (trash / "info").mkdir()
    cache = root / "cache"
    cache.mkdir()
    for name, days in (("month-old", 45), ("recent", 2)):
        (trash / "files" / name).write_text(name)
        date = (datetime.datetime.now() - datetime.timedelta(days=days)).strftime("%Y-%m-%dT%H:%M:%S")
        (trash / "info" / f"{name}.trashinfo").write_text(
            f"[Trash Info]\nPath={root}/{name}\nDeletionDate={date}\n"
        )

    mounts = root / "mounts"
    mounts.write_text("")

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
    with subprocess.Popen(
        [sys.argv[1], "--ui=ncurses"], stdin=slave, stdout=slave, stderr=slave,
        env={**os.environ, "TERM": "xterm", "LC_ALL": "C.UTF-8",
             "PREEN_LANG": "en", "XDG_DATA_HOME": str(root), "XDG_CACHE_HOME": str(cache),
             "PREEN_MOUNTS_FILE": str(mounts)},
    ) as process:
        os.close(slave)
        try:
            expect_output(master, b"Trash")
            os.write(master, b"j" * 64 + b"kkk\r")
            if expect_any(master, [b"Trash locations", b"Newest deletions first"]) == b"Trash locations":
                os.write(master, b"\r")
                expect_output(master, b"Newest deletions first")
            os.write(master, b"D")
            expect_output(master, b"Deleted at least how many days ago?")
            os.write(master, b"30\r")
            expect_output(master, b"Permanently delete these trash items?")
            assert (trash / "files" / "recent").exists() and (trash / "files" / "month-old").exists()
            os.write(master, b"y")
            expect_output(master, b"Trash operation results")
            assert (trash / "files" / "recent").exists() and not (trash / "files" / "month-old").exists()
            os.write(master, b"qqq")
            assert process.wait(timeout=4) == 0
        finally:
            if process.poll() is None:
                process.kill()
            os.close(master)
