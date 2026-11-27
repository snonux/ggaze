/*:*
 * ggaze — image format detection
 *
 * Magic-byte sniffing. No GTK -> unit-testable. detect_format() and
 * detect_jpeg_peek_dims_from_bytes() operate on bytes already in memory and
 * do no I/O; detect_jpeg_peek_dims_from_path() is the one exception: it
 * opens the file and walks its marker segments for call sites that hand a
 * path straight to a decoder rather than loading bytes themselves (the
 * thumbnail and info paths, through loader.c). Both are ONE walk over a
 * GInputStream (_jpeg_walk(), on a memory stream or a buffered file
 * stream), so the in-memory and the on-disk answer cannot differ, and it
 * shares its marker step with icc.c and intact.c (streamread.h). What the
 * walk guarantees, which markers end it and why -- it has to read the frame
 * header every decoder behind it reads, or none -- is in detect.h (task
 * rn4). detect_jpeg_peek_admits() turns a walk's result into the verdict
 * every JPEG-decoding call site (jpeg.c, pixbuf.c, loader.c) applies, so
 * the bound comparison, the fail-closed rule and the error messages exist
 * once (mu0).
 *
 * The same idea closes a second stall (task tb2): every magic-number rule
 * carries the smallest complete file its format allows, and
 * detect_reject_truncated() lets the loader refuse a file shorter than that
 * before any decoder sees it. On a glycin desktop (Fedora >= 41) gdk-pixbuf
 * forwards unknown-to-it formats to sandboxed loader subprocesses, and the
 * JXL one was measured to wait forever on a truncated codestream, with no
 * cancellable or timeout the caller could apply; the minimum-length gate is
 * the one bound available from this side.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "detect.h"

#include <gio/gio.h>
#include <string.h>

#include "streamread.h"

/* Smallest complete file per signature (see detect_min_file_len() in
 * detect.h for the contract: signature plus the fixed-size mandatory header
 * structure, never entropy data, optional parts or trailers, so these are
 * under-estimates a valid file can never fall below). Each must stay <=
 * GGAZE_DETECT_SNIFF_LEN; test_detect.c asserts that. */
enum {
   /* SOI (2) + smallest frame header (marker 2, length 2, precision 1,
    * height 2, width 2, Nf 1, one component 3 = 13) + smallest scan header
    * (marker 2, length 2, Ns 1, one component 2, Ss/Se/AhAl 3 = 10). EOI
    * is not counted: a camera-truncated file lacking it still decodes. */
   MIN_LEN_JPEG = 25,
   /* 8-byte signature + IHDR chunk (length 4, type 4, data 13, CRC 4). */
   MIN_LEN_PNG = 33,
   /* 6-byte header + 7-byte logical screen descriptor. */
   MIN_LEN_GIF = 13,
   /* 12-byte RIFF/WEBP header + the first chunk's 8-byte header. */
   MIN_LEN_WEBP = 20,
   /* 8-byte header + 2-byte entry count + one 12-byte IFD entry. */
   MIN_LEN_TIFF = 22,
   /* 6-byte ICONDIR + one 16-byte ICONDIRENTRY. */
   MIN_LEN_ICO = 22,
   /* 2-byte signature + the bit-packed SizeHeader / ImageMetadata / frame
    * header / TOC (never under 4 bytes together) + at least 2 bytes of
    * group data. The smallest valid codestream known (jxl art) is 12
    * bytes; 8 leaves margin below it. */
   MIN_LEN_JXL_CODESTREAM = 8,
   /* 12-byte signature box + 16-byte ftyp box (size, type, major brand,
    * minor version; the mandatory "jxl " compatible brand would add 4) +
    * 8-byte jxlc box header + MIN_LEN_JXL_CODESTREAM of codestream. */
   MIN_LEN_JXL_CONTAINER = 44,
   /* 16-byte ftyp box + 12-byte meta FullBox header + 8-byte mdat box
    * header; the mandatory meta children (hdlr, pitm, iloc, iinf, iprp)
    * add far more in any real file. Shared by AVIF and HEIF. */
   MIN_LEN_BMFF = 36,
};

