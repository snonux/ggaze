# Tech Stack

## Core

| Concern        | Choice                                    | Notes                                   |
|----------------|-------------------------------------------|-----------------------------------------|
| Language       | C (C11)                                   | `-Wall -Wextra`, no glib-style boilerplate beyond what GTK needs |
| UI toolkit    | GTK4 ≥ 4.10                               | custom viewer widget; `GtkDropTarget` for file/folder drops |
| Native look   | libadwaita (decided)                     | GNOME styling; see decision #29 |
| Object/async  | GLib / GObject / GTask                    | GLib and GIO ≥ 2.74                         |
| Config        | GSettings + Gio                           | schema `org.buetow.ggaze` |
| Build          | Meson ≥ 1.1 + Ninja                             | GNOME/Fedora standard                    |
| Packaging     | RPM (Fedora)                              | AppStream metainfo                       |
| Conventions   | c-best-practices skill                   | see [coding-conventions.md](coding-conventions.md) |
| Image proc.  | GEGL + babl *(optional, feature-gated)* | quick enhance, color mgmt, export copy; see [gegl.md](gegl.md) |
| Video | GStreamer 1.20+ with app and video libraries (optional) | Playback, thumbnails and JPEG frame capture |
| Clipboard    | GdkClipboard + GdkContentProvider        | `image/png` (pixels) and `text/uri-list` (files) for `Ctrl+c` |
| Folder watch | GFileMonitor (GIO)                       | live auto-refresh of the current dir (external adds/deletes) |
| Testing      | `meson test` + gcov/gcovr                 | ≥80% per plain-C module, gated in CI; see Testing below |
| Quality audit | `auditing-code-quality` skill            | at milestones (C: c-best-practices + find-code-bugs + SOLID + beyond-SOLID) |

## Image decode

Tiered: a sniffed-format dispatcher selects a backend; GdkPixbuf is the
fallback for anything common it already supports.

