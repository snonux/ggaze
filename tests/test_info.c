/*:*
 * ggaze — info / EXIF unit test
 *
 * Gathers EXIF from the fixtures: plain.jpg (orientation 1) and rot6.jpg
 * (orientation 6, 8x4 stored). Asserts dimensions, orientation, and that
 * the format string is non-empty. Uses $GGAZE_FIXTURES_DIR.
 *
 * Also covers hardening against malformed/crafted input: oversized JPEG
 * headers (mu0) and a malformed EXIF Orientation entry with a mismatched
 * format/undersized data buffer (lu0) -- both must fail safe, never crash --
 * and the truncated / empty / garbage-JXL files the loader's decode gate
 * (tb2) must turn away before gdk-pixbuf's glycin loaders can hang on them.
 * xb2: the colour-space line -- an embedded profile's name (swapped.png /
 * swapped.jpg), the sRGB assumption for an untagged file, an unreadable
 * profile (badicc.png) -- and info_exif_orientation() on its own.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "info.h"

#include <glib.h>
#include <libexif/exif-data.h>
#include <libexif/exif-tag.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ggaze-config.h"
#include "loader/detect.h"

static GgazeInfo *
info_from_fixture(const char *c_name) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char  *c_path = g_build_filename(c_dir, c_name, NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);
   GgazeInfo *p_info = info_new(p_file);
   g_assert_nonnull(p_info);
   g_object_unref(p_file);
   return (p_info);
}

static void
test_plain_jpeg(void) {
   GgazeInfo *p_info = info_from_fixture("plain.jpg");
   g_assert_cmpint(p_info->i_width, ==, 6);
   g_assert_cmpint(p_info->i_height, ==, 3);
   g_assert_cmpint(p_info->i_orientation, ==, 1); /* Horizontal (normal) */
   g_assert_nonnull(p_info->c_format);
   g_assert(p_info->i_size > 0);
   char *c_fmt = info_format(p_info);
   g_assert_nonnull(c_fmt);
   g_free(c_fmt);
   info_delete(p_info);
}

static void
test_rotated_jpeg(void) {
   GgazeInfo *p_info = info_from_fixture("rot6.jpg");
   /* Stored dimensions are 8x4 (before orientation is applied). */
   g_assert_cmpint(p_info->i_width, ==, 8);
   g_assert_cmpint(p_info->i_height, ==, 4);
   g_assert_cmpint(p_info->i_orientation, ==, 6); /* Rotate 90 CW */
   /* uo4: the card says what the tag means, not its number ("Orientation:
    * 6"), and that the view already honours it. */
   char *c_rot = info_format(p_info);
   g_assert_nonnull(
      g_strstr_len(c_rot, -1, "Orientation: rotated 90\u00b0 CW (applied)"));
   g_assert_null(g_strstr_len(c_rot, -1, "Orientation: 6"));
   g_free(c_rot);
   info_delete(p_info);
}

static void
test_png_no_exif(void) {
   GgazeInfo *p_info = info_from_fixture("small.png");
   g_assert_cmpint(p_info->i_width, ==, 5);
   g_assert_cmpint(p_info->i_height, ==, 2);
   g_assert_cmpint(p_info->i_orientation, ==, 0); /* no EXIF */
   g_assert_null(p_info->c_camera);               /* no EXIF → no camera */
   info_delete(p_info);
}

/* Byte-wise (alignment-safe) 16/32-bit reads and a 16-bit write, since the
 * TIFF fields below sit at arbitrary offsets inside a byte buffer -- casting
 * to a wider integer pointer and dereferencing would be misaligned-access
 * undefined behavior. */
static guint16
_tiff_u16(const guint8 *p, gboolean b_big) {
   return (b_big ? (guint16)((p[0] << 8) | p[1])
                 : (guint16)((p[1] << 8) | p[0]));
}

static guint32
_tiff_u32(const guint8 *p, gboolean b_big) {
   return (b_big ? ((guint32)p[0] << 24) | ((guint32)p[1] << 16) |
                      ((guint32)p[2] << 8) | p[3]
                 : ((guint32)p[3] << 24) | ((guint32)p[2] << 16) |
                      ((guint32)p[1] << 8) | p[0]);
}

static void
_tiff_set_u16(guint8 *p, gboolean b_big, guint16 u_val) {
   if (b_big) {
      p[0] = (guint8)(u_val >> 8);
      p[1] = (guint8)(u_val & 0xFF);
   } else {
      p[0] = (guint8)(u_val & 0xFF);
      p[1] = (guint8)(u_val >> 8);
   }
}