/* One magic-number rule: u_len bytes of p_magic at p_offset identify
 * e_format, whose smallest complete file is u_min_len bytes. Rules are
 * tried in order; the first match wins. */
typedef struct {
   GgazeFormat   e_format;
   gsize         u_offset;
   gsize         u_len;
   const guint8 *p_magic;
   gsize         u_min_len;
} MagicRule;

static const guint8 MAGIC_JPEG[] = {0xFF, 0xD8, 0xFF};
static const guint8 MAGIC_PNG[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
static const guint8 MAGIC_GIF[] = {'G', 'I', 'F', '8'};
static const guint8 MAGIC_RIFF[]    = {'R', 'I', 'F', 'F'};
static const guint8 MAGIC_WEBP[]    = {'W', 'E', 'B', 'P'};
static const guint8 MAGIC_TIFF_LE[] = {'I', 'I', 0x2A, 0x00};
static const guint8 MAGIC_TIFF_BE[] = {'M', 'M', 0x00, 0x2A};
static const guint8 MAGIC_ICO[]     = {0x00, 0x00, 0x01, 0x00};
static const guint8 MAGIC_JXL_CS[]  = {0xFF, 0x0A};
static const guint8 MAGIC_JXL_BOX[] = {0x00, 0x00, 0x00, 0x0C,
                                       'J',  'X',  'L',  ' '};
static const guint8 MAGIC_FTYP[]    = {'f', 't', 'y', 'p'};
static const guint8 MAGIC_AVIF[]    = {'a', 'v', 'i', 'f'};
static const guint8 MAGIC_AVIS[]    = {'a', 'v', 'i', 's'};
static const guint8 MAGIC_HEIC[]    = {'h', 'e', 'i', 'c'};
static const guint8 MAGIC_HEIX[]    = {'h', 'e', 'i', 'x'};
static const guint8 MAGIC_MIF1[]    = {'m', 'i', 'f', '1'};

/* Single-magic formats (WebP and the ISO BMFF brands need two checks and are
 * handled after this table). */
static const MagicRule MAGIC_RULES[] = {
   {GGAZE_FMT_JPEG, 0, sizeof(MAGIC_JPEG), MAGIC_JPEG, MIN_LEN_JPEG},
   {GGAZE_FMT_PNG, 0, sizeof(MAGIC_PNG), MAGIC_PNG, MIN_LEN_PNG},
   {GGAZE_FMT_GIF, 0, sizeof(MAGIC_GIF), MAGIC_GIF, MIN_LEN_GIF},
   {GGAZE_FMT_TIFF, 0, sizeof(MAGIC_TIFF_LE), MAGIC_TIFF_LE, MIN_LEN_TIFF},
   {GGAZE_FMT_TIFF, 0, sizeof(MAGIC_TIFF_BE), MAGIC_TIFF_BE, MIN_LEN_TIFF},
   {GGAZE_FMT_ICO, 0, sizeof(MAGIC_ICO), MAGIC_ICO, MIN_LEN_ICO},
   {GGAZE_FMT_JXL, 0, sizeof(MAGIC_JXL_CS), MAGIC_JXL_CS,
    MIN_LEN_JXL_CODESTREAM},
   {GGAZE_FMT_JXL, 0, sizeof(MAGIC_JXL_BOX), MAGIC_JXL_BOX,
    MIN_LEN_JXL_CONTAINER},
};

static gboolean
_has_magic(const guint8 *p_head, gsize u_len, gsize u_offset,
           const guint8 *p_magic, gsize u_magic_len) {
   return (u_len >= u_offset + u_magic_len &&
           memcmp(p_head + u_offset, p_magic, u_magic_len) == 0);
}

/* ISO BMFF (AVIF / HEIF): an "ftyp" box at offset 4 and the brand at 8. */
static GgazeFormat
_detect_bmff(const guint8 *p_head, gsize u_len) {
   if (!_has_magic(p_head, u_len, 4, MAGIC_FTYP, 4)) {
      return (GGAZE_FMT_UNKNOWN);
   }
   if (_has_magic(p_head, u_len, 8, MAGIC_AVIF, 4) ||
       _has_magic(p_head, u_len, 8, MAGIC_AVIS, 4)) {
      return (GGAZE_FMT_AVIF);
   }
   if (_has_magic(p_head, u_len, 8, MAGIC_HEIC, 4) ||
       _has_magic(p_head, u_len, 8, MAGIC_HEIX, 4) ||
       _has_magic(p_head, u_len, 8, MAGIC_MIF1, 4)) {
      return (GGAZE_FMT_HEIF);
   }
   return (GGAZE_FMT_UNKNOWN);
}

/* The one sniff behind detect_format() and detect_min_file_len(): returns
 * the format and stores the matched signature's minimum complete-file
 * length in *p_min_len (0 when unrecognised). Kept together so a signature
 * can never gain a format without a minimum, or vice versa. */
static GgazeFormat
_sniff(const guint8 *p_head, gsize u_len, gsize *p_min_len) {
   *p_min_len = 0;
   if (p_head == NULL || u_len == 0) {
      return (GGAZE_FMT_UNKNOWN);
   }
   for (gsize u = 0; u < G_N_ELEMENTS(MAGIC_RULES); u++) {
      const MagicRule *p_r = &MAGIC_RULES[u];
      if (_has_magic(p_head, u_len, p_r->u_offset, p_r->p_magic, p_r->u_len)) {
         *p_min_len = p_r->u_min_len;
         return (p_r->e_format);
      }
   }
   /* WebP: RIFF .... WEBP */
   if (_has_magic(p_head, u_len, 0, MAGIC_RIFF, 4) &&
       _has_magic(p_head, u_len, 8, MAGIC_WEBP, 4)) {
      *p_min_len = MIN_LEN_WEBP;
      return (GGAZE_FMT_WEBP);
   }
   GgazeFormat e_bmff = _detect_bmff(p_head, u_len);
   if (e_bmff != GGAZE_FMT_UNKNOWN) {
      *p_min_len = MIN_LEN_BMFF;
   }
   return (e_bmff);
}

GgazeFormat
detect_format(const guint8 *p_head, gsize u_len) {
   gsize u_min_len;
   return (_sniff(p_head, u_len, &u_min_len));
}

const char *
detect_format_name(GgazeFormat e_format) {
   switch (e_format) {
   case GGAZE_FMT_JPEG:
      return ("JPEG");
   case GGAZE_FMT_PNG:
      return ("PNG");
   case GGAZE_FMT_GIF:
      return ("GIF");
   case GGAZE_FMT_WEBP:
      return ("WebP");
   case GGAZE_FMT_TIFF:
      return ("TIFF");
   case GGAZE_FMT_ICO:
      return ("ICO");
   case GGAZE_FMT_JXL:
      return ("JXL");
   case GGAZE_FMT_AVIF:
      return ("AVIF");
   case GGAZE_FMT_HEIF:
      return ("HEIF");
   case GGAZE_FMT_UNKNOWN:
   default:
      return ("unknown");
   }
}

gsize
detect_min_file_len(const guint8 *p_head, gsize u_len) {
   gsize u_min_len;
   (void)_sniff(p_head, u_len, &u_min_len);
   return (u_min_len);
}

gboolean
detect_reject_truncated(const guint8 *p_head, gsize u_len, GError **p_err) {
   gsize       u_min_len;
   GgazeFormat e_format = _sniff(p_head, u_len, &u_min_len);
   /* u_len is the whole file or GGAZE_DETECT_SNIFF_LEN bytes of it, and
    * every minimum is <= GGAZE_DETECT_SNIFF_LEN, so u_len < u_min_len can
    * only mean the file itself is too short. */
   if (u_len >= u_min_len) {
      return (TRUE);
   }
   g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
               "truncated %s file: %" G_GSIZE_FORMAT
               " bytes, the smallest complete %s file is %" G_GSIZE_FORMAT,
               detect_format_name(e_format), u_len,
               detect_format_name(e_format), u_min_len);
   return (FALSE);
}

