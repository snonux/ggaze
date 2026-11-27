#ifndef GGAZE_DETECT_H
#define GGAZE_DETECT_H

/*:*
 * ggaze — image format detection
 *
 * Content-sniffing (magic bytes), never extension-based. detect_format() takes
 * the first N bytes of a file and returns the detected GgazeFormat. The loader
 * uses this to dispatch to the right backend; see docs/architecture.md "Image
 * decode" and docs/tech-stack.md.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
   GGAZE_FMT_UNKNOWN = 0,
   GGAZE_FMT_JPEG, /* FF D8 FF */
   GGAZE_FMT_PNG,  /* 89 50 4E 47 0D 0A 1A 0A */
   GGAZE_FMT_GIF,  /* "GIF8" */
   GGAZE_FMT_WEBP, /* RIFF .... WEBP */
   GGAZE_FMT_TIFF, /* II 2A 00 | MM 00 2A */
   GGAZE_FMT_ICO,  /* 00 00 01 00 */
   GGAZE_FMT_JXL,  /* FF 0A | "....JXL " container */
   GGAZE_FMT_AVIF, /* ftyp avif/avis */
   GGAZE_FMT_HEIF  /* ftyp heic/heix/mif1 */
} GgazeFormat;

/* Sniff p_head (u_len bytes) and return the detected format. Never reads
 * past u_len. Returns GGAZE_FMT_UNKNOWN if the buffer is too short or
 * unrecognized. */
GgazeFormat detect_format(const guint8 *p_head, gsize u_len);

/* Short display name of e_format ("JPEG", "JXL", ...; "unknown" for
 * GGAZE_FMT_UNKNOWN), for error messages and toasts. Never NULL. */
const char *detect_format_name(GgazeFormat e_format);

/* How many bytes the loader sniffs from the start of a file before it picks
 * a backend. Every minimum returned by detect_min_file_len() is <= this, so a
 * sniff buffer that is shorter than the minimum proves the FILE is shorter
 * than the minimum (detect_reject_truncated() relies on that). */
#define GGAZE_DETECT_SNIFF_LEN 64

/* The smallest byte count a file starting with p_head can have and still
 * carry the complete mandatory header structure of its sniffed format:
 * signature plus the fixed-size boxes/chunks/segments every valid file of
 * that format must contain (a JXL container needs its ftyp and codestream
 * boxes, a PNG its IHDR chunk, ...). Deliberately an under-estimate --
 * entropy data, optional chunks and trailers are never counted -- so a
 * shorter file can never be valid, while a longer one may still be garbage
 * the real decoder has to reject. 0 (no constraint) for an unrecognised or
 * empty header. Exists because gdk-pixbuf on a glycin desktop hands such a
 * truncated file to a sandboxed loader subprocess that, for JXL, waits
 * forever for the bytes that never come (task tb2); rejecting the file up
 * front is the only bound the caller can put on that. */
gsize detect_min_file_len(const guint8 *p_head, gsize u_len);

/* Apply detect_min_file_len() to a sniff buffer: p_head/u_len must be either
 * the whole file or its first GGAZE_DETECT_SNIFF_LEN bytes. Returns TRUE
 * when the file is at least as long as its format's minimum (or its format
 * is unknown); FALSE with a recoverable G_IO_ERROR_INVALID_DATA naming the
 * format and both lengths otherwise (p_err may be NULL). */
gboolean detect_reject_truncated(const guint8 *p_head, gsize u_len,
                                 GError **p_err);

/* Per-dimension / total-pixel caps applied to EVERY decoder's declared or
 * reported dimensions before any allocation sized off them (JPEG frame
 * header, libjpeg output, libjxl basic info, libavif/libheif decoded
 * planes, and for the GdkPixbuf fallback the size a PNG / GIF / WebP header
 * declares plus the size of whatever pixbuf it hands back).
 * Defined once here, enforced by detect_dims_within_bounds() below, so the
 * backends cannot drift out of sync -- they used to carry three copies of
 * the same constants and the AVIF backend had no cap at all. 32768 per side
 * / 100M total pixels (~400 MB RGBA) comfortably admits real camera photos.
 * The GGAZE_JPEG_* spellings are kept as aliases for the JPEG peek helpers.
 */
