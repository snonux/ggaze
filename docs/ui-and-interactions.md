# UI & Interactions

## Design language (gthumb, but KISS)

The look and layout are reminiscent of **gthumb**: a libadwaita header bar with
prev/next, loupe and view toggle, a thumbnail grid like gthumb's browser grid,
and a full-window dark viewer like gthumb's viewer mode — familiar to GNOME
image-app users.

The **KISS** part — things gthumb has that ggaze deliberately drops:
- No folder/sidebar tree (single folder; you point ggaze at a path).
- No catalogs, albums, or tags. `/` filters the open folder by image name;
  it does not search other folders.
- No status bar clutter — the header title carries the filename, `n/total`
  and `✓ N marked`.
- The edit panel (`a`) opens beside the photo. A separate dialog handles
  RAW to JPEG export for a selection (`Ctrl+e`).
- Use `o` or `Shift+o` to open a path in a file chooser.

## Window layout

- `GtkApplicationWindow` holding a `GtkStack` with two views:
  - **Grid view** — `GgazeGrid`: a flow/grid of thumbnails for the whole folder.
  - **Large view** — `GgazeViewer`: the single-image canvas, fills the window.
- A header bar above them (always there; hidden in fullscreen) — its title
  is `filename · n/total`, plus `· N marked` when marks exist, with a `✓`
  in front of the count when the image on screen is one of them, plus
  `· /query` while a name filter is on.
- Header bar buttons show a key beside each icon. Previous, next and the
  grid toggle are on the left. The loupe, slideshow, fullscreen and menu
  are on the right. Use `F10` to search the menu or `,` for Preferences.
- The viewer background defaults to dark. Preferences also offers black,
  grey and a checkerboard that makes transparency visible.

## Video controls

When a local clip is open, `h` and `l` still move between files. Playback
stops on leaving the clip. Use the buttons below the video or search
`video` in the help window. The timeline supports dragging. `F5` still
runs the folder slideshow.

