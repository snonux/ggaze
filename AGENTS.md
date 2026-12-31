# AGENTS.md — guide for coding agents working on ggaze

ggaze is a small, fast, native GTK4 image viewer in C for Fedora/GNOME. This
file is the entry point for a fresh-context agent: read it first, then the
linked `docs/`. Humans should read `README.md`.

## Load these skills as instructions (not as shell commands)

- `agent-task-management` — task workflow (use `~/go/bin/ask` subcommands only)
- `c-best-practices` — C style, authoritative for all C here
- `solid-principles` — OO/design review
- `beyond-solid-principles` — architecture review
- `find-code-bugs` — defect hunting (at audit milestones)

## Build / test / coverage

```sh
meson setup build
ninja -C build
meson test -C build
meson test -C build --suite unit
meson test -C build --suite integration

# coverage gate: every plain-C module needs >=80% of its lines run (see
# "The coverage gate" below). Needs gcovr and the full feature set.
meson setup build-cov -Db_coverage=true -Draw=enabled -Dgegl=enabled -Djxl=enabled \
  -Davif=enabled -Dheif=enabled -Djpeg=enabled
ninja -C build-cov
env -u WAYLAND_DISPLAY XDG_RUNTIME_DIR=$(mktemp -d) \
  xvfb-run -a -s "-screen 0 1280x1024x24" meson test -C build-cov
build-aux/coverage-gate.sh build-cov

# run the tree's build without installing (builds build/, points
# GSETTINGS_SCHEMA_DIR at it; no args = the current directory)
./run-ggaze [FILE|FOLDER]

# leak check (run after every major feature — see "Memory" below); CI's
# `asan-gegl` lane is this build with every optional feature forced on.
# tests/meson.build hands each suite that needs them the LSan suppressions
# (tests/lsan_suppressions.txt), here and in CI: no LSAN_OPTIONS to set.
meson setup build-asan -Db_sanitize=address,undefined
env -u WAYLAND_DISPLAY XDG_RUNTIME_DIR=$(mktemp -d) \
  xvfb-run -a -s "-screen 0 1280x1024x24" \
  env ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 G_DEBUG=gc-friendly \
  meson test -C build-asan
```

**Run integration lanes one at a time, or give each its own display.** The
`is_parallel : false` that keeps the popover suites from racing each other
serialises tests *within one* `meson test` invocation and cannot do more —
meson has no cross-process lock on the display. So `meson test -C build` and
`meson test -C build-asan` running concurrently against one X display
reintroduce the contention in full, and what you see is a fatal signal in an
unrelated suite that reads like a product crash. CI is safe (one invocation
per lane, each under its own `xvfb-run -a`); a developer running two of the
commands above at once is not. See `tests/meson.build`, "SCOPE OF THE
GUARANTEE", for the measured instances.

### CI lanes

`.woodpecker/ci.yml` runs five lanes on `fedora:40`, one build each. Every
lane runs the unit track, then the integration track under `xvfb-run -a`.

| Lane | Features | Extra |
|------|----------|-------|
| `minimal` | all optional backends disabled | |
| `gegl` | raw, gegl, jxl, avif, heif, jpeg, video all `enabled` | a second `jpeg=disabled` build, unit track only |
| `coverage` | as `gegl`, `-Db_coverage=true` | `build-aux/coverage-gate.sh build` fails the lane below the gate |
| `asan` | as `minimal`, `-Db_sanitize=address,undefined` | `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 G_DEBUG=gc-friendly` |
| `asan-gegl` | as `gegl`, `-Db_sanitize=address,undefined` | the same environment; libgomp linked in, for a leak in fedora:40's GEGL module loading that LSan cannot attribute (the comment in `ci.yml` has the stack) |

The full-feature lanes install `LibRaw-devel`, `libjxl-devel`, `libavif-devel` and
`libheif-devel` from Fedora, and `libheif-freeworld` from RPM Fusion: Fedora's
own libheif has no HEVC decoder, and without one `test_loader_heif` fails on
`tests/fixtures/tiny.heic` (it has no skip for that).

CI gives slower runners headroom with `meson test -t` (3 plain, 4
instrumented). The GIF walk-limit test enforces its own time bounds.
The loader rejects excess junk before invoking the GIF decoder.

