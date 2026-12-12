import errno
import fcntl
import os
from pathlib import Path
import pty
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time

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
    raise AssertionError(f"missing all of {labels!r}: {bytes(output[-900:])!r}")


def open_terminal(arguments, environment, columns=110, rows=24):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
    process = subprocess.Popen(
        arguments,
        stdin=slave,
        stdout=slave,
        stderr=slave,
        env=environment,
    )
    os.close(slave)
    return master, process


def base_environment(**extra):
    return {
        **os.environ,
        "TERM": "xterm",
        "LC_ALL": "C.UTF-8",
        "PREEN_LANG": "en",
        **extra,
    }


def navigation(binary, root):
    master, process = open_terminal(
        [binary, "--ui=ftxui", str(root)], base_environment()
    )
    try:
        expect_output(master, b"root-file")
        os.write(master, b"\r")
        expect_output(master, b"only-here")
        os.write(master, b"\r")
        expect_output(master, b"File details")
        os.write(master, b"h")
        expect_output(master, b"only-here")
        os.write(master, b"h")
        expect_output(master, b"root-file")
        os.write(master, b"G")
        os.write(master, b"\r")
        expect_output(master, b"File details")
        os.write(master, b"h")
        os.write(master, b"gg")
        os.write(master, b"\r")
        expect_output(master, b"only-here")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def detail_pane(binary, root):
    (root / "root-file").write_bytes(b"x" * 1024)
    (root / "subdir").mkdir()
    master, process = open_terminal(
        [binary, "--ui=ftxui", str(root)], base_environment()
    )
    try:
        expect_all(master, [b"Details", b"Path", b"Modified", b"Regular file"])
        os.write(master, b"j")
        expect_output(master, b"Directory")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def detail_narrow(binary, root):
    (root / "root-file").write_bytes(b"x" * 1024)
    master, process = open_terminal(
        [binary, "--ui=ftxui", str(root)], base_environment(), columns=80
    )
    try:
        output = bytearray()
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            readable, _, _ = select.select([master], [], [], 0.1)
            if readable:
                try:
                    output.extend(os.read(master, 65536))
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    break
            if b"\xe2\x80\xba " in output and b"Regular file" in output:
                break
        assert b"\xe2\x80\xba " in output, "missing folded detail line"
        assert b"Regular file" in output, "missing folded detail type"
        assert b"Details" not in output, "detail pane should collapse on narrow terminals"
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def detail_preview(binary, root):
    (root / "notes.txt").write_text("preview-marker-line\nsecond line\n")
    master, process = open_terminal(
        [binary, "--ui=ftxui", str(root)], base_environment()
    )
    try:
        expect_output(master, b"preview-marker-line")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def detail_thumbnail(binary, root):
    import struct
    import zlib

    width = height = 32
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            raw += bytes((x * 8 % 256, y * 8 % 256, 128))

    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    (root / "pic.png").write_bytes(png)

    master, process = open_terminal(
        [binary, "--ui=ftxui", str(root)], base_environment()
    )
    try:
        expect_all(master, [b"Details", b"Preview", b"\xe2\x96\x80"])
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def help_page(binary, root, language):
    (root / "root-file").write_bytes(b"x")
    environment = base_environment(PREEN_LANG=language)
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, str(root)], environment)
    title = "键位帮助".encode() if language == "zh-CN" else b"Keyboard help"
    try:
        expect_output(master, b"root-file")
        os.write(master, b"?")
        expect_output(master, title)
        os.write(master, b"G")
        expect_output(master, "搜索和筛选输入".encode() if language == "zh-CN" else b"Search and filter prompts")
        os.write(master, b"q")
        expect_output(master, b"root-file")
        os.write(master, b"\x1bOP")
        expect_output(master, title)
        os.write(master, b"q")
        expect_output(master, b"root-file")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def about_page(binary, root, language):
    (root / "root-file").write_bytes(b"x")
    environment = base_environment(PREEN_LANG=language)
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, str(root)], environment)
    title = "关于 preen".encode() if language == "zh-CN" else b"About preen"
    version = "版本".encode() if language == "zh-CN" else b"Version"
    star = "点个 Star".encode() if language == "zh-CN" else b"Star it on GitHub"
    help_title = "键位帮助".encode() if language == "zh-CN" else b"Keyboard help"
    try:
        expect_output(master, b"root-file")
        os.write(master, b"A")
        expect_all(
            master,
            [title, version, b"MIT", b"https://github.com/storm-1614/preen", star],
        )
        os.write(master, b"?")
        expect_output(master, help_title)
        os.write(master, b"q")
        expect_output(master, title)
        os.write(master, b"A")
        expect_output(master, b"root-file")
        os.write(master, b"A")
        expect_output(master, title)
        os.write(master, b"\x1b")
        expect_output(master, b"root-file")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def help_prompt(binary, root):
    trash_root = root / "Trash"
    (trash_root / "files").mkdir(parents=True)
    (trash_root / "info").mkdir()
    cache = root / "cache"
    cache.mkdir()
    (trash_root / "files" / "example").write_text("example")
    (trash_root / "info" / "example.trashinfo").write_text(
        f"[Trash Info]\nPath={root}/example\nDeletionDate=2026-01-01T00:00:00\n"
    )
    mounts = root / "mounts"
    mounts.write_text("")
    environment = base_environment(XDG_DATA_HOME=str(root), XDG_CACHE_HOME=str(cache),
                                   PREEN_MOUNTS_FILE=str(mounts))
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary], environment)
    try:
        expect_output(master, b"Trash")
        os.write(master, b"j" * 64 + b"kkk\r")
        if expect_any(master, [b"Trash locations", b"Newest deletions first"]) == b"Trash locations":
            os.write(master, b"\r")
            expect_output(master, b"Newest deletions first")
        os.write(master, b"/")
        expect_output(master, b"Search file name or original path")
        os.write(master, b"?\r")
        expect_output(master, b"Search: ?")
        os.write(master, b"qqq")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def theme(binary, root):
    (root / "root-file").write_bytes(b"x")
    environment = base_environment()
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, str(root)], environment)
    try:
        expect_output(master, "FTXUI · dark".encode())
        os.write(master, b"\x1bOQ")
        expect_output(master, "FTXUI · light".encode())
        os.write(master, b"\x1bOQ")
        expect_output(master, "FTXUI · mono".encode())
        os.write(master, b"\x1bOQ")
        expect_output(master, "FTXUI · dark".encode())
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def theme_cli(binary, root):
    (root / "root-file").write_bytes(b"x")
    environment = base_environment()
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, "--theme=light", str(root)], environment)
    try:
        expect_output(master, "FTXUI · light".encode())
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)

    environment = base_environment(PREEN_THEME="mono", **{})
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, str(root)], environment)
    try:
        expect_output(master, "FTXUI · mono".encode())
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)

    bad = subprocess.run(
        [binary, "--theme=bogus", str(root)],
        capture_output=True,
        text=True,
        env=base_environment(),
    )
    assert bad.returncode == 2, bad
    assert "Unknown theme" in bad.stderr, bad.stderr