- **GdkPixbuf** (fallback) — PNG, JPEG, GIF, WebP, TIFF, ICO. Animated
  GIF/WebP play in the large view (task yb2, decision #46; see "Animated
  GIF / WebP" below); everything else sees their first frame.
- **libjpeg-turbo** (optional, direct) — 1/8-scale JPEG preview.
- **libjxl** — JPEG XL.
- **libavif** — AVIF.
- **libheif** — HEIF / HEIC (and AVIF via libheif if libavif absent).
- **LibRaw** (optional, ≥ 0.21, Fedora `LibRaw-devel`) — `-Draw=auto`
  detects `libraw`. Use `enabled` to require it or `disabled` to
  omit it. DNG (Ricoh GR IV) and RAF (Fujifilm X100V) are the target
  formats. Camera support depends on the LibRaw version.
  The thumbnail path prefers an embedded preview. Full development
  uses camera white balance and 16-bit sRGB output. GEGL is optional for
  viewing. With GEGL, saving edits to `shot.DNG` or `shot.RAF` creates
  `shot-enhanced.jpg` beside it, with collision suffixing.
- **GEGL loaders** (optional) — ICC-aware PNG and JPEG decode on the edit
  path for eligible files. See [gegl.md](gegl.md).
- **Orientation** — decoders return upright pixels before manual transforms.

RAW dispatch precedes the regular backend table. A RAF signature routes
directly to the RAW path. For a TIFF signature the loader also checks for
a DNG or RAF suffix. A JPEG with a DNG suffix still follows the JPEG path.
LibRaw opens local paths. It reads the active area and camera crop before
development, then ggaze applies the crop to the upright RGB output. The
X100V’s standard RAF needs a correction for LibRaw 0.22.3’s shortened
inset. The output is 6240×4160 for that RAF and 6192×4128 for the GR IV
DNG tested. Portrait orientation swaps those dimensions.

The backend contract in [loader.h](../src/loader/loader.h) includes
`can_load`, `load` and optional `load_progressive`. Meson feature options
allow a GdkPixbuf-only build.

### The decode gate (task tb2)

**The glycin hazard.** On Fedora >= 41 gdk-pixbuf no longer decodes in
process: every format (JXL, AVIF, HEIF, and on Fedora 44 even JPEG/PNG) is
forwarded to a sandboxed `glycin` loader subprocess, and the pixbuf calls
that take a path or a `GdkPixbufLoader` (`gdk_pixbuf_new_from_file_at_scale`,
`gdk_pixbuf_get_file_info`, `gdk_pixbuf_loader_close`) block on it with **no
cancellable and no timeout** reachable from the caller. `glycin-jxl` was
measured to wait forever on *every* garbage or truncated JXL fed to it (an
8-byte codestream, a 60-byte one and a box-wrapped container alike);
`glycin-avif`/`-heif` and the raster loaders return promptly on bad input.
Because the large view, the thumbnail pool and the info worker all run
decodes on `GTask` threads that cannot be interrupted once gdk-pixbuf has the
file, one such file used to hang a worker for good.

Every loader entry point (`loader_load`, `loader_load_pixbuf_scaled`,
`loader_peek_dimensions`) therefore sniffs the first
`GGAZE_DETECT_SNIFF_LEN` (64) bytes -- read with `g_input_stream_read_all`,
so the sniff length is truly min(file, 64) even on a FIFO or GVFS stream --
and refuses, **in this order, before any decoder sees the file**:

1. an empty file -- `G_IO_ERROR_INVALID_DATA`;
2. a file shorter than the smallest complete file its signature's format
   allows (`detect_reject_truncated()`) -- `G_IO_ERROR_INVALID_DATA`;
3. any JXL when the `jxl` feature is off -- `G_IO_ERROR_NOT_SUPPORTED`,
   "JXL support is not built in (enable the jxl feature)".

1 and 2 are properties of the bytes and hold in every build; 3 is a property
of the build and only decides what happens to a file that could be complete.
The order is what keeps the truncated-file contract build-independent.

**How exact "before any decoder sees the file" is.** The gate is
`loader_sniff_bytes()`, a function of bytes; the entry points run it on the
first 64 bytes of one open. Where the gated bytes are the decoded bytes the
guarantee is exact: `loader_load()`'s pixbuf backend loads the whole file
once and gates *that* buffer before the `GdkPixbufLoader` sees it -- with
`loader_sniff_bytes_for_fallback()`, which is the gate plus the dispatch
rule: bytes that a table-dispatched backend of the build claims are refused
(`G_IO_ERROR_BUSY`, "<format> file changed while loading; try again" --
a status-line message, and a code a caller could tell from the gate's
`INVALID_DATA`/`NOT_SUPPORTED` and the backends' generic `FAILED`; no
caller matches it today, and `loader.c` notes why a future auto-reload
must not key on the code alone -- it is also GIO's mapping of `EBUSY`), since
the fallback can only be
holding them because the file changed between the dispatcher's sniff and
the backend's read. The dispatch rule is what makes the JXL refusal
build-independent rather than a property of the minimal build: with
libjxl the plain gate *admits* a JXL (the jxl backend decodes complete
ones), so a garbage JXL swapped in after the sniff would otherwise reach
the `GdkPixbufLoader` and hang glycin-jxl; with the rule it is refused in
every build (`tests/test_loader_pixbuf.c` calls `pixbuf_backend.load`
directly with garbage and with the smallest real JXLs and asserts the
refusal under both `GGAZE_HAVE_JXL` values). The thumbnail cache read
gates its entry the same way and decodes a PNG only (below). Where a
gdk-pixbuf decode opens the file **once more** -- the fit-to-size decode in
`loader_load_pixbuf_scaled()` (a stream fed to a `GdkPixbufLoader`) and
`gdk_pixbuf_get_file_info()` in `loader_peek_dimensions()` (by path) -- the
sniff is one open and the decode another, and a file replaced in between (a
rename racing a thumbnail pass) reaches gdk-pixbuf unsniffed. That is a
rename away from the sniff on a local disk, not something an attacker
steers, and closing it would mean holding every source file of a thumbnail
pass in memory; it is documented, not closed.

**Per-signature minimum** (`detect.c`; signature plus the fixed-size
mandatory header structure, never entropy data, optional chunks or trailers,
so a valid file can never fall below it; every value <= 64 so a short sniff
buffer proves a short file):

| signature | minimum | counted structure |
|-----------|---------|-------------------|
| JPEG `FF D8 FF` | 25 | SOI + smallest SOF (13) + smallest SOS (10); no EOI |
| PNG | 33 | 8-byte signature + IHDR chunk (4+4+13+4) |
| GIF `GIF8` | 13 | header + logical screen descriptor |
| WebP `RIFF....WEBP` | 20 | RIFF/WEBP header + first chunk header |
| TIFF `II 2A 00` / `MM 00 2A` | 22 | header + entry count + one IFD entry |
| ICO `00 00 01 00` | 22 | ICONDIR + one ICONDIRENTRY |
| JXL codestream `FF 0A` | 8 | signature + bit-packed headers + 2 bytes of group data (smallest known real codestream is 12) |
| JXL container `....JXL ` | 44 | signature box + ftyp + jxlc box header + codestream minimum |
| AVIF/HEIF `ftyp` + `avif`/`avis`/`heic`/`heix`/`mif1` | 36 | ftyp + meta FullBox header + mdat header |

The gate is proven not to over-tighten against the smallest real 1x1 file of
every format (`tests/helpers/tiny_images.h`: lossless WebP 36 B, lossy WebP
42 B, GIF 43 B, JXL codestream 62 B, PNG 67 B, ICO 70 B, JXL container 102 B,
TIFF 123 B, JPEG 159 B), each of which must pass the gate and decode wherever
the build has a decoder.

**JXL without libjxl is refused, not attempted.** The minimum-length gate
closes only the truncated class; a JXL that is long enough but garbage still
hangs `glycin-jxl` forever, and a worker that can never be cancelled is worse
than a missing decode. So a minimal build (no `jxl` feature) never hands a
JXL -- bare codestream or container -- to gdk-pixbuf at all: a valid one
costs a "not built in" message, a garbage one costs nothing. AVIF/HEIF stay
on the gdk-pixbuf fallback because their glycin loaders fail fast.

**The JPEG frame-header walk reads what the decoders read, or nothing.**
Every JPEG decode -- the jpeg backend's two phases, the gdk-pixbuf
fallback, the thumbnail's at-scale decode -- is preceded by the
decoder-free walk in `detect.c`, which refuses a declared size over the
cap. That guard is only as good as the walk's agreement with the decoders,
so it follows the marker stream as libjpeg's `next_marker()` does (stray
and `FF` fill bytes skipped, `FF 00` a stuffed zero and no marker; the step
is `streamread.c`'s, shared with `icc.c` and `intact.c`) and reports **no
frame header** -- which every caller refuses exactly like an oversized one
-- wherever the decoders part ways or would give up: `SOS`/`EOI` before any
`SOFn`; a restart marker, `TEM` or a second `SOI` ahead of the frame header
(no length for libjpeg, a length-prefixed segment for glycin's zune-jpeg, so
the bytes behind one are two different files to the two); a segment length
under 2; the end of the file. It is bounded by segments (1024) and by 64 KiB
of stray bytes in total, not by a byte prefix: segments are skipped with a
seek, so a camera JPEG with 100 KiB of EXIF ahead of its frame header costs
a few reads. Task rn4 replaced a scan that took `FF 00` for a segment
(hopping over the real frame header to a decoy), answered "not a JPEG, go
ahead" for a length under 2, and read a fixed 64 KiB prefix (refusing 101 of
the 601 JPEGs of the local camera corpus). `tests/helpers/jpeg_layouts.h`
builds the layouts; `tests/test_detect.c` pins the walk against them.

**The cap covers the gdk-pixbuf fallback as well.** gdk-pixbuf has no
dimension cap a caller can rely on: its PNG loader decoded a 12 KB file
declaring 10001x10001 into a 100-megapixel texture (718 MB), and glycin
does not return at all from a 43-byte GIF declaring 20000x20000. So the
fallback (`pixbuf.c`) and the thumbnail's at-scale decode
(`loader_load_pixbuf_scaled()`) read the size a PNG's IHDR, a GIF's logical
screen or a WebP's VP8X / VP8 / VP8L header declares
(`detect_header_within_bounds()`, on the sniff bytes) and refuse one over
`GGAZE_IMAGE_MAX_SIDE` / `GGAZE_IMAGE_MAX_PIXELS` with
`G_IO_ERROR_NOT_SUPPORTED` before any decoder runs -- the verdict
`loader_peek_dimensions()` already gave such a file. Formats with no header
read there (TIFF, ICO, BMP, ...) are checked after the decode
(`pixbuf_util_within_bounds()`), which bounds the texture copy and
everything downstream but not the decode itself (task sn4).

**`loader_peek_dimensions()` order.** A JPEG's size comes from that walk
(no gdk-pixbuf, no libjpeg decode, every build), and the walk *decides* for
two of its outcomes: a declared size over the cap and a file with no frame
header both fail closed (`FALSE`, gdk-pixbuf never asked -- the same
verdict `loader_load()` and `loader_load_pixbuf_scaled()` give the same
file; a header parse that decodes no pixels is still a glycin sandbox
spawn). A SOF declaring a zero side (a DNL-deferred height, legal JPEG) is
never reported as a size; it alone defers to gdk-pixbuf's header parse,
whose own `> 0` check then answers. A format a specific backend claims
(JXL/AVIF/HEIF) is sized by that backend's decode and *never* by
`gdk_pixbuf_get_file_info()`, which on a glycin desktop hangs on garbage JXL
and spawns a sandbox even for a valid one; only the rest use the gdk-pixbuf
header parse. The previous order asked gdk-pixbuf first, which hung the
info worker on garbage JXL even in a build with libjxl.
`tests/test_loader_pixbuf.c` proves the "never asked" part by counting the
opens of a regular temp file with an inotify watch (`IN_OPEN` together with
`IN_CLOSE_NOWRITE`, because inotify coalesces an event identical to the
tail of its unread queue and every open the loader makes is closed before
the next, so the queue alternates and nothing merges). The kernel queues
`IN_OPEN` inside `openat()` itself, so once `loader_peek_dimensions()` has
returned the count is exact -- no helper thread, no deadline, no ordering
assumption: two (sniff + frame-header walk) for an oversized header, for a
file with no frame header and for a sized one, three when the peek
legitimately defers to gdk-pixbuf's header parse (the zero-height vector),
and flipping either verdict fails the count. An earlier
version counted FIFO writer sessions instead, which is only sound for a
file shorter than every read made of it (a file that exactly fills a
`read_all()` is satisfied without EOF, the reader closes first, and the
next open is served by the still-open session): it flaked ~1.5 % of runs
and could pass the oversized case with the wrong count. The FIFO harness
is kept for what it is sound for -- proving the two header reads (the
sniff's `read_all()` and the walk's `read_all()`s over a buffered stream)
cope with a file delivered in two chunks.

**The thumbnail cache read is gated too, on the bytes it decodes, and
bounded.** `~/.cache/thumbnails` is shared with every TMS-compliant app,
so an entry under ggaze's name is as untrusted as a source file:
`thumbnail.c` reads the entry into memory once -- chunk by chunk, abandoned
the moment it would exceed `GGAZE_THUMB_ENTRY_MAX_BYTES` (16 MiB, sixteen
times the raw RGBA of a 512 px square; `thumbnail.h`), so a planted
multi-GB entry costs one chunk past the cap and never a whole-file load
into the pool worker (an entry padded to exactly the cap is still served,
one byte more is regenerated: `test_oversize_entry_regenerated`) -- runs
`loader_sniff_bytes()` on that buffer, and decodes it through a
`GdkPixbufLoader` (`pixbuf_util_decode_bytes()`, the same routine the
pixbuf backend uses) only when the sniff says PNG -- a TMS entry is a PNG
by spec, so anything else is junk to regenerate, not to decode -- and the
PNG's header (`detect_header_dims()`) declares no more pixels a side than
the bucket the entry sits in (128, 256 or 512). The byte cap does not
bound that: a 12 KB entry declaring 10001x10001 used to be decoded in full
(425 MB peak RSS per pool worker) before the loader's 100-megapixel cap
refused it, and one just under that cap with the right `Thumb::*` keys
was shown at its full size
(`test_entry_over_bucket_regenerated`,
`test_huge_declared_entry_not_decoded`). gdk-pixbuf
never gets the entry's path, so there is no second open for a foreign
writer to race and no gdk-pixbuf sniff to disagree with ours; the
`Thumb::MTime`/`Thumb::URI` tEXt options come back through the loader
exactly as they did from `gdk_pixbuf_new_from_file()` (the persistence
tests assert on them). The length gate alone would not do here: a JXL
longer than its minimum but garbage still hangs `glycin-jxl`, in a build
with libjxl included.

**Minimal build.** `GGAZE_HAVE_ANY_BACKEND` (derived in `ggaze-config.h`
from the four `GGAZE_HAVE_*` loader flags) compiles the backend table, the
progressive dispatch and the backend-only thumbnail/info paths out of a
build with no loader feature, so the minimal CI lane carries no code that
no input could reach and its coverage figure for `loader.c` is honest.

**Error-domain change on the thumbnail path.** Because the sniff opens the
file before gdk-pixbuf does, a missing or unreadable file now surfaces from
`loader_load_pixbuf_scaled()` (and so from `thumbnail_get_finish()`) as a
`G_IO_ERROR` (`NOT_FOUND`, `PERMISSION_DENIED`, ...) from GIO, no longer as
the `G_FILE_ERROR` gdk-pixbuf's path-taking call used to raise. Nothing in
ggaze matched on `G_FILE_ERROR`; callers that only check the domain
`G_IO_ERROR` for "the thumbnail failed" are unaffected.

### Animated GIF / WebP (task yb2)

**Shape.** The loader's contract stays "one `GdkTexture` per file". For a
multi-frame GIF/WebP that texture is the **first frame**, and the other
frames ride on it as GObject qdata: a `GgazeAnimation`
(`src/loader/animation.{c,h}`: one immutable `GdkTexture` per later frame
plus every frame's delay; `animation_attach` / `animation_lookup`, one
quark). Only `GgazeViewer` looks for it. Consequences, all by construction
rather than by special-casing: the texture LRU bounds the frames with the
texture they belong to (cap 4, evicted together); prefetch caches them like
any still; last-write-wins is unchanged; the grid's at-scale decode, the
histogram, the enhance graph, the crop/straighten/rotate tools, the
clipboard's `image/png` and hold-`Space` compare all operate on the first
frame. An enhance preview is a different texture with nothing attached, so
it is static; releasing `Space` hands the first-frame texture back and the
animation restarts from frame one, the same rule under which zoom resets.

**Which files take the animated path** is decided without a decoder:
`animation_probe()` walks a GIF's blocks (image descriptors, skipping
extensions, colour tables and LZW sub-blocks by their length prefixes) or a
WebP's RIFF chunks (the VP8X animation flag, one ANMF chunk per frame) and
reports the frame count and the canvas. Two or more frames within
`animation_within_budget()` is what makes the pixbuf backend ask
`GdkPixbufLoader` for its animation instead of its pixbuf. The budget has
three parts: frames × canvas ≤ `GGAZE_ANIM_MAX_PIXELS` (=
`GGAZE_IMAGE_MAX_PIXELS`, 100 M pixels, i.e. 400 MB RGBA with every frame
held: the same worst case the cache already allows a still), a canvas of at
most `GGAZE_ANIM_MAX_CANVAS_PIXELS` (4 Mi pixels, e.g. 2048 × 2048: each
frame is uploaded on the main thread the first time it is drawn, 16 MiB at
that size), and at most `GGAZE_ANIM_MAX_FRAMES` (1000; a crafted
200 000-frame 1 × 1 GIF passes the pixel budget but not this). Everything
else, including an animation over any part of the budget, takes the still
path byte-for-byte as before: the first frame, nothing attached, a
`g_debug` line saying so. A decoder that returns a static image for a
probed animation (a webp module without frame support) also attaches
nothing — the still is right, only the motion is missing. The walk is
O(file), runs on the decode thread over the already-gated bytes, and never
over-reads (`tests/test_animation.c` probes every prefix of both fixtures
under ASan). No EXIF orientation is applied on the animated path: GIF has
none, and a rotated first frame over unrotated frames would be wrong twice.

