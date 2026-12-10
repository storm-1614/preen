# Arch Linux packaging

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