/* Find the Exif TIFF header ("Exif\0\0" followed by "II"/"MM") inside a JPEG
 * byte buffer, locate the IFD0 entry for EXIF_TAG_ORIENTATION (0x0112), and
 * rewrite its declared format from SHORT (3) to UNDEFINED (7) while leaving
 * its component count (1) untouched. libexif's exif_data_load_data_entry()
 * allocates entry->data as exif_format_get_size(format)*components bytes
 * (exif-data.c) -- UNDEFINED x 1 component allocates just 1 byte, versus the
 * 2 bytes exif_get_short() unconditionally reads. UNDEFINED (rather than the
 * more obvious BYTE) is used deliberately: libexif's own exif_data_fix() /
 * exif_entry_fix() pass, run by default after every parse, auto-"repairs" an
 * Orientation entry declared as BYTE/SBYTE/LONG/SLONG/SSHORT back to SHORT
 * with a correctly sized buffer -- verified empirically with a standalone
 * probe against libexif 0.6.26 -- but leaves UNDEFINED (and a few other
 * formats outside that conversion list) untouched, so it survives to reach
 * _get_orientation() as the genuine surviving attack surface. This crafts
 * the exact mismatched-format/undersized-buffer case lu0 exists to guard
 * against: a malformed but well-formed-enough-to-parse EXIF Orientation
 * entry that makes _get_orientation()'s old unchecked exif_get_short() call
 * read one byte past the end of the 1-byte heap allocation (confirmed via
 * Valgrind memcheck: "Invalid read of size 2 ... 0 bytes inside a block of
 * size 1 alloc'd" -- see lu0's annotation for the full non-tautological
 * verification). Returns TRUE if the Orientation entry was found and
 * patched. */
static gboolean
_patch_orientation_format_undefined(guint8 *p_buf, gsize u_len) {
   for (gsize u = 0; u + 10 < u_len; u++) {
      if (memcmp(p_buf + u, "Exif\0\0", 6) != 0) {
         continue;
      }
      guint8  *p_tiff     = p_buf + u + 6;
      gsize    u_tiff_len = u_len - (u + 6);
      gboolean b_big;
      if (memcmp(p_tiff, "MM", 2) == 0) {
         b_big = TRUE;
      } else if (memcmp(p_tiff, "II", 2) == 0) {
         b_big = FALSE;
      } else {
         continue;
      }
      if (u_tiff_len < 8) {
         continue;
      }
      guint32 u_ifd0_off = _tiff_u32(p_tiff + 4, b_big);
      if (u_ifd0_off + 2 > u_tiff_len) {
         continue;
      }
      guint16 u_num_entries = _tiff_u16(p_tiff + u_ifd0_off, b_big);
      for (guint16 u_i = 0; u_i < u_num_entries; u_i++) {
         gsize u_entry_off = u_ifd0_off + 2 + (gsize)u_i * 12;
         if (u_entry_off + 12 > u_tiff_len) {
            break;
         }
         guint8 *p_entry = p_tiff + u_entry_off;
         guint16 u_tag   = _tiff_u16(p_entry, b_big);
         if (u_tag != EXIF_TAG_ORIENTATION) {
            continue;
         }
         _tiff_set_u16(p_entry + 2, b_big, 7); /* EXIF_FORMAT_UNDEFINED */
         return (TRUE);
      }
   }
   return (FALSE);
}

/* lu0: _get_orientation() used to check only p_entry->components/data being
 * non-null before calling exif_get_short(), which always reads 2 bytes. A
 * crafted Orientation entry that declares a mismatched format (here
 * UNDEFINED instead of the required SHORT) gets a 1-byte data allocation
 * from libexif (see _patch_orientation_format_undefined() above) --
 * exif_get_short() then reads one byte past that allocation (confirmed via
 * Valgrind memcheck against a standalone probe -- see lu0's annotation).
 * Exercises the REAL public entry point (info_new()) and asserts the fixed
 * behavior: format/size are validated before any read, so the malformed
 * entry is treated as unknown orientation (0) rather than triggering an
 * out-of-bounds read. */
static void
test_malformed_exif_orientation_format(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char  *c_src = g_build_filename(c_dir, "plain.jpg", NULL);
   gchar *p_buf = NULL;
   gsize  u_len = 0;
   g_assert_true(g_file_get_contents(c_src, &p_buf, &u_len, NULL));
   g_free(c_src);
   g_assert_true(_patch_orientation_format_undefined((guint8 *)p_buf, u_len));

   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-info-badexif-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_buf, u_len), ==, (glong)u_len);
   close(i_fd);
   g_free(p_buf);

   GFile     *p_file = g_file_new_for_path(c_tmp);
   GgazeInfo *p_info = info_new(p_file);

   g_assert_nonnull(p_info);
   g_assert_cmpint(p_info->i_orientation, ==, 0); /* unknown, not an OOB read */
   /* Dimensions are unaffected -- only the Orientation tag was patched. */
   g_assert_cmpint(p_info->i_width, ==, 6);
   g_assert_cmpint(p_info->i_height, ==, 3);

   info_delete(p_info);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* Locate the baseline SOF0 marker (0xFF 0xC0) in a JPEG byte buffer and
 * overwrite its declared height/width with 65500 (0xFFDC), the largest value
 * libjpeg's own JPEG_MAX_DIMENSION check still accepts at header-read time.
 * Mirrors tests/test_loader_jpeg.c's _patch_sof_dims_huge. */