**Decode: every frame, once, on the worker.**
`pixbuf_util_animation_to_texture()` steps a `GdkPixbufAnimationIter`
through the probed number of frames on the decode thread and turns each
into a texture of its own. Three things about gdk-pixbuf make this step
more than a loop, all measured:

- **The pixels must be copied.** gdk-pixbuf 2.42's own GIF loader (CI's
  fedora:40, Debian trixie's 2.42.12) keeps the compressed data and
  composites each frame **on demand into one shared buffer**, which
  `gdk_pixbuf_animation_get_static_image()` and every iterator hand out.
  A texture wrapping that buffer changes under its consumers at the next
  advance: the cached "first frame" read back as the last frame drawn, and
  the histogram and enhance workers read it while the main thread redrew
  it (review finding 1 of yb2, reproduced on 2.42.12). Every frame texture
  therefore owns a copy (`gdk_pixbuf_copy`; an opaque pixbuf is copied by
  the alpha conversion anyway). glycin's frames are separate pixbufs, but
  the copy is what makes the guarantee independent of the decoder.
- **The clock is synthetic,** and each frame is sampled 1 ms into its slot:
  glycin's iterator treats a slot's start as the previous frame's (sampling
  exactly at a boundary showed frame 0 twice and lost frame 3), 2.42's as
  the new one's.
