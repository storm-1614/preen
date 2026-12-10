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


def expect_all(fd, labels):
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
        if all(label in output for label in labels):
            return
    raise AssertionError(f"missing some of {labels!r}: {bytes(output[-1500:])!r}")


def write_item(trash, payload_name, original):
    (trash / "files").mkdir(parents=True, exist_ok=True)
    (trash / "info").mkdir(exist_ok=True)
    (trash / "files" / payload_name).write_text(payload_name)
    (trash / "info" / f"{payload_name}.trashinfo").write_text(
        f"[Trash Info]\nPath={original}\nDeletionDate=2026-01-01T00:00:00\n"
    )


def main():
    binary, frontend = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        home_trash = root / "Trash"
        volume = root / "volume"
        volume_trash = volume / f".Trash-{os.geteuid()}"
        write_item(home_trash, "home-only", root / "home-only")
        write_item(volume_trash, "volume-only", volume / "volume-only")

        mounts = root / "mounts"
        mounts.write_text(f"/dev/fake {volume} ext4 rw 0 0\n")

        cache = root / "cache"
        cache.mkdir()
        environment = {
            **os.environ,
            "TERM": "xterm",
            "LC_ALL": "C.UTF-8",
            "PREEN_LANG": "en",
            "XDG_DATA_HOME": str(root),
            "XDG_CACHE_HOME": str(cache),
            "PREEN_MOUNTS_FILE": str(mounts),
        }
        environment.pop("PREEN_TUI", None)

        master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
        with subprocess.Popen(
            [binary, f"--ui={frontend}"],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=environment,
        ) as process:
            os.close(slave)
            try:
                expect_all(master, [b"Storage overview"])
                os.write(master, b"j" * 64 + b"kkk\r")
                expect_all(master, [b"Trash locations", b"Home trash",
                                    f".Trash-{os.geteuid()}".encode()])
                os.write(master, b"j\r")
                expect_all(master, [b"Newest deletions first",
                                    f".Trash-{os.geteuid()}".encode(), b"volume-only"])
                os.write(master, b"q")
                # ncurses rewrites only changed cells, so the shared "Trash "
                # prefix of the title is not emitted again; the rows are.
                expect_all(master, [b"Home trash", b"Volume "])
                os.write(master, b"q")
                expect_all(master, [b"Storage overview"])
                os.write(master, b"q")
                assert process.wait(timeout=4) == 0
            finally:
                if process.poll() is None:
                    process.kill()
                os.close(master)


if __name__ == "__main__":
    main()