#define GGAZE_IMAGE_MAX_SIDE 32768
#define GGAZE_IMAGE_MAX_PIXELS 100000000ULL
#define GGAZE_JPEG_MAX_SIDE GGAZE_IMAGE_MAX_SIDE
#define GGAZE_JPEG_MAX_PIXELS GGAZE_IMAGE_MAX_PIXELS

/* The one bounds check every backend runs before allocating pixels: rejects
 * a zero side, a side over GGAZE_IMAGE_MAX_SIDE, a pixel count over
 * GGAZE_IMAGE_MAX_PIXELS, and a side that does not fit the gint
 * GdkMemoryTexture takes; then computes the RGBA byte length with checked
 * 64-bit arithmetic. c_backend prefixes the error message ("jxl", ...).
 * Returns TRUE and stores the byte length in *p_rgba_len (may be NULL) when
 * within bounds; FALSE with a recoverable G_IO_ERROR (p_err may be NULL)
 * otherwise. */
gboolean detect_dims_within_bounds(const char *c_backend, guint64 u_w,
                                   guint64 u_h, gsize *p_rgba_len,
                                   GError **p_err);

/* The pixel size a PNG, GIF or WebP declares in its first bytes, for the
 * formats only the GdkPixbuf fallback decodes: a PNG's IHDR, a GIF's
 * logical screen, a WebP's VP8X canvas or -- in a file without one -- its
 * VP8 / VP8L frame. All of them sit inside the first
 * GGAZE_DETECT_SNIFF_LEN bytes, so the loader's sniff buffer is enough.
 * TRUE with *p_w and *p_h set when p_head is one of those formats and
 * holds the whole field; FALSE (outputs untouched) for every other format
 * and for a header cut short or without the structure the size lives in.
 * Never reads past u_len. The size is the declared one, as untrusted as
 * the file. */
gboolean detect_header_dims(const guint8 *p_head, gsize u_len, guint32 *p_w,
                            guint32 *p_h);

/* The cap, applied to what detect_header_dims() reads: FALSE with a
 * G_IO_ERROR_NOT_SUPPORTED (p_err may be NULL) when p_head declares a side
 * over GGAZE_IMAGE_MAX_SIDE or more than GGAZE_IMAGE_MAX_PIXELS; TRUE
 * otherwise -- including for a format it reads no size of and for a
 * declared side of 0, which the decoder refuses on its own. It exists
 * because gdk-pixbuf has no cap of its own that a caller can rely on: a
 * 12 KB PNG declaring 10001x10001 decoded to 100 megapixels (task sn4),
 * and on a glycin desktop a 43-byte GIF declaring 20000x20000 does not
 * come back at all. A PNG whose first chunk is not IHDR is refused here
 * too (G_IO_ERROR_INVALID_DATA): no decoder accepts one, and a size that
 * cannot be read where every decoder reads it is not a small size (the
 * lesson of rn4).
 *
 * The error message begins with the format's name ("PNG: ", "GIF: ",
 * "WebP: "), which is how a test tells this guard's refusal from the
 * later check on a decoded pixbuf ("decoded image: "): both end in the
 * same error code.
 *
 * For a GIF this is half the guard. The header holds the LOGICAL SCREEN
 * only; each frame has an image descriptor of its own further into the
 * file, and that is what a decoder allocates for (a 1x1 screen with a
 * 60000x60000 frame passes here). Every call site that hands a GIF to a
 * decoder therefore also runs animation_gif_frames_within_bounds()
 * (loader/animation.h) over the whole file. The call sites are three --
 * the pixbuf backend's load, the fit-to-size decode and
 * loader_peek_dimensions(), whose gdk_pixbuf_get_file_info() is a decoder
 * run on a glycin desktop -- and all three apply both checks. */
gboolean detect_header_within_bounds(const guint8 *p_head, gsize u_len,
                                     GError **p_err);