- **`get_delay_time()` means two things.** 2.42's GIF iterator reports the
  time *left* in the current frame (100, then 99 a millisecond later);
  glycin's bridge and webp-pixbuf-loader 0.2.7 report the frame's whole
  delay. `_iter_counts_down()` asks twice inside frame 0 to tell which, and
  the walk adds the 1 ms sampling offset back for the first kind, so every
  frame keeps the delay the file gave it. Both report a 0 ms GIF delay as
  100 ms.

The cost of taking the frames up front is load latency: the first frame
appears once the whole walk is done. Measured with a synthetic noisy GIF,
120 frames of 640×480 took ~0.3–0.5 s on Fedora 44 (glycin) and ~1 s on
2.42.12 (Debian trixie container); 10 frames of 2048×2048 took ~0.3 s and
~1 s. The walk checks the load's `GCancellable` between frames, so `h`/`l`
past an animation stops its decode at the next frame, and the neighbour
prefetch pays it off the main thread. Memory is frames × canvas × 4 — RSS
after one loop of a 120-frame 640×480 animation was 160 MB — which is what
the pixel budget bounds.

**Playback** is the viewer's, and it only picks which of those immutable
textures to draw. A tick callback on the widget's frame clock
(`gtk_widget_add_tick_callback`) compares the frame time with when the
next frame is due and switches the index; the due time advances by each
frame's delay clamped by `animation_frame_delay_ms()` (never under
`GGAZE_ANIM_MIN_DELAY_MS`, 20 ms — GIF stores delays in 10 ms units and 0
is common; browsers clamp the same way), and restarts from "now" after a
stall rather than racing through the missed frames. **Per-frame
main-thread cost** is therefore a comparison and a redraw — no decode, no
composition, no pixel copy — plus, the first time each frame is drawn, the
renderer's upload of that texture (≤ 16 MiB at the canvas cap); later
loops draw the uploaded textures again instead of creating new ones. (The
first version of this feature composited and wrapped a fresh texture per
tick on the main thread: 1-2 ms per 640×480 frame on glycin, but ~130 ms
per 3000×3000 frame, and a new upload every loop forever — review finding
4.) Frames are drawn at the first frame's geometry (they are the canvas
size), so zoom, pan, the fit ratio and the tool overlay's `GgazeViewerGeom`
describe the canvas throughout. A delay of -1 (a non-looping GIF on its
last frame) removes the tick callback and the frame holds. Because the walk
takes one pass of the frames, a GIF whose loop count is finite but more
than one plays for ever; one that plays once holds its last frame.

