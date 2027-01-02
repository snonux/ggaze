# Architecture

Layered: a thin GTK shell over a small set of focused C modules. Each module
has one job and a narrow interface; the UI never calls decoders directly.

## Modules

The module list -- one line per `src/` file, what it owns -- is the "Module
map" in [`AGENTS.md`](../AGENTS.md#module-map). It lives there only (a
second copy here drifted: it lacked `fileops`, `edit-mode`, `icc`,
`streamread` and `loader/intact`), and a unit test fails when a source file
is missing from it. The sections below describe how the modules work
together.

## Responsibilities

- **app** — owns the `GtkApplication`, registers actions, handles the `open`
  signal (files **or a directory** → window), single-instance behavior. A
  directory arg opens the folder in the grid; a file arg opens its parent
  folder with that file current; several files open the first one's folder
  in the grid with it current. Every open is **one pass** through
  `window.c _open_now`: the start file and the grid/large intent travel
  with the folder, so the cursor is placed before the navigator's `changed`
  handler is connected and the choke point, the load and the enhance panel's
  preview batch run once (the multi-file open used to open the folder and
  then place the cursor, which re-ran all of it for any start file not
  sorted first — gd2). Because the first entry now goes through the same
  `_open_resolve_target` / `_report_open_target` as a single-file open, it
  decides the folder the same way: a folder first opens that folder itself
  and a missing or non-image first entry opens its folder on the
  first-sorted image with a status message. An explicit DNG or RAF open
  reveals RAW pairs in the new navigator for this folder session without
  changing Preferences. The remaining entries only ask for the grid.