static void
_patch_sof_dims_huge(guint8 *p_buf, gsize u_len) {
   for (gsize u = 0; u + 8 < u_len; u++) {
      if (p_buf[u] == 0xff && p_buf[u + 1] == 0xc0) {
         p_buf[u + 5] = 0xff;
         p_buf[u + 6] = 0xdc;
         p_buf[u + 7] = 0xff;
         p_buf[u + 8] = 0xdc;
         return;
      }
   }
   g_assert_not_reached();
}

/* mu0 review round 2: info_new() (via _fill_dims()) called
 * gdk_pixbuf_new_from_file() directly on the source file, bypassing
 * loader.c's guard entirely -- and info_new() runs synchronously on the GTK
 * main thread (window.c's _show_info, the info keybinding), so an unguarded
 * stall there freezes the whole UI. Exercises the REAL public entry point
 * (info_new()) with the crafted 65500x65500-SOF0 header: asserts a non-NULL
 * GgazeInfo with dimensions left at their zero default (the same fallback
 * info_new() already used for any other GdkPixbuf failure) plus a tight
 * wall-clock budget -- pre-fix, this call stalled ~28s (GdkPixbuf/glycin
 * pre-allocating a huge sparse memfd off the declared size before its own
 * internal cap rejected it). */
static void
test_oversized_jpeg(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char  *c_src = g_build_filename(c_dir, "plain.jpg", NULL);
   gchar *p_buf = NULL;
   gsize  u_len = 0;
   g_assert_true(g_file_get_contents(c_src, &p_buf, &u_len, NULL));
   g_free(c_src);
   _patch_sof_dims_huge((guint8 *)p_buf, u_len);

   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint i_fd = g_file_open_tmp("ggaze-info-oversized-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_buf, u_len), ==, (glong)u_len);
   close(i_fd);
   g_free(p_buf);

   GFile *p_file = g_file_new_for_path(c_tmp);

   gint64     i_start = g_get_monotonic_time();
   GgazeInfo *p_info  = info_new(p_file);
   gdouble    d_secs  = (g_get_monotonic_time() - i_start) / 1e6;

   g_assert_nonnull(p_info);
   g_assert_cmpint(p_info->i_width, ==, 0);
   g_assert_cmpint(p_info->i_height, ==, 0);
   /* 5s leaves generous headroom above the microsecond-scale header peek
    * while catching a regression back to the ~28s stall long before any CI
    * per-test timeout would. */
   g_assert_cmpfloat(d_secs, <, 5.0);

   info_delete(p_info);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* The first 64 KiB of a JPEG were all the loader's size guard used to read
 * (detect.h's former GGAZE_JPEG_PEEK_LEN); the padded files below put the
 * frame header past it. */
#define GGAZE_OLD_JPEG_PEEK_PREFIX 65536u

/* Prepend a maximal-length (65533-byte, the largest a JPEG marker segment may
 * legally declare) filler APP0 segment ahead of p_src's SOI+rest, pushing
 * whatever follows (p_src's frame header, huge-patched or honest) past
 * GGAZE_OLD_JPEG_PEEK_PREFIX. Returns a newly g_malloc'd buffer (caller
 * frees with g_free) via *p_out_len. */
static guint8 *
_build_padded_oversized_jpeg(const guint8 *p_src, gsize u_src_len,
                             gsize *p_out_len) {
   const guint16 u_fill_seglen = 0xFFFD; /* max length, incl. itself */
   GByteArray   *p_out         = g_byte_array_new();
   const guint8  soi[]         = {0xFF, 0xD8};
   g_byte_array_append(p_out, soi, (guint)sizeof(soi));
   const guint8 app0_hdr[] = {0xFF, 0xE0, (guint8)(u_fill_seglen >> 8),
                              (guint8)(u_fill_seglen & 0xFF)};
   g_byte_array_append(p_out, app0_hdr, (guint)sizeof(app0_hdr));
   guint   u_fill_payload = (guint)u_fill_seglen - 2;
   guint8 *p_zeros        = g_new0(guint8, u_fill_payload);
   g_byte_array_append(p_out, p_zeros, u_fill_payload);
   g_free(p_zeros);
   /* Skip p_src's own leading 2-byte SOI before appending the rest of it. */
   g_byte_array_append(p_out, p_src + 2, (guint)(u_src_len - 2));
   *p_out_len = p_out->len;
   return (g_byte_array_free(p_out, FALSE));
}

/* Negative of the test below (task rn4): an HONEST 6x3 frame header behind
 * the same filler -- the layout of a camera JPEG with a full-size EXIF
 * preview -- is sized. While the guard read a fixed 64 KiB prefix it could
 * not see this frame header and failed closed: "Size unknown (not
 * decodable)" on the card of a picture the viewer was showing (101 of the
 * 601 JPEGs in the local corpus). */
static void
test_padded_past_prefix_small_jpeg(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char  *c_src = g_build_filename(c_dir, "plain.jpg", NULL);
   gchar *p_buf = NULL;
   gsize  u_len = 0;
   g_assert_true(g_file_get_contents(c_src, &p_buf, &u_len, NULL));
   g_free(c_src);
   gsize   u_padded_len;
   guint8 *p_padded =
      _build_padded_oversized_jpeg((guint8 *)p_buf, u_len, &u_padded_len);
   g_free(p_buf);
   g_assert_cmpuint(u_padded_len, >, GGAZE_OLD_JPEG_PEEK_PREFIX);

   gchar *c_tmp = NULL;
   gint i_fd = g_file_open_tmp("ggaze-info-padded-small-XXXXXX", &c_tmp, NULL);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_padded, u_padded_len), ==,
                   (glong)u_padded_len);
   close(i_fd);
   g_free(p_padded);

   GFile     *p_file = g_file_new_for_path(c_tmp);
   GgazeInfo *p_info = info_new(p_file);
   g_assert_nonnull(p_info);
   g_assert_cmpint(p_info->i_width, ==, 6);
   g_assert_cmpint(p_info->i_height, ==, 3);
   info_delete(p_info);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* mu0 review round 3: the CRITICAL bypass. The loader's size guard only
 * scanned a bounded 64 KiB prefix then; a filler marker segment ahead of
 * the huge-patched SOF0 pushes it past that prefix, so the scan used to
 * come back as plain "no SOF found" and _fill_dims() treated that the same
 * as "not a JPEG, safe to proceed" -- reintroducing the exact ~28-30s
 * GdkPixbuf stall the guard exists to close, this time freezing the whole
 * UI (info_new() runs on the GTK main thread). Since rn4 the guard walks
 * the segments to the frame header wherever it is, so this file has no
 * size because of what it declares. Exercises the REAL public entry point
 * (info_new()): dimensions stay at their zero default and the call returns
 * fast, not after a multi-second stall. */
static void
test_padded_past_prefix_oversized_jpeg(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char  *c_src = g_build_filename(c_dir, "plain.jpg", NULL);
   gchar *p_buf = NULL;
   gsize  u_len = 0;
   g_assert_true(g_file_get_contents(c_src, &p_buf, &u_len, NULL));
   g_free(c_src);
   _patch_sof_dims_huge((guint8 *)p_buf, u_len);

   gsize   u_padded_len;
   guint8 *p_padded =
      _build_padded_oversized_jpeg((guint8 *)p_buf, u_len, &u_padded_len);
   g_free(p_buf);
   g_assert_cmpuint(u_padded_len, >, GGAZE_OLD_JPEG_PEEK_PREFIX);

   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd =
      g_file_open_tmp("ggaze-info-padded-oversized-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_padded, u_padded_len), ==,
                   (glong)u_padded_len);
   close(i_fd);
   g_free(p_padded);

   GFile *p_file = g_file_new_for_path(c_tmp);

   gint64     i_start = g_get_monotonic_time();
   GgazeInfo *p_info  = info_new(p_file);
   gdouble    d_secs  = (g_get_monotonic_time() - i_start) / 1e6;

   g_assert_nonnull(p_info);
   g_assert_cmpint(p_info->i_width, ==, 0);
   g_assert_cmpint(p_info->i_height, ==, 0);
   /* Same 5s budget as test_oversized_jpeg(): must fail fast, not stall. */
   g_assert_cmpfloat(d_secs, <, 5.0);

   info_delete(p_info);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* info_new() on a temp file holding p_buf/u_len must come back promptly
 * with the dimensions left at their zero default ("Size unknown"), never
 * stall: info gathering is the third public entry point in front of the
 * loader's decode gate (task tb2), and the one a user hits by pressing `i`
 * on whatever file the grid landed on. */
static void
_info_dims_unknown_fast(const guint8 *p_buf, gsize u_len) {
   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-info-gate-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_buf, u_len), ==, (glong)u_len);
   close(i_fd);

   GFile     *p_file  = g_file_new_for_path(c_tmp);
   gint64     i_start = g_get_monotonic_time();
   GgazeInfo *p_info  = info_new(p_file);
   gdouble    d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
   g_assert_nonnull(p_info);
   g_assert_cmpint(p_info->i_width, ==, 0);
   g_assert_cmpint(p_info->i_height, ==, 0);
   g_assert_cmpfloat(d_secs, <, 5.0);

   info_delete(p_info);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* A 4-byte JXL signature: pre-fix loader_peek_dimensions() handed the path
 * to gdk_pixbuf_get_file_info(), which on a glycin desktop never returned. */
static void
test_truncated_jxl_fails_fast(void) {
   const guint8 h[] = {0xFF, 0x0A, 0x10, 0x00};
   _info_dims_unknown_fast(h, G_N_ELEMENTS(h));
}

static void
test_empty_file_fails_fast(void) {
   _info_dims_unknown_fast((const guint8 *)"", 0);
}

/* A JXL long enough to clear the length gate but garbage: refused up front
 * without libjxl, failed promptly by libjxl with it -- and in neither
 * build handed to gdk_pixbuf_get_file_info(), which used to run FIRST. */
static void
test_garbage_jxl_fails_fast(void) {
   guint8 h[60] = {0xFF, 0x0A};
   _info_dims_unknown_fast(h, sizeof(h));
}

/* Overwrite the baseline SOF0's declared height with 0: legal JPEG (a DNL
 * marker would supply the height later) that detect_jpeg_dims_within_bounds()
 * deliberately does not treat as oversized. */
static void
_patch_sof_height_zero(guint8 *p_buf, gsize u_len) {
   for (gsize u = 0; u + 8 < u_len; u++) {
      if (p_buf[u] == 0xff && p_buf[u + 1] == 0xc0) {
         p_buf[u + 5] = 0;
         p_buf[u + 6] = 0;
         return;
      }
   }
   g_assert_not_reached();
}

/* A DNL-deferred height of 0 must leave the card at "Size unknown", not
 * report 6x0: loader_peek_dimensions() used to return TRUE with a zero
 * height straight from the SOF peek. Fast, because the decoder-free peek
 * defers only to gdk-pixbuf's header parse, never to a decode. */
static void
test_dnl_zero_height_jpeg_size_unknown(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char  *c_src = g_build_filename(c_dir, "plain.jpg", NULL);
   gchar *p_buf = NULL;
   gsize  u_len = 0;
   g_assert_true(g_file_get_contents(c_src, &p_buf, &u_len, NULL));
   g_free(c_src);
   _patch_sof_height_zero((guint8 *)p_buf, u_len);

   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-info-dnl-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_buf, u_len), ==, (glong)u_len);
   close(i_fd);
   g_free(p_buf);

   GFile     *p_file  = g_file_new_for_path(c_tmp);
   gint64     i_start = g_get_monotonic_time();
   GgazeInfo *p_info  = info_new(p_file);
   gdouble    d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
   g_assert_nonnull(p_info);
   g_assert_cmpint(p_info->i_width, ==, 0);
   g_assert_cmpint(p_info->i_height, ==, 0);
   g_assert_cmpfloat(d_secs, <, 5.0);

   info_delete(p_info);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* xb2: the colour space the card names. swapped.png / swapped.jpg carry a
 * hand-built profile called "ggaze swapped RGB" (tests/fixtures/gen.py);
 * the line says so, and adds "may be managed on enhance/export" only when the
 * caller established it (b_icc_managed: info_new cannot know, it leaves it
 * FALSE -- the enhancer's answer is test_enhancer_icc's to pin). */
static void
test_colorspace_embedded_profile(void) {
   GgazeInfo *p_png = info_from_fixture("swapped.png");
   g_assert_cmpint(p_png->e_icc, ==, GGAZE_ICC_EMBEDDED);
   g_assert_cmpstr(p_png->c_colorspace, ==, "ggaze swapped RGB");
   char *c_fmt = info_format(p_png);
   g_assert_false(p_png->b_icc_managed);
   g_assert_nonnull(
      g_strstr_len(c_fmt, -1, "Color space: ggaze swapped RGB (embedded ICC)"));
   g_assert_nonnull(g_strstr_len(c_fmt, -1, "6\u00d73"));
   g_assert_null(g_strstr_len(c_fmt, -1, "managed"));
   g_free(c_fmt);
   p_png->b_icc_managed = TRUE;
   c_fmt                = info_format(p_png);
   g_assert_nonnull(g_strstr_len(c_fmt, -1,
                                 "Color space: ggaze swapped RGB (embedded "
                                 "ICC; may be managed on enhance/export)"));
   g_free(c_fmt);
   info_delete(p_png);

   GgazeInfo *p_jpg = info_from_fixture("swapped.jpg");
   g_assert_cmpint(p_jpg->e_icc, ==, GGAZE_ICC_EMBEDDED);
   g_assert_cmpstr(p_jpg->c_colorspace, ==, "ggaze swapped RGB");
   g_assert_cmpint(p_jpg->i_width, ==, 8);
   g_assert_cmpint(p_jpg->i_height, ==, 8);
   info_delete(p_jpg);
}

/* No profile: sRGB is what every path assumes, and the card says so. */
static void
test_colorspace_assumed_srgb_without_profile(void) {
   GgazeInfo *p_info = info_from_fixture("plain.jpg");
   g_assert_cmpint(p_info->e_icc, ==, GGAZE_ICC_NONE);
   g_assert_null(p_info->c_colorspace);
   char *c_fmt = info_format(p_info);
   g_assert_nonnull(g_strstr_len(c_fmt, -1, "Color space: sRGB (assumed"));
   g_free(c_fmt);
   info_delete(p_info);
}

/* A format icc.c does not search (tiny.avif) is "not read", never
 * "sRGB (assumed)": the card must not vouch for a search it did not do. */
static void
test_colorspace_uninspected_format(void) {
   GgazeInfo *p_info = info_from_fixture("tiny.avif");
   g_assert_cmpint(p_info->e_icc, ==, GGAZE_ICC_UNINSPECTED);
   g_assert_null(p_info->c_colorspace);
   char *c_fmt = info_format(p_info);
   g_assert_nonnull(
      g_strstr_len(c_fmt, -1, "Color space: not read for this format"));
   g_assert_null(g_strstr_len(c_fmt, -1, "sRGB (assumed"));
   g_free(c_fmt);
   info_delete(p_info);
}

/* badicc.png: an iCCP whose content is not a profile. The card must say
 * "unreadable", never name it and never silently call it sRGB. */
static void
test_colorspace_unreadable_profile(void) {
   GgazeInfo *p_info = info_from_fixture("badicc.png");
   g_assert_cmpint(p_info->e_icc, ==, GGAZE_ICC_UNREADABLE);
   g_assert_null(p_info->c_colorspace);
   char *c_fmt = info_format(p_info);
   g_assert_nonnull(
      g_strstr_len(c_fmt, -1, "Color space: embedded ICC profile unreadable"));
   g_free(c_fmt);
   info_delete(p_info);
}

/* xb2 review: the profile's 'desc' is the file's text. A newline in it
 * must not start a fake card line, and a paragraph must not fill the
 * card: control characters become spaces, the name is cut at
 * INFO_ICC_DESC_MAX characters (not bytes: the cut never splits a UTF-8
 * sequence) with an ellipsis. */
static void
test_colorspace_description_is_capped_and_one_line(void) {
   GString *p_desc = g_string_new("line1\nline2\t");
   for (int i = 0; i < 100; i++) {
      g_string_append(p_desc, "\u00e9"); /* 2 bytes, 1 character */
   }
   GgazeInfo t_info    = {0};
   t_info.e_icc        = GGAZE_ICC_EMBEDDED;
   t_info.c_colorspace = p_desc->str;
   char       *c_fmt   = info_format(&t_info);
   const char *c_line  = g_strstr_len(c_fmt, -1, "Color space: ");
   g_assert_nonnull(c_line);
   g_assert_null(strchr(c_line, '\n')); /* the card's last line: one line */
   g_assert_true(g_str_has_prefix(c_line, "Color space: line1 line2 "));
   const char *c_name = c_line + strlen("Color space: ");
   const char *c_end  = g_strstr_len(c_name, -1, "\u2026 (embedded ICC)");
   g_assert_nonnull(c_end);
   g_assert_true(g_utf8_validate(c_name, c_end - c_name, NULL));
   g_assert_cmpint(g_utf8_strlen(c_name, c_end - c_name), ==,
                   INFO_ICC_DESC_MAX);
   g_free(c_fmt);
   /* A short name is shown whole, with no ellipsis. */
   t_info.c_colorspace = "Display P3";
   c_fmt               = info_format(&t_info);
   g_assert_nonnull(
      g_strstr_len(c_fmt, -1, "Color space: Display P3 (embedded ICC)"));
   g_free(c_fmt);
   g_string_free(p_desc, TRUE);
}

/* --- EXIF text on the card (task yn4) -------------------------------------
 *
 * Make, Model, the lens name and the rest are the file's text, not ggaze's,
 * exactly like an ICC profile's description: nothing in them may start a
 * card line of its own or hand GtkLabel bytes that are not UTF-8. */

/* Every text field goes through the same clean-up: a line break of any
 * kind (control characters, and the Unicode line / paragraph separators
 * Pango also breaks at) becomes a space. Pre-fix a Make of "Evil\nColor
 * space: FAKE LINE" put a forged "Color space:" line on the card. */
static void
test_exif_text_stays_on_its_line(void) {
   GgazeInfo t_info  = {0};
   t_info.c_camera   = "Evil\nColor space: FAKE LINE";
   t_info.c_lens     = "tab\there\r\nand a C1 \xc2\x85 break";
   t_info.c_focal    = "line\xe2\x80\xa8sep";       /* U+2028 */
   t_info.c_aperture = "para\xe2\x80\xa9graph";     /* U+2029 */
   t_info.c_datetime = "Zuik\xc3\xb6 \xe6\x97\xa5"; /* valid: kept as is */
   char  *c_fmt      = info_format(&t_info);
   char **a_lines    = g_strsplit(c_fmt, "\n", -1);
   g_assert_cmpuint(g_strv_length(a_lines), ==, 7);
   g_assert_cmpstr(a_lines[0], ==, "Size unknown (not decodable)");
   g_assert_cmpstr(a_lines[1], ==, "Camera: Evil Color space: FAKE LINE");
   g_assert_cmpstr(a_lines[2], ==, "Lens: tab here  and a C1   break");
   g_assert_cmpstr(a_lines[3], ==, "Focal: line sep");
   g_assert_cmpstr(a_lines[4], ==, "Aperture: para graph");
   g_assert_cmpstr(a_lines[5], ==, "Date: Zuik\xc3\xb6 \xe6\x97\xa5");
   g_assert_true(g_str_has_prefix(a_lines[6], "Color space: sRGB"));
   g_strfreev(a_lines);
   g_free(c_fmt);
}

/* Bytes that are not UTF-8 (a Latin-1 Model, as cameras and editors do
 * write) come out as U+FFFD, so the card text is always valid UTF-8.
 * Pre-fix info_format returned them untouched and the text went to
 * gtk_label_set_text() invalid. */
static void
test_exif_text_is_valid_utf8(void) {
   GgazeInfo t_info = {0};
   t_info.c_camera  = "caf\xe9 \xff\xfe";
   t_info.c_iso     = "\xc3"; /* a sequence cut off at the end */
   char *c_fmt      = info_format(&t_info);
   g_assert_true(g_utf8_validate(c_fmt, -1, NULL));
   g_assert_nonnull(
      strstr(c_fmt, "\nCamera: caf\xef\xbf\xbd \xef\xbf\xbd\xef\xbf\xbd\n"));
   g_assert_nonnull(strstr(c_fmt, "\nISO: \xef\xbf\xbd\n"));
   g_free(c_fmt);
}

/* One ASCII entry of p_exif's IFD0 holding c_text's bytes as they are. */
static void
_exif_add_ascii(ExifData *p_exif, ExifTag e_tag, const char *c_text) {
   ExifEntry *p_entry = exif_entry_new();
   exif_content_add_entry(p_exif->ifd[EXIF_IFD_0], p_entry);
   p_entry->tag        = e_tag;
   p_entry->format     = EXIF_FORMAT_ASCII;
   p_entry->components = strlen(c_text) + 1;
   p_entry->size       = (unsigned int)p_entry->components;
   p_entry->data       = malloc(p_entry->size); /* libexif frees it */
   g_assert_nonnull(p_entry->data);
   memcpy(p_entry->data, c_text, p_entry->size);
   exif_entry_unref(p_entry);
}

/* A temp copy of plain.jpg (caller unlinks and frees the path) with a new
 * EXIF block, built by libexif, as its first segment: Make = c_make and
 * Model = c_model, byte for byte. */
static gchar *
_write_jpeg_with_camera(const char *c_make, const char *c_model) {
   ExifData *p_exif = exif_data_new();
   _exif_add_ascii(p_exif, EXIF_TAG_MAKE, c_make);
   _exif_add_ascii(p_exif, EXIF_TAG_MODEL, c_model);
   unsigned char *p_blob = NULL; /* "Exif\0\0" + TIFF */
   unsigned int   u_blob = 0;
   exif_data_save_data(p_exif, &p_blob, &u_blob);
   exif_data_unref(p_exif);
   g_assert_cmpuint(u_blob, >, 6);
   g_assert_cmpuint(u_blob, <, 0xfff0);

   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   gchar       *c_src = g_build_filename(c_dir, "plain.jpg", NULL);
   gchar       *c_jpg = NULL;
   gsize        u_jpg = 0;
   g_assert_true(g_file_get_contents(c_src, &c_jpg, &u_jpg, NULL));
   g_free(c_src);
   guint       u_seg    = u_blob + 2; /* APP1 length: itself + the block */
   guint8      a_app1[] = {0xff, 0xe1, (guint8)(u_seg >> 8), (guint8)u_seg};
   GByteArray *p_out    = g_byte_array_new();
   g_byte_array_append(p_out, (const guint8 *)c_jpg, 2); /* SOI */
   g_byte_array_append(p_out, a_app1, sizeof(a_app1));
   g_byte_array_append(p_out, p_blob, u_blob);
   g_byte_array_append(p_out, (const guint8 *)c_jpg + 2, (guint)(u_jpg - 2));
   free(p_blob);
   g_free(c_jpg);

   gchar *c_tmp = NULL;
   gint   i_fd  = g_file_open_tmp("ggaze-info-exif-XXXXXX.jpg", &c_tmp, NULL);
   g_assert_cmpint(i_fd, >=, 0);
   close(i_fd);
   g_assert_true(g_file_set_contents(c_tmp, (const gchar *)p_out->data,
                                     (gssize)p_out->len, NULL));
   g_byte_array_unref(p_out);
   return (c_tmp);
}

/* The whole path, from a file: libexif hands Make and Model over byte for
 * byte, and the card built from info_new()'s result still has one Camera
 * line, one Color space line and valid UTF-8. */
static void
test_exif_hostile_make_model_from_file(void) {
   gchar *c_tmp =
      _write_jpeg_with_camera("Evil\nColor space: FAKE LINE", "caf\xe9");

   GFile     *p_file = g_file_new_for_path(c_tmp);
   GgazeInfo *p_info = info_new(p_file);
   g_assert_nonnull(p_info);
   char *c_fmt = info_format(p_info);
   g_assert_true(g_utf8_validate(c_fmt, -1, NULL));
   g_assert_nonnull(
      strstr(c_fmt, "\nCamera: Evil Color space: FAKE LINE caf\xef\xbf\xbd\n"));
   const char *c_real = strstr(c_fmt, "\nColor space: ");
   g_assert_nonnull(c_real);
   g_assert_null(strstr(c_real + 1, "\nColor space: "));
   g_assert_nonnull(strstr(c_real, "sRGB (assumed"));
   g_free(c_fmt);
   info_delete(p_info);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* Stray bytes between two JPEG segments, which libjpeg skips: an untagged
 * file is still "sRGB (assumed)" -- not "unreadable" -- and a profiled one
 * still names its profile (xb2 review). */
static void
test_colorspace_padded_jpeg(void) {
   const char *C_NAMES[] = {"plain.jpg", "swapped.jpg"};
   for (gsize u = 0; u < G_N_ELEMENTS(C_NAMES); u++) {
      char *c_src =
         g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), C_NAMES[u], NULL);
      char *c_data = NULL;
      gsize u_len  = 0;
      g_assert_true(g_file_get_contents(c_src, &c_data, &u_len, NULL));
      /* the offset right after the first segment */
      gsize    u_hi  = (guint8)c_data[4];
      gsize    u_seg = 4 + ((u_hi << 8) | (guint8)c_data[5]);
      GString *p_pad = g_string_new_len(c_data, (gssize)u_seg);
      g_string_append_len(p_pad, "\x00\x11\x22", 3);
      g_string_append_len(p_pad, c_data + u_seg, (gssize)(u_len - u_seg));
      char *c_tmp =
         g_build_filename(g_get_tmp_dir(), "ggaze-pad-XXXXXX.jpg", NULL);
      int i_fd = g_mkstemp(c_tmp);
      g_assert_cmpint(i_fd, >=, 0);
      close(i_fd);
      g_assert_true(
         g_file_set_contents(c_tmp, p_pad->str, (gssize)p_pad->len, NULL));
      GFile     *p_file = g_file_new_for_path(c_tmp);
      GgazeInfo *p_info = info_new(p_file);
      g_assert_cmpint(p_info->e_icc, ==,
                      u == 0 ? GGAZE_ICC_NONE : GGAZE_ICC_EMBEDDED);
      info_delete(p_info);
      g_object_unref(p_file);
      unlink(c_tmp);
      g_free(c_tmp);
      g_string_free(p_pad, TRUE);
      g_free(c_data);
      g_free(c_src);
   }
}

