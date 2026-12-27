# Open Questions

The original questions are grouped by topic. The answers below describe
the current implementation. [PLAN.md](PLAN.md) preserves decision history.

## A. libadwaita or plain GTK4?
- libadwaita → GNOME-native styling, follows release style, but opinionated
  (header bar patterns, no theming overrides).
- plain GTK4 → full control, works under any GTK theme, less "GNOME-native".
- **Decision:** libadwaita (decision #29).

## B. App ID / GApplication name
- **Decision:** `org.buetow.ggaze` (decision #30).

## C. Image decode strategy
- GdkPixbuf provides the fallback. Optional backends add support for
  additional formats and a low-resolution JPEG preview. See
  [tech-stack.md](tech-stack.md#image-decode).

## D. Thumbnail grid view
- The grid and large view share a cursor. Use `Enter` to open a picture
  and `Esc` to back out. Visible thumbnails take precedence over prefetch.
- Removed items stay dimmed until refresh unless hidden in Preferences.

## E. Single instance?
- `GApplication` single-instance means a second `ggaze img.jpg` reuses the
  window and loads the new image. Convenient; small risk of state confusion.
- **Decision:** single instance, replace on new `open` (decision #32).

## F. Recursive directory walking
- Each grid lists a single folder. Only the search for a folder cell's
  preview descends into subfolders, with limits on depth and directory count.

## G. Color management
- **Resolved (xb2, decision #45):** with GEGL, the enhance preview, its
  hold-`Space` compare and the `s` export of a PNG/JPEG with an embedded
  non-sRGB profile are colour-managed: `gegl:png-load` / `gegl:jpg-load` tag
  the buffer with the embedded profile's babl space, the chain runs in it
  (sRGB for CMYK / grey), the preview asks babl for sRGB, and
  the PNG and JPEG exporters write the source's profile back byte for
  byte (a WebP export comes out sRGB: its saver reads the pixels as sRGB and
  babl converts). Two proposed ops do not exist on gegl 0.4.72
  (`gegl:icc-file-loader`, `gegl:convert-color-space`; the real ops are
  `gegl:icc-load`, `gegl:convert-space`, `gegl:cast-space`) and no op beyond
  the loaders and savers was needed. An sRGB-profiled or untagged file, and
  any file or embedded profile GEGL's loaders or babl cannot be trusted
  with (gegl.md "Color management": babl does not bounds-check tag data,
  so the profile is vetted first), keeps the loader path exactly as
  before. lcms2 is linked in GEGL builds after all, but only to check that
  a CMYK profile opens before babl keeps a broken LCMS transform. The plain view
  stays as the decoder delivers it (sRGB assumed), and the info card names
  the colour space in every build (`icc.{c,h}`). Left open: RGB profiles
  babl cannot parse (LUT-only; such a file keeps the loader path), profiles
  in WebP/AVIF/HEIF/JXL, managing the plain view, and non-sRGB displays.

## H. Scroll behavior default
- Zoom by default. Preferences also offers navigation and pan when zoomed.

## I. Trash vs delete (decided)
- `d` moves the file to a local `<folder>/.Trash/` directory (created lazily,
  collision-suffixed), undoable with `u`. This is **not** the system trash.
- `D` permanently deletes (unlink), no undo.
- Confirm deletion of multiple files or a single mark away from the cursor.

## J. Packaging targets
- Fedora RPM and AppStream metadata.

## K. Camera-dump specifics
- Work in the folder supplied by the user. Sort by filename by default.
  The other choices are modification time and file size.
- Hide same-stem RAW files with JPEG twins by default (decision #33).
  Preferences can reveal them. Opening a DNG or RAF directly reveals pairs
  for that folder session (decision #64). Listing a RAW extension and
  decoding its contents are separate capabilities.

## L. Custom viewer widget vs GtkPicture
- `GtkPicture` is simplest but limited zoom/pan. A custom `GtkWidget` gives
  cursor-centered zoom, pan clamping, animated transitions.
- **Decision:** custom viewer widget (decision #31).

## M. Destination configuration storage
- Preferences stores ordered name/path pairs in GSettings (`a(ss)`).

## N. Move vs copy, and collision policy
- Move via `g_file_move`. Append `-1`, `-2`, … on collision.

## O. Auto-hotkey scheme past 10 destinations
- `1`–`9`, `0`, then `a`–`z` give 36 shortcuts. Use the arrow keys
  and `Enter` for later rows.

## P. Undo depth
- **Decision (ho4, 2026-11-27):** trash undo is a bounded stack (64 `d`
  batches per folder session), walked back one batch per `u` — every trash
  toast says "u to undo", and after `d d d` only the last file could be
  brought back. Move undo stays one level. See
  `docs/ui-and-interactions.md` "Undo".

## Q. Marks vs re-sort / view switch / trash
- Marks are path-based and held by the navigator: a re-sort reflows but keeps
  marks; a view switch preserves them; trashing a marked item clears its mark.

## R. External programs — command format & launch
- `e` launches a configured program with `GSubprocess`. The `%f` placeholder
  refers to the current file on disk, even with marks or a live edit.

## S. Shell scripts — execution model
- `!` runs a configured command asynchronously through `/bin/sh -c`.
  File and directory paths travel as positional arguments. Use `%f` for
  the current file and `%d` for the folder. A folder-only script can run
  with no current image. On exit, rescan if the same folder is still open.

## T. Thumbnail size — range, step, and cache
- Persist `thumbnail-size` in GSettings. Resize in 32 px steps from 64 to
  512 px. TMS buckets are `normal` (128), `large` (256) and `x-large` (512).

## U. GEGL integration
- Optional Meson feature. The custom viewer displays scaled previews as
  textures. Press `s` to export a full-resolution copy beside the original.
  The name includes `-enhanced` and a numeric suffix on collision.
  Unsaved changes prompt Save/Discard/Cancel on user navigation, opening
  a new file, removal, moving or quitting.
- With LibRaw, `Ctrl+e` exports a selection of DNG or RAF files to JPEG
  with optional shared presets. It leaves the current edit and its save
  state intact (decision #65).

## V. Clipboard — pixels vs URIs
- With marks, offer the files as `text/uri-list` and `text/plain`.
  Otherwise offer the displayed texture as PNG, including the scaled
  preview if one is shown. Use `s` for a full-resolution edited copy.

## W. Crop, straighten & rotate tools
- Apply color edits, quarter turns, straighten, then crop (decision #35).
  Use `[`/`]` for turns, `r` to straighten and `c` to crop. In a tool,
  `Enter` applies and `Esc` cancels. Hold `Space` to compare with the
  original at the current zoom and pan.

## X. Enhance — fixed presets vs tunable parameters
- The edit panel stacks presets. Digits toggle the eight built-ins.
  Append up to 24 user graphs via Preferences. Select with `j`/`k` and
  adjust a tunable strength with `h`/`l` or the slider. See
  [gegl.md](gegl.md) and decisions #49–#52.

## Y. EXIF orientation
- Decoders produce upright pixels. Manual transforms compose on that
  result. Export writes the transformed pixels. General EXIF preservation
  is outside the export contract.

## Z. Opening files, folders & drag-drop
- A folder opens in the grid, a single file in large view. For multiple
  entries, the first determines the folder and selection in the grid.
  A new open reuses the window. Use `o` for files or `Shift+o` for folders.

## AA. Folder monitoring
- Watch the current folder with `GFileMonitor`, coalesce changes for
  250 ms and fall back to a nearby image on external removal.