/* --- the JPEG frame-header walk -------------------------------------------
 *
 * A JPEG's frame header (SOFn) declares up to 65535x65535 in a few bytes,
 * and the decoders behind ggaze size their work off it before they look at
 * the scan: gdk-pixbuf's glycin loader pre-allocates and stalls for tens of
 * seconds with no cancellable (mu0 review), libjpeg decodes an 8188x8188
 * partial of garbage at 1/8 scale. So every JPEG-decoding call site reads
 * the frame header first, with the walk below, and refuses the file when
 * the declared size is over the caps (detect_jpeg_peek_admits()).
 *
 * That guard is only as good as the walk's agreement with the decoders: a
 * walk that reads a DIFFERENT frame header than the decoder does protects
 * nothing. The decoders are third-party code that changes under ggaze
 * (libjpeg-turbo, gdk-pixbuf 2.42's libjpeg loader on CI, glycin's
 * zune-jpeg on a current desktop), and they do not read a marker stream
 * alike, so the walk does not try to be any one of them. It fails closed
 * instead: it walks from the SOI to the first scan header (SOS) and
 * reports a size only for a file with EXACTLY ONE frame header (SOFn: any
 * of FF C0-CF but C4, C8, CC) ahead of it, reached through nothing the
 * decoders are known to read differently. Everything else has NO frame
 * header as far as the guard is concerned, and is refused:
 *   - no SOFn ahead of the SOS, or an EOI first (nothing to size);
 *   - two or more SOFn ahead of the SOS. Each decoder takes the first one
 *     IT knows for the frame, and they know different ones: zune-jpeg
 *     0.5.15 handles C0-C2 and skips every other SOFn as an ordinary
 *     segment, so behind a lossless or arithmetic SOFn it reads the next
 *     baseline one, where libjpeg has long stopped (rn4 review: a 16x16
 *     SOF3 ahead of a 65500x65500 SOF0 was admitted as 16x16);
 *   - a SOFn whose length is not 8 + 3 x its component count, or that has
 *     no components: both decoders refuse it, and a longer one could hold
 *     another frame header in the bytes the walk would skip;
 *   - a restart marker (FF D0-D7), TEM (FF 01) or a second SOI: libjpeg
 *     takes these for markers without a length, zune-jpeg skips them as
 *     length-prefixed segments (measured, glycin-loaders 2.2.6), so the
 *     bytes behind one are two different files to the two decoders;
 *   - a segment length under 2 (a length counts itself): libjpeg reads a
 *     COM / APPn like that as empty, zune-jpeg fails;
 *   - an APP0 declaring a length under 8 (JFIF's is 16, JFXX's at least
 *     8): zune-jpeg 0.5.15 reads one byte past an APP0 of length 6, eats
 *     the FF of the marker behind it and resyncs onto a later one (rn4
 *     review: a 16x16 SOF0 right behind such an APP0, the huge one further
 *     on). This closes the one read-past known in that decoder;
 *   - the end of the file, a read error, or a segment that runs past it
 *     (so a file cut ahead of its scan header has no frame header either);
 *   - more stray bytes in total than STREAMREAD_JPEG_MAX_PAD, or more
 *     segments than GGAZE_JPEG_PEEK_MAX_SEGMENTS.
 * Between those, the walk follows the marker stream the way libjpeg's
 * next_marker() does (streamread_jpeg_marker_budgeted(): stray bytes and
 * FF fill bytes ahead of a marker are skipped, FF 00 is a stuffed zero and
 * no marker) and skips every other segment (APPn, COM, DQT, DHT, DAC, DRI,
 * DNL, the reserved ones) by its declared length.
 *
 * What that establishes, and what it does not. The agreement with the
 * decoders is MEASURED, not proven: against the layouts in
 * tests/helpers/jpeg_layouts.h (each one a file that once got a decoy past
 * the guard), with libjpeg-turbo 3.1 and glycin-loaders 2.2.6 /
 * zune-jpeg 0.5.15, whose header parse was also read arm by arm for
 * segments it does not consume by their declared length (the APP0 above
 * is the only one found). A decoder that reads some OTHER segment past or
 * short of its length, or that takes a marker the walk skips for the start
 * of something, can still be steered to a frame header the walk never saw;
 * a new decoder version is a reason to run those layouts again, and a new
 * disagreement is one more rule here, not a different design. What a
 * decoder does AFTER the first scan header is outside the walk too (both
 * of today's refuse a second frame header there).
 *
 * Task rn4: the scan before the walk took FF 00 for a segment (and hopped
 * over the real frame header to a decoy), called a length under 2 "not a
 * JPEG" (which every caller read as "go ahead"), and looked at a fixed
 * 64 KiB prefix only (which refused every camera JPEG with a full-size
 * EXIF preview ahead of its frame header: 101 of the 601 in the local
 * corpus). Its first walk stopped at the first SOFn and trusted every
 * segment length, which the review's two layouts above got past.
 *
 * The walk is bounded by segments, not bytes: a segment is skipped with a
 * seek, so its cost is one read per segment however far in the scan
 * header lies. */