/* info_exif_orientation(): the validated Orientation read on its own. */
static void
test_exif_orientation_alone(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   char       *c_rot = g_build_filename(c_dir, "rot6.jpg", NULL);
   char       *c_pln = g_build_filename(c_dir, "plain.jpg", NULL);
   char       *c_png = g_build_filename(c_dir, "small.png", NULL);
   g_assert_cmpint(info_exif_orientation(c_rot), ==, 6);
   g_assert_cmpint(info_exif_orientation(c_pln), ==, 1);
   g_assert_cmpint(info_exif_orientation(c_png), ==, 0);
   g_assert_cmpint(info_exif_orientation("/nonexistent/ggaze.jpg"), ==, 0);
   g_free(c_rot);
   g_free(c_pln);
   g_free(c_png);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   if (g_getenv("GGAZE_FIXTURES_DIR") == NULL) {
      g_test_skip("GGAZE_FIXTURES_DIR unset");
      return (g_test_run());
   }
   g_test_add_func("/info/plain_jpeg", test_plain_jpeg);
   g_test_add_func("/info/rotated_jpeg", test_rotated_jpeg);
   g_test_add_func("/info/png_no_exif", test_png_no_exif);
   g_test_add_func("/info/malformed_exif_orientation_format",
                   test_malformed_exif_orientation_format);
   g_test_add_func("/info/oversized_jpeg", test_oversized_jpeg);
   g_test_add_func("/info/padded_past_prefix_small_jpeg",
                   test_padded_past_prefix_small_jpeg);
   g_test_add_func("/info/padded_past_prefix_oversized_jpeg",
                   test_padded_past_prefix_oversized_jpeg);
   g_test_add_func("/info/truncated_jxl_fails_fast",
                   test_truncated_jxl_fails_fast);
   g_test_add_func("/info/empty_file_fails_fast", test_empty_file_fails_fast);
   g_test_add_func("/info/garbage_jxl_fails_fast", test_garbage_jxl_fails_fast);
   g_test_add_func("/info/colorspace_embedded_profile",
                   test_colorspace_embedded_profile);
   g_test_add_func("/info/colorspace_assumed_srgb_without_profile",
                   test_colorspace_assumed_srgb_without_profile);
   g_test_add_func("/info/colorspace_uninspected_format",
                   test_colorspace_uninspected_format);
   g_test_add_func("/info/colorspace_unreadable_profile",
                   test_colorspace_unreadable_profile);
   g_test_add_func("/info/colorspace_description_is_capped_and_one_line",
                   test_colorspace_description_is_capped_and_one_line);
   g_test_add_func("/info/exif_text_stays_on_its_line",
                   test_exif_text_stays_on_its_line);
   g_test_add_func("/info/exif_text_is_valid_utf8",
                   test_exif_text_is_valid_utf8);
   g_test_add_func("/info/exif_hostile_make_model_from_file",
                   test_exif_hostile_make_model_from_file);
   g_test_add_func("/info/colorspace_padded_jpeg", test_colorspace_padded_jpeg);
   g_test_add_func("/info/exif_orientation_alone", test_exif_orientation_alone);
   g_test_add_func("/info/dnl_zero_height_jpeg_size_unknown",
                   test_dnl_zero_height_jpeg_size_unknown);
   return (g_test_run());
}