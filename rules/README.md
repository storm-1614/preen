# 声明式清理规则

终端版启动时加载本目录的 `.toml` 文件。更改或新增规则后重新启动即可，已有二进制无需重编译。开发构建默认读取项目中的 `rules/`。用 `PREEN_RULES_DIR=/path/to/rules` 可以指定完整的替代规则目录，其中应包含一条 Pacman 配置。

## 应用缓存

每个文件声明一条规则，例如：

```toml
version = 1
type = "files"
id = "example-cache"
label = "示例应用缓存"
root = "example"
directories = ['Profile [0-9]+/cache']
file_pattern = '[a-z0-9]+\.bin'
required_file = "marker"
companion_suffix = ".sig"
```

- `id` 在规则目录内唯一，`label` 是清理确认清单里的默认名称。可在文件末尾的 `[labels]` 表提供额外语言，例如 [Yay 规则](yay.toml) 中的 `zh`。
- `root` 是相对用户缓存根目录的字面路径。例如 `example` 对应 `$XDG_CACHE_HOME/example`，默认使用 `~/.cache/example`。
- `directories` 中每项从 `root` 开始，按斜杠拆成目录分量，每一分量做整串 ECMAScript 正则匹配。`"."` 表示直接匹配规则根目录中的文件。
- `file_pattern` 对候选文件名做整串匹配。正则通常使用 TOML 单引号字符串，以原样保留反斜杠。
- `required_file` 和 `companion_suffix` 是可选项。前者要求候选目录里存在指定的普通文件，后者允许同目录下已有匹配文件的附属文件，例如 `.sig`。
- 同一路径命中多个规则时只列一次，采用按文件名排序后最先匹配的规则标签。

绝对路径、越界路径、未知字段、无效表达式或重复规则 ID 会报告规则文件错误。执行时仍按用户确认的候选清单复查文件身份和权限。

## Pacman

`pacman.toml` 提供 `version = 1`、`type = "pacman"` 和默认 `keep` 值。终端页可以调整该次清理的保留数。系统工具路径、执行权限及候选重检由程序管理。
