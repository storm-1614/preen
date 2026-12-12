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


def expect_output(fd, label):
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
        if label in output:
            return
    raise AssertionError(f"missing {label!r}: {bytes(output[-900:])!r}")


def main():
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        mode = sys.argv[2] if len(sys.argv) == 3 else ""
        folder_selection = mode == "folder_cleanup"
        cleanup = mode in {"cleanup", "folder_cleanup"}
        yay_cleanup = mode == "yay_cleanup"
        about_mode = mode == "about"
        english = mode in {"english", "language_fallback"}
        if yay_cleanup or english:
            project = root / "yay" / "example"
            project.mkdir(parents=True)
            archive = project / "example-1-1-any.pkg.tar.zst"
            archive.write_bytes(b"archived package" * 4096)
            recipe = project / "PKGBUILD"
            recipe.write_bytes(b"recipe")
            other_cache = root / "chromium" / "Default" / "Cache" / "Cache_Data"
            other_cache.mkdir(parents=True)
            retained_cache = other_cache / "0123456789abcdef_0"
            retained_cache.write_bytes(b"another application's cache")
        elif cleanup:
            thumbnails = root / "thumbnails" / "normal"
            thumbnails.mkdir(parents=True)
            selected = thumbnails / ("a" * 32 + ".png")
            unselected = thumbnails / ("b" * 32 + ".png")
            selected.write_bytes(b"selected")
            unselected.write_bytes(b"unselected")
            if folder_selection:
                other_group = root / "thumbnails" / "xx-large"
                other_group.mkdir()
                outside = other_group / ("c" * 32 + ".png")
                outside.write_bytes(b"unselected folder")
        else:
            (root / "nested").mkdir()
            (root / "nested" / "only-here").write_bytes(b"x" * 32768)
            (root / "root-file").write_bytes(b"x")
        master, slave = pty.openpty()
        try:
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 110, 0, 0))
            environment = {**os.environ, "TERM": "xterm", "LC_ALL": "C.UTF-8", "XDG_CACHE_HOME": str(root)}
            environment["PREEN_CONFIG"] = str(root / "test-config.toml")
            if mode == "language_fallback":
                environment["PREEN_LANG"] = "zz-ZZ"
            elif english:
                environment.pop("PREEN_LANG", None)
            else:
                environment["PREEN_LANG"] = "zh-CN"
            arguments = [sys.argv[1], "--ui=ncurses"]
            if not (cleanup or yay_cleanup or english or about_mode):
                arguments.append(str(root))
            with subprocess.Popen(
                arguments,
                stdin=slave,
                stdout=slave,
                stderr=slave,
                env=environment,
            ) as process:
                os.close(slave)
                slave = -1
                try:
                    if about_mode:
                        expect_output(master, "理羽 · 存储总览".encode())
                        os.write(master, b"a")
                        expect_output(master, "关于 preen".encode())
                        os.write(master, b"\r")
                        expect_output(master, "理羽 · 存储总览".encode())
                    elif english:
                        expect_output(master, "preen · Storage overview".encode())
                        os.write(master, b"\r")
                        expect_output(master, b"Space select")
                        os.write(master, b" d")
                        expect_output(master, b"[Yay build directories (keep PKGBUILD)]")
                        assert archive.exists()
                        os.write(master, b"q")
                        expect_output(master, b"yay")
                    elif yay_cleanup:
                        expect_output(master, "理羽 · 存储总览".encode())
                        os.write(master, b"\r")
                        expect_output(master, "空格 勾选标记项".encode())
                        os.write(master, b" ")
                        expect_output(master, "选 1 / 2".encode())
                        assert archive.exists()
                        os.write(master, b"d")
                        expect_output(master, "确认清理".encode())
                        os.write(master, b"y")
                        expect_output(master, "清理结果".encode())
                        assert not archive.exists() and recipe.exists() and retained_cache.exists()
                        os.write(master, b"q")
                        expect_output(master, b"yay")
                    elif cleanup:
                        expect_output(master, "理羽 · 存储总览".encode())
                        os.write(master, b"\r")
                        expect_output(master, b"thumbnails")
                        os.write(master, b"c")
                        expect_output(master, b"normal/")
                        if not folder_selection:
                            os.write(master, b"\r")
                            expect_output(master, b"a" * 32 + b".png")
                        assert selected.exists() and unselected.exists()
                        os.write(master, b" d")
                        expect_output(master, "确认清理".encode())
                        assert selected.exists() and unselected.exists()
                        os.write(master, b"\x1b")
                        expect_output(master, "全选/清空".encode())
                        assert selected.exists() and unselected.exists()
                        os.write(master, b"yd")
                        expect_output(master, "确认清理".encode())
                        assert selected.exists() and unselected.exists()
                        os.write(master, b"y")
                        expect_output(master, "清理结果".encode())
                        assert not selected.exists()
                        if folder_selection:
                            assert not unselected.exists() and outside.exists()
                        else:
                            assert unselected.exists()
                        os.write(master, b"q")
                        expect_output(master, b"thumbnails")
                    else:
                        expect_output(master, b"root-file")
                        os.write(master, b"\r")
                        expect_output(master, b"only-here")
                        os.write(master, b"\r")
                        expect_output(master, "文件详情".encode())
                        os.write(master, b"h")
                        expect_output(master, b"only-here")
                        os.write(master, b"h")
                        expect_output(master, b"root-file")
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
    main()