/* JPEG marker codes the frame-header walk tells apart. SOF0-SOF15 span
 * 0xC0-0xCF, but three codes in that range are reused for non-frame
 * segments and must be skipped rather than misread as a frame header. */
#define GGAZE_JPEG_MARKER_TEM 0x01
#define GGAZE_JPEG_MARKER_DHT 0xC4
#define GGAZE_JPEG_MARKER_JPG 0xC8
#define GGAZE_JPEG_MARKER_DAC 0xCC
#define GGAZE_JPEG_MARKER_RST0 0xD0
#define GGAZE_JPEG_MARKER_SOS 0xDA

/* A SOFn's fixed part: length (2), precision (1), height (2), width (2),
 * component count (1). A frame header declaring a shorter length is one no
 * decoder accepts. */
#define GGAZE_JPEG_SOF_MIN_LEN 8

static gboolean
_is_sof_marker(guint8 u_marker) {
   return (u_marker >= 0xC0 && u_marker <= 0xCF &&
           u_marker != GGAZE_JPEG_MARKER_DHT &&
           u_marker != GGAZE_JPEG_MARKER_JPG &&
           u_marker != GGAZE_JPEG_MARKER_DAC);
}

/* TRUE for a marker that ends the walk with no frame header (detect.h has
 * the reasons): RST0-RST7 (D0-D7), SOI (D8), EOI (D9), SOS (DA) -- one
 * contiguous range -- and TEM. The first three and TEM are where libjpeg
 * and zune-jpeg read on differently; EOI and SOS are where there is
 * nothing left to find. */