### The coverage gate

**Every plain-C module must have at least 80 % of its lines run by the test
suite; the `coverage` lane fails otherwise.** The modules are the "Plain-C
modules" list under "Architecture invariants" below —
`build-aux/coverage-gate.sh` reads the names from that list, so adding a
module there puts it under the gate, and a listed module the build did not
compile fails the gate rather than dropping out of it. The measure is gcovr's
line coverage per source file over one run of **both** tracks on a
full-feature build: `enhancer` and `intact` exist only with GEGL, and
`clipboard`'s tests need a display. GTK widget modules and the decode
backends are measured by the same run but not gated. Gate and target are the
same number, 80; `coverage-gate.sh build-cov 90` asks for more.

## Two test tracks (both mandatory)

| Track | Where | What | Gate |
|-------|------|------|------|
| unit | `tests/test_<module>.c` | plain-C modules, no display | must be green; with the integration track, >=80% line coverage of every plain-C module |
| integration | `tests/test_<flow>.c` | cross-module flows, real temp dirs, real GTK on a real display | must be green; no coverage gate on the widget modules |

Integration tests are **not** offscreen and there is no headless GTK backend
here: each `main()` returns 77 (meson SKIP) when `gtk_init_check()` fails, and
on X11 they really do map popover surfaces. CI (`.woodpecker/ci.yml`) runs the
track as `xvfb-run -a -s "-screen 0 1280x1024x24" meson test -C build --suite
integration` on `fedora:40`, so **the X11 backend is the backend CI tests**.
The screen is named because `xvfb-run`'s default differs by packaging —
fedora:40's is 640x480, on which `settings_ui`, `grid_cancel` and
`enhance_flow` fail on window geometry alone. On a Wayland desktop
`xvfb-run` alone does not reproduce that — GDK still finds the Wayland socket,
and unsetting `WAYLAND_DISPLAY` is not enough because libwayland falls back to
`$XDG_RUNTIME_DIR/wayland-0`. Reproduce the CI lane with:

```sh
env -u WAYLAND_DISPLAY XDG_RUNTIME_DIR=$(mktemp -d) \
  xvfb-run -a -s "-screen 0 1280x1024x24" \
  meson test -C build --suite integration
```

**Use that form for day-to-day local runs, not just for reproducing CI.**
Several suites present real toplevels — `test_grid_select_gate`,
`test_settings_ui`, `test_delete_safety`, `test_enhance_flow` (several
sites), `test_gestures` (every fixture) and
the `/open_external` subtests that map a popover (`popup_really_maps` and
the gg2 close/focus ones) (`grep -rn gtk_window_present tests/` for
the current list) — so a run against your live session steals focus and pops
windows over whatever you are doing.
The command above renders into Xvfb instead: nothing reaches your screen. It
is also the *stronger* lane for popover coverage, since a popover on one of the
never-presented toplevels the subtests build maps only on X11 — so preferring
it locally costs nothing except GDK-Wayland-backend coverage. Run the
live-display lane before claiming a lane green on Wayland; otherwise stay in
Xvfb and keep your desktop.

