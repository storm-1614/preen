# preen · 理羽

preen is a Linux terminal tool for finding what takes up disk space and cleaning selected caches. Browse storage by category, drill down to individual files, and review the cleanup plan before applying it.

理羽是一款 Linux 终端磁盘清理工具。你可以按类别查看占用，展开到具体文件，再勾选要清理的内容。界面默认英文，支持简体中文。

## Features

- **Storage overview.** Browse application caches, Pacman package caches, system logs, disk temporary files, and your home trash. System logs, temporary files, and trash are available for read-only inspection.
- **Application cache cleanup.** Select individual files or a folder's matching candidates. Built-in rules cover desktop thumbnails, Yay package archives and signatures, and HTTP cache entries from Firefox, Chromium, and Chrome.
- **Pacman cache cleanup.** Select packages by name and adjust how many recent versions to retain. The default is three per package, architecture, and configured cache directory. preen uses `paccache` to preview and apply the selected policy. [paccache manual](https://man.archlinux.org/man/paccache.8)
- **Editable rules.** Add or change TOML rules and restart the app to load them. The interface shows disk usage separately from the estimated space a cleanup can reclaim.

## Build and run

The source build is tested on Arch Linux. It requires a C++20 compiler and standard library with `std::format`, CMake, Ninja, pkg-config, ncursesw, and toml++.

On Arch Linux, install the build dependencies:

```sh
sudo pacman -S --needed base-devel cmake ninja ncurses tomlplusplus
```

Install `pacman-contrib` to enable Pacman cache cleanup. The system's `sudo` handles authentication when `paccache` needs elevated permissions. Launch preen itself as your normal user. [Arch package details](https://archlinux.org/packages/extra/x86_64/pacman-contrib/)

From the repository root:

```sh
cmake -S . -B build -G Ninja
cmake --build build
./build/preen
```

Open a specific directory in the TUI, print a read-only allocation report in bytes, or switch to Simplified Chinese:

```sh
./build/preen "$HOME/.cache"
./build/preen-scan "$HOME/.cache"
PREEN_LANG=zh-CN ./build/preen
```

## Using the TUI

| Key | Action |
| --- | --- |
| `Enter` | Open a category, directory, file details, or a package's candidate list |
| `Space` | Select a marked item or toggle a cleanup candidate |
| `c` | Open cleanup preview in the application or Pacman cache view |
| `[` / `]` | Lower or raise the retention count in Pacman cleanup |
| `d` | Review the selected cleanup |
| `y` | Apply the cleanup from the confirmation screen |
| `h` / `q` | Go back or quit, as shown in the footer |

Selecting a folder selects only files matched by a cleanup rule. For application caches, preen checks file identity again before deletion and reports removed, skipped, and failed items. Pacman candidates are checked again before execution; a changed preview requires another confirmation.

## Rules and development

- [Cleanup rules](rules/README.md) describes the TOML format. Set `PREEN_RULES_DIR` to use a different rule directory.
- [Translations](i18n/README.md) explains how to add a language or translate a rule label.
- [Architecture](ARCHITECTURE.md) describes the shared core and plans for the GUI, the authorization helper, and Arch packaging.

Run the test suite with:

```sh
ctest --test-dir build --output-on-failure
```

Install Python to enable the pseudo-terminal interaction tests. The tests use temporary fixtures and simulated authorization. CMake generates `build/compile_commands.json` for clangd.

## License

preen is licensed under the [MIT License](LICENSE).