static gboolean
_marker_ends_walk(guint8 u_marker) {
   return (u_marker == GGAZE_JPEG_MARKER_TEM ||
           (u_marker >= GGAZE_JPEG_MARKER_RST0 &&
            u_marker <= GGAZE_JPEG_MARKER_SOS));
}

/* The stream is right behind a SOFn's length field (u_seglen): read the
 * declared size. *p_w and *p_h are written only when the frame header is
 * whole -- a file that ends inside it has no size (libjpeg, reading from
 * memory, makes one up from the EOI it fakes at the end of its input). */
static GgazeJpegPeekStatus
_jpeg_walk_sof(GInputStream *p_in, gsize u_seglen, guint32 *p_w, guint32 *p_h) {
   guint8 c_sof[GGAZE_JPEG_SOF_MIN_LEN - 2]; /* precision, h, w, components */
   if (u_seglen < GGAZE_JPEG_SOF_MIN_LEN ||
       streamread_exact(p_in, c_sof, sizeof(c_sof), NULL) != STREAMREAD_OK) {
      return (GGAZE_JPEG_PEEK_NO_FRAME);
   }
   *p_h = ((guint32)c_sof[1] << 8) | c_sof[2];
   *p_w = ((guint32)c_sof[3] << 8) | c_sof[4];
   return (GGAZE_JPEG_PEEK_OK);
}

/* One step of the walk: find the next marker and, unless it ends the walk,
 * take its segment. TRUE to keep walking. FALSE when the walk is over,
 * with *p_status set: GGAZE_JPEG_PEEK_OK from a frame header (and the size
 * in *p_w and *p_h), GGAZE_JPEG_PEEK_NO_FRAME for everything else -- no
 * marker (EOF, a read error, the padding budget *pu_pad spent), a marker
 * that ends the walk, or a segment whose length is under 2 or runs past
 * the end. Every length read from the file is 16 bits and is checked
 * before it is used, so nothing here can run away. */