**When it plays.** Only while the widget is mapped (`map`/`unmap`
vfuncs): the grid page, an unpresented window and a destroyed one cost no
frames. The ticks come from the toplevel's frame clock, which GDK stops
driving for a surface that is not being presented — a minimized window, or
on Wayland one the compositor sends no frame callbacks (e.g. fully
covered) — and playback pauses with it; a partly covered window keeps
playing. It holds the first frame while a crop / straighten tool is up
(`ggaze_viewer_hold_first_frame`, called by `tool-ctrl.c`), since the tool
lays out and applies against the first frame, and resumes from the first
frame when the tool ends.

**The gdk-pixbuf animation API is deprecated in 2.44** in favour of
glycin's own, which fedora:40 does not ship and ggaze does not depend on;
the calls live in `src/loader/pixbuf-util.c` alone, which silences the
deprecation per call site or section (`G_GNUC_BEGIN_IGNORE_DEPRECATIONS`)
with a note saying why. Moving the decode onto `GlyImage` frames is a
possible follow-up once the minimum platform has glycin.

**WebP gap.** Animated WebP needs a gdk-pixbuf that decodes WebP frames:
Fedora ≥ 41's glycin bridge does (verified here), and so does the separate
`webp-pixbuf-loader` (0.2.7 verified in a Debian trixie container). That
module cannot iterate a WebP cut mid-frame and logs a warning plus a
GdkPixbuf critical from inside `gdk_pixbuf_loader_write()`/`close()` before
failing the decode; `/loader/pixbuf/truncated_animation_is_gated`
tolerates exactly those two messages during its WebP decode. CI's
fedora:40 image installs no WebP module at all, so there a WebP does not
open and the WebP subtests skip, exactly as the existing WebP decode tests
do. The GIF path is covered on every lane.