| Keys in a video | Action |
|---|---|
| `Space` | Play or pause |
| `Shift+m`, `p` | Toggle mute, toggle autoplay for new clips |
| `j`, `k` | Seek forward or back 5 seconds |
| `Shift+j`, `Shift+k` | Seek forward or back 30 seconds |
| `,`, `.` | Pause and step back or forward one frame |
| `[`, `]`, `\` | Slow down, speed up, restore 1× |
| `Ctrl+s` | Save a frame as a new JPEG beside the clip |
| `Ctrl+,` | Open Preferences |
| `y` | Copy the current clip as a file, or copy all marked files |

## Opening files & folders

- **CLI arg**: `ggaze IMG_0001.jpg` opens that file (large view, its folder as
  the navigator); `ggaze ~/Downloads/Camera/` opens the folder directly in the
  grid.
- **Sub-folders**: the grid shows the open folder's sub-folders as folder
  cells ahead of the images (sorted by name; dot-folders such as `.Trash`
  are left out, a symlink to a folder counts). A cell previews an image
  from inside that folder: the first one in the current sort (RAW sidecars
  hidden the same way as the listing), or, when the folder has no image of
  its own, the first image a depth-first walk of its sub-folders finds
  (name order, dot-folders skipped, symlink cycles not re-entered). The
  preview is that image's ordinary thumbnail, with a small folder badge.
  Until it is ready, and when the walk finds nothing, the cell shows the
  folder icon. `..` stays an up arrow. `Enter` or a double-click on
  one opens it in the grid; from there a `..` cell (and `Backspace`) leads
  back up, with the highlight back on the folder that was left. The way up
  ends at the folder that was opened from outside (CLI, `o`/`O`, a drop) —
  `..` never climbs above it. `h`/`l`/`j`/`k` and the arrows move the
  highlight over folder cells like over images; a folder is never the
  current image and cannot be marked, and `d`/`D`/`m` do nothing while the
  highlight rests on one (unless files are marked). A folder with
  sub-folders but no images shows these cells, not the "No images" page.
- **Trash / delete keep the grid in place**: a trashed (`d`) or deleted
  (`D`) image's cell turns into a grey box (it says "Press Ctrl+R to refresh") and stays exactly where it was —
  also across the folder rescans that follow — so no other cell moves while
  culling. `Ctrl+r` refreshes the folder and removes the boxes. The disk
  work runs on a worker thread, in key-press order; the UI never waits for
  it, and each file is greyed as it actually leaves the disk. `u` (and a
  folder change, Empty Trash) first wait for removals still in flight.
- Visible photos and folder previews get first priority on every scroll,
  resize or grid change. Running decodes finish, then workers take visible
  cells before prefetching the next page. Unfinished cells above the
  viewport no longer delay painting the current page. Folder rescans keep
  unchanged thumbnails.
- **Drag-and-drop**: drop a file or a folder onto the window to open it — a
  folder opens the grid; a file opens it (large view, parent folder as
  navigator); multiple files open the first file's folder in the grid with the
  first selected — in one pass, like a single-file open that lands in the
  grid: the first file is loaded once, whatever its position in the sort
  order. The **first entry decides** and the rest only ask for the grid: a
  folder as the first entry opens that folder itself (not its parent); a
  first entry that is missing, unrecognised or a hidden dotfile opens its
  folder on the first-sorted image. The status line explains why, as it
  does for a single-file open. A drop highlight marks the target.
- **`o`** opens a file dialog (image filter; "All files" available);
  **`Shift+o`** opens a folder dialog.

### Camera RAW and JPEG pairs

- With LibRaw enabled, open supported RAW files such as Ricoh GR IV DNG
  and Fujifilm X100V RAF. The grid can show a camera's embedded preview.
  The large view uses the developed image with camera white balance and
  sRGB colour. It can take longer to load and look different.
- **Hide RAW sidecars** is on by default. In a folder with `DSCF0012.JPG`
  and `DSCF0012.RAF`, the grid shows the JPEG. A RAW file on its own
  stays listed. Opening a DNG or RAF directly reveals pairs for that folder
  session. If the current RAW has unsaved edits, turning on **Hide RAW
  sidecars** keeps pairs visible for that session too. To keep them visible
  across folders, press `,`, select General (`Ctrl+1`) and switch off
  **Hide RAW sidecars**.
- Moving, trashing or permanently deleting a JPEG leaves its hidden RAW
  twin on disk. To act on both files, show both and mark each with `v`.
- With GEGL enabled, `a` opens the edit panel for the developed photo.
  Hold `Space` to compare with the unedited development, including through
  the `z` loupe. Press `s` to write a separate `DSCF0012-enhanced.jpg`.

### Batch JPEG export

With GEGL, mark JPEGs with `v` or `Ctrl+a`, open one and enable a preset
with `a` then `1`–`8`. Press `Ctrl+Shift+s` (**Batch enhance JPEGs…** in
`F10`). Check the photo count, skipped count and presets, then press
`Enter`. The batch uses the active strengths, omits crop and rotation
including straightening, and writes full-size `-enhanced` copies. With no
marks it uses the current JPEG. Both `.jpg` and `.jpeg` qualify, regardless
of case. Existing files are kept. `Esc` cancels or stops after the current
file. The edit in the panel stays as it was, including any unsaved changes.

To reuse the last presets you saved with `s` or the Save prompt in this
window, press `Shift+a` on another image. This replaces its active presets
and keeps its own crop, rotation and straightening. Press `u` in the panel
to undo the change, or `s` to save a copy.

Builds with LibRaw and GEGL offer **Export RAW to JPEG…** in `F10`.

1. Reveal the RAW files first. Mark individual images with `v`, a range
   from the last mark with `Shift+v`, or all images in the current listing
   with `Ctrl+a`. This includes images beyond the visible rows of the grid.
   A filename filter keeps earlier marks even on files it hides. To start
   fresh, clear any filter and marks with `Esc` before filtering with `/`.
2. Press `Ctrl+e`. Only marked DNG and RAF files qualify. ggaze skips
   other formats and leaves hidden RAW twins alone. With no marks it
   uses the current DNG or RAF.
3. By default ggaze exports the developed photos without edits. If a
   preset is active, toggle **Apply active presets** with `Alt+p` to use
   the enabled presets and their current strengths on every file. The
   batch omits cropping, rotation and straightening. It leaves the current
   edit’s save state alone. Use `s` to save that edit separately.
4. Press `Enter` to start or `Esc` to cancel. ggaze follows the current
   sort order and shows progress in the dialog.
   During export, `Esc` stops after the current file. Completed files
   stay on disk. Press `Esc` to close the result.

Full-size copies go beside their originals. For `DSCF0012.RAF`, ggaze
tries `DSCF0012-enhanced.jpg`, then `DSCF0012-enhanced-1.jpg`, and so on
until it finds a free name.

## Views & modes

- **Empty window** — starting ggaze without a path opens an empty window.
  Press `o` for an image or `Shift+o` for a folder.
- **Grid view** — opens for a folder or several files. The highlight
  follows the navigator cursor.
- **Large view** — opens for a single file or a photo selected with `Enter`.
- **Fullscreen** — `f` toggles fullscreen in both the grid and the large
  view, hiding the header. `F11` and the top-right button toggle it too.
  Back and Escape leave fullscreen on. `q` quits.
- **Slideshow** — `Shift+s` / `F5` opens the large view if needed and
  advances every N seconds (`slideshow-delay`, 0.1 s to
  an hour). The same key, `Esc`, any navigation key, a swipe and a
  navigate-mode wheel notch stop it; starting it over an unsaved edit asks
  first.

View switching never loses the cursor: grid→large opens on the selected cell;
large→grid scrolls that cell into view and focuses it. **Marks persist across
views** (an accent-coloured frame and tint on the grid cell; `N marked` in
the title, with a `✓` when the image on screen is marked), so you can mark in
detail view and move from either.

### Animated GIF / WebP

- An animated GIF (or WebP, where gdk-pixbuf decodes its frames) **plays by
  itself in the large view**, looping for ever (a GIF that says "play
  once" holds its last frame), from its first frame each time it is shown.
  There is no play/pause key: `h`/`l` away and back restarts it, and the
  grid page, a minimized window (or, on Wayland, one the compositor stops
  presenting) pause it — frames are only produced while the picture is on
  screen. The first frame appears once every frame is decoded (a large
  animation takes longer to open than a still of the same size).
- With the desktop's animations switched off (GNOME "Reduced motion",
  `gtk-enable-animations`) an animated image stays on its **first frame**;
  the setting is followed live.
- Zoom, pan, fit and `0` work as on a still; the whole animation is one
  picture of the canvas size.
- The **grid thumbnail is the first frame**, and so is everything that
  reads "the picture" rather than watches it: the `i` card's dimensions and
  histogram, `Ctrl+c`'s `image/png`, the enhance preview and `s` export, the
  crop / straighten / rotate tools and hold-`Space`. An enhance preview is
  therefore static. Releasing `Space` returns to that edited still.
  While the **crop or straighten tool** is up the animation
  holds its first frame (the one the tool crops or straightens) and plays
  on from the first frame when the tool ends.
- Frame delays under 20 ms play at 20 ms (a 0 ms GIF is common). An
  animation over the playback budget is shown as its first frame only,
  like a still: frames × canvas over the still pixel cap (100 M pixels), a
  canvas over 4 Mi pixels (2048 × 2048), or more than 1000 frames.

- **Move popup** — transient, opened by `m`. Lists configured destinations,
  each with an auto-assigned hotkey (`1`-`9`, `0`, then `a`-`z` in order). Type
  the hotkey to move the marked set (or the current image if none marked);
  `Esc` cancels. Order in settings = hotkey order.

## Keybindings (default)

The header shows shortcuts beside its icons, menu entries list their keys
and popups label their choices. The viewer's shortcuts, help, header
tooltips and menu labels come from the same table in `shortcuts.c`.
Navigation uses vi keys and arrows. In the large view `h`/`l` and `←`/`→`
browse, and `j`/`k` and `↑`/`↓` pan. With the edit panel open the vi keys
control presets and the arrows keep their usual jobs.

In the grid, vi cursor moves (including Shift selections), `g`, `Shift+g`
and `Ctrl+b` / `Ctrl+f` return keyboard focus from the toolbar before
moving. This keeps the highlighted item visible and makes `Enter` open it.
In grid view, arrows and `Enter` still operate a focused toolbar button.
Search fields, choosers and edit tools keep their own bindings.

Open keyboard help with `?` or `F1`, or the action menu with `F10`.
Both focus a search field immediately. Each word matches letters in order,
ignoring case and allowing gaps, in the label or keys. Help also searches
section names, so `crp mv rect` finds the crop tool’s rectangle movement
keys. Try `batch enhance` or `batch raw` for the steps from selection to
export, `relative` for setting up a subfolder like `./Keep`, `unsaved` for
the save prompt or `preferences` for list and form controls. When no menu
label or key matches, the menu searches action descriptions too, so `magnify` finds the loupe
and `dng jpg` finds RAW export. Emptying the query restores the whole list.
In help, `Ctrl+n/p`
or the up/down arrows scroll. In the menu, use `Ctrl+n/p` or the arrows
to focus a result, then `j/k` to move and `Enter` to run it. While typing,
`j/k` are ordinary letters. `Esc` dismisses the window or menu.

Keys are written the way the UI prints them (menu, hint bar, status
lines): a capital letter is its Shift chord, so `Shift+g` is the key `G`.
This is the one full key table; `tests/test_keymodes.c` fails when a key
the table in `shortcuts.c` binds is not written here.

| Key            | Action |
|----------------|--------|
| `h` / `Left`   | previous image |
| `l` / `Right` | next image |
| `PageUp` / `PageDown`, `Ctrl+b` / `Ctrl+f` | grid: cursor (and view) one full page up / down — as many rows as are visible; large view: previous / next image |
| `Shift+h` / `Shift+j` / `Shift+k` / `Shift+l`, `Shift+Up` / `Shift+Down` (and `Shift+Left` / `Shift+Right`) | grid: extend the marks from where the run of such moves began to the new cell (moving back unmarks again); it stays when the keys are released until the next plain cursor move. Press `v` first to keep the whole range. Earlier marks survive even if the range shrinks over them; large view: pan |
| `j` / `Down`   | cursor down one row (grid) / pan down (large) |
| `k` / `Up`     | cursor up one row (grid) / pan up (large) |
| `Shift+h` / `Shift+l`, `Shift+Left` / `Shift+Right` | pan left / right (large) |
| `v`            | keep an active Shift selection, otherwise toggle the highlighted / current mark |
| `Shift+v`      | range-mark from last mark to current (says so when there is no mark to start from) |
| `Ctrl+a`       | mark all images in the current listing, respecting the filename filter |
| `Ctrl+Shift+a` | clear all marks including hidden ones, leaving marked-only review first |
| `Ctrl+m` | toggle marked images only in the grid and large view |
| `Alt+1`, `Alt+2`, `Alt+3`, `Alt+4`, `Alt+5`, `Alt+6`, `Alt+7`, `Alt+8`, `Alt+9` | move marks or the current photo directly to that numbered destination |
| `Shift+a` | apply the last saved presets and strengths (GEGL) |
| `Ctrl+Shift+s` | batch enhance JPEGs with the active presets (GEGL) |
| `y` / `Ctrl+c` | copy image (or the marked images) to clipboard |
| `g` / `Home`   | first image |
| `Shift+g` / `End` | last image |
| `Enter`        | grid → large (open highlighted) |
| `Esc`          | back one step, stopping at the folder you opened. Never quits |
| `Shift+t` | toggle compact grid with edge-to-edge photos. The uncropped preview follows keyboard selection until the pointer moves again |
| `z` | toggle the square loupe. Click or drag to move it. Use `+`, `-` or wheel for independent zoom |
| `Alt+[` / `Alt+]` | shrink / enlarge the loupe (also Ctrl+wheel) |
| `Alt+h` / `Alt+j` / `Alt+k` / `Alt+l` | move the loupe left / down / up / right |
| `F3` | Toggle keyboard hints. This preference persists. Explicit Help still lists all shortcuts. |
| `F2` | About ggaze. Use `Alt+w` for the website, `Alt+l` for the license or `Esc` to close |
| `t`            | toggle grid ↔ large |
| `+` / `=`, `Ctrl++` / `Ctrl+=`, `keypad +` | zoom in (large) / grow thumbnails (grid) |
| `-` / `_`, `Ctrl+-`, `keypad -` | zoom out (large) / shrink thumbnails (grid) |
| `0`, `Ctrl+0`, `keypad 0` | zoom fit ↔ 100% (large) / reset thumbnail size (grid) — nothing else, in every mode |
| `Space`        | hold to compare original vs modified (large, enhance; a colour-managed preview compares against the managed original) |
| `f` / `F11`    | toggle fullscreen |
| `s` / `Ctrl+s` | save an edited copy (GEGL); no auto-save |
| `Ctrl+e` | export marked DNG and RAF images to JPEG, or the current RAW with no marks ([Batch JPEG export](#batch-jpeg-export), LibRaw and GEGL) |
| `Shift+s` / `F5` | start / stop slideshow (large view; any navigation key, a swipe and a navigate-mode wheel notch stop it) |
| `i`            | show / hide the info card (hides itself after 5 s; follows `h` / `l` while it is up) |
| `/`            | filter the open folder by image name. A prompt replaces the header title (placeholder "Image names"). Type fragments of the names to keep: case does not matter, and several words keep a file whose name contains any of them. `Enter` (or clicking away) keeps the filter and closes the prompt; `Esc` clears it. Folders stay listed. While a filter is on the title shows `· /query`, and `/` again reopens the prompt with that text selected. Opening another folder clears it. A folder where nothing matches says so, and `Esc` (prompt already closed) clears the filter before it clears marks |
| `d` / `Delete` | move the marked images (else the current one) to `.Trash` (status line offers `u`), then next; `u` restores the whole batch, another `u` the `d` before it |
| `Shift+d` / `Shift+Delete` | delete permanently (no trash), then next; no undo. Acts on the marked images if there are any and then asks first (also for a single marked image that is not the one on screen); the image on screen alone is deleted without a question |
| `Shift+e`      | empty this folder's `.Trash` (confirm dialog; no undo) |
| `Ctrl+r`       | refresh the folder: re-read it and drop the grey placeholders of trashed / deleted images, so the grid closes up |
| `m`            | move marks (or current) → destination popup |
| `e`            | open current image in an external program → popup |
| `!`            | run a shell script → popup (e.g. `usbimport`) |
| `a`            | open / close the **edit panel** beside the image (GEGL) — presets, crop, straighten, rotate, save, revert; in the grid, where an open panel is hidden, `a` goes back to the large view and shows it (it never closes a panel you cannot see) |
| `1`–`8`        | toggle preset N (layered) — **only while the edit panel is open and on screen** (large view); with it closed, or hidden beside the grid, a digit does nothing. The digit also selects that preset's card. Only the first eight rows (the built-ins) have a digit: your own presets, listed after them, are reached with `j` / `k` and `Enter` |
| `j` / `k`      | **edit panel open:** select the next / previous preset card — every row, your own presets after the built-ins included; the list scrolls to keep it in view (a ring marks it; stops at the first and last) — instead of panning (`Down` / `Up` still pan) |
| `Enter`        | **edit panel open:** toggle the selected preset (any row), as a digit does |
| `h` / `l`      | **edit panel open:** lower / raise the selected preset's **strength** one step, turning it on (`Shift`: five steps) — instead of previous / next image; `Left` / `Right` and `Page Up` / `Page Down` still change the image, so flicking through a folder with the arrows never moves a strength. A preset with nothing to tune (Auto-fix, Warm) says so (and that `←`/`→` or `PgUp`/`PgDn` change the image) and changes nothing |
| `c`            | crop tool (GEGL; opens the edit panel first): rectangle overlay; `Enter` applies, `Esc` cancels — see "Crop, straighten & rotate tools" |
| `r`            | straighten tool (GEGL; opens the edit panel first): horizon drag / `h` `l` nudge ±0.5°, `a` auto-crop; `Enter` / `Esc` |
| `]` / `[`      | rotate 90° clockwise / counter-clockwise (GEGL, one-shot; opens the edit panel first; repeat for 180°/270°) |
| `x`            | revert every edit in large view, press again to restore, with the panel open or closed |
| `u` / `Ctrl+z` | undo the last `d` / `m` (restore from `.Trash` or move back); press again to walk back through the earlier `d`s, newest first — **with the edit panel open and on screen, undo the last edit step instead** (see "Undo / redo of edit steps") |
| `Shift+u` / `Ctrl+Shift+z` | redo the edit step undone last (edit panel open, large view only; elsewhere nothing) |
| `o` / `Ctrl+o` | open image dialog (image filter) |
| `Shift+o` / `Ctrl+Shift+o` | open folder dialog |
| `Backspace` / `Alt+Up` | large view, one step per press: close loupe → stop slideshow → cancel tool → close the visible edit panel (keeps edits) → grid (keeps marks and cursor); in the grid, up to the parent folder, bounded by the folder that was opened. Never clears marks or quits; navigating away from an unsaved edit still prompts Save/Discard/Cancel |
| `,` / `Ctrl+,` | preferences (destinations, editors, scripts, presets, sort, …) |
| `F10`          | search the main menu by action or key (the edit entries only in a build with GEGL) |
| `?` / `F1`     | shortcuts overlay |
| `q` | quit |


In fullscreen, `F1` or `?` opens help over the picture and stops a
running slideshow. Use `Ctrl++`, `Ctrl+-` and `Ctrl+0` to change or
reset text size in help and the `F10` menu. `Esc` closes help first.

`Esc` closes the active prompt or loupe, stops a slideshow, cancels
crop or straighten, closes the edit panel while keeping the edit,
clears the name filter, then marked-only mode, then marks,
returns to the grid, then
goes up one folder per press. It stops at the folder you opened.
`Backspace` keeps marks. Use `q` or close the window to quit.

Press `z` to magnify part of a photo, opening the selected image from
the grid if needed. Click or drag over the detail, or use `Alt+h/j/k/l`
to move the loupe. Hold `Space` to compare through the loupe without
losing zoom or pan. Press `z` or `Esc` to close it. The loupe requests a
more detailed edit preview where available
(up to 4096 pixels on the long side). Export uses full resolution.
Opening crop or straighten closes the loupe so the tool owns the drag.

Caps Lock never turns a letter into its Shift chord: with it on, `h` still
moves the crop rectangle (`Shift+h` grows it), `a` is still the tool's
aspect / auto-crop key, `c` still the crop tool — the key table matches a
letter Caps Lock upper-cased as the plain letter. So in the edit panel
`u` with Caps Lock on is still undo, and `Shift+u` (whatever case it
arrives in) redo.

### Edit modes and the key-hint bar

Edit keys are **modal**. Three contexts own keys beyond the table above,
and each owns them only while it is on screen:

| Mode | Live while | Its own keys |
|------|------------|--------------|
| **Edit** | the edit panel is open and on screen (large view), no tool up | `1`–`N` presets — one digit per preset row, at most 8 (the built-ins; rows past them have none) · `j`/`k` select a preset card (any row) · `Enter` toggles it · `h`/`l` its strength, `Shift` five steps (the vi keys only: the arrows stay global) · `u` / `Ctrl+z` undo and `U` / `Ctrl+Shift+Z` redo an edit step (plus the global `c` `r` `[` `]` `s` `x` `Space` `a`/`Esc` it lists) |
| **Crop** | the crop tool is up | `h`/`j`/`k`/`l` move · `Shift+h/j/k/l` grow that side · `Ctrl+h/j/k/l` shrink that side · `a` aspect cycle (free → 1:1 → 3:2 → 4:3 → 16:9 → original) · `Enter` apply · `Esc` cancel |
| **Straighten** | the straighten tool is up | `h`/`l` (and `-`/`+`) nudge ½° · `a` auto-crop · `Enter` apply · `Esc` cancel |

A tool's keys win over the panel's, which win over the global table; a key
none of those modes owns keeps its global meaning. After a tool ends,
`h` adjusts preset strength until the panel closes.
While a mode is active a **key-hint bar** runs
along the bottom of the large view listing exactly that mode's live keys,
e.g.

```
Edit   1–8 presets · j/k select · Enter toggle · h/l strength · c crop · r straighten · [/] rotate · s save copy · x revert · u/Shift+u undo/redo · Space hold: original · a/Esc close
Crop   h/j/k/l move · Shift+h/j/k/l grow · Ctrl+h/j/k/l shrink · a aspect · Enter apply · Esc cancel
```

The bar lists the preset digits that exist: `1–8 presets` with the eight
built-ins, `1/2 presets` or `1 preset` with fewer, no presets segment for
none. Your own presets add rows after the built-ins but no digits — the
bar never promises a `9`; `j/k select` and `Enter toggle` reach them. The bar, the edit panel's button keys, the `?` help, the header
tooltips and the `F10` menu are all generated from `shortcuts.c`'s one
table (rows scoped to a mode, each with a short hint label and, for the
menu, a short label such as *Crop* where the help says "Crop tool (Enter
applies, Esc cancels)"), so they cannot drift from the keys that actually
work. Inside the panel `j`/`k` select a preset card, `Enter` toggles it
and `h`/`l` tune its strength (8i2) — the vi keys only: while the panel
is the key mode the image still changes with `←` / `→` or `Page Up` /
`Page Down`, and `Up` / `Down` and `Shift+←` / `Shift+→` still pan a
zoomed picture; `u` / `Ctrl+z` are the panel's own undo. All of them are
the global keys again the moment the panel closes or hides with the grid.
Under a crop / straighten tool the tool's own `h`/`j`/`k`/`l` and `Enter`
come first; of the keys the tool leaves alone the panel still gets the
digits and `u` (refused with "Finish the current tool first", see "Undo /
redo of edit steps"), but never the selected card's `j` / `k` / `Enter` /
`h` / `l` — a selection or strength moved behind a modal tool would
re-render and record steps behind it; there they keep their global
meaning. `Shift` held on a key that prints nothing (`Enter`, `Esc`, the
arrows) only matters where a mode binds its Shift chord (`Shift+←`
pans); elsewhere it is ignored, so `Shift+Enter` applies a crop and
`Shift+Esc` cancels it.

## Mouse / touch

- Right-click the grid or large photo for the same menu as `F10`.
  This leaves the current selection unchanged. In fullscreen, move into
  the top right of the picture to reveal the menu button. The name
  filter appears above the picture while the header is hidden.
- Search for `mouse` or `chooser` in keyboard help to see gestures and
  the keys that work in the move, program and script lists.
- **Scroll** — `zoom` (default), `pan-when-zoomed`, or `navigate` next/prev
  — `scroll-behavior` setting. In `navigate` a notch is exactly `l` / `h`:
  it stops a running slideshow and goes through the Save/Discard/Cancel
  prompt (the slideshow stop is new with zb2; before it a notch turned the
  page under a running slideshow and left it running).
- **Click-drag** — pan when zoomed in, or position the active loupe.
- **Double-click** — toggle fit ↔ 100% (large view; not while the crop or
  straighten tool or the loupe owns the canvas).
- **Middle-click** — on the highlighted end of a Shift selection, keep
  that whole range. On another thumbnail, toggle its mark. In large
  view, toggle fullscreen.
- **Touch** (large view; zb2, decision #48). None of these touches the
  mouse, the wheel or the `scroll-behavior` setting, and all work the same
  in fullscreen:
  - **Pinch** — zoom around the pinch midpoint (a touchpad pinch too —
    on **Wayland only**: X11 does not deliver touchpad pinch events to
    GTK 4, so under X11 only a touchscreen pinches), through the same zoom
    rule, 2 %–6400 % clamp (widened to the fit ratio) and NaN guard as
    the wheel
    (`src/gesture-math.c`, see "Zoom behavior"). The zoom is absolute from
    where the pinch began, and the picture **moves with the midpoint**:
    the image pixel under the fingers stays under them, so two fingers
    moved together at a constant distance drag the picture, as common
    viewers do. Over a **fitted** picture a two-finger move whose finger
    distance stays within 10 % keeps it fitted (it has nothing to pan, and
    fit must survive for `0`, a window resize and the swipe); pinching out
    and back within that 10 % returns to fit — **where the picture is now**:
    fit mode does not re-centre (a fitted picture may sit anywhere in its
    letterbox, as a one-finger drag leaves it), so the position the
    fingers gave it along the letterbox is kept rather than snapping back
    to where the pinch began; zoom and position are both continuous
    across the band's edge. Past the 10 % the zoom picks
    up **from the edge of that band**, not from where the fingers began:
    the first step out is still the fit size and the picture grows (or
    shrinks) smoothly from there, rather than jumping straight to 110 %
    (90 %) of fit. A pinch that starts while
    one finger is already dragging takes that drag away where the finger
    is — a pan stops; a crop tool lets go and keeps the rectangle as far as it was dragged; a straighten
    tool drops its horizon line **without levelling** (the line was never
    finished — ending it would level by whatever the finger jittered) —
    and the second finger never drags it.
  - **Swipe** — one finger, flicked horizontally: leftward = next image,
    rightward = previous. It must travel ≥ 80 px, end at ≥ 300 px/s in the
    same direction, and stay mostly horizontal (|dy| ≤ ½|dx|); a slower,
    shorter, vertical or reversing drag is not a swipe. It is exactly `l` /
    `h`: a dirty enhance preview raises the Save/Discard/Cancel prompt
    first. It is **refused** while the picture is zoomed wider than the
    window (the same finger is panning it — zoom out or `0` first) and
    while the loupe, crop or straighten tool owns the drag. A flick
    whose finger was already down
    when a running slideshow stepped to the next picture turns **no** page
    when it lands (it was aimed at the picture the slideshow replaced;
    turning again would skip one); the slideshow keeps running, and the
    next flick navigates and stops it as usual. Touch only: a mouse drag
    pans or moves the active loupe or tool.
  - **Two-finger tap** — toggle the info card (`i`). Both fingers down and
    the first one up within 250 ms, the midpoint moving ≤ 20 px and the
    finger distance changing ≤ 10 %; whatever tiny zoom the fingers caused
    is undone, and so is any pan the first finger made before the second
    landed (the view goes back to what it was before the *first* finger
    went down, and the 250 ms and 20 px count from that finger), so a
    fitted view stays fitted. A tap edits nothing either: when its first
    finger had grabbed the crop rectangle, the rectangle goes back to what
    it was before that finger went down. A touchpad pinch is never a tap.
    A new picture on screen mid-pinch (the slideshow, a preview render) ends
    the pinch: the rest of it neither zooms nor taps; a new picture or
    leaving the large view mid-drag ends that drag the same way (a tool
    lets go as on a pinch) — also when the new "picture" is none at all
    (the view blanked between files): the tool still lets go of the line
    or the rectangle it held.

## Zoom behavior

- Fit-to-window is the default on load.
- `0` toggles fit ↔ 100% (double-click also toggles).
- Zoom centers on cursor (mouse) / pinch midpoint (touch) / window center (keys).
  A scroll event does not always carry a pointer position — plain X11 wheel
  events carry none — and zoom then falls back to the **window center** rather
  than to a bogus point. Do not "simplify" that fallback away by ignoring
  `gdk_event_get_position()`'s return value: it writes NaN to its
  out-parameters on failure, and a NaN reaching the pan state makes the image
  vanish for good (hx0). `viewer.c` guards both the scroll centre and the pan,
  and the zoom rule itself (`gesture_math_zoom_about`, shared by the wheel,
  the keys and a pinch) refuses any non-finite input.
- Panning clamps so the image can't drift off-screen.
- Zoom is limited to 2 %–6400 % (`GGAZE_ZOOM_MIN`/`MAX`), except that either
  limit gives way to the fit-to-window ratio when that lies outside it: the
  upper one rises to it — a small enough image in a large window fits above
  6400 %, and clamping to the bare ceiling made zoom-in *shrink* it (jx0) —
  and the lower one falls to it — a 32768 px panorama in a 600 px window fits
  at 1.83 %, and clamping to the bare floor made zoom-out (`-`, the wheel, a
  pinch in) *enlarge* it (zb2). At either end zooming further is a no-op,
  never a reversal — also when a resize moved the fit ratio since the zoom
  was set (a panorama zoomed out to 1.83 % stays there, rather than jumping
  to 2 %, after the window widens; zooming back in, or a two-finger pan's
  wobble, moves it only as far as asked).
- Zoom is in **image** pixels, whatever the texture's resolution: an
  enhance preview is rendered from a copy scaled to the view (8l2,
  [gegl.md](gegl.md) "The live preview renders at display resolution")
  yet stands for the image, so fit, `0`'s 100 % and the crop / straighten
  overlays are the image's. Zoomed past about 1.5x fit, the preview is
  shown **magnified** (soft at a 64 MP photo's 100 %); the saved copy is
  the full-resolution result. The status line says so when a zoom
  crosses into that — *Preview at 17 % resolution — s saves full size* —
  once per crossing (again after a trip back to fit), never at fit and
  never for a full-resolution picture.

## Info overlay (`i`)

`i` shows the card for the image on screen; it hides itself after 5 s, and
`i` again hides it at once. While it is up it **follows the navigation**:
the card goes down the moment the file changes (it never shows one file's
data over another's picture) and comes back for the new image, so `i` once
and then `h` / `l` compares a burst. A status line ("Trashed …", "Cannot
show …") replaces the card.

The card at the top left shows these details where available.
- dimensions, format, file size (the filename is in the window title)
- EXIF: camera, lens, focal length, aperture, shutter, ISO, date taken,
  orientation (auto-applied on load)
- **histogram** of the image on screen: red, green and blue as translucent
  bars over a grey luminance (Rec.709) curve, 64 bins, one shared scale, for
  judging exposure while culling. It is built from the *displayed* texture
  (so an active enhance preview shows the preview's histogram), but only
  when that texture provably belongs to the current file: from the grid, or
  while a cache-miss decode is still in flight (the previous picture stays
  up until the new one lands), the card comes up without a plot rather than
  with another file's. The plot follows the picture for as long as the card
  is up: a decode landing under the card fills its plot in, hold-Space
  swaps the plot to the original's and back, and a preset landing replaces
  it with the new preview's (the old plot is cleared at once, the new one
  is binned in the background), and `t` to the grid under a card takes the
  plot down while the text stays (`t` back fills it in again). The text and
  the auto-hide timer are not touched by any of that.
- **color space** (decision #45): the embedded ICC profile's own name for a
  PNG or JPEG that carries one — `Color space: Display P3 (embedded ICC)` —
  plus `; may be managed on enhance/export` inside the parentheses only
  when this build's enhance path would apply it as far as the headers tell
  (GEGL built in, a local file within the size caps, a JPEG only with the
  `jpeg` feature's libjpeg, a profile the enhancer vets and babl parses that
  is not sRGB and fits the image's colour components). "May": the
  whole-file checks are too slow for the card (docs/gegl.md), so a file
  whose data turns out broken still falls back. A PNG/JPEG with no profile
  reads `sRGB (assumed, no embedded profile)`; a profile container that is
  there but broken (or holds no profile) reads `embedded ICC profile
  unreadable (shown as sRGB)` — never a silent sRGB. WebP/AVIF/HEIF/JXL are
  not searched and read `not read for this format (shown as sRGB)`. The
  profile's name is the file's text: it is shown on one line (control
  characters become spaces) and cut at 64 characters with `…`. Padding
  between JPEG segments (which libjpeg skips) does not make a profile
  "unreadable". The plain large view is not colour-managed by ggaze (it
  shows what the decoder delivers); the enhance preview and the `s` export
  are, with GEGL, for a PNG/JPEG whose profile is not sRGB. **Compare
  semantics:** holding `Space` over such a managed preview shows the
  *managed* original (the file through the same managed decode, no preset),
  so the compare shows only what the presets did; turning the preview off
  (the last preset off, `x`) goes back to the plain, unmanaged view,
  so on a host whose decoder does not apply profiles (fedora:40's native
  loaders; a glycin desktop does apply them) that switch can show a colour
  shift no preset caused — the managed side is the correct one. Until the
  first render of a file lands, hold-`Space` shows the plain view.
Loaded lazily; never blocks display of the pixels. The histogram is gathered
in the same background task as the EXIF text, only once `i` is pressed. The
binning itself is subsampled to at most 512×512 pixels, so that part costs
the same for a 100-megapixel photo as for a small one; the pixels are read
straight out of the decoded texture's own memory (no copy, whatever the
size). A texture in a layout the binner cannot read needs a temporary
copy. Above 32 megapixels (128 MiB), or if that copy cannot be allocated,
the card shows the metadata alone. While the card is up, moving to a new
image updates the histogram as soon as the new texture is available.

## Grid view behavior

- Thumbnails load from the `thumbnail` cache (M7), decoding lazily as cells
  scroll into view; never block the grid on a full decode.
- Trashed (`.Trash`), moved and permanently-deleted items stay in place as
  a **grey box** of the cell's size with a dimmed name and the hint "Press
  Ctrl+r to refresh", so the grid does not reflow under the cursor
  while culling; `Ctrl+r` (or *Refresh folder* in the menu) closes the grid
  up. The **Hide trashed items** preference leaves them out from the start.
- `h`/`l`/`j`/`k`, arrow keys, `g`/`G`, and click all move the cursor: `h`/`l` prev/next cell, `j`/`k` row
  down/up. `Enter` opens large; `d`/`D` work here too.
- Re-sorting (name / modification time / size) reflows the grid and keeps the
  current image visible.
- **Resizable thumbnails**: `+`/`-` grow/shrink the thumbnails, and the grid
  auto-reflows (GtkFlowBox) to fit the window — more columns when
  small, fewer when large. Size persists in GSettings (`thumbnail-size`) and
  is restored on next launch; `0` resets to default.
- Marks: `v` keeps a live Shift range. Otherwise it toggles the mark of the current cell (an accent frame and
  tint); `Shift+v` range-marks from the last mark (and says so when there
  is none); `Ctrl+a` marks all; middle-clicking the active endpoint keeps the range. On other cells it toggles a mark.
  `d`, `Shift+d` and `m` all act on the marked set, or on the current image
  when nothing is marked.

## Selection & moving

- **Marks** are a lightweight multi-select, shared by grid and large views.
  Toggle with `v`, range with `V`, all with `Ctrl+a`, clear with `Esc`.
- **Review** with `Ctrl+m`. Folders disappear and both views show only
  marked photos matching the current name filter. Unmark one with `v` to
  remove it from the review. Press `Ctrl+m` again to leave the review,
  even after removing the last mark. Marks hidden by the name filter
  still count for move, trash and export.
- **Direct moves** use `Alt+1` through `Alt+9` in destination order.
  Press `,`, `Ctrl+2`, then `Alt+1` in Preferences to add a destination.
  Use `./Keep` or `./Picks/Print` to create subfolders beside the source
  images, or an absolute path for one fixed folder. Relative paths require
  the leading `./` and reject empty components, `.`, `..` and symlinks.
- **`m` → move popup**: a small popover listing the configured destinations.
  Each entry shows an auto-assigned hotkey in order — `1`, `2`, `3` … (then `0`,
  then `a`-`z`). Example:
  ```
  Move 3 images to:
   1  irregular ninja
   2  alt irregular ninja
   3  something else
  ```
  Press `2` to move to "alt irregular ninja"; `Esc` cancels. Destinations
  are configured in Preferences (`,`) as an ordered list of name → path pairs.
- **Move semantics**: `g_file_move` (rename on same filesystem, else copy +
  delete). On name collision in the destination, suffix `-1`, `-2`, …. After
  a move, moved files stay listed but **dimmed** (`navigator_mark_removed`),
  mirroring trash — the navigator does not drop them and the grid does not
  remove their cells; the large view just advances past them and the counter
  updates. A move stops at the first file that will not move, and "moved"
  is what the mover moved: a target that had already vanished is reported as
  a failure ("Move to X failed: …", or "Moved 1 of 2 images to X; then
  failed: …"), records no undo of its own, and only has its cell dimmed if
  it still had one. A move that moves **nothing** (a read-only destination,
  a file that is gone) leaves the undo of the move before it in place: `u`
  still takes that one back.
- **Undo**: `u` undoes the last `d` (restore from `.Trash`) **or** the last
  `m` (move the set back to their original paths), whichever happened more
  recently — and **repeated `u` walks back**: every `d` of this folder
  session is a step (a marked set binned with one `d` is one step), so
  `d d d` then `u u u` brings all three back, newest first. The status line
  names what came back: "Restored IMG_0003.jpg from Trash", "Restored 5
  images from Trash", "Move undone". Trash undo is a stack of at most 64
  steps; **move undo is one level** (a new move replaces the record of the
  one before). A move sits in that order where it happened: `d` · `m` · `d`
  undoes as trash, move, trash. Reopening a folder gives both trash and move
  a fresh undo state for that folder, so `u` never reaches back into a
  folder you've since navigated away from, and Empty Trash clears the trash
  steps (one that fails part-way — "Empty Trash failed after N: …" — keeps
  the steps for the files it left in `.Trash`). With nothing left, `u` says "Nothing to undo" — or, when `.Trash`
  still holds files it cannot reach (binned before the folder was opened, or
  more than 64 steps ago), "Nothing more to undo — N earlier images are still
  in .Trash". An undo puts back **every file that will go back**: one that
  will not (its name is taken again, its copy is gone) does not stop the
  others and is named in the status line ("Restored 2 images from Trash, 1
  failed: c.jpg: …", "Undo failed: c.jpg: …"). It stays undoable but steps
  aside: the next `u` goes on with the earlier steps and the other engine,
  and retries it last — so one stuck file never hides the rest behind it.

## Copy to clipboard

- **`Ctrl+c`** (or menu *Copy*) puts the current picture on the clipboard so
  you can paste it into other apps (Katogram, GIMP, chat clients) — like gthumb.
- **No marks** → copies the **displayed** image **pixels** as PNG (modified
  if a preview is active — at the preview's display resolution, since the
  live preview renders a scaled copy (8l2), and the status line says so
  with the size, *Copied edited preview (1600×1200) — s saves full size*;
  `s` saves the full-resolution edit — else original, *Copied image*) via
  `GdkClipboard` +
  `GdkContentProvider` for `image/png`; pastes as an image. Decoding runs in a
  `GTask` thread so the UI doesn't block.
- **Marks present** → copies the marked **files** as `text/uri-list` (plus a
  `text/plain` path list), so file-aware apps and file managers can paste them.
- A toast confirms ("Copied image" / "Copied 3 images").

## Opening in an external program

- **`e` → external-program popup**: same popover pattern as `m`. Lists the
  configured programs, each with an auto-assigned hotkey (`1`, `2`, … then `0`,
  `a`-`z`). Example:
  ```
  Open IMG_0001.jpg in:
   1  GIMP
   2  ImageMagick identify
   3  Nomacs
  ```
  Press `2` to launch that program with the current image's path; `Esc`
  cancels.
- Acts on the **current image** (the **original file on disk**, not the
  preview). To open the modified version, export it first (`s`).
- Programs are configured in Preferences (`,`) as an ordered list of
  name → command pairs. The command uses freedesktop `Exec` placeholders:
  `%f` = the single current file path (e.g. `gimp %f`, `identify %f`); a
  command that names no `%f` gets the path as its last argument (`gimp`
  opens the image too). A started program is confirmed ("Opening IMG in
  GIMP…"), since a heavy editor takes seconds to show a window.
- Launch is **detached and non-blocking** (GSubprocess); ggaze stays
  responsive and the image stays open. Failures show a toast.

## Running shell scripts

- **`!` → scripts popup**: same popover pattern as `m`/`e`. Lists the
  configured shell scripts, each with an auto-assigned hotkey (`1`, `2`, …
  then `0`, `a`-`z`). Example:
  ```
  Run script:
   1  usbimport (import from camera)
   2  build contact sheet
  ```
  Press `1` to run that script; `Esc` cancels.
- Scripts run **asynchronously** via a shell (`/bin/sh -c`), so pipes,
  redirection, and `~/` expansion all work. ggaze never blocks on them; a
  toast shows "running usbimport…" while it runs.
- Placeholders: `%f` = current image path, `%d` = current folder (e.g.
  `~/scripts/usbimport %d`, or just `~/scripts/usbimport` with no args).
  The paths reach the script as shell arguments, never as script text, so
  a file name cannot inject anything; write `%f` bare or inside your own
  quotes (`"%f"`, `'%f'`) — it is one argument either way. `%%` is a
  literal `%`.
- On completion, ggaze **rescans the directory** (scripts like `usbimport`
  add files); a toast reports success/failure and the exit status, and
  on a failure the first line the script wrote to stderr ("Script 'x'
  failed (exit 1): convert: no such file"). The script's stderr is
  collected in an unlinked temp file -- not a pipe, so a child left running
  in the background does not hold the result up -- and passed on to
  ggaze's own stderr when the script exits (up to 64 KiB).
- Scripts are configured in Preferences (`,`) as an ordered list of
  name → command pairs (`a(ss)`), separate from `editors`.

## Quick enhance (GEGL, optional)

- **`a` → the edit panel**: a narrow column *beside* the large view,
  inside the main window (switching to the large view first if needed) —
  no second window, no popover. The image keeps the whole viewer. It is the
  **one home of every edit**, compact enough that all eight built-in
  presets show without scrolling in a 1280×800 window (your own presets
  add rows below them, and the preset list scrolls). The controls appear
  in this order, with shortcuts on the buttons.
  - **Title row** — just *Edit* (the window title already names the file)
    and a flat close button `a/Esc ✕` (tooltip "Close (a/Esc)").
  - **Original** — hold this row with the primary mouse button or hold
    `Space` to compare. Release to return to the edit. Use `x` to revert.
  - **Presets** — one **row card** per preset: the eight built-ins, then
    **your own** from Preferences in their Preferences order (ai2), at
    most 32 rows in all (24 of yours; Preferences refuses more). The first
    eight rows carry their digit (`1`–`8`). User presets show a `j/k · Enter`
    badge. Each row shows a thumbnail of the preset applied alone, its name,
    its **strength** when it has one to tune (`+0.5`, `1.3`; 8i2), and a
    check mark. An enabled preset's row is **highlighted and checked**; the
    **selected** row (`j`/`k`, a digit, a click) wears a **ring**, a
    different mark from the on state, and under it — for a tunable preset
    — its **strength slider** (the preset's own range, a tick at the
    default; one slider at a time, so all eight rows still fit).
    Preferences can turn the thumbnails off for label-only rows. The
    thumbnails render **after** the large preview (8l2): opening the panel
    and pressing a preset at once shows the preview first, the cards a
    moment later — they are cut from the preview's scaled source, so they
    cost no decode of their own; a preview dropped before it lands (`x`,
    `u` back to no edit, the save prompt's Discard) lets them start at
    once. The rows and the Original always show the
    **untransformed** image —
    they are references for the colour presets alone and ignore a crop,
    straighten or turn. More presets than fit the window **scroll** — only
    the preset list: the title, Original, Transform and the actions below
    never move — and `j` / `k` scroll the selected row (with its slider)
    into view.
  - **Transform** — one row of four icon buttons with key badges and
    tooltips: crop `c`, straighten `r`, rotate left `[`, rotate right `]`
    (the same actions as the keys).
  - **Save state and actions** — one line saying *No edits yet*, *Unsaved
    edits · original kept* or *Saved as …*, and *Saving
    IMG_0001-enhanced.jpg…* for as long as an export runs (2o4; an export
    is finished even if the window is closed over it, docs/gegl.md) —
    followed by *· rendering…*
    while a preview render has been pending for more than 300 ms (8l2;
    a *Rendering…* pill with a spinner also shows over the top of the
    view, with or without the panel, and both go when the render lands,
    fails or is superseded) — then **Save copy** `s` (naming
    the file it will write, `as IMG_0001-enhanced.jpg`) beside **Revert**
    `x`, and under them **Undo** `u` and **Redo** `Shift+u`, each
    insensitive while there is nothing to undo / redo.

  Example:
  ```
  Edit                       a/Esc ✕
  [thumb] Original
          Hold here or Space
  PRESETS
  [thumb] 1  Auto-fix             ✓   <- on: highlighted + checked
  [thumb] 2  Brightness    +0.8   ✓
  [thumb] 3  Contrast       1.3
 ([thumb] 4  Saturation     1.6   ✓)  <- selected: a ring ...
   ━━━━━━━━━━━━━━━━━━━●━━━━━━━          ... and its slider
   …
  [thumb] 8  Denoise          4
  [thumb] Film look  j/k · Enter  ✓
  [thumb] Punch  j/k · Enter  1.3
  TRANSFORM
  [✂ c] [⟳ r] [↶ [] [↷ ]]
  Unsaved edits · original kept
  [⤓ Save copy   s] [⟲ Revert x]
     as IMG_0001-enhanced.jpg
  [↶ Undo      u] [↷ Redo Shift+u]
  ```
  While the panel is open the key-hint bar under the image lists its keys
  (see "Edit modes and the key-hint bar"). Presets are **layered**:
  pressing `1` toggles "Auto-fix" on as a **non-destructive live preview**,
  and `2` composes "Brightness" on top of it — press either again to toggle
  it back off. The digits are the **panel's keys**: with the panel closed
  they do nothing, so no edit can change without the panel showing it. A
  hotkey/card click does **not** close the panel (toggling combinations
  while comparing is the point); `Esc`, re-pressing `a` or the close
  button closes it and **keeps** the edit on screen — `Esc` never
  discards. Closing the panel while a crop or straighten tool is up (its
  close button, the menu) cancels the tool first, as `Esc` would, so no
  tool is ever left running without the panel. **`x`** (or *Revert*)
  drops every edit in large view. Press `x` again or click *Restore*
  to recover the edit on this photo. The shortcut works with the panel
  closed. `c`, `r`, `[` and `]` open
  the panel first when it is closed, then act. The panel stays open across
  navigation (re-previewed and its Save target renamed for the new image)
  and is **hidden** with the grid, back with the large view — while hidden
  it is no key mode: digits do nothing, `x` says it works in the large
  view, `Esc` goes straight on to the grid's marks / parent-folder steps.
- **Preset strength (8i2).** A preset may have **one tunable number** —
  Brightness's exposure, Contrast's contrast, Saturation's scale, Cool's
  exposure, Sharpen's amount, Denoise's iterations (Auto-fix and Warm have
  none). With the panel open, `h` / `l` lower / raise the **selected**
  preset's strength one step (`Shift`: five) along the grid its slider
  snaps to,
  within its range, and **turn it on** if it was off; its card and slider
  show the value, the status line says it (*Brightness +0.6*, or
  *Brightness is at its maximum (+2)*), and the title names it when it is
  not the default (`… · Auto-fix, Brightness +0.6`). A mouse user drags
  the selected card's slider instead (clicking a card toggles and selects
  it, showing its slider); the value snaps to the preset's steps. On a
  preset with nothing to tune `h` / `l` say *Auto-fix has no strength to
  adjust (on / off only — Enter toggles it; ←/→ or PgUp/PgDn change
  image)* and change nothing. The mouse wheel over a slider scrolls the
  cards, never the strength. The
  strength is part of the edit: the render (coalesced while `l` is held —
  the one in flight and one more, the last value always lands), `s`'s
  export, the saved / dirty rule (a strength moved off the saved value is
  unsaved, moved back saved again; only presets that are on count — a
  tuned preset switched off is no unsaved change) and undo all include
  it; a run of `h` / `l` presses on one card undoes as **one step**
  (another card, a save or closing the panel ends the run, so undo can
  stop at the saved value), as does one drag of the slider. A
  Preferences change keeps every strength (see "Editing your presets
  while they are on" below). Every preset is back at its **default** on another image and
  after `x`. The cards' preview thumbnails show each preset at its
  default. The **selection** is not an edit: it survives navigation and
  undo never moves it.
- **Undo / redo of edit steps.** With the panel open and on screen, `u` /
  `Ctrl+z` (or *Undo*) undo the last **edit step** and `U` /
  `Ctrl+Shift+Z` (or *Redo*) redo it; the status line names it — *Undid:
  Auto-fix on*, *Redid: crop*, *Undid: rotate right*, *Undid: straighten
  1.0° CW*, *Undid: Brightness +0.8*, *Undid: revert all* — or says
  *Nothing to undo* / *Nothing to redo*. An edit step is a preset toggled
  (digit, card or `Enter`), a run of strength steps on one card (`h` / `l`
  pressed any number of times, or one slider drag; another card, another
  kind of step or a new drag starts a new one), one quarter
  turn (each `[` / `]`), a crop applied with `Enter`, a straighten applied
  with `Enter` (one step, however many nudges it took), and **`x`** — so a
  revert is undoable. A second `x` undoes only a revert at the top of
  the current photo's history. In the panel, `u` right after `x` also
  puts every edit back at once.
  Opening or cancelling a tool is no step. A new step after an undo drops
  what could have been redone; the history keeps the last **64** steps,
  forgetting the oldest. It belongs to **the image**: another image (a
  navigation, an open, the folder running on), the Save/Discard gate's
  *Discard* and the slideshow's silent discard all
  clear it — only `x` is itself a step. A render that **fails** (a user
  preset naming an operation that is not installed, say) undoes the step
  that could not be rendered and keeps the rest — *Edit failed: preset
  'Punch': no GEGL operation 'gegl:saturaton' — fix the preset in
  Preferences (,)* — where it used to drop the whole edit and its history
  under a bare "Enhance failed"; only with no step to go back to is the
  edit dropped. Undo and redo put the whole edit
  state back through the same live-preview path a toggle takes, so the
  saved / dirty rule holds exactly: stepping back to the combination `s`
  wrote is *saved* again (no prompt on moving on), stepping off it is
  unsaved. Under a crop or straighten tool `u` / `U` are **refused** with
  "Finish the current tool first (Enter applies, Esc cancels)", like `[` /
  `]`: the tool's own nudges are not steps, and cancelling the tool on a
  `u` meant as "take my last nudge back" would silently drop the whole
  rectangle or angle. A preset toggled *under* a tool is a step that
  records the transform the tool started from, never its unapplied
  working angle. Outside the panel — closed, or hidden with the grid —
  `u` / `Ctrl+z` undo the last trash or move exactly as before, and the
  menu's *Undo edit* / *Redo edit* only say where they work.
- **Hold `Space`** shows the original; release shows the current edit — with
  or without the panel.
- **The preview renders at display resolution** (8l2, decision #53): the
  edit is rendered from the image scaled to about 1.5x the view's fit
  size (decoded once per image, or taken from the picture already on
  screen), so a key press updates a 64 MP photo in ~0.1 s instead of
  ~10 s; `s` and the save prompt's Save export at full resolution,
  unchanged. Blur and sharpen radii are scaled with the preview, so
  Sharpen looks as it will in the saved copy; Denoise's iteration count
  is not (it looks a little stronger on the preview). Details:
  [gegl.md](gegl.md) "The live preview renders at display resolution".
- Presets are GEGL op graph strings, the built-ins included (Brightness =
  `gegl:exposure exposure={s:0.5:-2..2:0.1}`; the full table is in
  [gegl.md](gegl.md) "Built-in presets"). User presets are configured in
  Preferences (`,`) as `enhance-presets` (`a(ss)` name → gegl-graph); one
  number in a graph may be marked tunable with
  `{s:DEFAULT:MIN..MAX}` or `{s:DEFAULT:MIN..MAX:STEP}` (C-locale
  numbers; the step defaults to a twentieth of the range), which gives the
  preset its card value, slider and `h` / `l` — a graph without one is on /
  off only, exactly as before. The preset editor checks the whole graph
  as the edit panel would run it and says what is wrong on its hint line
  (an operation that is not installed or is not a filter, an unknown
  property, a value that is not one — `1,5` — or lies outside the
  property's range; [gegl.md](gegl.md) "A graph is checked while its chain
  is built"). It explains the placeholder syntax and
  refuses a malformed placeholder with the reason (a second one, a missing
  field, an empty range, a default outside it, a step that is not
  positive). Each of your presets is a **row of the edit panel** after
  the built-ins, in the editor's order: `j` / `k` select it, `Enter`
  toggles it, `h` / `l` and its slider tune it, and it is in the title,
  the save state and undo exactly like a built-in (ai2). The panel holds
  32 rows, so **24** presets of yours: at that many the editor's *Add* is
  insensitive and says why, and an entry stored past it (written with
  `gsettings`, say) is listed as *Ignored*.
- **Editing your presets while they are on (ai2).** Preferences applies
  every change at once, and the edit on screen follows **its presets**,
  not their row numbers: each preset keeps its on / off, strength and the
  selection in whatever row it moves to. A preset is the same one when it
  has the same name and graph; else the same name (its graph edited —
  a kept strength is clamped into the new range); else the same graph
  (renamed). So adding, moving, editing or renaming one never turns
  another on or off, and a **removed** preset simply drops out of the
  edit. The undo history is carried along the same way (a step that only
  toggled a removed preset goes with it) rather than cleared, so the
  steps taken before still undo. The picture renders again only when what
  it runs changed — an enabled preset edited or removed, two enabled ones
  swapped; a copy saved earlier stays *saved* only while it still renders
  the same (otherwise the state is unsaved, and moving on prompts). An
  edit of both the name and the graph at once reads as a removal plus a
  new preset. Hiding built-ins you never use is not offered: their rows
  and digits stay fixed, which keeps `1`–`8` meaning the same everywhere.
- Applying the enabled preset chain runs off the GTK main thread (a GTask
  worker); the UI stays responsive while GEGL processes, and a newer
  toggle/navigation/discard supersedes a still-in-flight one (last-write-wins
  — its result is dropped when it lands).
- **`s` / `Ctrl+s`** (or the panel's *Save copy* button, or menu *Save
  edited copy*) writes the enhanced result to `<name>-enhanced.<ext>`, or
  `<name>-enhanced-1.<ext>`, `-2`, … if that name is already taken (same
  collision convention as the move popup) — the **original is never
  touched**. JPEG, PNG and WebP keep their extension. DNG and RAF produce
  a JPEG, as in `IMG_0001.DNG` → `IMG_0001-enhanced.jpg`. ggaze **never
  auto-saves**. After a successful save, the preview stays on screen and
  moving on no longer prompts. Press `s` again to export another numbered
  copy. Changing the enabled presets, their strengths or the transform
  makes the preview unsaved. Returning to the exact combination on disk
  restores the saved state.
- **Dirty state + prompt on navigate:** an active enhance preview that has
  not been exported since its last change is "dirty". Navigating to another image (`h`/`l`/`g`/`G`/scroll),
  picking a different image in the grid (double-click/Enter, middle-click
  mark, `j`/`k` cursor move, or toggling back to large on another cell),
  typing a filename filter that hides the current image,
  trashing/deleting/moving the current file (`d`/`D`/`m`), opening a
  different file/folder (`o`, drag-and-drop, `F10` → Open image), or quitting —
  either via `q` **or** the window manager's close button / Alt+F4 —
  with a dirty preview prompts **Save** (export the copy, then proceed),
  **Discard** (drop the preview, proceed), or **Cancel** (stay). If the
  export **fails** (read-only folder, full disk, ...), Save behaves like
  Cancel plus an error message: the preview is kept and nothing proceeds, so
  an unwritable destination can never cost the enhancement. `s` clears
  dirty by putting the work on disk (see above); toggling every preset back
  off, or `x` / *Revert* in large view, discards it directly
  (explicit, no prompt). `Esc` and `0` never do. Starting a slideshow over an unsaved edit asks like any
  other way of leaving the image; its auto-advance is the one exception: it discards a dirty
  preview silently rather than blocking on a prompt no one is there to
  answer.
- **One prompt at a time, and it decides for the image it named.** Only one
  Save/Discard/Cancel dialog is ever up per window. Most triggers are input
  and the modal grab swallows them anyway, but three are not: Alt+F4 / the WM
  close button, a single-instance `ggaze <file>` arriving over D-Bus, and a
  drag-and-drop. Those are **queued**, not stacked and not dropped — one slot,
  newest wins, with a status line saying so. Answering **Save** or **Discard**
  performs the original action and then retries the queued one through the same
  gate; **Cancel** means "stay here, keep the preview", so the queued request is
  discarded too (again with a status line). Repeated Alt+F4 therefore still
  produces exactly one dialog and one quit. The one answer that proceeds and
  still drops the queue is a **quit**: by the time the queued request would
  run, the window is already closing, and a closing window can honour no
  request — so it is discarded (and logged) rather than half-run against a
  dead window.
- The action is bound to the image the prompt was **raised for**, not to
  whatever is current when it is answered. That distinction is real: GTK4
  modality is input-only, so the slideshow timer and the folder's file monitor
  keep running behind the dialog. They can move to the next image, and — via
  the rescan the monitor triggers — **prune marks** whose file has left the
  folder. `d`/`D`/`m` therefore capture the whole target set at key-press time,
  including the choice of marks or current image. `D` with one file marked
  deletes that file or nothing, never "whatever is current now because the
  mark disappeared", and three marks still ask the >1-mark confirmation even
  if two of them vanish while the prompt is up. Answering Discard can never
  trash, delete or move a file the user did not pick, and a captured target
  that no longer exists is refused with a status line instead of failing
  silently. Trashing, deleting or moving a target set that does not contain
  the current image does not advance the cursor, so nothing is skipped
  unseen. If the preview itself is
  gone by the time Save is pressed, ggaze reports "nothing to save" and still
  performs the action rather than silently doing neither.
- Browsing uses the ordinary image loader. GEGL renders the edit previews,
  preset cards and exports. Without GEGL, the menu and `?` omit editing
  actions. Pressing `a`, `c`, `r`, `[`, `]`, `s` or `x` reports that editing
  is unavailable. Digits do nothing and `u` / `Ctrl+z` undo file operations.
  See [gegl.md](gegl.md).

## Crop, straighten & rotate tools (GEGL)

Non-destructive, like enhance — they add ops to the same live preview graph
(compose order, decision #35: colour presets → rotate 90° → straighten →
crop); `s` exports the composed result and navigating away prompts
Save/Discard/Cancel exactly as for a preset. The title names what is on
screen (`… · Auto-fix · 90° CW, crop`). Large view only; in the grid `c`,
`r`, `[` and `]` first open the highlighted image large, and they open the
edit panel first when it is closed (its *Transform* buttons are the same
actions). If GEGL is not built in, all four report "Editing is not available in this build (compiled without GEGL)", and neither the menu nor the `?` help lists the edit entries.
While a tool is up the key-hint bar under the image lists its keys.

- **`c` → crop tool:** a rectangle overlay on the image (outside dimmed,
  rule-of-thirds lines, corner handles), starting as the whole image — or as
  the crop already applied, so it can be adjusted rather than redrawn. A crop
  that a straighten has pushed entirely outside the view crops nothing, so
  the tool starts from the whole image again then (never from a sliver
  clamped into the border).
  - Mouse: drag inside to move, drag an edge or corner to resize.
  - Keyboard: `h`/`j`/`k`/`l` move the rectangle; `Shift`+`h`/`j`/`k`/`l`
    **grow** the side the key points at (`Shift+h` moves the left edge out,
    `Shift+l` the right, `Shift+k` the top, `Shift+j` the bottom),
    `Ctrl`+`h`/`j`/`k`/`l` **shrink** that side (moves it in) — all four
    edges alike, 1 % of the image's shorter side per press. `a` cycles the
    aspect lock **free → 1:1 → 3:2 → 4:3 → 16:9 → original (the image's own
    shape) → free**, each the largest such rectangle centred inside the
    rectangle as it was before the run of `a` presses (so cycling never
    shrinks it, and coming round to *free* gives that rectangle back); the
    status line names the lock and the next one (`Crop aspect: 1:1 (a:
    next is 3:2)`). *Original* comes last because the tool starts on the
    whole image, where it changes nothing — as the first press it made `a`
    look dead. The digits are not crop keys (`0` is zoom, `1`–`8` the
    panel's presets).
  - `Enter` applies (`gegl:crop`; a rectangle still covering the whole image
    removes the crop), `Esc` or `c` again cancels and restores. `Enter` and
    a drag are refused while `Space` holds the original ("Release Space
    first") or the preview under the rectangle is still rendering ("Preview
    still rendering"); the rectangle is hidden meanwhile, and a refused drag
    grabs nothing, so the gesture cannot go on once the preview is back.
  - While the tool is open the image is shown **without** its crop so the
    rectangle can be adjusted — but the crop already applied still counts:
    `s` inside the tool exports the cropped copy and navigating away still
    prompts for it. A saved crop stays saved through `c` / `Esc`.
- **`r` → straighten tool:** level the horizon; a grid overlay helps.
  - Mouse: drag a line along the horizon; the image rotates to level it
    (the angle adds to the current one).
  - Keyboard: `h` / `-` nudge counter-clockwise, `l` / `+` clockwise, by
    0.5°, within ±45°; `a` toggles the auto-crop of the rotated corners
    (default on, decision #35; off keeps the whole rotated bounding box —
    the preview then shows **transparent** corners while a JPEG export gets
    **black** ones, since JPEG has no alpha; a PNG export keeps them
    transparent). The auto-crop trims one extra pixel per side so every
    kept pixel is opaque; that needs an image whose inscribed rectangle is
    at least 3 px per side — straightening anything smaller (a 3×2 at 45°)
    is not meaningful and may keep translucent edge pixels.
  - Every change renders live (`gegl:rotate` about the centre); holding a
    nudge key queues one re-render, not one per repeat. `Enter` keeps it,
    `Esc` or `r` again restores the angle the tool started with. A crop
    already applied follows the changing image: its rectangle is kept whole
    and re-centred on the centre the straighten turns about, and only the
    part of it inside the straightened image is cropped (in the preview and
    the export). So a rectangle touching the border is never eroded — nudge
    away and back and the crop is exactly what it was, unconditionally: when
    nothing of it lies inside the image at the new angle it is kept but
    crops nothing, the title says `crop (outside view)`, the status line
    says so, and `s` exports without a crop until a nudge back (or `Esc`)
    brings the image back over it.
  - A horizon drag is measured on the picture on screen, so it is refused
    (with a status line) while a render is still pending after fast nudges
    ("Preview still rendering") or while `Space` holds the original
    ("Release Space first"); repeat the drag once the preview is back.
- **`[` / `]` → rotate 90°:** one-shot, no overlay — `]` clockwise, `[`
  counterclockwise; repeat to reach 180°/270°, four presses are the original
  again. Non-destructive (`gegl:rotate`, an exact pixel permutation); a crop
  already applied turns with the image.
- The tool keys are **modal**: while a tool is active they belong to it
  (`h` moves the rectangle instead of going to the previous image), the
  other tool's key and `[`/`]` are refused until `Enter`/`Esc`, and any key
  not listed keeps its usual meaning. Navigating away (opening another file
  or folder with `o`/`O`/a drop included — the open runs the same reset a
  navigation does, whichever position the file sorts to), or leaving the
  large view, ends a tool without applying it — leaving the large view is
  an `Esc`:
  a nudged straighten goes back to the angle it started with, the crop
  tool's rectangle is dropped and the crop already applied stays. So does
  discarding the preview
  under it — `x` / *Revert*, the gate's Discard, the slideshow's
  auto-advance — and a render that failed under it, which drops what the
  tool had not applied and keeps the edits made before it: the tool is
  gone before the transform is reset, so nothing it was editing can come
  back on a later nudge or `Enter`. `?` lists the tool keys under *Crop tool (c)* and
  *Straighten tool (r)*; the key-hint bar lists them while the tool is up.
- The crop rectangle is drawn over, and its drags measured on, only the
  exact picture rendered for the current state (not merely one of the same
  size): after `]` `]` then `c`, or a preset toggled with the tool up, the
  rectangle appears — and `Enter` is accepted — once that render is on
  screen.
- All compose with enhance presets in the same preview graph; hold `Space`
  compares against the original as usual.

## Compare original vs modified (hold)

Enhancing or undoing an edit preserves zoom and pan. Press `0` from
manual zoom to fit the picture again. Move the pointer over the photo
while holding `Space` for a vertical split. The original is on the left,
the edit on the right. Release to return to the full edit.

- **Hold `Space`** to momentarily show the **original** image; **release** to
  return to the **modified** (preview-graph) image — a quick before/after to
  decide whether to `s` save. Only meaningful when a preview (enhance / crop /
  straighten / rotate) is active; otherwise original == modified, no-op.
- Large view only. Works with or without the edit panel open; the panel's
  key-hint bar names it. The comparison preserves zoom, pan and loupe position.
- A preview rendered from a scaled copy (8l2) is compared with that copy
  itself — the same resolution and the same (colour-managed or not)
  decode — so the before/after differs only by the edit, not by
  sharpness.
- On an animated GIF/WebP the modified image is a still of the first frame;
  a full-size comparison can replay the original animation, while a
  scaled comparison uses the unedited first frame.

## Hotkey visibility

Hotkeys are not hidden — each is printed on the element it triggers:

- **Menu items** show their keys beside the action name. For example,
  *Copy* lists `y` and `Ctrl+c`, and *Save edited copy* lists `s` and
  `Ctrl+s`. The `?` help gives longer descriptions.
- **Header-bar buttons** show a key beside the icon and all bindings
  in the tooltip.
- In the unsaved edit dialog use `Alt+c` to cancel, `Alt+d` to discard
  or `Alt+s` to save a copy. Confirmation dialogs show `Alt+d` for delete
  and `Alt+e` for empty trash.
- In Preferences use `Ctrl+1` for General and `Ctrl+2` for Commands.
  In Commands, `Alt+1` through `Alt+3` add a destination, program or script.
  With GEGL, `Alt+4` adds a preset.
  Focus an entry and use `Alt+e` to edit, `Alt+k` or `Alt+j` to move it
  or `Alt+r` to remove it. In the form use `Alt+n` for the name and the
  displayed shortcut for the value. `Enter` confirms and `Esc` cancels.
- **Keyboard hints** are on by default. Change `show-hints` with `F3`,
  the main menu or Preferences. Hiding hints leaves action names,
  warnings, explicit help and keyboard commands available.
- **Popup** entries (move / open-in / scripts) and the edit panel's
  preset cards lead with the hotkey: `1  irregular ninja`, `1  GIMP`,
  `1  usbimport`, `1  Auto-fix`; the panel's other buttons carry a key
  badge (`✂ c`, `Save copy   s`, `Revert   x`, `a/Esc ✕`).
- **Key-hint bar**: while the edit panel or a tool is active, a bar under
  the image lists that mode's live keys (see "Edit modes and the key-hint
  bar").
- **Shortcuts overlay** (`?`) includes the viewer, editing tools, RAW
  workflow, search controls, dialogs and Preferences. Dialog-specific
  shortcuts only apply in their own dialog.

## Reachability (keyboard + GUI)

Use the keyboard or click a header button or menu item. The header shows
these shortcuts.

| Element            | Hotkey        |
|--------------------|---------------|
| prev / next        | `h` / `l` or `←` / `→` while editing |
| toggle grid/large  | `t`           |
| loupe              | `z`           |
| slideshow          | `F5` / `Shift+s` |
| fullscreen         | `f`           |
| help button        | `?` / `F1`    |
| app menu           | `F10`         |

App menu (via `F10`) items — each reachable by arrows + `Enter` and by
click, each labelled with its keys. The menu includes Open image, Open
folder, Export RAW to JPEG, Refresh folder, Back one step, Back / parent folder · Copy,
Move, Open in external program, Run script, Edit panel, Batch enhance JPEGs,
Repeat last saved presets, Crop, Straighten,
Rotate left / right, Save edited copy, Revert or restore edits, Undo / Redo edit
· Direct moves to the first nine configured destinations by name
· Trash, Delete permanently,
Undo, Empty Trash · First / Last image, Mark / unmark or keep range, Mark range, Mark all,
Clear all marks, Show marked only · Previous / Next image, Toggle large / grid,
Filter by name, Compact grid, Fullscreen, Slideshow, Info overlay,
Square loupe, Smaller loupe, Larger loupe, Zoom in / out,
Fit / 100% · Toggle keyboard hints, Preferences, Help · Keyboard shortcuts and mouse, About ggaze, Quit.
`_MENU_SECTIONS` in `window.c` lists the fixed actions. Direct moves use
the destination names and order from Preferences. The shortcuts table
supplies the keys for both. Adjust sort order, background colour and
the hide-trashed toggle in Preferences.
The move popup and all dialogs (open, preferences, shortcuts overlay) are
likewise fully operable by keyboard and by mouse.

The tool bar under the image has clickable **Aspect** for crop,
**Left**, **Right** and **Auto-crop** for straightening, and **Apply**
and **Cancel** for both. Each button shows its primary shortcut.

## Self-documenting

The UI explains itself; the manual is a bonus, not a requirement.

- Hotkeys are printed on their elements (see Hotkey visibility).
- A tooltip on every header-bar button (name + keys); every menu item
  carries its keys in its label.
- `?` opens searchable shortcut help. Dialogs show their local shortcuts.
- The header shows `n / total` + filename (+ `N marked` when marks exist);
  the grid greys out trashed/deleted items and frames marked ones; the move
  popup shows each destination's hotkey and the count being moved ("Move 3
  images to:").
- The info overlay (`i`) shows EXIF, format, and size on demand.
- Empty states ("no images in this folder") and toasts ("Moved 3 → irregular
  ninja", "Undo") narrate every side-effect.

If a user can't tell what a key or button does by looking, that's a bug.

## Culling workflow notes
- `d` moves the file to `<folder>/.Trash/` (created lazily), advancing to the
  next image automatically, so `d d d` clears a run of rejects without
  re-aiming. A transient toast confirms and offers **Undo** (`u`), and it
  means it for each of them: `u u u` brings the three back one by one,
  newest first, each named in the status line.
- `D` permanently deletes (unlinks) — fast path for obvious garbage; **no
  undo**. ggaze asks before deleting multiple marked images or one marked
  image other than the current one. Only pressing **Delete** on that
  dialog deletes: Cancel, `Esc`, closing the dialog and a window teardown
  underneath it all mean *no*, and nothing is touched. While the dialog is up
  the window itself refuses to close (Alt+F4 / the WM button are not input
  events, so the modal grab does not stop them) — answer the dialog and the
  close goes through.
- Counter in the header (`n / total`) reflects *remaining* images so you can
  see the folder shrinking as you cull.
- `.Trash` lives with the shoot: easy to inspect, empty via the menu, or
  `rsync`/`rm -rf` from a shell. Never the system trash.