/* More marker segments ahead of the scan header than any real file has:
 * an ICC profile may span 255 APP2 segments and extended XMP as many APP1
 * ones; a camera file has a dozen. Past this the walk gives up (no frame
 * header) instead of following a crafted chain to the end of the file. */
#define GGAZE_JPEG_PEEK_MAX_SEGMENTS 1024

typedef enum {
   GGAZE_JPEG_PEEK_OK,       /* Exactly one frame header ahead of the first
                              * scan header; *p_w and *p_h are the size it
                              * declares (either may be 0, or over the
                              * caps: the caller judges). */
   GGAZE_JPEG_PEEK_NOT_JPEG, /* No SOI (FF D8) at the start, or nothing to
                              * read at all (NULL, empty, unopenable, a read
                              * that fails before the SOI): not a JPEG as
                              * far as this guard can tell, so it has
                              * nothing to say and the caller's next check
                              * or the real decoder judges the bytes. */
   GGAZE_JPEG_PEEK_NO_FRAME  /* An SOI, but no frame header the decoders
                              * would agree on (the list above). The
                              * declared size is unknown and may be
                              * anything: callers MUST refuse the file like
                              * an oversized one, never proceed as for
                              * GGAZE_JPEG_PEEK_NOT_JPEG. */
} GgazeJpegPeekStatus;

/* Walk p_buf (a whole JPEG file in memory) to its first scan header and
 * report the one frame header ahead of it. No decoder is involved and
 * nothing but the buffer is read. *p_w and *p_h are written for
 * GGAZE_JPEG_PEEK_OK only. */
GgazeJpegPeekStatus detect_jpeg_peek_dims_from_bytes(const guint8 *p_buf,
                                                     gsize u_len, guint32 *p_w,
                                                     guint32 *p_h);

/* The same walk over the file at c_path, for the call sites that hand a
 * path to a decoder (the thumbnail and info paths, through loader.c)
 * instead of loading the bytes first. Reads the segment headers only: the
 * payloads are seeked over, so a scan header megabytes into the file
 * costs a few reads, not the file. A path that is not a regular file and
 * cannot seek (a FIFO) is walked as far as its buffered reads reach and
 * fails closed (GGAZE_JPEG_PEEK_NO_FRAME) at the first segment larger than
 * the buffer. *p_w and *p_h are written for GGAZE_JPEG_PEEK_OK only. */
GgazeJpegPeekStatus detect_jpeg_peek_dims_from_path(const char *c_path,
                                                    guint32 *p_w, guint32 *p_h);

/* Compare a JPEG's declared u_w/u_h against the caps above (a thin wrapper
 * over detect_dims_within_bounds() with the "jpeg" prefix). Returns TRUE if
 * within bounds. On an oversized violation, returns FALSE and (if p_err is
 * non-NULL) sets *p_err to a G_IO_ERROR describing the limit -- callers that
 * don't propagate a GError (e.g. info.c, which simply omits dimensions on
 * any failure) may pass NULL. A zero side is within bounds: a height of 0
 * is legal JPEG (a DNL marker supplies it later), which the decoders here
 * refuse on their own and promptly -- when it is the file's ONE frame
 * header, which is what GGAZE_JPEG_PEEK_OK says of the size it comes
 * with. It is still no size to report: loader_peek_dimensions() answers
 * FALSE for it without asking any decoder. */
gboolean detect_jpeg_dims_within_bounds(guint32 u_w, guint32 u_h,
                                        GError **p_err);

/* The guard itself, on a walk's result: may a decoder see this file? TRUE
 * for a frame header within the caps and for GGAZE_JPEG_PEEK_NOT_JPEG (not
 * this guard's file). FALSE with p_err set (may be NULL) for an oversized
 * frame header (G_IO_ERROR_NOT_SUPPORTED) and for GGAZE_JPEG_PEEK_NO_FRAME
 * (G_IO_ERROR_INVALID_DATA): a JPEG whose frame header cannot be read the
 * way the decoders read it is refused, not waved through. One function so
 * the three call sites (jpeg.c, pixbuf.c, loader.c) cannot drift apart on
 * what "no frame header" means -- that drift was failure path B of rn4. */
gboolean detect_jpeg_peek_admits(GgazeJpegPeekStatus e_status, guint32 u_w,
                                 guint32 u_h, GError **p_err);

G_END_DECLS

#endif /* GGAZE_DETECT_H */