def filter_browse(binary, root):
    (root / "zebra").write_bytes(b"z" * 32768)
    (root / "alpha").write_bytes(b"a" * 16384)
    (root / "alpine").write_bytes(b"p" * 8192)
    environment = base_environment()
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, str(root)], environment)
    try:
        expect_output(master, b"zebra")
        os.write(master, b"s")
        expect_output(master, b"Sort: name")
        os.write(master, b"s")
        expect_output(master, b"Sort: size")
        os.write(master, b"/")
        os.write(master, b"zebra")
        expect_output(master, b" /zebra")
        os.write(master, b"\r")
        expect_output(master, b"Filter: zebra")
        os.write(master, b"\r")
        expect_output(master, b"File details")
        os.write(master, b"h")
        os.write(master, b"\x1b")
        time.sleep(0.15)
        os.write(master, b"/")
        expect_output(master, " /▏".encode())
        os.write(master, b"\x1b")
        time.sleep(0.15)
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def filter_cache(binary, root):
    thumbnails = root / "thumbnails" / "normal"
    thumbnails.mkdir(parents=True)
    (thumbnails / ("a" * 32 + ".png")).write_bytes(b"selected")
    (thumbnails / ("b" * 32 + ".png")).write_bytes(b"unselected")
    environment = base_environment(PREEN_LANG="zh-CN", XDG_CACHE_HOME=str(root))
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary], environment)
    try:
        expect_output(master, "理羽 · 存储总览".encode())
        os.write(master, b"\r")
        expect_output(master, b"thumbnails")
        os.write(master, b"c")
        expect_output(master, b"normal/")
        os.write(master, b"/")
        os.write(master, b"a")
        expect_output(master, " /a".encode())
        os.write(master, b"\r")
        expect_output(master, "筛选：a".encode())
        os.write(master, b"s")
        expect_output(master, "排序：大小".encode())
        os.write(master, b"qq")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def settings_theme(binary, root):
    config = root / "config.toml"
    (root / "root-file").write_bytes(b"x")
    environment = base_environment(PREEN_CONFIG=str(config))
    environment.pop("PREEN_TUI", None)
    environment.pop("PREEN_THEME", None)
    master, process = open_terminal([binary, str(root)], environment)
    try:
        expect_output(master, "FTXUI · dark".encode())
        os.write(master, b"T")
        expect_output(master, b"Theme picker")
        os.write(master, b"j")
        expect_output(master, "FTXUI · light".encode())
        os.write(master, b"s")
        time.sleep(0.2)
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)
    assert 'theme = "light"' in config.read_text()

    master, process = open_terminal([binary, str(root)], environment)
    try:
        expect_output(master, "FTXUI · light".encode())
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)

    config.write_text('theme = "auto"\n')
    auto_environment = {**environment, "COLORFGBG": "0;15"}
    master, process = open_terminal([binary, str(root)], auto_environment)
    try:
        expect_output(master, "FTXUI · light".encode())
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def settings_language(binary, root):
    config = root / "config.toml"
    config.write_text('language = "zh-CN"\ntheme = "dark"\n')
    (root / "root-file").write_bytes(b"x")
    environment = base_environment(PREEN_CONFIG=str(config))
    environment.pop("PREEN_TUI", None)
    environment.pop("PREEN_LANG", None)
    master, process = open_terminal([binary, str(root)], environment)
    try:
        expect_output(master, "指定目录".encode())
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def settings_frontend(binary, root):
    config = root / "config.toml"
    config.write_text('frontend = "ncurses"\n')
    (root / "root-file").write_bytes(b"x")
    environment = base_environment(PREEN_CONFIG=str(config))
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, str(root)], environment)
    try:
        expect_output(master, b"Selected directory")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def colors(binary, root):
    (root / "root-file").write_bytes(b"x")
    master, process = open_terminal(
        [binary, "--ui=ftxui", str(root)], base_environment()
    )
    try:
        output = bytearray()
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            readable, _, _ = select.select([master], [], [], 0.1)
            if readable:
                try:
                    output.extend(os.read(master, 65536))
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    break
            if b"root-file" in output and all(
                sequence in output
                for sequence in (b"\x1b[44m", b"\x1b[43m", b"\x1b[36m")
            ):
                break
        assert b"\x1b[44m" in output, "missing blue title bar"
        assert b"\x1b[43m" in output, "missing yellow preview badge"
        assert b"\x1b[36m" in output, "missing cyan size column"
        assert b"\x1b[104m" in output, "missing selected-row highlight"
        assert b"\x1b[97m" in output, "missing white key hints"
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def default(binary, root):
    (root / "root-file").write_bytes(b"x")
    environment = base_environment()
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, str(root)], environment)
    try:
        output = bytearray()
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            readable, _, _ = select.select([master], [], [], 0.1)
            if readable:
                try:
                    output.extend(os.read(master, 65536))
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    break
            if b"root-file" in output and b"FTXUI" in output:
                break
        assert b"FTXUI" in output, "default frontend badge missing"
        assert b"\x1b[43m" in output, "default frontend is not FTXUI"
        assert b"root-file" in output
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def environment(binary, root):
    (root / "root-file").write_bytes(b"x")
    master, process = open_terminal(
        [binary, str(root)], base_environment(PREEN_TUI="ftxui")
    )
    try:
        expect_output(master, b"root-file")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def vim_motion(binary, root):
    for index in range(30):
        (root / f"item-{index:02d}").write_bytes(b"x" * ((index + 1) * 8192))
    master, process = open_terminal(
        [binary, "--ui=ftxui", str(root)], base_environment()
    )
    try:
        expect_output(master, b"item-29")
        os.write(master, b"G")
        os.write(master, b"\r")
        expect_output(master, b"item-00")
        os.write(master, b"h")
        os.write(master, b"gg")
        os.write(master, b"3j")
        os.write(master, b"\r")
        expect_output(master, b"item-26")
        os.write(master, b"h")
        os.write(master, b"5k")
        os.write(master, b"\r")
        expect_output(master, b"item-29")
        os.write(master, b"h")
        os.write(master, b"\x04")
        os.write(master, b"\r")
        expect_output(master, b"item-20")
        os.write(master, b"h")
        os.write(master, b"\x15")
        os.write(master, b"\r")
        expect_output(master, b"item-29")
        os.write(master, b"qq")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def cleanup(binary, root):
    thumbnails = root / "thumbnails" / "normal"
    thumbnails.mkdir(parents=True)
    selected = thumbnails / ("a" * 32 + ".png")
    unselected = thumbnails / ("b" * 32 + ".png")
    selected.write_bytes(b"selected")
    unselected.write_bytes(b"unselected")
    master, process = open_terminal(
        [binary, "--ui=ftxui"],
        base_environment(PREEN_LANG="zh-CN", XDG_CACHE_HOME=str(root)),
    )
    try:
        expect_output(master, "理羽 · 存储总览".encode())
        os.write(master, b"\r")
        expect_output(master, b"thumbnails")
        os.write(master, b"c")
        expect_output(master, b"normal/")
        os.write(master, b"\r")
        expect_output(master, b"a" * 32 + b".png")
        assert selected.exists() and unselected.exists()
        os.write(master, b" ")
        os.write(master, b"d")
        expect_output(master, "确认清理".encode())
        assert selected.exists() and unselected.exists()
        os.write(master, b"y")
        expect_output(master, "清理结果".encode())
        assert not selected.exists()
        assert unselected.exists()
        os.write(master, b"q")
        expect_output(master, b"thumbnails")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def yay_directory(binary, root):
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
    master, process = open_terminal(
        [binary, "--ui=ftxui"],
        base_environment(PREEN_LANG="zh-CN", XDG_CACHE_HOME=str(root)),
    )
    try:
        expect_output(master, "理羽 · 存储总览".encode())
        os.write(master, b"\r")
        expect_output(master, b"yay")
        os.write(master, b" ")
        expect_output(master, b"yay/")
        assert archive.exists()
        os.write(master, b"d")
        expect_output(master, "确认清理".encode())
        assert archive.exists()
        os.write(master, b"y")
        expect_output(master, "清理结果".encode())
        assert not archive.exists()
        assert recipe.exists() and retained_cache.exists()
        os.write(master, b"q")
        expect_output(master, b"yay")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def trash(binary, root):
    import datetime

    trash_root = root / "Trash"
    (trash_root / "files").mkdir(parents=True)
    (trash_root / "info").mkdir()
    cache = root / "cache"
    cache.mkdir()
    for name, days in (("month-old", 45), ("recent", 2)):
        (trash_root / "files" / name).write_text(name)
        date = (datetime.datetime.now() - datetime.timedelta(days=days)).strftime(
            "%Y-%m-%dT%H:%M:%S"
        )
        (trash_root / "info" / f"{name}.trashinfo").write_text(
            f"[Trash Info]\nPath={root}/{name}\nDeletionDate={date}\n"
        )
    mounts = root / "mounts"
    mounts.write_text("")
    master, process = open_terminal(
        [binary, "--ui=ftxui"],
        base_environment(XDG_DATA_HOME=str(root), XDG_CACHE_HOME=str(cache),
                         PREEN_MOUNTS_FILE=str(mounts)),
    )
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
        assert (trash_root / "files" / "recent").exists()
        assert (trash_root / "files" / "month-old").exists()
        os.write(master, b"y")
        expect_output(master, b"Trash operation results")
        assert (trash_root / "files" / "recent").exists()
        assert not (trash_root / "files" / "month-old").exists()
        os.write(master, b"qqq")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)