static gboolean
_jpeg_walk_step(GInputStream *p_in, gsize *pu_pad, guint32 *p_w, guint32 *p_h,
                GgazeJpegPeekStatus *p_status) {
   guint8 u_marker = 0;
   guint8 c_len[2];
   *p_status = GGAZE_JPEG_PEEK_NO_FRAME;
   if (streamread_jpeg_marker_budgeted(p_in, &u_marker, pu_pad, NULL) !=
          STREAMREAD_OK ||
       _marker_ends_walk(u_marker) ||
       streamread_exact(p_in, c_len, sizeof(c_len), NULL) != STREAMREAD_OK) {
      return (FALSE);
   }
   gsize u_seglen = ((gsize)c_len[0] << 8) | c_len[1];
   if (_is_sof_marker(u_marker)) {
      *p_status = _jpeg_walk_sof(p_in, u_seglen, p_w, p_h);
      return (FALSE);
   }
   /* A length counts its own two bytes. The skip is a seek on a file, so
    * a segment running past the end shows as EOF here or at the next
    * marker read, never as a size. */
   return (u_seglen >= 2 &&
           streamread_skip(p_in, u_seglen - 2, NULL) == STREAMREAD_OK);
}

/* The walk behind both entry points (detect.h says what it guarantees):
 * SOI, then marker by marker to the first frame header, giving up after
 * GGAZE_JPEG_PEEK_MAX_SEGMENTS segments or STREAMREAD_JPEG_MAX_PAD stray
 * bytes in total. A failed or short read of the SOI itself is "not a JPEG"
 * (the caller's decoder reports the unreadable file); once the SOI has
 * been seen, every failure is "no frame header". */
static GgazeJpegPeekStatus
_jpeg_walk(GInputStream *p_in, guint32 *p_w, guint32 *p_h) {
   guint8 c_soi[2];
   if (streamread_exact(p_in, c_soi, sizeof(c_soi), NULL) != STREAMREAD_OK ||
       c_soi[0] != 0xFF || c_soi[1] != 0xD8) {
      return (GGAZE_JPEG_PEEK_NOT_JPEG);
   }
   GgazeJpegPeekStatus e_status = GGAZE_JPEG_PEEK_NO_FRAME;
   gsize               u_pad    = 0;
   for (guint u = 0; u < GGAZE_JPEG_PEEK_MAX_SEGMENTS; u++) {
      if (!_jpeg_walk_step(p_in, &u_pad, p_w, p_h, &e_status)) {
         return (e_status);
      }
   }
   return (GGAZE_JPEG_PEEK_NO_FRAME);
}

GgazeJpegPeekStatus
detect_jpeg_peek_dims_from_bytes(const guint8 *p_buf, gsize u_len, guint32 *p_w,
                                 guint32 *p_h) {
   if (p_buf == NULL || u_len == 0 || u_len > (gsize)G_MAXSSIZE) {
      return (GGAZE_JPEG_PEEK_NOT_JPEG);
   }
   /* A stream over the caller's buffer (not copied, not freed): the same
    * walk as the on-disk one, with a skip that is a pointer move. */
   GInputStream *p_in =
      g_memory_input_stream_new_from_data(p_buf, (gssize)u_len, NULL);
   GgazeJpegPeekStatus e_status = _jpeg_walk(p_in, p_w, p_h);
   g_object_unref(p_in);
   return (e_status);
}

GgazeJpegPeekStatus
detect_jpeg_peek_dims_from_path(const char *c_path, guint32 *p_w,
                                guint32 *p_h) {
   if (c_path == NULL) {
      return (GGAZE_JPEG_PEEK_NOT_JPEG);
   }
   GFile            *p_file = g_file_new_for_path(c_path);
   GFileInputStream *p_raw  = g_file_read(p_file, NULL, NULL);
   g_object_unref(p_file);
   if (p_raw == NULL) {
      return (GGAZE_JPEG_PEEK_NOT_JPEG); /* unreadable: let the real decoder
                                          * produce its own error */
   }
   /* Buffered, because the marker search reads a byte at a time; every
    * read below is a read_all (streamread_exact), so a FIFO, a pipe or a
    * GVFS stream delivering the header in pieces is read the same as a
    * file that has it all. The buffered stream owns and closes p_raw. */
   GInputStream *p_in = g_buffered_input_stream_new(G_INPUT_STREAM(p_raw));
   g_object_unref(p_raw);
   GgazeJpegPeekStatus e_status = _jpeg_walk(p_in, p_w, p_h);
   g_object_unref(p_in);
   return (e_status);
}

