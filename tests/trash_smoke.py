import datetime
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

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
    with subprocess.Popen(
        [sys.argv[1], "--ui=ncurses"], stdin=slave, stdout=slave, stderr=slave,
        env={**os.environ, "TERM": "xterm", "LC_ALL": "C.UTF-8",
             "PREEN_LANG": "en", "XDG_DATA_HOME": str(root), "XDG_CACHE_HOME": str(cache)},
    ) as process:
        os.close(slave)
        try:
            expect_output(master, b"Home trash")
            os.write(master, b"j" * 64 + b"k\r")
            expect_output(master, b"Newest deletions first")
            os.write(master, b"D")
            expect_output(master, b"Deleted at least how many days ago?")
            os.write(master, b"30\r")
            expect_output(master, b"Permanently delete these trash items?")
            assert (trash / "files" / "recent").exists() and (trash / "files" / "month-old").exists()
            os.write(master, b"y")
            expect_output(master, b"Trash operation results")
            assert (trash / "files" / "recent").exists() and not (trash / "files" / "month-old").exists()
            os.write(master, b"qq")
            assert process.wait(timeout=4) == 0
        finally:
            if process.poll() is None:
                process.kill()
            os.close(master)
