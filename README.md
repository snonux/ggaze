# ggaze — GTK Gaze

A small, fast, native image viewer for Fedora Linux, written in C with GTK4.
Its job: **quickly preview a folder of pictures downloaded from a camera,
cull the rejects, move on.** Think `feh` / `nsxiv` / `qiv`, but GNOME-native
and KISS — no library, no database, no sidecars. The layout nods to gthumb
(header bar, thumbnail grid, full-window viewer) without the weight.

**[Read the illustrated ggaze guide](docs/guide/README.md)**. Follow
[your first shoot](docs/guide/02-first-shoot.md), set up
[one-key moves into Keep](docs/guide/06-moving.md), or learn to
[repeat an edit and enhance a batch](docs/guide/10-batch.md).
[Pick a frame from a video](docs/guide/15-video.md) covers clips in mixed folders.

![ggaze thumbnail grid: a folder of fifteen landscape images in four columns under a dark header bar](docs/screenshots/grid.png)

![ggaze large view: a dusk mountain landscape with the info card (dimensions, format, size, camera, RGB histogram) in the top-left corner](docs/screenshots/large-view.png)

*The thumbnail grid, and the large view with the info overlay (`i`). The
pictures are procedurally generated; `docs/screenshots/make-screenshots.sh`
re-renders them and re-takes both shots under Xvfb.*

> **Status:** usable for its core job (browse, cull, move, open externally,
> run scripts, quick GEGL enhance, crop / straighten / rotate 90°). Optional
> LibRaw support opens camera RAW files. Animated GIF/WebP play in the large
> view when the decoder supplies frames. Thumbnails use the first frame.

