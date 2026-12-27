# ggaze — GTK Gaze

A small, fast, native image viewer for Fedora Linux, written in C with GTK4.
Its job: **quickly preview a folder of pictures downloaded from a camera,
cull the rejects, move on.** Think `feh` / `nsxiv` / `qiv`, but GNOME-native
and KISS — no library, no database, no sidecars. The layout nods to gthumb
(header bar, thumbnail grid, full-window viewer) without the weight.

![ggaze thumbnail grid: a folder of fifteen landscape images in four columns under a dark header bar](docs/screenshots/grid.png)

![ggaze large view: a dusk mountain landscape with the info card (dimensions, format, size, camera, RGB histogram) in the top-left corner](docs/screenshots/large-view.png)

*The thumbnail grid, and the large view with the info overlay (`i`). The
pictures are procedurally generated; `docs/screenshots/make-screenshots.sh`
re-renders them and re-takes both shots under Xvfb.*

> **Status:** usable for its core job (browse, cull, move, open externally,
> run scripts, quick GEGL enhance, crop / straighten / rotate 90°). Animated
> GIF/WebP play in the large view; thumbnails and everything else use the
> first frame.

## Quick start

```
ggaze ~/Downloads/Camera/
ggaze ~/Downloads/Camera/IMG_0001.jpg
```

`ggaze FILE` opens that image in the large view, with its folder to flip
through. `ggaze FOLDER` opens the folder as a thumbnail grid; `Enter` drops
into the large view. `ggaze FILE...` (several files, or a multi-file drop
onto the window) opens the first file's folder in the grid with that file
selected — the first entry decides the folder, the rest only ask for the
grid.

For a first pass through a shoot, use `h/j/k/l` to move around the grid,
`g` and `G` to jump to the beginning and end, and `/` to filter by filename.
Open a photo with `Enter`. Press `a` to edit, `j/k` to select a preset,
`Enter` to toggle it, and `h/l` to adjust its strength where available.
Hold `Space` to compare with the original. Press `s` to save a full-size
edited copy. Left and Right still browse photos with the panel open.

**Find a shortcut** with `?` or `F1`. Type a few letters, such as `prvimg`
for Previous image, or `crp mv rect` for moving a crop rectangle. **Find an
action** with `F10`. Type to narrow the menu, press `Ctrl+n` or `↓` to focus
a result and `Enter` to run it. `Esc` closes the menu or help.

| Key | Action |
|-----|--------|
| `h` / `l`, `←` / `→` | previous / next image |
| `Enter` / `Esc` | grid → large view / one step back (`Esc` stops at the starting folder, `Backspace` keeps marks) |
| `q` | quit (or close the window) |
| `z` | toggle the 4× loupe. Click or drag to inspect a detail, or move with `Alt+h/j/k/l` |
| `Space` | hold to see the original at the same zoom and pan, release to see your edit |
| `Alt+s`, `Alt+d`, `Alt+c` | save, discard or cancel in the unsaved edits dialog |
| `v`, `Shift+v`, `Ctrl+a` | mark, range-mark, mark all |
| `d` / `Delete` | trash the marked images (else the current one) to `.Trash`; `u` undoes it |
| `Shift+d` | delete permanently (asks first, unless it is just the image on screen) |
| `m` | move the marked images → destination popup (`1`, `2`, …); `u` undoes it |
| `i` | info card: EXIF, colour space, histogram |
| `+` / `-`, `0` | zoom in / out (thumbnail size in the grid), fit ↔ 100% |
| `a` | the edit panel (with GEGL): presets, crop (`c`), straighten (`r`), rotate (`[` `]`); `s` saves an edited copy, the original is never modified |
| `f`, `Shift+s` | fullscreen, slideshow |
| `?` | **the full, always-current key table** |

On a touchscreen: pinch to zoom, swipe left / right for the next / previous
image, tap with two fingers for the info card. With a mouse: double-click
toggles fit ↔ 100%, middle-click toggles fullscreen.