gboolean
detect_jpeg_peek_admits(GgazeJpegPeekStatus e_status, guint32 u_w, guint32 u_h,
                        GError **p_err) {
   switch (e_status) {
   case GGAZE_JPEG_PEEK_OK:
      return (detect_jpeg_dims_within_bounds(u_w, u_h, p_err));
   case GGAZE_JPEG_PEEK_NO_FRAME:
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                  "jpeg: no readable frame header (damaged file?); refusing "
                  "to decode an image of unknown size");
      return (FALSE);
   case GGAZE_JPEG_PEEK_NOT_JPEG:
   default:
      return (TRUE);
   }
}

gboolean
detect_dims_within_bounds(const char *c_backend, guint64 u_w, guint64 u_h,
                          gsize *p_rgba_len, GError **p_err) {
   if (u_w == 0 || u_h == 0) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "%s: zero-sized image (%" G_GUINT64_FORMAT
                  "x%" G_GUINT64_FORMAT ")",
                  c_backend, u_w, u_h);
      return (FALSE);
   }
   if (u_w > GGAZE_IMAGE_MAX_SIDE || u_h > GGAZE_IMAGE_MAX_SIDE ||
       u_w * u_h > GGAZE_IMAGE_MAX_PIXELS) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "%s: image too large (%" G_GUINT64_FORMAT
                  "x%" G_GUINT64_FORMAT ", max %d per side / %llu pixels)",
                  c_backend, u_w, u_h, GGAZE_IMAGE_MAX_SIDE,
                  (unsigned long long)GGAZE_IMAGE_MAX_PIXELS);
      return (FALSE);
   }
   /* Both sides are <= 32768 here, so w*h*4 is at most ~4e9 * 4 and fits a
    * 64-bit gsize; the gint and gsize checks are kept for 32-bit targets. */
   if (u_w > (guint64)G_MAXINT || u_h > (guint64)G_MAXINT) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "%s: dimensions exceed gint range", c_backend);
      return (FALSE);
   }
   guint64 u_bytes = u_w * u_h * 4u;
   if (u_bytes > (guint64)G_MAXSIZE) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "%s: buffer size overflows gsize", c_backend);
      return (FALSE);
   }
   if (p_rgba_len != NULL) {
      *p_rgba_len = (gsize)u_bytes;
   }
   return (TRUE);
}

/* --- declared size of the fallback's formats (detect.h, task sn4) -------- */

/* Where a PNG's size ends: signature (8), IHDR length (4), "IHDR" (4),
 * width (4), height (4), both big-endian. */
#define GGAZE_PNG_SIZE_END 24

static guint32
_le16(const guint8 *p) {
   return ((guint32)p[0] | ((guint32)p[1] << 8));
}

static guint32
_be32(const guint8 *p) {
   return (((guint32)p[0] << 24) | ((guint32)p[1] << 16) |
           ((guint32)p[2] << 8) | (guint32)p[3]);
}

static gboolean
_png_header_dims(const guint8 *p_head, gsize u_len, guint32 *p_w,
                 guint32 *p_h) {
   if (u_len < GGAZE_PNG_SIZE_END || memcmp(p_head + 12, "IHDR", 4) != 0) {
      return (FALSE);
   }
   *p_w = _be32(p_head + 16);
   *p_h = _be32(p_head + 20);
   return (TRUE);
}

/* "GIF8xa" (6), then the logical screen's width and height, 16 bits each,
 * little-endian. */
static gboolean
_gif_header_dims(const guint8 *p_head, gsize u_len, guint32 *p_w,
                 guint32 *p_h) {
   if (u_len < 10) {
      return (FALSE);
   }
   *p_w = _le16(p_head + 6);
   *p_h = _le16(p_head + 8);
   return (TRUE);
}

