# Arch Linux packaging

> 当前配方固定在 `v0.5.0`。如需 `0.7.0-alpha` 的 Qt 桌面版，请按[项目构建说明](../../README.md#build-and-run)从当前源码构建。

Build and install the package from this directory:

```sh
makepkg -si
```

The PKGBUILD downloads the `v0.5.0` source archive and FTXUI 6.1.9, then
statically links FTXUI. Runtime dependencies are resolved by pacman from the
official repositories: `glibc`, `libgcc`, `libstdc++`, `ncurses`, `sqlite`,
`tomlplusplus`, `libpng`, and `libjpeg-turbo`. `pacman-contrib` and `sudo` are
optional dependencies for the corresponding cleanup screens.

`PREEN_DEV_DATA=OFF` keeps the packaged binaries independent of the build
directory; runtime rules and translations are installed under
`/usr/share/preen`.
