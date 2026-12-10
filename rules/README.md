# 声明式清理规则

终端版启动时加载本目录的 `.toml` 文件。更改或新增规则后重新启动即可，已有二进制无需重编译。开发构建默认读取项目中的 `rules/`。用 `PREEN_RULES_DIR=/path/to/rules` 可以指定完整的替代规则目录，其中应包含一条 Pacman 配置。

## 应用缓存

每条规则声明一个 TOML 文件，`type` 决定候选是单个文件还是整个目录。文件规则示例：

```toml
version = 1
type = "files"
id = "example-cache"
label = "示例应用缓存"
base = "cache"
root = "example"
directories = ['Profile [0-9]+/cache']
file_pattern = '[a-z0-9]+\.bin'
required_file = "marker"
companion_suffix = ".sig"
```

- `id` 在规则目录内唯一，`label` 是清理确认清单里的默认名称。可在文件末尾的 `[labels]` 表提供额外语言，例如 [Yay 规则](yay.toml) 中的 `zh`。
- `base` 选择规则的根目录，默认 `cache`。可选值见下表。`root` 是相对该根目录的字面路径；`root = "."` 表示根目录本身。例如 `base = "cache"`、`root = "example"` 对应 `$XDG_CACHE_HOME/example`，默认使用 `~/.cache/example`。
- `directories` 中每项从 `root` 开始，按斜杠拆成目录分量，每一分量做整串 ECMAScript 正则匹配。`"."` 表示规则根目录本身；文件规则在此查找文件，目录规则在此捕获目录。
- `file_pattern` 对候选文件名做整串匹配。正则通常使用 TOML 单引号字符串，以原样保留反斜杠。
- `required_file` 和 `companion_suffix` 是可选项。前者要求候选目录里存在指定的普通文件，后者允许同目录下已有匹配文件的附属文件，例如 `.sig`。
- 同一路径命中多个文件规则时只列一次，采用按文件名排序后最先匹配的规则标签。目录规则先于文件规则应用。

### 缓存根

| `base` | 根目录 | 典型内容 |
| --- | --- | --- |
| `cache`（默认） | `$XDG_CACHE_HOME`，默认 `~/.cache` | 工具下载、编译和网页缓存 |
| `data` | `$XDG_DATA_HOME`，默认 `~/.local/share` | 应用数据目录内的缓存子目录，例如 Steam `appcache`、WPS 缓存 |
| `config` | `$XDG_CONFIG_HOME`，默认 `~/.config` | Chromium 系、Electron、VS Code 等放在配置目录里的 `Cache`、`Code Cache`、`GPUCache` |
| `state` | `$XDG_STATE_HOME`，默认 `~/.local/state` | 目前没有内置规则，保留给以后使用 |
| `flatpak` | `~/.var/app` | Flatpak 应用各自的 `cache` 目录 |

`data`、`config`、`flatpak` 根目录还包含文档、配置、包存储等不能当作缓存删除的内容，因此规则必须精确到可重建的缓存子目录；总览也只统计规则命中的候选，不会把整个目录算成缓存。`~/.local/share/uv`、`~/.local/share/pnpm/store` 这类位置是已安装工具和包存储，删除会破坏现有环境，因此不作为缓存规则。`/var/cache` 由系统所有，不走用户规则；总览中的系统缓存页通过固定白名单和特权助手 `preen-system-cache-helper` 清理 `fontconfig`、`man`、`ldconfig`、`swcatalog`，Pacman 缓存仍由 `paccache` 处理，`libvirt`、`lxc`、`samba` 等状态目录不在此列。

绝对路径、越界路径、未知字段、无效表达式或重复规则 ID 会报告规则文件错误。执行时仍按用户确认的候选清单复查文件身份和权限。

## 目录清理

目录规则把匹配到的目录本身作为一条候选，适合构建缓存这类“整个目录都可以重建”的位置。勾选一条候选会递归清理目录内容，只保留 `keep` 中列出的顶层名称。

```toml
version = 1
type = "directories"
id = "yay-build-dirs"
label = "Yay build directories (keep PKGBUILD)"
root = "yay"
directories = ['.+']
required_file = "PKGBUILD"
keep = ["PKGBUILD"]

[labels]
zh = "Yay 构建目录（保留 PKGBUILD）"
```

- `directories` 完全匹配的目录成为候选，例如 `yay/example`；不会把目录里的文件逐条列出。`"."` 表示规则根目录本身。
- `required_file` 与文件规则相同：候选目录内必须存在该普通文件才会列出。
- `keep` 可选，列出候选目录顶层要保留的文件或目录名。名称不能包含斜杠，也不能重复。省略或留空时，清理会连同候选目录本身一起删除。
- 预计释放量按递归分配空间计算，排除 `keep` 项；同一硬链接只计一次。
- 预览会记录目录树快照。执行前重新测量；目录身份、条目或元数据变化时跳过。递归删除不跟随符号链接，也不跨设备。
- 同一目录同时命中目录规则和文件规则时，目录规则优先，内部文件不会重复列为候选。

## 日志文件清理

`type = "log_files"` 的规则把行式日志文件作为候选。预览只读取文件，按行解析时间戳，找出“早于保留天数”的前缀；执行时重新解析并原地截断这个前缀。文件 inode、所有者、权限和开头没有时间戳的说明行都会保留。压缩的轮转文件（`.gz`、`.xz`、`.zst`、`.bz2`、`.zip`）和 journald 的 `.journal` 文件会被跳过。