The whole key table with every detail, and the mouse / touch gestures:
`docs/ui-and-interactions.md` (and `man ggaze`, whose key section is
generated from the program's own table).

## Install

On Fedora, the script does everything — build dependencies (via `dnf`),
build, and install into `~/.local`, including `org.buetow.ggaze.desktop`
and the app icon, so ggaze shows up in the GNOME Activities overview:

```sh
./packaging/install-fedora.sh
```

Override with `PREFIX=/usr/local` (needs write access) or skip the packages
with `SKIP_DEPS=1`.

By hand: install the build dependencies (see below), then from the
checkout:

```sh
make install                      # release build into ~/.local (no root)
sudo make install PREFIX=/usr/local   # or system-wide
make update                       # git pull, rebuild, reinstall
make uninstall                    # remove what the last install put in place
```

`make` alone just builds (`build-release/`), `make test` runs the unit tests.
Optional backends (GEGL, JPEG XL, AVIF, HEIF, libjpeg) are used when their
`-devel` packages are installed; override with e.g.
`make install MESON_OPTS="-Dgegl=disabled"`. With the `~/.local` prefix,
make sure `~/.local/bin` is on your `PATH`; the desktop entry, icon, man page
and GSettings schema land under `~/.local/share`.

## Build

```sh
meson setup build
ninja -C build
meson test -C build          # all tests
meson test -C build --suite unit
meson test -C build --suite integration
```

A minimal build (GdkPixbuf-only, no GEGL, no libjpeg) is valid and fast,
and is what the minimal CI lane builds:

```sh
meson setup build -Dgegl=disabled -Djxl=disabled -Davif=disabled -Dheif=disabled -Djpeg=disabled
```

Enable optional backends with the matching feature option (`auto` by default):

```sh
meson setup build -Dgegl=enabled
```

Coverage (every plain-C module ≥80% of its lines, gated in CI; needs
`gcovr` and the full feature set — details in `AGENTS.md`):

```sh
meson setup -Db_coverage=true build-cov
ninja -C build-cov
meson test -C build-cov
build-aux/coverage-gate.sh build-cov
```

## Dependencies (Fedora)

This is the one list; the other documents and the packaging refer to it.

```
# build tools
meson ninja-build gcc pkgconf-pkg-config desktop-file-utils
# required
gtk4-devel glib2-devel libadwaita-devel gdk-pixbuf2-devel libexif-devel
# optional (each a meson feature, `auto`: used when installed)
libjpeg-turbo-devel                      # jpeg: fast JPEG decode, JPEG export
libjxl-devel   libavif-devel   libheif-devel
gegl04-devel babl-devel lcms2-devel      # gegl: the edit panel (lcms2 comes
                                         # with babl-devel; named for clarity)
# checks (CI): clang-tools-extra (clang-format) xorg-x11-server-Xvfb
```

`gegl04-devel` is the GEGL 0.4 package on Fedora (there is no `gegl-devel`
on Fedora 40).

## Documentation

The full design lives in `docs/`:

- [`docs/PLAN.md`](docs/PLAN.md) — living tracker + decisions log
- [`docs/IMPLEMENTATION.md`](docs/IMPLEMENTATION.md) — execution plan (this repo's roadmap in practice)
- [`docs/goals-and-scope.md`](docs/goals-and-scope.md) — what ggaze is and is not
- [`docs/architecture.md`](docs/architecture.md) — modules + data flow
- [`docs/ui-and-interactions.md`](docs/ui-and-interactions.md) — views, keybindings, gestures
- [`docs/tech-stack.md`](docs/tech-stack.md) — libraries, decode backends, settings keys
- [`docs/coding-conventions.md`](docs/coding-conventions.md) — C style
- [`docs/gegl.md`](docs/gegl.md) — optional GEGL enhance plan
- [`docs/open-questions.md`](docs/open-questions.md) — undecided items

Contributing and agent workflow: see `AGENTS.md`.

## License

GPL-3.0-or-later. See [`LICENSE`](LICENSE).