## Progressive preview (low-res first)

On a visible JPEG load the optional direct backend decodes the image at
1/8 scale with libjpeg-turbo, applies orientation and emits a partial texture.
GdkPixbuf supplies the full-resolution image. Prefetch and synchronous loads
skip the partial frame.

## Thumbnail cache

- freedesktop Thumbnail Managing Standard: `~/.cache/thumbnails/normal`
  (128×128), `large` (256×256) and `x-large` (512×512) under the user
  cache directory. Visible cells take priority over background prefetch.
- Store PNG with `Thumb::URI`, `Thumb::MTime`, `Thumb::Size` keys, the way
  the standard says to write one: into a temp file in the bucket directory,
  mode 0600, renamed over the entry when complete (a second window or
  Nautilus never reads a half-written PNG, and a thumbnail of a private
  picture is not world-readable); the temp file is removed when the write
  or the rename fails.
- A picture smaller than the bucket is cached at its own size, never
  enlarged to fill it (the cache is shared; a 5x2 PNG is a 5x2 entry).
- Verify before trust, and re-decode on any mismatch: `Thumb::MTime` must equal
  the source file's mtime (staleness), `Thumb::Size`, when present, must
  equal its byte length (the mtime is whole seconds, and `cp -p` /
  `touch -r` / `exiftool -P` put another picture under the same second),
  and `Thumb::URI`, when present, must
  equal the source URI — the entry is named only `md5(URI)`, so this is what
  stops a hash collision or another app's entry from displaying the wrong
  picture.