Backends are not equivalent, so a green Wayland run is not evidence about CI:
a popover on a never-presented toplevel maps on X11 but not on Wayland, and
X11 seat grabs are display-global (see `tests/meson.build`, "suites that need
exclusive use of the display's seat grab").

`test_loader_pixbuf` **fails** (does not skip) when a gdk-pixbuf module that
gdk-pixbuf2 itself ships -- `png`, `gif`, `jpeg` -- is missing: on CI's
`fedora:40` and on any desktop that is a broken test machine, not an
optional feature, and a silent skip once hid a dead test for weeks. On a box
deliberately stripped of those modules, set
`GGAZE_TEST_ALLOW_MISSING_PIXBUF_LOADERS=1` to skip the affected decodes
instead. Optional modules (`webp`, `tiff`, `ico`, `jxl`) are always skipped
when absent.

Shared helpers go in `tests/helpers/`; fixtures in `tests/fixtures/` (grow per
milestone). Integration suites land with the milestone that first makes a flow
possible — see `docs/IMPLEMENTATION.md` "Planned integration suites".

**Optional realistic corpus:** `./sample-images/` (a local, NOT git-tracked
613-image camera dump: 601 JPEG + 12 PNG, sizes up to 46MB, varied EXIF) is
the realistic test corpus for integration tests and leak-check sessions. Any
test or scripted session that uses it MUST skip cleanly when the directory is
absent (so CI, which only has `tests/fixtures/`, stays green) and MUST NOT
mutate the corpus — work on temp copies. The committed `tests/fixtures/` are
the CI-portable baseline; `./sample-images/` is a local supplement.

The optional RAW test uses `GGAZE_RAW_SAMPLES` for local copies of
`fuji.RAF` (X100V) and `ricoh.DNG` (GR IV). See `docs/IMPLEMENTATION.md`.
CI uses the synthetic `bayer.dng` generated by `tests/fixtures/gen-dng.py`.

## Conventions (enforced)

- `docs/coding-conventions.md` summarizes; the `c-best-practices` skill wins.
- 3-space indent, 80 cols, K&R braces, `*` on the variable (`Token *p_token`),
  parenthesized returns (`return (x);`), return type on its own line.
- One module per `foo.h` + `foo.c`; every concrete type gets `type_new` /
  `type_delete` (pair them); plain-C modules own no GtkWidget and are
  unit-testable without a display.
- `clang-format --dry-run --Werror` must be clean on every `*.c`/`*.h`
  (`.clang-format` matches the conventions). CI fails on a dirty tree. The
  config targets LLVM clang-format >=16 (Fedora 40 ships 18, package
  `clang-tools-extra`); it uses the cross-version key spellings (`UseTab`,
  `AlwaysBreakAfterReturnType`) so both the Fedora-40 CI toolchain and
  newer local builds accept it. The tree must be clean under BOTH 18 and a
  current release (22): they align the continuation lines of a multi-line
  statement inside an `AlignConsecutive*` run differently, so keep such a
  statement out of the run (an `if`/`else`, a helper, or a blank line)
  rather than accept whichever layout the local formatter picks. Check 18
  in a `fedora:40` container before pushing a layout-heavy change.
- Header guards uppercase from filename with the project prefix
  (`GGAZE_NAVIGATOR_H`). `.c` includes: own
  header first, blank line, system `<...>`, then project `"..."`.

## Optional features are OFF in the minimal CI lane

`raw`, `gegl`, `jxl`, `avif`, `heif`, `jpeg`, `video` are meson `feature`s (default `auto`). The
**minimal** CI lane forces all disabled (`jpeg` too, explicitly: with every
backend off `GGAZE_HAVE_ANY_BACKEND` is 0 and the `#else` branches of the
loader's `#if GGAZE_HAVE_ANY_BACKEND` blocks are compiled and tested only
there, so a lane that left `jpeg=auto` would never build them) and must stay
green; the **gegl** lane forces all seven `enabled`, so a missing `-devel`
package fails the configure instead of shrinking the build (see "CI lanes"
above). Never break the minimal build
when adding an optional backend — gate code with `GGAZE_HAVE_*` from
`ggaze-config.h` and toast "Editing is not available in this build
(compiled without GEGL)" gracefully; the menu and the `?` help leave the
edit entries out there.

## Architecture invariants (do not violate)

- Only the main thread touches GTK widgets. Decode runs in `GTask` threads.
- **One active load per window.** Issuing a new load cancels the previous
  `GCancellable` and drops its result. The viewer only ever shows a texture
  whose path == `navigator.current` (**last-write-wins**).
- Bounded `GdkTexture` LRU (cap 4 and 384 MiB of pixels, except a larger current file) to bound memory.
- Plain-C modules (`navigator`, `folderpreview`, `loader`, `detect`,
  `animation`, `thumbnail`, `trash`, `fileops`, `mover`, `opener`, `runner`,
  `enhancer`, `info`,
  `histogram`, `texturecache`, `clipboard`, `viewload`, `pathutil`,
  `settings-pair`, `undo`, `croprect`, `transform`, `gesture-math`, `icc`,
  `streamread`, `intact`, `edit-history`, `preset-strength`,
  `preview-scale`, `logical-size`, `video-stream`) own no
  GtkWidget and are
  unit-tested standalone (`clipboard` is the exception: its content
  providers need a GdkDisplay, so its tests sit in the integration track).
- An animated GIF/WebP is **one texture per file** like any still: the
  loader returns its first frame with the other frames attached as
  textures of their own (`loader/animation.h`, decoded and COPIED on the
  worker -- gdk-pixbuf 2.42 hands out one shared, mutating composite
  buffer), and only the viewer plays it. Every other
  consumer (cache, prefetch, grid, histogram, enhance, tools, clipboard)
  operates on the first frame by construction; keep it that way.

## Memory (C has no GC)

After **every major feature milestone**, run a `+leakcheck` pass before
starting the next feature: ASan build + `G_DEBUG=gc-friendly`, full test suite
(unit + integration), and a scripted elevator-pitch session; any leak blocks
the next milestone. See `docs/IMPLEMENTATION.md` "Memory-leak profiling".

## Module map

This is the ONE module list (`docs/architecture.md` links here). Every
`src/**/*.c` must appear in it: `build-aux/check-module-map.sh`, run by the
`module_map` unit test, fails otherwise.

```
src/main.c            entry, CLI, GtkApplication
src/app.{c,h}         GApplication, single-instance, open (files or folder)
src/window.{c,h}      GgazeWindow : layout (header bar + menu, grid/large/empty stack) and action routing
src/video-stream.{c,h} optional GStreamer playback and poster decoding (plain C)
src/video-view.{c,h} optional video transport, timeline and JPEG frame capture
src/viewload.{c,h}    large-view load pipeline: texture LRU, one active load, prefetch, last-write-wins
src/info-overlay.{c,h} EXIF card + histogram + status line over the stack (async gather)
src/histogram.{c,h}   RGB/luminance binner over a texture (plain C, subsampled)
src/histogram-view.{c,h} GgazeHistogramView : GtkWidget (snapshot-drawn plot on the card)
src/viewer.{c,h}      GgazeViewer : GtkWidget (large canvas, zoom/pan, touch gestures, tool overlay hook)
src/gridview.{c,h}    GgazeGrid (thumbnail overview; intent signals, no window action names)
src/search-list.{c,h} shared fuzzy filtering and rows for keyboard help and F10
src/hints.{c,h}       live keyboard hint visibility and alternate labels for GTK controls
src/shortcuts.{c,h}   the ONE key table: bindings, ? help, header tooltips, menu labels, mode-scoped keys (panel/crop/straighten) + hint lines
src/popup_list.{c,h}  shared hotkey list popover (e / ! / m)
src/batch-export.{c,h} optional batch JPEG enhancement and DNG/RAF export dialog, preset snapshot and serial queue
src/save-gate.{c,h}   Save/Discard/Cancel prompt gate (async Save)
src/delete-confirm.{c,h} permanent-delete confirm: several marked images, or one that is not the image on screen
src/dialog-util.{c,h} alert-dialog toplevel lookup shared by the dialog modules
src/navigator.{c,h}   dir listing, sort/filter, marks, GFileMonitor; "changed" carries GgazeNavChange flags
src/folderpreview.{c,h} which image a folder cell previews: the first in the folder, else a depth-first walk of its sub-folders (plain C)
src/trash.{c,h}       .Trash bin + permanent delete + restore + empty
src/fileops.{c,h}     trash / delete / move / undo POLICY over navigator + trash + mover + undo: targets, background worker (key-press order), placeholders, cursor after a removal, the status wording (plain C)
src/mover.{c,h}       configurable move destinations (undoable)
src/opener.{c,h}      configurable external programs
src/runner.{c,h}      configurable shell scripts (async /bin/sh -c, single-pass %f/%d)
src/undo.{c,h}        which of trash/move `u` undoes
src/pathutil.{c,h}    stem/ext split, safe mkdir -p, non-colliding child names
src/settings-pair.{c,h} the (name, value) pair of the a(ss) lists
src/ggaze-enums.h     shared preference enums
src/enhancer.{c,h}    optional GEGL presets (built-in table + user graphs), export naming, ICC-aware load/export
src/enhancer-gegl.h   the GEGL buffer/texture/export operations (sync + async), the live preview's source API
src/enhancer-preview.c optional live preview: per-image scaled-down source, its render, the card thumbnails (enhancer-private.h shares enhancer.c's load/chain)
src/preview-scale.{c,h} how far the live preview is scaled down (view -> source scale, thumbnail scale, which GEGL props are pixel lengths), plain C
src/logical-size.{c,h} the image size a (scaled-down) texture stands for, as qdata on the texture; the viewer lays textures out at it
src/enhance-ctrl.{c,h} optional enhance feature controller (mask, previews, side panel, saved flag, async save, edit undo/redo)
src/enhance-ui.{c,h}  optional pure edit side-panel widget construction (presets, transform, actions)
src/croprect.{c,h}    crop rectangle rules (move/resize/aspect/hit/drag/quarter turn), plain C
src/gesture-math.{c,h} zoom about a point (wheel/keys/pinch) + swipe / two-finger-tap rules, plain C
src/transform.{c,h}   rotate 90 / straighten / crop state + the sizes the tools and the chain share
src/tool-ctrl.{c,h}   optional modal crop (c) / straighten (r) session: viewer overlay, keys, drags
src/edit-mode.{c,h}   optional edit-key router (active tool, then the open panel, before the global table) + the key-hint bar
src/edit-history.{c,h} bounded undo/redo of edit steps over whole edit snapshots (32-bit mask + strengths + transform), with runs and a remap for a changed preset list, plain C
src/preset-strength.{c,h} a preset graph's one tunable number {s:DEFAULT:MIN..MAX[:STEP]}: parse, clamp, step, C-locale text, plain C
src/clipboard.{c,h}   image/png (displayed texture) or file-URI content providers
src/thumbnail.{c,h}   freedesktop TMS cache (bounded pool)
src/texturecache.{c,h} bounded LRU of decoded GdkTextures (stamp: mtime ns, size, inode)
src/settings.{c,h}    GSettings wrapper (org.buetow.ggaze)
src/prefs.{c,h}       Preferences dialog (schema-driven enums, list editors)
src/info.{c,h}        EXIF/dimensions/colour-space gather (libexif, icc)
src/icc.{c,h}         embedded ICC profile of a PNG/JPEG + its desc name (plain C, every build)
src/streamread.{c,h}  bounded GInputStream reads (exact / skip / JPEG marker, EOF vs error) for icc + intact + detect's frame-header walk
src/loader/loader.{c,h}   sync + async load API; sniff, dispatch, explicit pixbuf fallback
src/loader/detect.{c,h}   content-sniff format detection + the one dimension cap
src/loader/animation.{c,h} animated GIF/WebP: decoder-free frame probe, the GIF frame-area cap (frames may exceed the logical screen), playback budget, delay clamp, frame store, texture <-> frames channel
src/loader/pixbuf-util.{c,h} GdkPixbuf -> upright GdkTexture; bytes -> pixbuf / animation decode; one owned texture per frame
src/loader/intact.{c,h}   GEGL builds: will GEGL's PNG/JPEG loader get through it? (complete, sound data, libjpeg ok)
src/loader/backends/       pixbuf.c jpeg.c jxl.c avif.c heif.c raw.c
```

## Design docs (read before touching a milestone)

`docs/PLAN.md` (tracker + decisions log), `docs/IMPLEMENTATION.md` (execution
plan + test-track tables + leak-check rules), `docs/architecture.md`,
`docs/ui-and-interactions.md`, `docs/tech-stack.md`, `docs/gegl.md`,
`docs/open-questions.md`. When docs disagree, the detail
docs are authoritative and `PLAN.md` gets updated.

## Keep the guide current

For every user-facing change, update the affected chapters in `docs/guide/`
and in-app help. Refresh screenshots that show changed controls using
`docs/screenshots/make-guide.sh`. Keep the README and shortcut tables in sync.

## Task workflow

Tasks are scoped to this git project via `~/go/bin/ask`. Use only its
subcommands (`list`, `ready`, `add`, `info`, `start`, `done`, `annotate`,
`modify`, `dep`, ...). When a task passes tests + sub-agent review, commit and
push to `origin main`, then mark `ask done <id>` and progress to the next ready
task.