def system_logs(binary, root):
    import datetime

    rules = root / "rules"
    rules.mkdir()
    (rules / "pacman.toml").write_text('version = 1\ntype = "pacman"\nkeep = 3\n')
    old = (datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(days=60)).strftime(
        "%Y-%m-%dT%H:%M:%S+0000"
    )
    new = (datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(days=1)).strftime(
        "%Y-%m-%dT%H:%M:%S+0000"
    )
    log = root / "test.log"
    log.write_text(f"header\n[{old}] old\n[{new}] new\n")
    (rules / "log.toml").write_text(
        f'''version = 1
type = "log_files"
id = "test-log"
label = "Test log"
root = "{root}"
files = ['test\\.log']
timestamp = '^\\[([^\\]]+)\\]'
timestamp_format = "%Y-%m-%dT%H:%M:%S%z"
'''
    )
    mounts = root / "mounts"
    mounts.write_text("")
    environment = base_environment(
        XDG_CACHE_HOME=str(root),
        XDG_DATA_HOME=str(root),
        PREEN_MOUNTS_FILE=str(mounts),
        PREEN_RULES_DIR=str(rules),
    )
    environment.pop("PREEN_TUI", None)
    master, process = open_terminal([binary, "--ui=ftxui"], environment)
    try:
        expect_output(master, b"Storage overview")
        # Move to the bottom and back past Large files, Installed software,
        # Specific software, Trash and Disk temporary files to System logs.
        os.write(master, b"Gkkkkk")
        time.sleep(0.2)
        os.write(master, b"\r")
        expect_output(master, b"System logs  /var/log")
        expect_output(master, b"c Open system log cleanup")
        os.write(master, b"c")
        expect_output(master, b"System log cleanup")
        os.write(master, b"j")
        time.sleep(0.1)
        os.write(master, b"\r")
        expect_output(master, b"Log file cleanup")
        os.write(master, b"d")
        expect_output(master, b"Truncate 1 files")
        os.write(master, b"y")
        expect_output(master, b"Log file cleanup results")
        os.write(master, b"q")
        expect_output(master, b"System log cleanup")
        os.write(master, b"qq")
        assert process.wait(timeout=4) == 0
        assert log.read_text() == f"header\n[{new}] new\n"
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def app_cleanup(binary, root):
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
    for directory in (database, picture, cache):
        directory.mkdir(parents=True)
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

    environment = base_environment(
        HOME=str(home),
        XDG_CACHE_HOME=str(home / ".cache"),
        XDG_CONFIG_HOME=str(home / ".config"),
        XDG_DATA_HOME=str(home / ".local/share"),
        PREEN_RULES_DIR=str(rules),
    )
    master, process = open_terminal([binary, "--ui=ftxui"], environment)
    try:
        expect_output(master, b"Storage overview")
        os.write(master, b"Gkk\r")
        expect_output(master, b"Specific software cleanup")
        expect_all(master, [b"Chat history", b"Chat media", b"Cache"])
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
        assert not database.exists()
        assert (picture / "photo.jpg").exists()
        assert (cache / "cache.bin").exists()
        os.write(master, b"q")
        expect_output(master, b"Storage overview")
        os.write(master, b"Gkk\r")
        expect_output(master, b"Specific software cleanup")
        expect_output(master, b"Chat media")
        os.write(master, b"l")
        expect_output(master, b"recent.txt")
        os.write(master, b" ")
        os.write(master, b"d")
        expect_output(master, b"Move the selected files to Trash?")
        os.write(master, b"y")
        expect_output(master, b"Moved 1 of 1")
        assert not recent.exists()
        os.write(master, b"q")
        expect_output(master, b"Specific software cleanup")
        os.write(master, b"q")
        expect_output(master, b"Storage overview")
        os.write(master, b"q")
        assert process.wait(timeout=4) == 0
    finally:
        if process.poll() is None:
            process.kill()
        os.close(master)