/* "RIFF" size "WEBP" (12), then the first chunk: fourcc at 12, size at 16,
 * payload from 20. Which chunk comes first says where the size is:
 *   VP8X  flags (1), reserved (3), canvas width - 1 (3), height - 1 (3)
 *   VP8   frame tag (3), start code 9D 01 2A, width (2), height (2), the
 *         low 14 bits of each (the top two are a scaling hint)
 *   VP8L  signature 2F, then width - 1 and height - 1, 14 bits each, in
 *         one little-endian 32-bit word
 * all little-endian. Anything else first is not a WebP a decoder takes.
 * The VP8X and VP8 fields end at offset 30, the VP8L one at 25 -- and a
 * complete lossless WebP can be that short (26 bytes) while declaring
 * 16384x16384, so each layout is checked against its own length. */
static gboolean
_webp_header_dims(const guint8 *p_head, gsize u_len, guint32 *p_w,
                  guint32 *p_h) {
   if (u_len < 25) {
      return (FALSE);
   }
   const guint8 *p_c = p_head + 20;
   if (u_len >= 30 && memcmp(p_head + 12, "VP8X", 4) == 0) {
      *p_w = 1u + (_le16(p_c + 4) | ((guint32)p_c[6] << 16));
      *p_h = 1u + (_le16(p_c + 7) | ((guint32)p_c[9] << 16));
      return (TRUE);
   }
   if (u_len >= 30 && memcmp(p_head + 12, "VP8 ", 4) == 0 && p_c[3] == 0x9D &&
       p_c[4] == 0x01 && p_c[5] == 0x2A) {
      *p_w = _le16(p_c + 6) & 0x3FFFu;
      *p_h = _le16(p_c + 8) & 0x3FFFu;
      return (TRUE);
   }
   if (memcmp(p_head + 12, "VP8L", 4) == 0 && p_c[0] == 0x2F) {
      guint32 u_bits = _le16(p_c + 1) | (_le16(p_c + 3) << 16);
      *p_w           = 1u + (u_bits & 0x3FFFu);
      *p_h           = 1u + ((u_bits >> 14) & 0x3FFFu);
      return (TRUE);
   }
   return (FALSE);
}

gboolean
detect_header_dims(const guint8 *p_head, gsize u_len, guint32 *p_w,
                   guint32 *p_h) {
   switch (detect_format(p_head, u_len)) {
   case GGAZE_FMT_PNG:
      return (_png_header_dims(p_head, u_len, p_w, p_h));
   case GGAZE_FMT_GIF:
      return (_gif_header_dims(p_head, u_len, p_w, p_h));
   case GGAZE_FMT_WEBP:
      return (_webp_header_dims(p_head, u_len, p_w, p_h));
   default:
      return (FALSE);
   }
}

gboolean
detect_header_within_bounds(const guint8 *p_head, gsize u_len, GError **p_err) {
   GgazeFormat e_format = detect_format(p_head, u_len);
   guint32     u_w = 0, u_h = 0;
   if (!detect_header_dims(p_head, u_len, &u_w, &u_h)) {
      /* Long enough to hold an IHDR and none there: fail closed (detect.h).
       * Every other "no size read" is a format this guard does not know or
       * a header its decoder rejects by itself. */
      if (e_format == GGAZE_FMT_PNG && u_len >= GGAZE_PNG_SIZE_END) {
         g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                     "PNG: the first chunk is not IHDR; refusing to decode "
                     "an image of unknown size");
         return (FALSE);
      }
      return (TRUE);
   }
   if (u_w == 0 || u_h == 0) {
      return (TRUE); /* not "too large": the decoder's to refuse */
   }
   return (detect_dims_within_bounds(detect_format_name(e_format), u_w, u_h,
                                     NULL, p_err));
}

gboolean
detect_jpeg_dims_within_bounds(guint32 u_w, guint32 u_h, GError **p_err) {
   /* A declared height of 0 is legal JPEG (a DNL marker supplies it later),
    * so a zero side is not "oversized": let the real decoder judge it. */
   if (u_w == 0 || u_h == 0) {
      return (TRUE);
   }
   return (detect_dims_within_bounds("jpeg", u_w, u_h, NULL, p_err));
}