```toml
version = 1
type = "log_files"
id = "log-pacman"
label = "Pacman log"
root = "/var/log"
files = ['pacman\.log', 'pacman\.log\.[0-9]+']
timestamp = '^\[([^\]]+)\]'
timestamp_format = "%Y-%m-%dT%H:%M:%S%z"

[labels]
zh = "Pacman 日志"
```

- `root` 必须是绝对且规范化的目录；内置规则固定使用 `/var/log`。特权助手只接受 `/var/log` 或其子目录。
- `files` 是相对 `root` 的 ECMAScript 正则数组，对相对路径做整串匹配；可以包含 `/` 以匹配子目录。目录 `journal` 和 `private` 不会被递归扫描。
- `timestamp` 在每一行内搜索，必须恰好包含一个捕获组；捕获到的文本交给 `timestamp_format` 解析。时间戳可以出现在行首，也可以出现在行内，例如 Nginx 的 `[...]`。
- `timestamp_format` 使用 `strptime` 指令，只接受 `%Y %y %m %d %e %H %M %S %a %b %B %z %F %T %R %%`。格式没有年份时，按当前年份解释；如果结果落在未来一天以上，就回退一年，以处理 12 月到 1 月的轮转。
- 没有时间戳的行视为上一条日志的续行。删除只在整行边界进行，因此不会留下半行。若文件里先出现新时间戳、后出现旧时间戳（顺序异常），预览不会删除任何内容。
- 预计释放量是旧前缀的字节数。执行前会再次解析；若文件已被轮转、变短或出现异常顺序，就跳过该文件并报告。写入在持有排他锁时原地进行，并尽量保留解析期间新追加的尾部。
- 当前用户可写的文件直接由进程截断；其他文件通过 `sudo` 调用窄范围的 `preen-log-helper`，助手会重新加载规则、确认路径位于 `/var/log` 下、拒绝符号链接和多硬链接文件，再执行截断。

## 内置规则覆盖

`rules/` 现在覆盖以下常见用户缓存。规则只匹配各软件公开的缓存目录，不匹配配置、历史、Cookie、会话、密钥或用户文档。规则可以分布在 `~/.cache`、`~/.local/share`、`~/.config` 和 `~/.var/app`；像 `~/.npm`、`~/.gradle` 这类非 XDG 缓存目录仍不在范围内，因为删除整个工具目录可能连同配置和已安装内容一起丢失。

| 类别 | 覆盖内容 |
| --- | --- |
| 浏览器 | Firefox 与 Thunderbird 的 `cache2`、`startupCache`、`shader-cache`、缩略图；Chromium、Chrome、Brave、Vivaldi、Edge、Opera 和 Chromium headless 的 `Cache_Data`、`Code Cache`、`GPUCache`、`ShaderCache`、`GrShaderCache`、`DawnCache`、`Media Cache`、`Service Worker/CacheStorage`，包括放在 `~/.config` 配置目录内的同类缓存。 |
| 包与构建工具 | pip、uv、pnpm、Yarn、Electron、electron-builder、node-gyp、Go build、ccache、sccache、clangd 索引、VS Code C++ IntelliSense、pre-commit、Ruff、mypy、Deno、Composer、vcpkg。 |
| 开发、测试与模型 | Playwright 浏览器、Selenium 驱动、Hugging Face `hub`、PyTorch、Whisper、Phpactor 索引。 |
| 桌面与图形 | Fontconfig、GStreamer 注册表、Mesa 着色器缓存、Blender 着色器与资产索引、Kdenlive 代理与缩略图、GIMP、VLC 封面、mpv 编译着色器。 |
| 应用与运行时 | Flatpak 仓库摘要与各应用 `cache`、Wine Mono/Gecko 安装包、Neovim `luac`、Spotify 浏览器缓存和音频缓存、Telegram 音频缓存、DaVinci Resolve 缓存、WPS Office 缓存、Clash Verge/CC Switch 网页缓存。 |
| AUR 助手 | Yay 和 Paru 的构建目录；保留 `PKGBUILD`，删除源码、工作树和安装包。 |
| 日志文件 | `/var/log` 下的 Pacman、syslog/messages、认证、dpkg、fail2ban、Nginx/Apache 访问/错误和 CUPS 日志；按 `[` / `]` 选择的保留天数原地截断旧行。 |

使用注意：

- 工具缓存应在对应程序空闲时清理。`uv`、`pip`、`go`、`ccache` 等工具在运行中可能正在写入缓存；先结束相关命令或构建。
- 目录规则会直接删除缓存目录，相关软件会在下次启动时重建。部分工具也提供原生命令（例如 `pip cache purge`、`uv cache clean`、`go clean -cache`），效果与删除对应目录相同。
- 模型与下载缓存（Hugging Face、PyTorch、Whisper、Playwright、Electron 等）删除后需要重新下载。
- `spotify-data` 规则会删除 Spotify 音频缓存，包括离线下载内容；离线歌曲需要重新下载。
- Hugging Face 规则只清理 `hub`，不会删除 `~/.cache/huggingface/token` 中的登录凭据。

参考：[XDG Base Directory](https://specifications.freedesktop.org/basedir-spec/latest/)、[pip caching](https://pip.pypa.io/en/stable/topics/caching/)、[uv caching](https://docs.astral.sh/uv/concepts/cache/)、[Chromium user data directory](https://chromium.googlesource.com/chromium/src/+/main/docs/user_data_dir.md)。

## Pacman

`pacman.toml` 提供 `version = 1`、`type = "pacman"` 和默认 `keep` 值。终端页可以调整该次清理的保留数。系统工具路径、执行权限及候选重检由程序管理。