def clipse_images(binary, root):
    source = Path(__file__).resolve().parent.parent
    rules = root / "rules"
    rules.mkdir()
    for name in ("pacman.toml", "log-clipse.toml"):
        shutil.copyfile(source / "rules" / name, rules / name)
    for frontend in ("ftxui", "ncurses"):
        home = root / frontend
        config = home / ".config"
        clipse = config / "clipse"
        images = clipse / "tmp_files"
        images.mkdir(parents=True)
        (clipse / "config.json").write_text("{}\n")
        (clipse / "clipboard_history.json").write_text(
            '{"clipboardHistory":[{"filePath":"tmp_files/linked.png"}]}\n'
        )
        age = time.time() - 4 * 86400
        for name in ("linked.png", "orphan.png"):
            image = images / name
            image.write_bytes(b"image fixture")
            os.utime(image, (age, age))
        stamp = time.strftime("%Y/%m/%d %H:%M:%S", time.localtime(age))
        (clipse / "clipse.log").write_text(f"{stamp} old log\n")
        mounts = home / "mounts"
        mounts.touch()
        environment = base_environment(
            HOME=str(home), XDG_CONFIG_HOME=str(config), XDG_CACHE_HOME=str(home / ".cache"),
            XDG_DATA_HOME=str(home / "data"), PREEN_MOUNTS_FILE=str(mounts),
            PREEN_CONFIG=str(home / "preen.toml"), PREEN_RULES_DIR=str(rules),
        )
        master, process = open_terminal([binary, f"--ui={frontend}"], environment, columns=150)
        try:
            expect_output(master, b"Application config caches")
            os.write(master, b"\r")
            expect_output(master, b"Space select marked item")
            os.write(master, b"\r")
            expect_output(master, b"c Preview log cleanup for this folder")
            os.write(master, b"c")
            expect_all(master, [b"File or folder", b"clipse.log", b"tmp_files/",
                                b"1 unreferenced images eligible for cleanup"])
            os.write(master, b"jd")
            expect_output(master, b"Clean old entries in 1 logs and remove 1 old images")
            assert (images / "orphan.png").exists()
            os.write(master, b"qq")
            assert process.wait(timeout=4) == 0
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            os.close(master)


