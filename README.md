# preen

preen is a Linux disk cleaner for the terminal and desktop. See where your space goes, inspect individual files, and review what will be removed before you confirm.

**0.7.0-alpha** adds a Qt 6 desktop app alongside the FTXUI and ncurses terminal interfaces. All three share cleanup rules and settings. English is the default language, and Simplified Chinese is also available.

[Build and run](#build-and-run) · [Desktop guide](#using-the-qt-6-desktop-app) · [Terminal guide](#using-the-tui) · [Settings](#settings)

## Frontends

### FTXUI terminal

Run `preen` for the keyboard-driven storage overview. Press `Enter` to explore a category, `Space` to select items, and `F1` for shortcuts.

![FTXUI storage overview showing disk usage by category and keyboard shortcuts](img/overview.png)

### Qt 6 desktop

Run `preen-qt` to see available space on your home volume. Expand a category to see its locations, then choose **Manage** to review cleanup options.

![Qt 6 storage overview showing home volume usage and expandable storage categories](img/qt-overview.png)

| Command | Purpose |
| --- | --- |
| `preen [directory]` | Start the terminal interface, optionally in a directory. |
| `preen --ui=ncurses` | Use the original ncurses interface. |
| `preen-qt [directory]` | Start the desktop app or open a directory in Disk explorer. |
| `preen-scan <directory>` | Print a read-only disk usage report in bytes. |

## Features

- **Storage overview.** Browse application caches in `~/.cache`, `~/.local/share`, `~/.config`, and `~/.var/app`, specific-software data, Pacman and APT package caches, system caches under `/var/cache`, system logs, disk temporary files, your trash on every mounted volume, and a large-file finder. Temporary-file results are read-only; system cache cleanup is limited to a privileged whitelist.
- **Large-file discovery and trash.** Open **Large files** from the overview to find files above a size threshold under your home directory, ranked by allocated space, with path filters, file details, selection, and confirmed moves to the home trash. A SQLite index makes reopening the finder and changing the threshold or filter instant; the index is loaded into memory on first use and kept until preen exits, while SQLite remains the durable store. Press `r` in the terminal or choose **Refresh** on the desktop to update the index.
- **Application cache cleanup.** Select individual files, a folder's matching candidates, or a whole build directory. Built-in rules cover browser caches, package and build tool caches, model caches, desktop and graphics caches, and Yay/Paru build directories (keeping `PKGBUILD`). Cache rules are not limited to `~/.cache`: Chromium-family and Electron apps often keep regenerable caches under `~/.config`, and Flatpak apps under `~/.var/app`. Data and config roots are measured by rule-matched cache candidates only, never as whole directories.
- **Specific software cleanup.** Open **App data** on the desktop or **Specific software** in the terminal to clean local data for chat applications such as QQ and WeChat, plus regenerable caches for tools such as Codex. Chat history databases, chat images/video/voice/files, caches, and logs are listed separately with their measured sizes. In the terminal, select with `Space`, review with `d`, and confirm with `y`. Applications that declare processes (QQ, WeChat, Telegram, Discord, Slack) must be closed; preen refuses to delete their data while they are running. Codex's cache is rebuilt on demand and can be cleaned while Codex runs. Chat history and media cannot be recovered after deletion.
- **Pacman cache cleanup.** Select packages by name and adjust how many recent versions to retain. The default is three per package, architecture, and configured cache directory. preen uses `paccache` to preview and apply the selected policy. [paccache manual](https://man.archlinux.org/man/paccache.8)
- **APT cache cleanup.** Preview downloaded archives and clear the default APT download cache through `apt-get clean`. [apt-get manual](https://manpages.debian.org/trixie/apt/apt-get.8.en.html)
- **Installed software and disuse candidates.** Browse manually installed Pacman or APT packages, their size, and the latest access time found on usage-relevant files. Review candidates before authorizing removal of the selected packages.
- **System log cleanup.** Keep the last few days of the systemd journal and vacuum older archived entries through `journalctl`'s native retention policy. A second mode applies rule-matched, line-oriented logs under `/var/log` (Pacman, syslog, authentication, dpkg, fail2ban, Nginx/Apache, CUPS) and removes only the lines older than the chosen retention in place. [journalctl manual](https://www.freedesktop.org/software/systemd/man/latest/journalctl.html)
- **Trash.** Browse the home trash or a trash on any mounted volume, search by name or original path, restore selected items, and permanently delete items by selection or age. [recycle-bin.yazi](https://github.com/uhs-robert/recycle-bin.yazi)
- **Editable rules.** Add or change TOML rules and restart the app to load them. The interface shows disk usage separately from the estimated space a cleanup can reclaim.

## Build and run

CMake builds `preen-qt` when it finds Qt 6 Widgets and Concurrent. Install `qt6-base` and `qt6-svg` on Arch, or `qt6-base-dev` and `libqt6svg6` on Debian and Ubuntu. Use `-DPREEN_QT=OFF` to skip the desktop frontend. The desktop and terminal binaries share settings, cleanup rules and the version string.

The source build supports Arch Linux, Debian 13, and Ubuntu 24.04 LTS or later. It requires a C++20 compiler and standard library with `std::format`, CMake, Ninja, pkg-config, ncursesw, sqlite, and toml++. The default FTXUI build also needs network access at configure time unless an installed FTXUI 6.1 package is found; pass `-DPREEN_FTXUI=OFF` to build without fetching FTXUI.

On Arch Linux, install the build dependencies:

```sh
sudo pacman -S --needed base-devel cmake ninja ncurses sqlite tomlplusplus
```

Install `pacman-contrib` to enable Pacman cache cleanup. The system's `sudo` handles authentication when `paccache` needs elevated permissions. System log cleanup uses the `journalctl` and `sudo` tools from a standard Arch install, and also authenticates through `sudo`. Installed-software removal uses `sudo` and `pacman -R`; preen never runs those privileged commands itself. Launch preen as your normal user. [Arch package details](https://archlinux.org/packages/extra/x86_64/pacman-contrib/)

On Debian and Ubuntu, install the build dependencies and `sudo` for privileged cleanup:

```sh
sudo apt-get install build-essential cmake ninja-build pkg-config git \
  libncurses-dev libsqlite3-dev libtomlplusplus-dev sudo
```

Install `libpng-dev` and `libjpeg-dev` if you want image thumbnails. Launch preen as your normal user.

From the repository root:

```sh
cmake -S . -B build -G Ninja \
  -DCMAKE_INSTALL_PREFIX=/usr/local \
  -DPREEN_DATA_DIR=/usr/local/share/preen
cmake --build build
./build/preen
./build/preen-qt  # when Qt was detected

# Optional: install the binaries, privileged helpers, rules, and translations.
sudo cmake --install build
```

The build tree keeps reading the checked-out `rules/` and `i18n/` directories;
an installed binary falls back to `PREEN_DATA_DIR`. Packagers should use
`-DCMAKE_INSTALL_PREFIX=/usr -DPREEN_DATA_DIR=/usr/share/preen
-DPREEN_DEV_DATA=OFF`, as the `packaging/arch/PKGBUILD` does.

Open a specific directory in the TUI, print a read-only allocation report in bytes, print the version, or switch to Simplified Chinese:

```sh
./build/preen "$HOME/.cache"
./build/preen-scan "$HOME/.cache"
./build/preen -v
PREEN_LANG=zh-CN ./build/preen
```

`-v` and `--version` print `preen <version>` to stdout and exit without opening
the interface, reading the user configuration, or loading a translation. The
version and prerelease suffix are defined in `CMakeLists.txt`. Local builds also record the short
Git revision for the About page.

## Using the Qt 6 desktop app

Launch preen as your regular user from the application menu or the build directory.

```sh
./build/preen-qt
./build/preen-qt --theme=dark "$HOME/Downloads"
./build/preen-qt --version
```

### Review a cleanup

In **App caches**, expand a folder to inspect its contents. A partially checked box means only some descendants are selected. With a filter active, checking a folder affects only matching items. Earlier selections remain in the plan, even when hidden by the filter. Choose **Review cleanup** to check the full list before confirming.

![Qt app cache tree with one thumbnail folder selected and its parent partially checked](img/qt-tree.png)

Some rules clean a whole directory as a unit. Double-click it to inspect its contents in a read-only view. For operations that require authorization, preen opens a terminal for the system prompt. Supported terminals include Konsole, GNOME Terminal, Kitty, XTerm, Alacritty, Xfce Terminal, and the system `x-terminal-emulator`.

### Inspect and open files

In **Disk explorer**, double-click folders to expand or collapse them. Search covers the folders loaded so far. Select a file to preview an image or the first 64 KiB of UTF-8 text. Code previews include line numbers, syntax highlighting, and optional word wrap. The **Properties** tab shows the full path, size, modification time, owner, and permissions.

![Qt Disk explorer in dark mode with a JavaScript file open in the syntax-highlighted preview](img/qt-preview.png)

Double-click a file or choose **Open** to use the default application for its MIME type. Executables and desktop launchers require confirmation. Trash entries open a details dialog, and protected app data cannot be opened from the cleanup list.

| Shortcut | Action |
| --- | --- |
| `Ctrl+F` | Focus the search field on the current page |
| `F3` / `Shift+F3` | Move to the next or previous visible item |
| `Space` | Toggle a checkbox |
| `Ctrl+,` | Open settings |
| `F1` | Show keyboard shortcuts |

## Using the TUI

FTXUI is the default interface, with the same screens and cleanup behaviour as
the original ncurses UI plus vim-style motions and a colour-coded layout:

```sh
./build/preen                    # FTXUI (default)
./build/preen --ui=ncurses       # original ncurses interface
PREEN_TUI=ncurses ./build/preen  # original ncurses interface
./build/preen "$HOME/.cache"     # FTXUI, opening one directory
./build/preen --theme=light      # light terminal theme
PREEN_THEME=mono ./build/preen   # monochrome theme
```

CMake uses an installed FTXUI 6.1 package when available and otherwise fetches
FTXUI v6.1.9 from upstream at configure time. Configure with
`-DPREEN_FTXUI=OFF` to omit it; the ncurses interface then becomes the default.
Four theme choices are available: `auto`, `dark` (default), `light`, and
`mono`. Choose one with `--theme=auto|dark|light|mono` or `PREEN_THEME`, press
`F2` to cycle, or press `T` / `F3` to open the theme picker. `auto` follows the
terminal background reported by `COLORFGBG` and falls back to dark. In the dark theme the blue title bar and yellow `FTXUI · theme` badge
distinguish the interface; selected rows use a bright blue background, sizes
are cyan, folders are yellow, status or result rows use green, yellow, and red,
and the bottom key hints are bright white. Directory browsing, cache cleanup, Pacman, and installed-package
lists use a vim-style `/` filter bar at the bottom of the screen; `Esc` cancels
the current filter. Directory, cache, and Pacman lists also support `n` / `N`
match jumps and `s` sorting. Directory browsing, large-file results, and the
application-cache preview show a **Details** side pane on terminals at least
104 columns wide, with the selected item's path, type, allocated size,
modification time, permissions, owner, symlink target, and matching cleanup
rule. The pane also previews the selection: the first lines of a text file, or
a PNG/JPEG thumbnail drawn with half-block characters (two vertical pixels per
cell, luminance shading in the `mono` theme). Image decoding is optional at
build time: configure with `-DPREEN_PREVIEW=OFF` to skip libpng/libjpeg and
keep text previews. On narrower terminals the same information collapses to
one line above the key hints. Press `?` or `F1` for the localized key help;
inside a text prompt use `F1`.

| Key | Action |
| --- | --- |
| `j` / `k` | Move down or up |
| `gg` / `G` | Jump to the first or last item |
| `Ctrl-d` / `Ctrl-u` | Move half a page |
| `Ctrl-f` / `Ctrl-b` | Move a full page |
| `5j`, `3k` | Repeat a motion with a count |
| `Enter` / `l` | Open a category, directory, file details, or a package's candidate list |
| `Space` | Select a marked item or toggle a cleanup candidate |
| `a` | Select all or clear the current list |
| `/` | Filter the current list by name; empty input clears the filter |
| `n` / `N` | Jump to the next / previous match |
| `s` | Toggle sorting by size or name |
| `c` | Open cleanup preview in the application cache, package cache, or system logs view |
| `[` / `]` | Lower or raise the retention count in Pacman or log cleanup, the large-file threshold, or the unused-package period |
| `d` | Review the selected cleanup |
| `y` | Apply the cleanup from the confirmation screen |
| `h` / `q` | Go back or quit, as shown in the footer |
| `?` / `F1` | Open the localized key help |
| `A` | Open the About page: version, build details, project link, and a star prompt |
| `F2` | Cycle the dark, light, and mono themes |
| `T` / `F3` | Open the theme picker; `s` saves the choice |

The original ncurses key bindings remain available with `--ui=ncurses` or
`PREEN_TUI=ncurses`.

| Key | Action |
| --- | --- |
| `Enter` | Open a category, directory, file details, or a package's candidate list |
| `Space` | Select a marked item or toggle a cleanup candidate |
| `a` | Open the About page from the storage overview |
| `c` | Open cleanup preview in the application cache, package cache, or system logs view |
| `[` / `]` | Lower or raise the retention count in Pacman or log cleanup, the large-file threshold, or the unused-package period |
| `d` | Review the selected cleanup |
| `y` | Apply the cleanup from the confirmation screen |
| `h` / `q` | Go back or quit, as shown in the footer |

The About page is available from any FTXUI screen with `A` and from the ncurses
storage overview with `a`. It shows the version and Git revision, the MIT
license, the active configuration and rules paths, and the project address. The
yellow star banner links
[github.com/storm-1614/preen](https://github.com/storm-1614/preen) — if preen
saves you some disk space, a star helps other people find it.

Selecting a folder selects only files matched by a cleanup rule. For application caches, preen checks file identity again before deletion and reports removed, skipped, and failed items. System cache cleanup is limited to the [allowlisted directories](#system-caches). Pacman uses `paccache` for package archives. Package cache previews are checked again before execution. A changed preview requires another confirmation.

### Specific software

Select **Specific software** in the storage overview to list local data for supported chat applications. The built-in rules cover QQ and WeChat, including native Linux and common Flatpak locations. Each application is split into chat history databases, chat media (images, video, voice, and received files), cache, and logs, so a small cache cleanup does not require deleting messages. The rules also cover Codex's regenerable `~/.codex/cache`; release payloads under `~/.codex/packages`, session databases, and `~/.codex/.tmp` are not included. Rows show the measured size and location; `Space` selects, `a` selects all, `d` opens the confirmation page, and `y` deletes. `r` rescans.

Press `l` or `Enter` on a row to open its **files by time** view. Files are ordered newest first and labelled with four age buckets: within 7 days, 7–30 days, 1–6 months, and older than 6 months. `[` / `]` filters by bucket, `s` cycles the sort order, and `/` filters by path. Text files show their first lines and PNG/JPEG files show a thumbnail in the details pane. Selected files are moved to the FreeDesktop Trash, not permanently deleted; empty the Trash to reclaim the space. Database, WAL, and session files are protected and cannot be selected individually because a partial delete can corrupt the application.

QQ and WeChat message databases are encrypted. preen lists their files with modification times and age buckets but cannot read message text or delete individual messages. Use the chat-history row's directory-level cleanup to remove the whole local message store, or export chat records from the application and place the plaintext export in an app data directory to preview it. Application configuration, login state, and session partitions are not included in the built-in rules.

For applications whose rules declare processes, preen checks the process before confirming and again before deleting; if QQ or WeChat is running, nothing is removed. Codex's cache rule declares no process and stays available while Codex runs. Chat history and chat media are permanently deleted at the row level and cannot be recovered. New applications or changed data paths can be added in `rules/apps/*.toml`; see the [application data rule format](rules/README.md#%E7%89%B9%E5%AE%9A%E8%BD%AF%E4%BB%B6%E6%95%B0%E6%8D%AE).

### Large files

Select **Large files** in the storage overview, alongside the cache, log, temporary-file, and trash entries, to scan your home directory. Results are regular files at or above the selected threshold, ranked by allocated space; symbolic links are not followed and other mounted filesystems are skipped.

The first scan stores files at or above 16 MiB in `$XDG_CACHE_HOME/preen/large-files.sqlite3` (default `~/.cache/preen/large-files.sqlite3`). Reopening the screen, changing the threshold, or applying a filter queries this index instead of rescanning the filesystem; press `r` to refresh it. The index records file identity for the safety checks used when moving files to the trash. Within one preen process the full index is loaded into memory once on first use and reused until exit; the SQLite file remains for the next run. Refreshing still walks and stats the filesystem, but only changed rows are written to SQLite and only changed entries are applied to the in-memory index. Use `[` / `]` to lower or raise the threshold (16 MiB to 4 GiB), `/` to filter by a path glob or substring, `Enter` for file details, `e` for read errors, and `r` to refresh the index. Press `Space` to select files, `a` to select all or clear, and `d` to review; press `y` on the confirmation screen to move the selected files into the home trash. Before moving, preen rechecks each file's identity and refuses symbolic links, directories, changed files, paths outside the scanned root, and files already inside the trash. Moving a file into the trash does not free disk space until the trash is emptied from the Home trash screen. The default threshold is 64 MiB and the screen keeps the largest 200 matches.

### APT package cache

Open **APT package cache** in the storage overview, then press `c` to review its contents and `y` to authorize cleanup. The action clears `/var/cache/apt/archives` and its `partial` directory through `apt-get clean`. If APT restricts access to `partial`, the estimate only includes visible entries. This action uses the default archive location and clears it as a whole.

### Installed software

Select **Installed software** in the storage overview to open the installed-software screen. On Arch, preen reads the local Pacman database and uses `pacman -Qeq`. On APT systems, it reads dpkg metadata and file lists and uses `apt-mark showmanual` to select manually installed packages. Dependencies are not offered for removal. Each row shows the package's installed size and the most recent access time found on its executables, shared libraries, configuration files, or a small data package's files. `[` / `]` switches the disuse period between 90, 180, 365, and 730 days, and `/` filters by package name. Large icon, documentation, and header trees are not fully scanned; if preen cannot establish usage evidence, it reports the package as unknown rather than unused.

A package is selectable only when it is explicitly installed, not required by another installed package, not one of the protected system packages, not currently running, and has access-time evidence older than the selected period. Packages that are running or lack usable access-time evidence are shown but cannot be selected. Keyrings, mirrorlists, kernel firmware, and boot-critical packages are protected even if their access times are old. This matters on filesystems mounted with `noatime`: preen never guesses that silence means disuse. Access times are evidence, not an audit trail; backup, indexing, or antivirus tools that read a package's files can also update them. Running-process detection reads `/proc` and is best-effort because another user's process may not expose its executable; close the software and review the confirmation list before removing it.

Press `d` to review the exact package list, then `y` to authenticate with `sudo`. Removal uses the fixed command `sudo -- /usr/bin/pacman -R --noconfirm -- <packages>`. It removes only the selected packages, does not recursively remove dependencies or orphans, and leaves Pacman's normal backup handling in place; modified configuration files are saved as `.pacsave`. preen re-reads the package database and access times first; if a package was reinstalled, became required by another package, or shows newer usage evidence, the plan is rejected and the refreshed list must be reviewed again. The report counts packages verified as no longer installed after the command exits.

On APT systems, preen conservatively protects possible providers of installed packages' dependencies, as well as essential, protected, held, and system-critical packages. After rechecking the selected packages, it runs `dpkg --no-act --remove` to validate the transaction, then runs `sudo -- /usr/bin/dpkg --remove -- <packages>`. dpkg retains package configuration files. [dpkg manual](https://manpages.debian.org/trixie/dpkg/dpkg.1.en.html)

### System logs

Open **System logs** from the storage overview and press `c` to choose a cleanup mode:

- **systemd journal** previews and vacuums archived journal files through `journalctl`. Use `[` / `]` to choose how many days of journal entries to keep, and `j` / `k` to scroll the list of archived journal files that match the policy. Each row shows the file's modification time and size; the confirmation screen repeats the file count and total size. Press `d` to review and `y` to confirm; `sudo` asks for authentication in the terminal. The report shows journal usage before and after the vacuum.
- **Log files (rule-based)** lists files under `/var/log` matched by the `log_files` rules. It parses each line's timestamp and removes only the prefix older than the chosen retention. The file's inode, owner, mode, and leading non-timestamp header are preserved; compressed rotations and journald files are skipped. Select the mode with `j` / `k`, open it with `Enter`, change the retention with `[` / `]`, then press `d` and `y`. Files writable by your user are truncated directly; protected files use `sudo` and `preen-log-helper`.

The journal estimate counts archived `*.journal` files older than the cutoff. The rule-based estimate counts the old prefixes it can parse, and execution rechecks every file before truncating. Files outside the matched rules are left untouched. Press `h` or `q` to return.

### System caches

Open **System caches** from the storage overview to clean the regenerable caches under `/var/cache` that are safe to rebuild: `fontconfig`, manual pages (`man`), the dynamic linker cache (`ldconfig`), and the software catalog (`swcatalog`). The screen shows each directory's allocated size and any read issues. Select entries with `Space`, review with `d`, and confirm with `y`; `sudo` asks for authentication in the terminal.

The privileged helper is `preen-system-cache-helper`, installed under `${CMAKE_INSTALL_LIBDIR}/preen/` (normally `/usr/lib/preen/`). It accepts only `--clean <fontconfig|man|ldconfig|swcatalog>` and resolves the path from a compiled-in whitelist. It rejects symlinks, directories not owned by root, and paths on another filesystem, removes the directory's contents without following symlinks, and keeps the directory itself. Pacman's package cache is not part of this list; `paccache` owns its retention policy. Stateful directories such as `libvirt`, `lxc`, `samba`, and `private` are deliberately excluded.

### Trash

Open **Trash** from the storage overview. preen looks for the XDG home trash and for per-volume trashes at `<mount>/.Trash/<uid>` or `<mount>/.Trash-<uid>`. When more than one trash exists, a **Trash locations** page lists the home trash and each mounted volume first; choose one to open its manager, and the manager header shows the selected path. With a single trash, the manager opens directly.

Press `/` to search by name or original path, `Enter` for item details, and `Space` to toggle an item. Press `r` to restore the selection to its original location without replacing an existing file, or `d` to review the selection for permanent deletion. Press `E` to review all paired items for permanent deletion. For each action, press `y` only after reviewing the confirmation screen.

Press `D` and enter the minimum number of days since deletion. For example, entering 30 includes items deleted at least 30 full days ago. Each day is 24 hours, based on the deletion time recorded in `.trashinfo`. Items with an unknown deletion time are excluded from this filter. The `e` key lists items with scan issues, including missing trash files or metadata. [FreeDesktop Trash specification](https://specifications.freedesktop.org/trash/latest/)

## Settings

preen reads `${PREEN_CONFIG}`, or
`${XDG_CONFIG_HOME:-$HOME/.config}/preen/config.toml` when that override is not
set. Command-line options override environment variables, which override the
config file:

```toml
theme = "auto"          # auto, dark, light, or mono
language = "en"         # optional; PREEN_LANG overrides it
frontend = "ftxui"      # optional; ftxui or ncurses
rules = ["desktop-thumbnails", "yay-build-dirs"]  # optional; empty enables all rules
```

The `frontend` setting chooses the terminal frontend. Launch `preen-qt` directly for the desktop UI. The terminal theme picker writes the selected theme back to this file when you press
`s`. Language, frontend, and enabled rule IDs can be edited here; restart preen
after changing them.

## Rules and development

- [Cleanup rules](rules/README.md) describes the TOML format. Set `PREEN_RULES_DIR` to use a different rule directory.
- [Translations](i18n/README.md) explains how to add a language or translate a rule label.
- [Architecture](ARCHITECTURE.md) describes the shared core, the Qt frontend, and how interactive commands reach a terminal.

Run the test suite with:

```sh
ctest --test-dir build --output-on-failure
```

With Qt enabled, `ctest --test-dir build -R qt_frontend --output-on-failure` runs the desktop smoke test offscreen. It uses a temporary home and intercepts file-open requests. Install Python to enable the pseudo-terminal interaction tests. The tests use temporary fixtures and simulated authorization. CMake generates `build/compile_commands.json` for clangd.

## TODO

- [x] Report installed software disk usage and show candidates for disuse when usage evidence is available.
- [x] Add large-file discovery with size-ranked results and path filters.
- [x] Add a Qt 6 desktop frontend with a storage overview, tree selection, file previews and MIME-based opening.
- [ ] Add an interactive radial disk usage view.
- [x] Broaden application and development cache coverage.
- [x] Add a journald retention policy for system logs.
- [x] Add rule-based in-place truncation of old lines in `/var/log` files.
- [ ] Add cleanup policies for temporary files.
- [ ] Support cross-device restore and restore to an alternative destination.
- [ ] Add recovery for interrupted permanent deletion and repair tools for unpaired trash entries.
- [ ] Move scan and cleanup into cancellable shared application jobs for the TUI and GUI.
- [x] Add `/` filtering, `n` / `N` match jumps, and `s` sorting to the directory, application cache, and Pacman lists.
- [x] Persist theme, language, default frontend, and enabled rules in XDG config; add a theme picker and an `auto` theme.
- [x] Add a side detail pane with path, size, mtime, type, and matching rule metadata.
- [ ] Extend terminal previews with more formats, image protocols and text scrolling.
- [ ] Add per-item confirmation exclusions, report export, free-space delta, and typed confirmation for large deletions.
- [ ] Add ASCII icon and no-color modes, long-path elision or horizontal scrolling, and a compact small-terminal layout.
- [ ] Add terminal mouse support for click selection, wheel scrolling, double-click open, and confirmation actions.
- [ ] Add range selection, cross-directory selection persistence, a command palette, and configurable keymaps.
- [ ] Add context-sensitive help and search within the help page.
- [ ] Add Pacman version and architecture columns plus a selected-package summary.
- [ ] Add trash per-volume filtering and sorting, and restore conflict handling.
- [ ] Add journal file-level selection and date range selection.
- [ ] Group large files by directory in the TUI and add exclusion and open-containing-directory actions.
- [ ] Add ANSI/screen snapshot tests across themes, narrow terminals, long paths, and CJK widths.
- [ ] Cache entry type metadata to avoid per-frame `stat` calls and reduce list rendering cost.
- [ ] Add a restricted authorization helper for system cleanup and package preen for Arch Linux.

## License

preen is licensed under the [MIT License](LICENSE).