- **This is what makes thumbnails survive a restart**, so reopening a folder
  re-uses last run's PNGs instead of re-decoding every file. Deliberately *not*
  a private `.ggaze` directory next to the pictures: the shared cache is also
  populated by Nautilus/gthumb, and picture folders are often read-only or
  cloud-synced. See decision #41.
- Gotcha that cost us exactly that persistence until ix0: gdk-pixbuf takes tEXt
  keys as `tEXt::Thumb::MTime` in `gdk_pixbuf_save()` **and** hands them back
  under that same prefixed name from its PNG loader. Reading the unprefixed
  `Thumb::MTime` silently yields `NULL`, i.e. "stale", i.e. a cache that is
  written on every run and never read.

## Video

`-Dvideo=auto` detects `gstreamer-app-1.0` and `gstreamer-video-1.0`.
Use `-Dvideo=disabled` to omit the player, discovery and MIME associations.
Playback and poster decoding require matching plugins for the container
and codec. The shared thumbnail cache stores clip length in microseconds
as `ggaze::DurationUS`. See [mixed folders](architecture.md#video-in-mixed-folders).

The silent fixture in `tests/fixtures/clip.webm` uses the VP8 decoder
from the good plugin set. To regenerate it, use a test pattern with
the same dimensions, duration and frame rate.

```sh
ffmpeg -f lavfi -i testsrc2=size=160x90:rate=24 -t 3 -an -c:v libvpx -g 24 -threads 2 -b:v 100k clip.webm
```

## Settings keys (GSettings schema `org.buetow.ggaze`)

- `sort`            — enum: name / capture-time / size. The historical
  `capture-time` key value sorts by filesystem modification time.
- `wrap`            — bool: wrap at folder ends
- `background`      — enum: black / dark / grey / checker
- `scroll-behavior` — enum: zoom / pan-when-zoomed / navigate
- `slideshow-delay` — double (seconds)
- `video-muted` — boolean, defaults to true
- `video-autoplay` — boolean, defaults to false
- `thumbnail-size` — int: grid thumbnail pixel size (resizable via `+`/`-`)
- `hide-trashed`    — bool
- `hide-raw-sidecars` — bool: hide RAW files with JPEG twins by default.
  An explicit DNG or RAF open reveals pairs for that folder session.
- `enhance-preview-thumbnails` — bool: preview thumbnails on the edit
  panel's preset cards
- `window-geometry` — `(iiib)` (width, height, fullscreen, maximized): the
  window's size and maximized state, stored at close and restored on
  launch (fullscreen is not restored)
- `destinations`    — `a(ss)`: ordered array of `(name, path)` pairs for the
  `m` move popup. List order determines auto-assigned hotkeys (`1`, `2`, …).
  The first nine also have direct `Alt+1` through `Alt+9` bindings.
  An absolute path names a fixed directory. A path beginning with `./`
  resolves under each source image's parent directory.
  Edited via the Preferences dialog (`,`) or `gsettings`.
- `editors`          — `a(ss)`: ordered array of `(name, command)` pairs for
  the `e` open-in-external popup. Commands use a file placeholder
  (`%f` = current file path); e.g. `gimp %f`, `identify %f`. Launched detached
  via `GSubprocess` (GLib), so ggaze stays responsive.
- `scripts`          — `a(ss)`: ordered array of `(name, command)` pairs for
  the `!` run-script popup. Run **asynchronously** through `/bin/sh -c`
  (pipes/redirection/`~/` work). Placeholders: `%f` = current image path,
  `%d` = current folder (paths passed as shell positional arguments). On exit,
  ggaze rescans the directory.
- `enhance-presets` — `a(ss)`: ordered array of `(name, gegl-graph)` pairs
  for the `a` edit panel (GEGL only). Up to 24 user presets follow the eight
  built-ins, which always have the digit keys.

## External deps

The Fedora package list is kept in one place: `README.md`, "Dependencies
(Fedora)". (This section used to carry a second copy, with a question mark
behind libadwaita and without libexif.)

## Testing

Run both Meson tracks. Unit tests run without a display. Integration tests
drive real GTK, including clipboard providers, in a private Xvfb session.
The coverage lane combines both tracks and enforces ≥80% line coverage for
each listed plain-C module with gcov/gcovr and `build-aux/coverage-gate.sh`.
Use the [build and test commands](../AGENTS.md#build--test--coverage).