def main():
    binary = sys.argv[1]
    mode = sys.argv[2]
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        # Keep local desktop preferences out of tests for the built-in defaults.
        os.environ["PREEN_CONFIG"] = str(root / "test-config.toml")
        os.environ.pop("PREEN_THEME", None)
        if mode == "navigation":
            (root / "nested").mkdir()
            (root / "nested" / "only-here").write_bytes(b"x" * 32768)
            (root / "root-file").write_bytes(b"x")
            navigation(binary, root)
        elif mode == "detail_pane":
            detail_pane(binary, root)
        elif mode == "detail_narrow":
            detail_narrow(binary, root)
        elif mode == "detail_preview":
            detail_preview(binary, root)
        elif mode == "detail_thumbnail":
            detail_thumbnail(binary, root)
        elif mode == "colors":
            colors(binary, root)
        elif mode == "default":
            default(binary, root)
        elif mode == "help":
            help_page(binary, root, "en")
        elif mode == "help_zh":
            help_page(binary, root, "zh-CN")
        elif mode == "about":
            about_page(binary, root, "en")
        elif mode == "about_zh":
            about_page(binary, root, "zh-CN")
        elif mode == "help_prompt":
            help_prompt(binary, root)
        elif mode == "theme":
            theme(binary, root)
        elif mode == "theme_cli":
            theme_cli(binary, root)
        elif mode == "filter_browse":
            filter_browse(binary, root)
        elif mode == "filter_cache":
            filter_cache(binary, root)
        elif mode == "settings_theme":
            settings_theme(binary, root)
        elif mode == "settings_language":
            settings_language(binary, root)
        elif mode == "settings_frontend":
            settings_frontend(binary, root)
        elif mode == "environment":
            environment(binary, root)
        elif mode == "vim_motion":
            vim_motion(binary, root)
        elif mode == "cleanup":
            cleanup(binary, root)
        elif mode == "yay_directory":
            yay_directory(binary, root)
        elif mode == "trash":
            trash(binary, root)
        elif mode == "system_logs":
            system_logs(binary, root)
        elif mode == "app_cleanup":
            app_cleanup(binary, root)
        elif mode == "clipse_images":
            clipse_images(binary, root)
        else:
            raise SystemExit(f"unknown mode {mode}")


if __name__ == "__main__":
    main()