Hold `h` or `l` to [scan a burst](docs/guide/04-large-view.md#scan-a-burst).
ggaze loads ahead in your direction of travel and can reuse a grid preview
while the full photo loads. The decoded photo cache holds up to four files
within a 384 MiB pixel budget. A larger current image can occupy it alone.

## Video in a camera folder

The optional GStreamer player opens local MP4, M4V, MOV, WebM, MKV and AVI
clips with the installed codecs. Look for a play triangle and duration in
the grid. Clips start paused and muted by default. Click the controls under
the picture or press `Space` to play, `j` or `k` to jump forward or back,
`,` or `.` to step through frames and `Ctrl+s` to save a new JPEG.
Use `h` and `l` to change files. Marking, moving and trashing work across
photos and clips. Press `F1` and search for `video` for the full list.

![Paused video with timeline, frame controls and Save frame](docs/guide/images/video-player.webp)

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

The grid gives visible photos and folder previews priority as you scroll.
For a first pass through a shoot, use `h/j/k/l` to move around the grid,
`g` and `G` to jump to the beginning and end, and `/` to filter by filename.
Open a photo with `Enter`. Press `a` to edit, `j/k` to select a preset,
`Enter` to toggle it, and `h/l` to adjust its strength where available.
Hold `Space` to compare with the original. Left and Right still browse
photos with the panel open.

**Since 0.7.0, `s` and `Ctrl+s` replace the original JPEG, PNG or WebP.**
Use [Save As](docs/guide/08-editing.md#save-a-copy) (`Ctrl+Alt+s`) to
keep the original. Saving can remove EXIF metadata. The saved photo
becomes the new starting point and undo cannot recover the old file.

**Find a shortcut** with the **?** button, `?` or `F1`. Search for
`mouse` to see gestures and their keys, or `chooser` for the move,
program and script lists. Type a few letters, such as `prvimg`
for Previous image, `magnify` for the loupe, `batch enhance jpeg` for
JPEGs or `batch raw` for RAW export. Help includes dialog keys. Try `unsaved` for
Save, Save As, Discard and Cancel. **Find an action** with `F10` or right-click
the grid or photo, even in fullscreen. Type to narrow the menu, press `Ctrl+n` or `↓` to focus
a result and `Enter` to run it. Help stays over your photo in fullscreen.
Use `Ctrl++`, `Ctrl+-` and `Ctrl+0` for larger, smaller or default text
in help and the action menu. `Esc` closes either one.

| Key | Action |
|-----|--------|
| `h` / `l`, `←` / `→` | previous / next image |
| `Enter` / `Esc` | grid → large view / one step back (`Esc` stops at the starting folder, `Backspace` keeps marks) |
| `q` | quit (or close the window) |
| `Shift+t` | toggle [compact thumbnails](docs/guide/03-grid.md#compact-thumbnails). Select or hover for an uncropped preview |
| `z` | toggle the square loupe. Click, drag or move with `Alt+h/j/k/l` |
| `+` / `-` or wheel with loupe open | change only its magnification |
| `Alt+[` / `Alt+]` or `Ctrl` + wheel | shrink or enlarge the square |
| `Space` | hold for the original. Move the pointer to compare original on the left with edit on the right |
| `x` | revert all edits, then press again to restore them on the same photo, even with the panel closed |
| `s` / `Ctrl+s` | save the current edit over the original photo |
| `Ctrl+Alt+s` | Save As a new file, keeping the original |
| `Alt+s`, `Alt+a`, `Alt+d`, `Alt+c` | save, save as, discard or cancel in the unsaved edits dialog |
| `Shift` + arrows or `h j k l` | extend or shrink the grid selection. Release `Shift` and press `v` to keep it |
| `v` | [keep the current Shift selection](docs/guide/05-marks.md#keep-several-separate-runs) or toggle one mark |
| `Shift+v`, `Ctrl+a` | mark a range from the last single mark, mark all |
| `F3` | [hide or show keyboard hints](docs/guide/14-keyboard.md#hide-the-keyboard-reminders). `F1` always shows the keys |
| `Ctrl+Shift+a` | clear all marks, even hidden ones, and leave marked-only view |
| `Ctrl+m` | review only marked photos, press again to return |
| `Alt+1`–`Alt+9` | move marks or the current photo directly to a configured destination |
| `Shift+a` | repeat the last saved presets and strengths on this photo (GEGL) |
| `Ctrl+Shift+s` | batch enhance JPEGs with the active presets (GEGL) |
| `Ctrl+e` | export marked DNG and RAF photos to JPEG (LibRaw and GEGL) |
| `d` / `Delete` | trash the marked images (else the current one) to `.Trash`; `u` undoes it |
| `Shift+d` | delete permanently (asks first, unless it is just the image on screen) |
| `m` | move the marked images → destination popup (`1`, `2`, …); `u` undoes it |
| `i` | info card: EXIF, colour space, histogram |
| `+` / `-`, `0` | zoom in / out (thumbnail size in the grid), fit ↔ 100%. Edits keep your zoom |
| `a` | the edit panel (with GEGL): presets, crop (`c`), straighten (`r`), rotate (`[` `]`) |
| `f` / `F11` | toggle fullscreen. `Esc` and Back stay in fullscreen |
| `Shift+s` / `F5` | start or stop the slideshow |
| `?` | search shortcuts for the viewer, editor, menus and dialogs |

On a touchscreen: pinch to zoom, swipe left / right for the next / previous
image, tap with two fingers for the info card. In large view, double-click
to switch between fit and 100% and middle-click for fullscreen. In the
grid, middle-click a thumbnail to mark it. In the editor, hold **Original**
to compare and use the buttons below the picture to apply or cancel a tool.

See the [interaction guide](docs/ui-and-interactions.md) for all shortcuts
and gestures. The key section in `man ggaze` comes from the program's own
shortcut table.

## Sort and enhance a shoot

Press `,` for Preferences, `Ctrl+2` for Commands and `Alt+1` to add a move
destination. Name it **Keep** and enter `./Keep` for the folder. As the
first destination it gets `Alt+1` in the viewer. ggaze creates a Keep
subfolder in each shoot as needed. Use an absolute path for a fixed folder.

Mark keepers with `v`, then press `Ctrl+m` to review them. Press `v` again
to drop a photo from the review. Press `m` to see the destinations or
`Alt+1` to move the whole marked set straight to Keep. With no marks,
the shortcut moves just the current photo. Outside the edit panel, `u`
undoes the last move in this folder.

For a batch edit, mark the JPEGs first. Open one and press `a`, then `2`
for Brightness. Adjust with `h` and `l`, then press `Ctrl+Shift+s` and
`Enter` to overwrite the marked JPEGs. Use **Save As** (`Alt+a`) to write
full-size copies beside the originals instead. The dialog lists
the presets and the number of eligible photos. `Esc` stops after the
current file. A filename filter can hide marked photos, which still count
for batch edits and moves.

To edit one photo at a time, save with `s`, browse to another
photo and press `Shift+a` to reuse those presets. Both methods leave crop,
rotation and straightening specific to each photo.

## Working with camera RAW files

With LibRaw enabled, open a local Ricoh GR IV `.DNG` or Fujifilm X100V
`.RAF` just like a JPEG. ggaze requires LibRaw 0.21 or newer. Both cameras
were tested with 0.22.3. Camera support can vary with the installed version.
The grid can use the camera's embedded preview. The large view develops
the RAW image to 16-bit sRGB with camera white balance, so its colours
may differ from the thumbnail. Camera film simulations stay in the
embedded preview. Full development can take a few seconds.

If you shoot RAW+JPEG, ggaze shows the JPEG by default when both files
have the same name apart from the extension. Opening a DNG or RAF directly
reveals pairs for that folder session. To show both files by default,
press `,` and turn off **General → Hide RAW sidecars**.
Moving, trashing or deleting the JPEG leaves its hidden RAW twin alone.
With GEGL enabled, `a` opens the usual edit panel and `s` opens Save As
for a separate JPEG such as `IMG_0001-enhanced.jpg`. The copy
uses the full developed resolution unless you crop it. It does not carry
over the camera’s EXIF metadata.

### Export a whole shoot to JPEG

1. Reveal any hidden RAW files as described above. Press `Ctrl+a` to mark
   all images in the current listing, or use `v` and `Shift+v` to pick a
   few. You can filter by filename with `/` before marking.
2. Press `Ctrl+e` or choose **Export RAW to JPEG…** from `F10`. ggaze
   skips everything except DNG and RAF files. With no marks, it uses the
   current RAW photo.
3. By default, ggaze develops each photo without edits. If you have
   presets enabled, press `Alt+p` to apply them at their current strengths
   to every photo. Press `Enter` to export in the current sort order.
   ggaze saves full-size JPEGs beside the originals.

The dialog shows progress and the result. `Esc` cancels before the start,
stops after the current photo while running, or closes the result. Existing
files stay intact. If `IMG_0001-enhanced.jpg` exists, ggaze tries
`IMG_0001-enhanced-1.jpg` and so on. Batch export requires LibRaw and GEGL.
Use `s` to save the current edit including any crop, rotation or straightening.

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
Optional backends (GEGL, JPEG XL, AVIF, HEIF, libjpeg, LibRaw, GStreamer) are used when their
`-devel` packages are installed; override with e.g.
`make install MESON_OPTS="-Dgegl=disabled"`. With the `~/.local` prefix,
make sure `~/.local/bin` is on your `PATH`; the desktop entry, icon, man page
and GSettings schema land under `~/.local/share`.

## Build

```sh
meson setup build
ninja -C build
meson test -C build --suite unit
env -u WAYLAND_DISPLAY XDG_RUNTIME_DIR=$(mktemp -d) \
  xvfb-run -a -s "-screen 0 1280x1024x24" meson test -C build --suite integration
```

A minimal build (GdkPixbuf-only, no GEGL, no libjpeg) is valid and fast,
and is what the minimal CI lane builds:

```sh
meson setup build -Dgegl=disabled -Djxl=disabled -Davif=disabled -Dheif=disabled -Djpeg=disabled -Draw=disabled -Dvideo=disabled
```

Enable optional backends with the matching feature option (`auto` by default):

```sh
meson setup build -Draw=enabled -Dgegl=enabled -Dvideo=enabled
```

Coverage (every plain-C module ≥80% of its lines, gated in CI; needs
`gcovr` and the full feature set — details in `AGENTS.md`):

```sh
meson setup build-cov -Db_coverage=true -Draw=enabled -Dgegl=enabled \
  -Djxl=enabled -Davif=enabled -Dheif=enabled -Djpeg=enabled -Dvideo=enabled
ninja -C build-cov
env -u WAYLAND_DISPLAY XDG_RUNTIME_DIR=$(mktemp -d) \
  xvfb-run -a -s "-screen 0 1280x1024x24" meson test -C build-cov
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
gstreamer1-devel gstreamer1-plugins-base-devel  # video, GStreamer 1.20+
gstreamer1-plugins-base gstreamer1-plugins-good # playback and WebM tests
libjpeg-turbo-devel                      # jpeg: fast JPEG decode, JPEG export
LibRaw-devel                             # raw: camera RAW files (>= 0.21)
libjxl-devel   libavif-devel   libheif-devel
gegl04-devel babl-devel lcms2-devel      # gegl: the edit panel (lcms2 comes
                                         # with babl-devel; named for clarity)
# checks (CI): clang-tools-extra (clang-format) xorg-x11-server-Xvfb
```

`gegl04-devel` is the GEGL 0.4 package on Fedora (there is no `gegl-devel`
on Fedora 40).

## Measure browsing speed

After a release build, use a photo and a folder from your own shoot.

```sh
ninja -C build-release tests/bench_browse
build-release/tests/bench_browse ~/Downloads/Camera/IMG_0001.jpg
build-release/tests/bench_browse ~/Downloads/Camera/
```

The read-only benchmark reports median times for seven runs after a
warm-up. A file measures a fresh 256 px thumbnail and a full decode.
A folder measures listing and natural sorting. These timings exclude
GTK rendering, thumbnail cache writes and prefetching. The operating
system may cache the file bytes between runs.

## Documentation

The full design lives in `docs/`:

- [`docs/PLAN.md`](docs/PLAN.md) — living tracker + decisions log
- [`docs/IMPLEMENTATION.md`](docs/IMPLEMENTATION.md) — execution plan (this repo's roadmap in practice)
- [`docs/goals-and-scope.md`](docs/goals-and-scope.md) — what ggaze is and is not
- [`docs/architecture.md`](docs/architecture.md) — modules + data flow
- [`docs/ui-and-interactions.md`](docs/ui-and-interactions.md) — views, keybindings, gestures
- [`docs/tech-stack.md`](docs/tech-stack.md) — libraries, decode backends, settings keys
- [`docs/coding-conventions.md`](docs/coding-conventions.md) — C style
- [`docs/gegl.md`](docs/gegl.md) — GEGL editing, previews and export
- [`docs/open-questions.md`](docs/open-questions.md) — undecided items

Contributing and agent workflow: see `AGENTS.md`.

## License

GPL-3.0-or-later. See [`LICENSE`](LICENSE).