- **window** — owns the two view modes (**grid** and **large**) in a
  `GtkStack`, the header bar, and the info overlay. Routes actions to
  the navigator, `viewload`, viewer and grid. The enhance controller
  tracks unsaved changes and `save-gate` prompts Save/Discard/Cancel
  before navigation away from a dirty preview. The window routes
  the `c`/`r`/`[`/`]` tool actions to `tool-ctrl` / `enhance-ctrl` (opening
  the edit panel first) and hands every key press to `edit-mode` first,
  which offers it to the active tool, then to the open panel, ahead of the
  global shortcut table (the modal edit keys, decision #49); it packs
  `edit-mode`'s key-hint bar under the large view. Has a
  `GtkDropTarget` accepting dropped files/folders (open them).
- **hints** — binds key badges and alternate labels to `show-hints`.
  F3 changes the preference for all windows. Explicit help retains the
  full key list. The window passes the preference to file operations
  for their optional undo reminders.
- **viewer** — the *large* view. Pure display widget. Takes a `GdkTexture`
  and owns zoom, pan, fit mode and the adjustable square loupe (`z`). Draws
  via GTK4 render nodes. Every geometry is in IMAGE pixels: a texture that
  stands for a larger image (`logical-size.h`: the enhance preview renders
  a scaled-down copy, 8l2) is laid out, zoomed and reported to the tool
  overlay at the image's size and drawn stretched over it; its
  "zoom-changed" signal and texel scale let the window say when such a
  preview is shown magnified. The window tracks the file currently
  displayed so renders and reloads for the same photo preserve zoom and
  pan. During a `Space` comparison the viewer holds the original and the
  latest render. Pointer motion only changes the snapshot clipping
  boundary. The original remains the histogram and clipboard source.
  **Plays an animated GIF/WebP** (yb2): the texture it is given is that file's first frame with the other frames
  attached as textures of their own (`loader/animation.h`, decoded by the
  loader's worker), and the viewer alone steps through them — a tick
  callback on the frame clock picks the frame due at the clamped delay
  (`animation_playback_advance`, plain C), drawn at the first frame's
  geometry, only while mapped and while the frame clock runs. The tick is
  on the clock only near a frame change (a timeout re-adds it 40 ms
  before the next one; a tick callback makes GDK draw every vblank). It
  plays as many times as the file says (GIF NETSCAPE2.0 count N → N + 1
  plays, no block → once; WebP ANIM count as is; 0 → for ever) and then
  holds the last frame, restarts from the first frame on every
  `set_texture`, remap and hold release, and holds the first frame while
  a crop / straighten tool is up. Every other accessor, and every other
  module, keeps seeing the first frame. **Touch gestures** (zb2, decision
  #48): a `GtkGestureZoom` pinch zooms about its midpoint (and pans with
  it) through the same
  zoom rule as the wheel and keys (`gesture-math`, plain C), a touch-only
  `GtkGestureSwipe` emits `navigate` (the window gates it like `h`/`l`),
  and a two-finger tap emits `toggle-info` (the window activates
  `win.info`) — intents only, no window action names in the viewer.
- **gridview** — the *thumbnail* view. A `GtkFlowBox` whose cells are
  reconciled in place with the navigator's listing, each cell rendered from
  the `thumbnail` cache. Thumbnail size is adjustable (`+`/`-`); cells reflow
  to fit the window. Size comes from GSettings `thumbnail-size`. In
  `compact-grid` mode photo tiles use cover fit and hide their captions.
  The grid draws the entire thumbnail above the hovered or selected
  tile in its snapshot. The preview has no hit target or layout size.
  Selection
  follows the navigator cursor. Double-click / `Enter` switches to large view
  on the selected item. A sub-folder cell previews an image from inside that
  folder: `folderpreview` (plain C) names the file — the first image in the
  folder under the current sort, or else the first a depth-first walk of its
  sub-folders finds — and the cell decodes that file's ordinary thumbnail.
  The preview does not hold up the image cells' top-to-bottom fill. `..`
  stays an up icon. Each viewport scan moves queued thumbnails for visible
  pictures and folder previews to the front of the bounded pool in reading
  order. Running decodes finish normally. A page below the viewport is
  prefetched. Only an earlier visible picture can hold up painting, so a
  scroll past a slow thumbnail releases the new page immediately.
- **loader** — runs decode in a `GTask` thread, returns a `GdkTexture` on the
  main thread. Format-specific backends are selected at build time.
  The optional LibRaw backend develops DNG and RAF into 16-bit sRGB
  and prefers embedded previews for thumbnails. Decoders apply orientation
  before the viewer or edit tools see the pixels. The loader sends the
  embedded JPEG as a temporary view only. It caches the developed texture.
  RAW textures use six bytes per pixel, about 149 MiB for a 6240×4160 RAF.
  The histogram reads the high byte of each channel directly.
  **Decode gate** (tb2): before any decoder — including the path-taking
  gdk-pixbuf calls the thumbnail (`loader_load_pixbuf_scaled`) and info
  (`loader_peek_dimensions`) paths make — every entry point sniffs the first
  64 bytes (`g_input_stream_read_all`, so FIFOs and GVFS streams sniff
  correctly) and refuses an empty file, a file shorter than its signature's
  smallest complete file (`detect_reject_truncated`, per-signature minimum
  table in `detect.c`) and, when the `jxl` feature is off, any JXL at all
  (`G_IO_ERROR_NOT_SUPPORTED`). Reason: on a glycin desktop gdk-pixbuf hands
  the file to a sandboxed loader with no cancel or timeout, and `glycin-jxl`
  waits forever on any garbage JXL — an uncancellable hung worker is worse
  than a missing decode. `loader_peek_dimensions` sizes a JPEG from its SOF
  header (decoder-free; an oversized or prefix-exceeding header fails
  closed without asking gdk-pixbuf, a zero side is never reported), a
  backend-claimed format through that backend, and only the rest through
  `gdk_pixbuf_get_file_info`. `loader_sniff_bytes` is the gate on bytes
  already in memory: the pixbuf backend re-runs it on the buffer it
  decodes as `loader_sniff_bytes_for_fallback` (the gate plus the dispatch
  rule -- whatever a specific backend of the build claims is refused, which
  is what keeps a JXL out of gdk-pixbuf in a libjxl build too), and the
  thumbnail cache read reads its entry once, bounded at
  `GGAZE_THUMB_ENTRY_MAX_BYTES`, gates those bytes and decodes a PNG entry
  only, and only one whose header declares no more than its bucket's size
  (through a `GdkPixbufLoader`, never by path) -- so wherever the
  gated bytes are the decoded bytes the guarantee is exact, and only the
  two gdk-pixbuf decodes that open the file once more (the fit-to-size
  thumbnail decode, the header-only size peek) remain best-effort against
  a file swapped between the sniff's open and theirs. Side effect: a
  missing or unreadable file fails the thumbnail path as a `G_IO_ERROR`
  from the sniff, no longer as gdk-pixbuf's `G_FILE_ERROR`.
  Details in [tech-stack.md](tech-stack.md) "The decode gate".
- **navigator** — lists the current directory by image extension, hides
  RAW twins when requested, sorts by name, modification time or size
  and exposes `current/prev/next`. Reopening a folder still enumerates
  it to pick up additions and changes. A bounded per-thread cache reuses
  filename collation keys across scans.
  A name filter (`navigator_set_name_filter`, the window's `/`) narrows
  that public listing to image basenames: shown indexes into the full file
  list, which the monitor still diffs unchanged. Sub-folders are not
  narrowed. Marks on a hidden file are kept; a range or mark-all only
  touches files the filter is showing.
  A Shift selection tags only the marks it adds as temporary. The grid
  calls `navigator_finish_selection` to keep these on `v` or to remove
  them on plain movement. Existing marks survive shrinking the range.
  The navigator also owns the **mark set** (multi-select): `navigator_toggle_mark`,
  `navigator_mark_range`, `navigator_mark_all`, `navigator_clear_marks`,
  `navigator_get_marks` (returns a `GList` of `GFile*`). Emits a `changed`
  signal on sort/filter/trash/move so grid + large stay in sync. Watches the
  directory with `GFileMonitor` and emits `changed` on external
  adds/deletes/moves and on files rewritten in place (debounced); if the
  current file is removed, falls back to the nearest. A monitor rescan
  reports **exactly** what changed — `LISTING` only for another file set or
  order, `CURSOR` only when current names another file, `CONTENT` (+
  `navigator_was_modified`) for rewritten files, and nothing when no listed
  file is affected — and a rewrite is reported only once its writer is done
  (`CHANGES_DONE_HINT`, not every `CHANGED`). The grid therefore reconciles
  its cells in place and the window re-shows the picture only when the
  current file itself is hit, so a folder a batch job is writing to does not
  make either view blink. Also lists the folder's sub-folders
  (`navigator_get_subdir*`, dot-folders excluded) apart from the listing,
  for the grid's folder cells; `GgazeWindow` opens one through the normal
  open path as a *browse* move that keeps its browse root (the folder
  opened from outside), which is where the grid's `..` stops. Owns no GTK
  state; testable standalone.
- **fileops** — the d / D / m / u policy over the engines. The window's
  `d` and `D` go through `fileops_trash_async` / `fileops_delete_files_async`:
  one worker thread does the rename / unlink in key-press order and hands
  each file back to the main loop, which dims it, advances and reports.
  The Trash engine is not thread-safe, so `fileops_flush` (undo, folder
  change, Empty Trash) waits for the worker before the main thread uses it.
  Removed entries keep their **position** in the navigator's listing across
  rescans (`_reconcile_removed`) until `navigator_refresh` (`Ctrl+r`)
  forgets them. That holds for a rescan landing between the worker's rename
  and the main loop's apply too: every queued file is announced with
  `navigator_set_removal_pending`, and a pending file that is gone at a
  re-read is kept as a removed placeholder instead of being dropped.
- **trash** — moves a file to `<dir>/.Trash/` (creating it lazily), preserving
  relative path uniqueness (suffix `-1`, `-2`… on collision). `D` calls
  `g_file_delete` instead. Keeps a bounded stack (64) of the batches binned
  — one batch per `d`, a file or a whole marked set — so repeated `u`
  restores walk back batch by batch; a batch that cannot be put back
  completely keeps its leftover files as the oldest batch. Never touches the
  system trash.
- **mover** — owns the configured destination list (loaded from settings) and
  performs `g_file_move` for a set of `GFile*` into a chosen destination, with
  collision suffixing. Records the last move (paths + dest) so `u` can move
  them back. Exposes `mover_get_dests` (ordered, for the popup + hotkey
  assignment). A relative destination such as `./Keep` starts at the
  source file's parent. Each component must be a real directory or be
  created successfully. Destinations, programs and scripts use `SettingsPair`.
- **opener** — `opener_get_progs` supplies the configured programs.
  `opener_launch` constructs an argument vector for `GSubprocess`,
  expanding `%f` to the current file's path.
- **runner** — `runner_get_scripts` supplies the configured commands.
  `runner_run` runs one asynchronously via `/bin/sh -c`, with the paths
  for `%f` and `%d` passed as positional arguments. The window reports
  completion and rescans the folder if it is still open.
- **enhancer** *(optional, if GEGL is enabled)* — builds the GEGL graph
  from active presets and strengths, then applies the quarter turns,
  straightening and crop in one `Transform` (decision #35).
  PNG/JPEG files with eligible non-sRGB profiles use GEGL's ICC-aware
  loaders after the loader gate and `loader/intact.c` checks (decision #45).
  The chain runs in the image's space, converts the preview and comparison
  to sRGB and preserves the profile on PNG/JPEG export.
  `enhancer-preview.c` builds a source per image at about 1.5× the view's
  fit size, reusing the viewer's decode when possible. It scales transforms
  and preset pixel lengths to that source (`transform_scale`,
  `preview-scale.h`) and tags the result with the export dimensions
  (`logical-size.h`). Export runs the chain at full resolution.
- **icc** — plain C: the embedded ICC profile of a PNG (iCCP) or JPEG (APP2
  ICC_PROFILE) and its `desc` name, for the info card's colour-space line in
  every build (no GEGL, no babl). **streamread** holds the bounded stream
  reads and the JPEG marker step it shares with **loader/intact** (GEGL
  builds only: will GEGL's PNG/JPEG loader get through this file? --
  container complete, PNG image data sound, libjpeg decodes it).
- **clipboard** — stateless provider builders for the `GdkClipboard`:
  `clipboard_build_texture_provider(GdkTexture *)` offers the DISPLAYED
  texture as `image/png` (already decoded, so only the PNG encode runs, on
  the caller's thread); `clipboard_build_uri_provider(GList *files)` offers
  the marked files as `text/uri-list` + `text/plain`. The window picks one in
  `ggaze_window_get_copy_provider` (marks → URIs, else pixels) and sets it;
  the builders never touch the clipboard, so the decision is testable
  without a clipboard round trip.
- **thumbnail** — reads/writes `~/.cache/thumbnails/` per the freedesktop
  Thumbnail Managing Standard; shared so multiple windows don't re-decode.
  Also feeds the gridview cells.
- **settings** — wraps a `GSettings` schema: sort order, wrap, background
  colour, scroll behavior (zoom, pan when zoomed or navigate), slideshow delay,
  `thumbnail-size` (grid thumbnail pixel size), hide-trashed and
  hide-raw-sidecars toggles,
  `destinations` — an ordered `a(ss)` array of `(name, path)` pairs
  used by the move popup, and `editors` — an ordered `a(ss)` array of
  `(name, command)` pairs used by the `e` open-in popup (`%f` = current path),
  and `scripts` — an ordered `a(ss)` array of `(name, command)` pairs used by
  the `!` run-script popup (`%f` = current path, `%d` = current folder; run
  via `/bin/sh -c`), and `enhance-presets` — an ordered `a(ss)` array of
  `(name, gegl-graph)` pairs: rows of the `a` edit panel after the eight
  built-ins (GEGL only; at most 24, decision #52). List order = hotkey
  order (`1`, `2`, …) in the `m` / `e` / `!` popups; in the edit panel it
  is row order, the digits `1`-`8` being the built-ins' and the user rows
  reached with `j` / `k`.

The `shortcuts` table supplies bindings, menu labels, help text and
mode-specific key hints. `search-list` handles fuzzy filtering in the
`F10` menu and `?` keyboard help.

## Data flow (next image, large view)

```
key 'l' → window action "next"
        → navigator.next() → path2
        → viewload_load_current → cache hit or loader_load_async [worker]
        → current request still valid? → viewer receives texture [main]
        → prefetch neighbours
```

## Data flow (grid ↔ large)

```
grid Enter / double-click → window.set_view(LARGE)
                          → navigator.set_current(selected_path)
                          → viewer shows that image
large Esc / Backspace     → window.set_view(GRID)
                          → gridview scrolls cursor into view, focused
```

## Data flow (trash / delete)

```
key 'd' → trash.bin(path)   → mv path → <dir>/.Trash/<name>  (undoable)
key 'D' → confirm multiple files or a single mark away from current
        → permanent deletion (no undo)
       → navigator_mark_removed(path) → dims the entry (stays listed) and
         clears its mark → emits 'changed'
       → gridview dims the cell; large view advances to next
```

## Data flow (move)

```
key 'm' → window shows move popup (GtkPopover)
        → mover_get_dests(mover) → configured destinations
        → popup assigns hotkeys 1..9,0,a.. by list order
key '2' or direct Alt+2 → capture the files and destination
        → check for unsaved edits and confirm the destination is unchanged
        → mover_move(mover, marked_paths, dests[1], &err)
        → g_file_move each (rename/copy+delete), collision-suffix
        → navigator_mark_removed(each) → dims the entries (mirrors trash;
          stays listed) and clears their marks → emits 'changed'
        → grid dims the cells; large advances; counter updates
        → mover records the move for 'u' undo
no marks? → move acts on navigator.current instead
'u' undo → one step per press, most recent first: the trash batches binned
           after the last move, that move (one level), then the trash
           batches from before it (undo.c counts the batches newer than the
           move; the engines say what they can still undo) within the SAME
           folder session (e.g. trash, move, trash, then undo three times)
           → reopening a folder resets both engines' undo state together,
           so a stale record from a folder no longer open is never reachable
```

## Data flow (open in external program)

```
key 'e' → window shows open-in popup (GtkPopover)
        → opener_get_progs(opener) → [ {"GIMP", "gimp %f"}, {"identify", …}, … ]
        → popup assigns hotkeys 1..9,0,a.. by list order
key '2' → opener_launch(current_path, progs[1], &err)
        → expand %f → argv; g_subprocess_new (detached)
        → toast on failure; ggaze stays responsive, image stays open
```

## Data flow (run shell script)

```
key '!' → window shows scripts popup (GtkPopover)
        → runner_get_scripts(runner) → [ {"usbimport", "~/scripts/usbimport %d"}, … ]
        → popup assigns hotkeys 1..9,0,a.. by list order
key '1' → runner_run(runner, current_path, dir, scripts[0], on_done, data, &err)
        → /bin/sh -c with %f and %d mapped to positional arguments
        → g_subprocess_wait_check_async → status while running
on done → navigator_rescan() (scripts may add/remove files)
        → status with exit code or error

   Folder-identity safety (mirrors eu0): the completion callback captures the
   folder the script ran against at launch time and rescans ONLY if the window
   still navigates that same folder. A single-instance open / drop that
   replaced the folder while the script ran does NOT trigger a rescan of the
   new folder (the script never touched it); only the completion status is
   shown. The callback holds an owned window ref and checks a disposed flag so
   it is safe if the window was closed while the script ran.
```

## Data flow (quick enhance, GEGL)

```
key 'a' → enhance side panel appended beside the large view (in-window)
        → enhancer_get_presets(enhancer) → [ {"Auto-fix", "gegl:stretch-contrast"}, … ]
        → one card per preset, hotkeys 1..8 by list order; a thumbnail batch
          asked for (it runs on the preview source, after any pending
          preview)
        → panel stays across navigation (re-previewed), hidden with the grid
key '1' → the image's preview SOURCE, built once per image  [GTask thread]
          (the decode on screen, or the managed decode, scaled to the view)
        → the chain on the source, transform + pixel lengths scaled
          [GTask thread] → GdkTexture standing for the export's size
          → viewer (non-destructive); pending > 300 ms: "Rendering…"
        → second press toggles off. In the panel, x reverts and Esc closes it.
key 's' → decode and render at full resolution in a worker
        → stage a private file, check source and edit, replace original
        → reset the edit history and reload the saved photo
Save As → choose a fresh path, reserve it and publish without replacement
        → the original stays on screen with its saved preview
navigate with dirty preview → prompt for Save / Save As / Discard / Cancel
        (all nav paths incl. grid/thumbnail selection, plus quit via 'q' or
         the WM close button; slideshow auto-advance discards silently)
GEGL disabled? → 'a' shows "Editing is not available in this build" toast
```

## Data flow (copy to clipboard)

```
y / Ctrl+c → ggaze_window_get_copy_provider(win)
         marks?    clipboard_build_uri_provider(marked_files) [text/uri-list + text/plain]
         no marks? clipboard_build_texture_provider(viewer texture) [image/png]
       → gdk_clipboard_set_content (main thread)
       → status: "Copied image" / "Copied N files" / for a scaled enhance
                 preview "Copied edited preview (W×H) — s saves full size"
```

The first load starts a decode on either side of the current photo.
After a step ggaze favours the next two files in the direction of travel.
If a requested file is already loading and its stamp matches, that worker
finishes the visible load. DNG and RAF skip background development.

Interrupt a pending load within 80 ms and a fresh cache miss waits 45 ms
before launching another decode. During that wait or a promoted load, the
viewer can borrow the local grid thumbnail after checking its file stamp.
The editor waits for the full decode. With no marks, Copy uses the displayed
texture, which may be a preview. On cold grid
loads libjpeg can decode JPEGs at reduced resolution. Colour profiles and
decoder warnings send the file through the regular decoder.

### Video in mixed folders

With the optional video feature the navigator lists local clips alongside
photos. The thumbnail pool caches a GStreamer poster and duration together.
The still-image loader skips clips during prefetch. Selecting one detaches
the image pipeline and clears its texture. A hidden grid selection never
starts playback. A video stack page counts as large view for navigation.

The video stream uses GStreamer playbin and a one-buffer appsink. GTK polls
for preroll or the latest frame without waiting on the decoder. A texture
owns the copied pixels independently of the pipeline. Leaving playback
stops the pipeline. Saving a frame snapshots that texture and writes a new
JPEG asynchronously with exclusive creation. The video control keys use
the same scoped table as the edit tools.

### Batch JPEG enhancement and RAW export

`Ctrl+Shift+s` and `Ctrl+e` capture the marked files or current image once.
The modal `batch-export` dialog keeps eligible paths and a snapshot of
the resolved preset graphs. JPEG enhancement requires active presets.
For DNG and RAF export, the user can opt into those presets. Each worker
gets one image and an identity transform. JPEG Save replaces each source
after checks. Save As and RAW export use a reserved new JPEG name.
An empty preset mask writes the developed buffer directly. Completions
update the progress bar and start the next file on the main thread.
Stopping lets the current file finish. A failed file increments the
failure count and the final dialog shows the first error. Replacing the
current JPEG reloads its pixels and resets the saved state. Any unapplied
geometry remains an edit. Saving copies leaves the editor unchanged.

## Concurrency model

- Only the main thread touches GTK widgets.
- Decode happens in `GTask` worker threads (one at a time per load, with a
  `GCancellable` so a rapid `llll` cancels stale work).
- LibRaw sessions share a mutex on worker threads. ggaze links the same
  `libraw` variant as Fedora’s GEGL RAW module. Mixing it with `libraw_r`
  caused file identification failures after GEGL initialization. The lock
  is released before JPEG preview decoding and the progress callback.
- Thumbnail I/O runs on a bounded `GThreadPool`.
- The LRU holds up to four decoded textures within 384 MiB of estimated
  pixel data, counting animation frames. An oversized visible file may
  occupy the cache alone. This budget excludes decoder and GPU memory.
  Every entry carries the file's stamp (mtime to
  the nanosecond where the filesystem records it, byte count, inode) as
  the cache miss read it BEFORE the decode started, and a `get` re-checks
  it with one query: a file rewritten in place -- even within the same
  second to the same byte count -- or atomically replaced is evicted and
  decoded afresh, never shown stale, and a rewrite landing mid-decode
  costs a redundant decode rather than a stale hit. Limits: many
  kernels/filesystems stamp mtimes from the coarse clock (1-4 ms ticks),
  so a same-size rewrite within one tick is still a hit; a whole-second
  filesystem falls back to seconds + size; grid thumbnails validate on
  the spec's whole-second `Thumb::MTime` + size (decision #47).
  An animated GIF/WebP is one entry like any still —
  its first frame, with the other frames riding on that texture and
  evicted with it; what such an entry may hold is bounded by the playback
  budget in `loader/animation.h` (frames × canvas ≤ 32 Mi pixels, i.e.
  128 MiB of RGBA; a canvas ≤ 4 Mi pixels; ≤ 1000 frames; beyond it the
  file is shown as its first frame). Every frame is decoded and copied
  into a texture of its own on the `GTask` thread; playback on the main
  thread only picks which texture to draw (plus the renderer's one-time
  upload of each frame). Memory, measured on Fedora 44 (glycin): a
  109-frame 640×480 GIF, just under the cap, holds 135 MB after its load
  and peaks at 270 MB during it (the decoder's frames and the copies live
  side by side until the decoder is dropped); one frame more takes the
  still path at 8 MB. Worst case if every file in sight is a maximal
  animation: 3 cache entries × 128 MiB held plus three decodes in flight
  (the visible load and two neighbour prefetches, which take every frame
  too — a first-frame-only prefetch would leave an entry a hit could not
  play; `viewload.c` `_prefetch`) at ~256 MiB peak each, ~1.125 GiB,
  plus the renderer's upload of the visible animation's frames as they
  play (up to another 128 MiB, system RAM on an integrated GPU with
  shared memory), ~1.25 GiB.
  The enhance controller may hold two more outside that cap — the current
  file's original as the viewer last showed it (the identity the tools
  and hold-`Space` compare against, learned at the window's texture choke
  point) and the rendered preview — bounded to those two, and released
  on navigation (an open or a drop of another file included: the open
  path runs the same identity reset, since a file that sorts first in its
  folder never emits "changed"), on a rewrite's rescan, and in dispose.
  The preview itself is small since 8l2: the render and the preview source
  it runs on (plus a 128 px copy for the cards and, for a scaled source
  once `Space` is first held, the source as a texture for the compare)
  are about the view's size
  (~1500x1100 x 4 bytes, ~6.6 MB each, on a 1280x800 window), whatever the
  photo's; building the source from the viewer's decode adds no second
  full-size decode. Building it for a colour-managed file does hold the
  full managed decode (`w × h × 4`) in the worker until it is scaled.
  With GEGL a THIRD one may join them for a colour-managed file (decision
  #45): the managed original hold-`Space` compares against, a full-size
  RGBA8 texture (`w × h × 4` bytes: ~100 MB at 24 MP, ~200 MB at 50 MP).
  It is built only on the first `Space` press over a managed render (a
  worker re-decodes the file), never with every render, and dropped on
  discard / nothing left to render, navigation, a rewrite and dispose — so
  a session that never holds `Space` pays nothing for it (docs/gegl.md
  "Color management").

## Threading / cancellation invariant

At most one *active* load per window. Issuing a new load cancels the previous
cancellable and drops its result. The viewer only ever shows a texture whose
path matches `navigator.current`.
