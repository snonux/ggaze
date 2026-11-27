/*:*
 * ggaze — format detection unit test
 *
 * Feeds magic-byte buffers to detect_format() and asserts the result. No
 * display. Covers every format plus edge cases (empty, too-short, garbage),
 * the JPEG frame-header walk (fixtures, the crafted layouts of
 * tests/helpers/jpeg_layouts.h that split it from the decoders in task rn4,
 * its bounds, and -- when present -- the local camera corpus), the shared
 * dimension cap, and the per-signature
 * minimum file length behind detect_reject_truncated() (task tb2): pinned
 * per rule, and proven not to over-tighten against the smallest real 1x1
 * file of every format (tests/helpers/tiny_images.h).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "loader/detect.h"

#include <gio/gio.h>
#include <glib.h>
#include <string.h>
#include <unistd.h>

#include "jpeg_layouts.h"
#include "streamread.h"
#include "tiny_images.h"

/* Locate the baseline SOF0 marker (0xFF 0xC0) in a JPEG byte buffer and
 * overwrite its declared height/width with 65500 (0xFFDC), mirroring
 * tests/test_loader_jpeg.c's _patch_sof_dims_huge (kept as a local copy
 * since this test binary does not link that one). */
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

static void
test_jpeg(void) {
   const guint8 h[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x10, 0x00};
   g_assert_cmpint(detect_format(h, G_N_ELEMENTS(h)), ==, GGAZE_FMT_JPEG);
}

static void
test_png(void) {
   const guint8 h[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0};
   g_assert_cmpint(detect_format(h, G_N_ELEMENTS(h)), ==, GGAZE_FMT_PNG);
}

static void
test_gif(void) {
   const guint8 h[] = {'G', 'I', 'F', '8', '9', 'a'};
   g_assert_cmpint(detect_format(h, G_N_ELEMENTS(h)), ==, GGAZE_FMT_GIF);
}

static void
test_webp(void) {
   const guint8 h[] = "RIFF\x00\x00\x00\x00WEBP";
   g_assert_cmpint(detect_format(h, 12), ==, GGAZE_FMT_WEBP);
}

static void
test_tiff_le(void) {
   const guint8 h[] = {'I', 'I', 0x2A, 0x00};
   g_assert_cmpint(detect_format(h, 4), ==, GGAZE_FMT_TIFF);
}

static void
test_tiff_be(void) {
   const guint8 h[] = {'M', 'M', 0x00, 0x2A};
   g_assert_cmpint(detect_format(h, 4), ==, GGAZE_FMT_TIFF);
}

static void
test_ico(void) {
   const guint8 h[] = {0x00, 0x00, 0x01, 0x00};
   g_assert_cmpint(detect_format(h, 4), ==, GGAZE_FMT_ICO);
}

static void
test_jxl_codestream(void) {
   const guint8 h[] = {0xFF, 0x0A, 0, 0};
   g_assert_cmpint(detect_format(h, 2), ==, GGAZE_FMT_JXL);
}

static void
test_jxl_container(void) {
   const guint8 h[] = {0x00, 0x00, 0x00, 0x0C, 'J', 'X', 'L', ' ', 0, 0, 0, 0};
   g_assert_cmpint(detect_format(h, 12), ==, GGAZE_FMT_JXL);
}

static void
test_avif(void) {
   const guint8 h[] = {0, 0, 0, 0, 'f', 't', 'y', 'p', 'a', 'v', 'i', 'f'};
   g_assert_cmpint(detect_format(h, 12), ==, GGAZE_FMT_AVIF);
}

static void
test_heif(void) {
   const guint8 h[] = {0, 0, 0, 0, 'f', 't', 'y', 'p', 'h', 'e', 'i', 'c'};
   g_assert_cmpint(detect_format(h, 12), ==, GGAZE_FMT_HEIF);
}

static void
test_unknown_garbage(void) {
   const guint8 h[] = {'h', 'e', 'l', 'l', 'o'};
   g_assert_cmpint(detect_format(h, G_N_ELEMENTS(h)), ==, GGAZE_FMT_UNKNOWN);
}

static void
test_empty_and_short(void) {
   g_assert_cmpint(detect_format(NULL, 0), ==, GGAZE_FMT_UNKNOWN);
   const guint8 h[] = {0xFF};
   g_assert_cmpint(detect_format(h, 1), ==, GGAZE_FMT_UNKNOWN);
}

/* The in-memory walk's verdict on p_jpg (consumes it). */
static GgazeJpegPeekStatus
_peek_bytes(GByteArray *p_jpg, guint32 *p_w, guint32 *p_h) {
   GgazeJpegPeekStatus e_status =
      detect_jpeg_peek_dims_from_bytes(p_jpg->data, p_jpg->len, p_w, p_h);
   g_byte_array_unref(p_jpg);
   return (e_status);
}

/* detect_jpeg_peek_dims_from_bytes(): real-file coverage using the
 * committed fixtures, plus the crafted-oversized-header case that
 * motivated adding it (mu0 review: GdkPixbuf stalls ~28s on this exact
 * input instead of failing fast, so backends must reject it before
 * decoding). */
static void
test_jpeg_peek_dims_plain(void) {
   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(_peek_bytes(ggtest_jpeg_fixture("plain.jpg"), &u_w, &u_h),
                   ==, GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, 6);
   g_assert_cmpuint(u_h, ==, 3);
}

static void
test_jpeg_peek_dims_rotated_uses_raw_dims(void) {
   /* rot6.jpg is 8x4 as declared by its SOF0 (EXIF Orientation=6 rotates it
    * to 4x8 only once a decoder applies the tag); the header-only peek must
    * report the raw, undecoded 8x4. */
   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(_peek_bytes(ggtest_jpeg_fixture("rot6.jpg"), &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, 8);
   g_assert_cmpuint(u_h, ==, 4);
}

static void
test_jpeg_peek_dims_oversized(void) {
   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(_peek_bytes(ggtest_jpeg_plain_huge(), &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, 65500);
   g_assert_cmpuint(u_h, ==, 65500);
   g_assert_cmpuint((guint64)u_w * u_h, >, GGAZE_JPEG_MAX_PIXELS);
}

/* No SOI, no opinion: the caller's next check or decoder judges the bytes.
 * That includes FF D8's absence in a buffer too short to hold it. */
static void
test_jpeg_peek_dims_not_jpeg(void) {
   const guint8 h[]   = {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'};
   const guint8 one[] = {0xFF};
   guint32      u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   g_assert_cmpint(
      detect_jpeg_peek_dims_from_bytes(h, G_N_ELEMENTS(h), &u_w, &u_h), ==,
      GGAZE_JPEG_PEEK_NOT_JPEG);
   g_assert_cmpint(detect_jpeg_peek_dims_from_bytes(one, 1, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_NOT_JPEG);
   g_assert_cmpint(detect_jpeg_peek_dims_from_bytes(NULL, 0, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_NOT_JPEG);
   g_assert_cmpint(detect_jpeg_peek_dims_from_bytes(h, 0, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_NOT_JPEG);
   g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   g_assert_cmpuint(u_h, ==, 0xdeadbeef);
}

/* An SOI and then the file ends -- at once, inside a segment, or inside
 * the frame header itself: a JPEG with no frame header, which is NOT the
 * "go ahead" answer above (libjpeg, reading from memory, fakes an EOI at
 * the end of its input and reads a cut frame header's size out of that). */
static void
test_jpeg_peek_dims_truncated(void) {
   const guint8 soi[]  = {0xFF, 0xD8};
   const guint8 app0[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00,
                          0x10, 'J',  'F',  'I',  'F'};
   const guint8 sof[]  = {0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x03};
   guint32      u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   g_assert_cmpint(detect_jpeg_peek_dims_from_bytes(soi, 2, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(
      detect_jpeg_peek_dims_from_bytes(app0, sizeof(app0), &u_w, &u_h), ==,
      GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(
      detect_jpeg_peek_dims_from_bytes(sof, sizeof(sof), &u_w, &u_h), ==,
      GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   g_assert_cmpuint(u_h, ==, 0xdeadbeef);
}

/* Write p_data (u_len bytes) to a unique temp file; caller frees the
 * returned path with g_free and removes the file with unlink. Mirrors the
 * _write_tmp helper in tests/test_loader_jpeg.c. */
static gchar *
_write_tmp(const guint8 *p_data, gsize u_len) {
   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-detect-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_data, u_len), ==, (glong)u_len);
   close(i_fd);
   return (c_tmp);
}

/* detect_jpeg_peek_dims_from_path() (mu0 review round 2): the path-based
 * twin used by call sites (thumbnail.c, info.c) that hand a path straight to
 * a decoder rather than loading bytes themselves first. */
static void
test_jpeg_peek_dims_from_path_plain(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar *c_path = g_build_filename(c_dir, "plain.jpg", NULL);

   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(detect_jpeg_peek_dims_from_path(c_path, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, 6);
   g_assert_cmpuint(u_h, ==, 3);
   g_free(c_path);
}

static void
test_jpeg_peek_dims_from_path_oversized(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar  *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   guint8 *p_buf  = NULL;
   gsize   u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   g_free(c_path);
   _patch_sof_dims_huge(p_buf, u_len);
   gchar *c_tmp = _write_tmp(p_buf, u_len);
   g_free(p_buf);

   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(detect_jpeg_peek_dims_from_path(c_tmp, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, 65500);
   g_assert_cmpuint(u_h, ==, 65500);
   g_assert_false(detect_jpeg_dims_within_bounds(u_w, u_h, NULL));

   unlink(c_tmp);
   g_free(c_tmp);
}

static void
test_jpeg_peek_dims_from_path_missing(void) {
   guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   g_assert_cmpint(
      detect_jpeg_peek_dims_from_path("/nonexistent/ggaze-mu0.jpg", &u_w, &u_h),
      ==, GGAZE_JPEG_PEEK_NOT_JPEG);
}

/* The path twin's own guards, which no real JPEG reaches: a NULL path is
 * NOT_JPEG before any I/O, and an empty file opens fine and reads nothing
 * (u_read == 0). The out-parameters stay untouched. */
static void
test_jpeg_peek_dims_from_path_null_and_empty(void) {
   guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   g_assert_cmpint(detect_jpeg_peek_dims_from_path(NULL, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_NOT_JPEG);

   gchar *c_empty = _write_tmp((const guint8 *)"", 0);
   g_assert_cmpint(detect_jpeg_peek_dims_from_path(c_empty, &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_NOT_JPEG);
   unlink(c_empty);
   g_free(c_empty);
   g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   g_assert_cmpuint(u_h, ==, 0xdeadbeef);
}

/* A read that FAILS after a successful open is NOT_JPEG too, so the real
 * decoder gets to produce its own error. Linux has one file whose read
 * reliably fails after a good open: /proc/self/mem at offset 0 is unmapped
 * (mmap_min_addr) and read() returns EIO, no disk fault needed. Its own
 * test, so that where it cannot be opened (a hardened kernel) the run
 * shows a SKIP rather than a pass that quietly did less; like the app,
 * the suite is Linux-only. The out-parameters stay untouched. */
static void
test_jpeg_peek_dims_from_path_failed_read(void) {
   guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   if (access("/proc/self/mem", R_OK) != 0) {
      g_test_skip("no readable /proc/self/mem: failed-read case not run");
      return;
   }
   g_assert_cmpint(
      detect_jpeg_peek_dims_from_path("/proc/self/mem", &u_w, &u_h), ==,
      GGAZE_JPEG_PEEK_NOT_JPEG);
   g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   g_assert_cmpuint(u_h, ==, 0xdeadbeef);
}

/* --- the frame-header walk against crafted layouts (task rn4) ------------
 *
 * tests/helpers/jpeg_layouts.h builds the files; what is asserted here is
 * the one property the size guard stands on: the walk reports the frame
 * header the DECODERS read, or no frame header at all -- never a smaller
 * one they do not read, and never "not a JPEG, go ahead". */

/* The walk's verdict on p_jpg, read from a temp file the way the thumbnail
 * and info paths read it (consumes p_jpg). The in-memory entry point the
 * backends use is asked about the same bytes and must give the same
 * answer, status and size: two guards that disagree are a way around one
 * of them. */
static GgazeJpegPeekStatus
_peek_file(GByteArray *p_jpg, guint32 *p_w, guint32 *p_h) {
   gchar              *c_tmp = _write_tmp(p_jpg->data, p_jpg->len);
   GgazeJpegPeekStatus e_status =
      detect_jpeg_peek_dims_from_path(c_tmp, p_w, p_h);
   unlink(c_tmp);
   g_free(c_tmp);
   guint32 u_mem_w = *p_w, u_mem_h = *p_h;
   g_assert_cmpint(detect_jpeg_peek_dims_from_bytes(p_jpg->data, p_jpg->len,
                                                    &u_mem_w, &u_mem_h),
                   ==, e_status);
   g_assert_cmpuint(u_mem_w, ==, *p_w);
   g_assert_cmpuint(u_mem_h, ==, *p_h);
   g_byte_array_unref(p_jpg);
   return (e_status);
}

/* Failure path A: FF 00 is a stuffed zero, not a segment. The old scan read
 * the two bytes behind it as a length, hopped over the real 65500x65500
 * frame header and reported the 6x3 decoy; libjpeg and glycin read the
 * real one, 60 s and 488 MB later. */
static void
test_jpeg_walk_ff00_is_not_a_segment(void) {
   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(_peek_file(ggtest_jpeg_layout_ff00_hop(), &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, GGTEST_JPEG_HUGE_SIDE);
   g_assert_cmpuint(u_h, ==, GGTEST_JPEG_HUGE_SIDE);
   g_assert_false(detect_jpeg_dims_within_bounds(u_w, u_h, NULL));
}

/* Failure path B: a COM (or APPn, or table) segment declaring length 0 or
 * 1. libjpeg takes a COM / APPn like that for an empty segment and reads
 * on to the huge frame header; the old scan called the file "not a JPEG",
 * which every caller read as "go ahead". The walk must not give that
 * answer for anything behind an SOI. */
static void
test_jpeg_walk_short_segment_length_is_no_frame(void) {
   const struct {
      guint8 u_code;
      guint  u_seglen;
   } cases[] = {{0xFE, 0}, {0xFE, 1}, {0xE3, 0}, {0xDB, 1}};
   for (gsize u = 0; u < G_N_ELEMENTS(cases); u++) {
      guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
      g_test_message("FF %02X, length %u", cases[u].u_code, cases[u].u_seglen);
      GgazeJpegPeekStatus e_status = _peek_file(
         ggtest_jpeg_layout_short_len(cases[u].u_code, cases[u].u_seglen), &u_w,
         &u_h);
      g_assert_cmpint(e_status, ==, GGAZE_JPEG_PEEK_NO_FRAME);
      g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   }
}

/* The markers the decoders DISAGREE on, ahead of the frame header: a
 * restart marker, TEM and a second SOI carry no length for libjpeg (the
 * SOI is an error there), while glycin's zune-jpeg skips each as a
 * length-prefixed segment (measured, glycin-loaders 2.2.6) -- so with a
 * 6x3 stream first and the huge one behind the "length", libjpeg reads
 * 6x3 and glycin 65500x65500. No single answer is right for both: there is
 * no frame header to report. The old scan said 6x3. */
static void
test_jpeg_walk_ambiguous_marker_is_no_frame(void) {
   const guint8 codes[] = {0xD0, 0xD7, 0x01, 0xD8};
   for (gsize u = 0; u < G_N_ELEMENTS(codes); u++) {
      guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
      g_test_message("FF %02X", codes[u]);
      GgazeJpegPeekStatus e_status =
         _peek_file(ggtest_jpeg_layout_marker_hop(codes[u]), &u_w, &u_h);
      g_assert_cmpint(e_status, ==, GGAZE_JPEG_PEEK_NO_FRAME);
      g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   }
}

/* Review of rn4, layout 1: a frame header of a kind zune-jpeg (glycin)
 * skips as a segment -- anything but C0-C2 -- ahead of the huge baseline
 * one. The walk stopped at the first SOFn, reported the decoy's 16x16 and
 * the load stalled 25 s; with the decoy's height 0 the info card's peek
 * went on to gdk-pixbuf, which stalled too. Two frame headers ahead of the
 * scan are no frame header, whatever kind the first is: a baseline decoy
 * (C0) is libjpeg's "duplicate SOF" and refused the same. */
static void
test_jpeg_walk_sof_decoy_is_no_frame(void) {
   const struct {
      guint8  u_code;
      guint16 u_h;
   } cases[] = {{0xC3, 16}, {0xC3, 0}, {0xC9, 16}, {0xCF, 16}, {0xC0, 16}};
   for (gsize u = 0; u < G_N_ELEMENTS(cases); u++) {
      guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
      g_test_message("FF %02X, 16x%u", cases[u].u_code, cases[u].u_h);
      GgazeJpegPeekStatus e_status = _peek_file(
         ggtest_jpeg_layout_sof_decoy(cases[u].u_code, 16, cases[u].u_h), &u_w,
         &u_h);
      g_assert_cmpint(e_status, ==, GGAZE_JPEG_PEEK_NO_FRAME);
      g_assert_cmpuint(u_w, ==, 0xdeadbeef);
      g_assert_false(detect_jpeg_peek_admits(e_status, u_w, u_h, NULL));
   }
}

/* Negative: ONE frame header ahead of the scan is sized whatever its kind
 * -- progressive (C2), lossless (C3), arithmetic (C9) and the rest. A
 * decoder that does not support the kind refuses the file by itself; one
 * that does sizes its work off exactly this header. C4, C8 and CC are not
 * frame headers (DHT, JPG, DAC): a file with only one of those has none. */
static void
test_jpeg_walk_lone_sof_kinds_are_sized(void) {
   const guint8 kinds[] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7,
                           0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF};
   for (gsize u = 0; u < G_N_ELEMENTS(kinds); u++) {
      guint32 u_w = 0, u_h = 0;
      g_test_message("FF %02X", kinds[u]);
      g_assert_cmpint(
         _peek_file(ggtest_jpeg_layout_lone_sof(kinds[u], 7, 5), &u_w, &u_h),
         ==, GGAZE_JPEG_PEEK_OK);
      g_assert_cmpuint(u_w, ==, 7);
      g_assert_cmpuint(u_h, ==, 5);
   }
   const guint8 others[] = {0xC4, 0xC8, 0xCC};
   for (gsize u = 0; u < G_N_ELEMENTS(others); u++) {
      guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
      g_test_message("FF %02X", others[u]);
      g_assert_cmpint(
         _peek_file(ggtest_jpeg_layout_lone_sof(others[u], 7, 5), &u_w, &u_h),
         ==, GGAZE_JPEG_PEEK_NO_FRAME);
      g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   }
}

/* SOI, p_lead, a 7x5 frame header, p_mid, a scan header, p_tail: the
 * walk's verdict (the size is checked when there is one). */
static GgazeJpegPeekStatus
_peek_around(const guint8 *p_lead, guint u_lead, const guint8 *p_mid,
             guint u_mid, gboolean b_sos) {
   GByteArray *p_jpg = ggtest_jpeg_new_soi();
   g_byte_array_append(p_jpg, p_lead, u_lead);
   ggtest_jpeg_append_sof(p_jpg, 0xC0, 7, 5);
   g_byte_array_append(p_jpg, p_mid, u_mid);
   if (b_sos) {
      ggtest_jpeg_append_sos(p_jpg);
   }
   guint32             u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   GgazeJpegPeekStatus e_status = _peek_file(p_jpg, &u_w, &u_h);
   g_assert_cmpuint(u_w, ==, e_status == GGAZE_JPEG_PEEK_OK ? 7 : 0xdeadbeef);
   g_assert_cmpuint(u_h, ==, e_status == GGAZE_JPEG_PEEK_OK ? 5 : 0xdeadbeef);
   return (e_status);
}

/* The frame header is the ONE ahead of the first scan header, whole and
 * of the length its component count gives (what libjpeg and zune-jpeg both
 * insist on): a second one, one whose length would let it hold something
 * else, one without components, and one no scan header follows -- the
 * file ends, or says EOI -- are all "no frame header". */
static void
test_jpeg_walk_frame_header_rules(void) {
   const guint8 none[] = {0};
   const guint8 eoi[]  = {0xFF, 0xD9};

   /* A second 7x5 baseline frame header. */
   const guint8 second[] = {0xFF, 0xC0, 0x00, 0x0B, 0x08, 0x00, 0x05,
                            0x00, 0x07, 0x01, 0x01, 0x11, 0x00};

   /* One component, but a length of 14 where 11 holds it. */
   const guint8 long_sof[] = {0xFF, 0xC1, 0x00, 0x0E, 0x08, 0x00, 0x05, 0x00,
                              0x07, 0x01, 0x01, 0x11, 0x00, 0x00, 0x00, 0x00};

   /* No components at all. */
   const guint8 no_comp[] = {0xFF, 0xC1, 0x00, 0x08, 0x08,
                             0x00, 0x05, 0x00, 0x07, 0x00};

   /* An (empty) table segment and a restart interval, as any real file
    * has between its frame and its scan header. */
   const guint8 dht[] = {0xFF, 0xC4, 0x00, 0x02, 0xFF,
                         0xDD, 0x00, 0x04, 0x00, 0x00};

   g_assert_cmpint(_peek_around(none, 0, none, 0, TRUE), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpint(_peek_around(none, 0, dht, sizeof(dht), TRUE), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpint(_peek_around(none, 0, second, sizeof(second), TRUE), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_around(long_sof, sizeof(long_sof), none, 0, TRUE), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_around(none, 0, long_sof, sizeof(long_sof), TRUE), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_around(no_comp, sizeof(no_comp), none, 0, TRUE), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_around(none, 0, none, 0, FALSE), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_around(none, 0, eoi, sizeof(eoi), TRUE), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
}

/* Review of rn4, layout 2: an APP0 of length 6. zune-jpeg reads one byte
 * past it (jpeg_layouts.h), loses the 16x16 frame header behind it and
 * finds the huge one; the walk trusted the length and said 16x16. No JFIF
 * or JFXX APP0 is shorter than 8, so every APP0 length under 8 ahead of
 * the scan is refused -- ahead of the frame header or behind it -- and 8
 * and JFIF's 16 are walked as before. */
static void
test_jpeg_walk_short_app0_is_no_frame(void) {
   guint32             u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   GgazeJpegPeekStatus e_status =
      _peek_file(ggtest_jpeg_layout_app0_len6(), &u_w, &u_h);
   g_assert_cmpint(e_status, ==, GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   g_assert_false(detect_jpeg_peek_admits(e_status, u_w, u_h, NULL));

   const guint8 none[] = {0};
   for (guint u_seglen = 2; u_seglen <= 16; u_seglen++) {
      guint8              app0[2 + 16] = {0xFF, 0xE0, 0x00, (guint8)u_seglen};
      GgazeJpegPeekStatus e_want       = GGAZE_JPEG_PEEK_OK;
      if (u_seglen < 8) {
         e_want = GGAZE_JPEG_PEEK_NO_FRAME;
      }
      g_test_message("APP0, length %u", u_seglen);
      g_assert_cmpint(_peek_around(app0, u_seglen + 2, none, 0, TRUE), ==,
                      e_want);
      g_assert_cmpint(_peek_around(none, 0, app0, u_seglen + 2, TRUE), ==,
                      e_want);
   }
}

/* Failure path C: a camera JPEG with a full-size EXIF APP1 and an APP2
 * ahead of the frame header puts it past 80 KiB. The old scan read a fixed
 * 64 KiB prefix, called that "inconclusive" and the callers refused the
 * photo (101 of the 601 JPEGs in the local corpus). The walk follows the
 * segments instead of a byte budget, so it gets there. */
static void
test_jpeg_walk_padded_small_is_sized(void) {
   GByteArray *p_jpg = ggtest_jpeg_layout_padded_small();
   g_assert_cmpuint(p_jpg->len, >, 2 * GGTEST_JPEG_PAD_PAYLOAD);
   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(_peek_file(p_jpg, &u_w, &u_h), ==, GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, 6);
   g_assert_cmpuint(u_h, ==, 3);
   g_assert_true(detect_jpeg_dims_within_bounds(u_w, u_h, NULL));
}

/* ... and the guard still holds behind the same padding: the huge frame
 * header is read as such (mu0 review round 3 pinned "inconclusive" for
 * this file; it is refused for what it declares now, not for where). */
static void
test_jpeg_walk_padded_huge_is_oversized(void) {
   guint32 u_w = 0, u_h = 0;
   g_assert_cmpint(_peek_file(ggtest_jpeg_layout_padded_huge(), &u_w, &u_h), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpuint(u_w, ==, GGTEST_JPEG_HUGE_SIDE);
   g_assert_cmpuint(u_h, ==, GGTEST_JPEG_HUGE_SIDE);
   g_assert_false(detect_jpeg_dims_within_bounds(u_w, u_h, NULL));
}

/* SOI, p_lead (u_lead bytes, may be none), then a 7x5 frame header: the
 * walk's verdict on it, with the size checked when there is one. */
static GgazeJpegPeekStatus
_peek_behind(const guint8 *p_lead, guint u_lead) {
   GByteArray *p_jpg = ggtest_jpeg_new_soi();
   if (u_lead > 0) {
      g_byte_array_append(p_jpg, p_lead, u_lead);
   }
   ggtest_jpeg_append_sof_sos(p_jpg, 7, 5);
   guint32             u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   GgazeJpegPeekStatus e_status = _peek_file(p_jpg, &u_w, &u_h);
   g_assert_cmpuint(u_w, ==, e_status == GGAZE_JPEG_PEEK_OK ? 7 : 0xdeadbeef);
   g_assert_cmpuint(u_h, ==, e_status == GGAZE_JPEG_PEEK_OK ? 5 : 0xdeadbeef);
   return (e_status);
}

/* What libjpeg reads past ahead of a marker is read past here too: FF fill
 * bytes, stray bytes, and FF 00 among the stray bytes. Measured with these
 * sequences ahead of a real stream: libjpeg and glycin read the frame
 * header behind them (glycin does not recognise a file whose third byte is
 * not FF, which is a refusal, not a different size). A walk refusing these
 * would refuse files the decoders show. */
static void
test_jpeg_walk_reads_past_padding(void) {
   const guint8 fill[]    = {0xFF, 0xFF, 0xFF};
   const guint8 stray[]   = {0x00, 0x12, 0x34};
   const guint8 stuffed[] = {0x00, 0xFF, 0x00, 0xFF, 0x00, 0x07};
   const guint8 com[]     = {0xFF, 0xFE, 0x00, 0x04, 'h', 'i', 0x00, 0x00};
   g_assert_cmpint(_peek_behind(NULL, 0), ==, GGAZE_JPEG_PEEK_OK);
   g_assert_cmpint(_peek_behind(fill, sizeof(fill)), ==, GGAZE_JPEG_PEEK_OK);
   g_assert_cmpint(_peek_behind(stray, sizeof(stray)), ==, GGAZE_JPEG_PEEK_OK);
   g_assert_cmpint(_peek_behind(stuffed, sizeof(stuffed)), ==,
                   GGAZE_JPEG_PEEK_OK);
   g_assert_cmpint(_peek_behind(com, sizeof(com)), ==, GGAZE_JPEG_PEEK_OK);
}

/* No frame header before the walk's end: an SOS or EOI first, a frame
 * header whose length cannot hold its fixed part, and a segment that runs
 * past the end of the file (its length is honoured as a seek on disk, so
 * the EOF shows at the next read rather than as a size). */
static void
test_jpeg_walk_no_frame(void) {
   const guint8 sos[]       = {0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00};
   const guint8 eoi[]       = {0xFF, 0xD9};
   const guint8 short_sof[] = {0xFF, 0xC0, 0x00, 0x07, 0x08,
                               0x00, 0x05, 0x00, 0x07};
   const guint8 past_eof[]  = {0xFF, 0xE0, 0xFF, 0xFD, 'J', 'F'};
   g_assert_cmpint(_peek_behind(sos, sizeof(sos)), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_behind(eoi, sizeof(eoi)), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_behind(short_sof, sizeof(short_sof)), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
   g_assert_cmpint(_peek_behind(past_eof, sizeof(past_eof)), ==,
                   GGAZE_JPEG_PEEK_NO_FRAME);
}

/* The walk follows GGAZE_JPEG_PEEK_MAX_SEGMENTS markers and no more: a
 * frame header that is the last of them is read, one marker further it is
 * not -- however small the file (these are 4 KiB), so a chain of segments
 * cannot keep a worker walking to the end of a file of any size. */
static void
test_jpeg_walk_segment_cap(void) {
   for (guint u_extra = 0; u_extra < 2; u_extra++) {
      GByteArray *p_jpg = ggtest_jpeg_new_soi();
      guint       u_n   = GGAZE_JPEG_PEEK_MAX_SEGMENTS - 1 + u_extra;
      for (guint u = 0; u < u_n; u++) {
         ggtest_jpeg_append_segment(p_jpg, 0xFE, 0);
      }
      ggtest_jpeg_append_sof_sos(p_jpg, 7, 5);
      guint32 u_w = 0, u_h = 0;
      g_assert_cmpint(_peek_file(p_jpg, &u_w, &u_h), ==,
                      u_extra == 0 ? GGAZE_JPEG_PEEK_OK
                                   : GGAZE_JPEG_PEEK_NO_FRAME);
   }
}

/* The stray-byte budget is the WALK's, not each marker's: two runs of
 * padding that are each well under STREAMREAD_JPEG_MAX_PAD are refused
 * once they exceed it together, and admitted when they add up to it
 * exactly. With a budget per marker, a file padding each of a thousand
 * segments would be read through a byte at a time. */
static void
test_jpeg_walk_padding_budget_is_total(void) {
   const guint u_half = STREAMREAD_JPEG_MAX_PAD / 2;
   for (guint u_extra = 0; u_extra < 2; u_extra++) {
      GByteArray *p_jpg = ggtest_jpeg_new_soi();
      ggtest_jpeg_append_fill(p_jpg, 0x00, u_half + u_extra);
      ggtest_jpeg_append_segment(p_jpg, 0xFE, 0);
      ggtest_jpeg_append_fill(p_jpg, 0x00, STREAMREAD_JPEG_MAX_PAD - u_half);
      ggtest_jpeg_append_sof_sos(p_jpg, 7, 5);
      guint32 u_w = 0, u_h = 0;
      g_assert_cmpint(_peek_file(p_jpg, &u_w, &u_h), ==,
                      u_extra == 0 ? GGAZE_JPEG_PEEK_OK
                                   : GGAZE_JPEG_PEEK_NO_FRAME);
   }
}

/* detect_jpeg_peek_admits(): the verdict the three call sites share. A
 * size within the caps and "not a JPEG" proceed; an oversized frame header
 * and "no frame header" are refused, each with its own error code. */
static void
test_jpeg_peek_admits(void) {
   GError *p_err = NULL;
   g_assert_true(detect_jpeg_peek_admits(GGAZE_JPEG_PEEK_OK, 6, 3, &p_err));
   g_assert_true(
      detect_jpeg_peek_admits(GGAZE_JPEG_PEEK_NOT_JPEG, 0, 0, &p_err));
   g_assert_no_error(p_err);
   g_assert_false(
      detect_jpeg_peek_admits(GGAZE_JPEG_PEEK_OK, 65500, 65500, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_clear_error(&p_err);
   /* The size arguments mean nothing without a frame header: even an
    * acceptable-looking one does not admit the file. */
   g_assert_false(
      detect_jpeg_peek_admits(GGAZE_JPEG_PEEK_NO_FRAME, 6, 3, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_clear_error(&p_err);
   g_assert_false(
      detect_jpeg_peek_admits(GGAZE_JPEG_PEEK_NO_FRAME, 0, 0, NULL));
}

/* Every JPEG of the local camera corpus (./sample-images, optional and
 * read-only) is sized by the walk and within the caps: the old 64 KiB
 * prefix refused 101 of the 601. Skips when the corpus is absent. */
static void
test_jpeg_walk_sizes_sample_corpus(void) {
   const gchar *c_dir = g_getenv("GGAZE_SAMPLE_DIR");
   GDir        *p_dir = (c_dir != NULL) ? g_dir_open(c_dir, 0, NULL) : NULL;
   if (p_dir == NULL) {
      g_test_skip("GGAZE_SAMPLE_DIR unset/absent (./sample-images)");
      return;
   }
   guint        u_jpegs = 0;
   const gchar *c_name;
   while ((c_name = g_dir_read_name(p_dir)) != NULL) {
      gchar *c_lower = g_ascii_strdown(c_name, -1);
      if (g_str_has_suffix(c_lower, ".jpg") ||
          g_str_has_suffix(c_lower, ".jpeg")) {
         gchar  *c_path = g_build_filename(c_dir, c_name, NULL);
         guint32 u_w = 0, u_h = 0;
         g_test_message("%s", c_name);
         g_assert_cmpint(detect_jpeg_peek_dims_from_path(c_path, &u_w, &u_h),
                         ==, GGAZE_JPEG_PEEK_OK);
         g_assert_cmpuint(u_w, >, 0);
         g_assert_cmpuint(u_h, >, 0);
         g_assert_true(detect_jpeg_dims_within_bounds(u_w, u_h, NULL));
         g_free(c_path);
         u_jpegs++;
      }
      g_free(c_lower);
   }
   g_dir_close(p_dir);
   g_test_message("%u JPEGs sized", u_jpegs);
}

/* detect_jpeg_dims_within_bounds() (mu0 review round 2): the bound
 * comparison + GError shared by every call site. */
static void
test_jpeg_dims_within_bounds(void) {
   GError *p_err = NULL;
   g_assert_true(detect_jpeg_dims_within_bounds(6, 3, &p_err));
   g_assert_no_error(p_err);
}

static void
test_jpeg_dims_within_bounds_oversized_sets_error(void) {
   GError *p_err = NULL;
   g_assert_false(detect_jpeg_dims_within_bounds(65500, 65500, &p_err));
   g_assert_nonnull(p_err);
   g_assert_cmpuint(p_err->domain, ==, (guint)G_IO_ERROR);
   g_error_free(p_err);
}

static void
test_jpeg_dims_within_bounds_null_err_ok(void) {
   /* Callers that don't propagate a GError (info.c) may pass NULL. */
   g_assert_false(detect_jpeg_dims_within_bounds(65500, 65500, NULL));
}

/* detect_min_file_len() / detect_reject_truncated() (task tb2): one
 * truncated vector per RULE in detect.c's table -- both TIFF byte orders,
 * both JXL spellings and all five ISO BMFF brands, not just one per
 * format -- each shorter than its format's minimum and each longer than the
 * bare signature (so the bound really is stricter than the sniff), with
 * the minimum PINNED to the value detect.c documents, so a silent change to
 * the table fails here. The vectors are the same ones
 * tests/test_loader_pixbuf.c pushes through the loader. */
typedef struct {
   const char *c_name;
   guint8      buf[12];
   gsize       u_len;
   GgazeFormat e_format;
   gsize       u_min; /* the documented smallest complete file */
} TruncatedVec;

static const TruncatedVec TRUNCATED[] = {
   {"jxl codestream", {0xFF, 0x0A, 0x10, 0x00}, 4, GGAZE_FMT_JXL, 8},
   {"jxl container",
    {0, 0, 0, 0x0C, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A},
    12,
    GGAZE_FMT_JXL,
    44},
   {"avif",
    {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'a', 'v', 'i', 'f'},
    12,
    GGAZE_FMT_AVIF,
    36},
   {"avis",
    {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'a', 'v', 'i', 's'},
    12,
    GGAZE_FMT_AVIF,
    36},
   {"heic",
    {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'h', 'e', 'i', 'c'},
    12,
    GGAZE_FMT_HEIF,
    36},
   {"heix",
    {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'h', 'e', 'i', 'x'},
    12,
    GGAZE_FMT_HEIF,
    36},
   {"mif1",
    {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'm', 'i', 'f', '1'},
    12,
    GGAZE_FMT_HEIF,
    36},
   {"webp",
    {'R', 'I', 'F', 'F', 0x10, 0, 0, 0, 'W', 'E', 'B', 'P'},
    12,
    GGAZE_FMT_WEBP,
    20},
   {"png", {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}, 8, GGAZE_FMT_PNG, 33},
   {"gif", {'G', 'I', 'F', '8', '9', 'a'}, 6, GGAZE_FMT_GIF, 13},
   {"tiff le", {'I', 'I', 0x2A, 0x00}, 4, GGAZE_FMT_TIFF, 22},
   {"tiff be", {'M', 'M', 0x00, 0x2A}, 4, GGAZE_FMT_TIFF, 22},
   {"ico", {0x00, 0x00, 0x01, 0x00}, 4, GGAZE_FMT_ICO, 22},
   {"jpeg", {0xFF, 0xD8, 0xFF}, 3, GGAZE_FMT_JPEG, 25},
};

static void
test_min_file_len_per_signature(void) {
   for (gsize u = 0; u < G_N_ELEMENTS(TRUNCATED); u++) {
      const TruncatedVec *p_v = &TRUNCATED[u];
      g_test_message("%s", p_v->c_name);
      g_assert_cmpint(detect_format(p_v->buf, p_v->u_len), ==, p_v->e_format);
      gsize u_min = detect_min_file_len(p_v->buf, p_v->u_len);
      g_assert_cmpuint(u_min, ==, p_v->u_min);
      g_assert_cmpuint(u_min, >, p_v->u_len);
      /* The loader sniffs GGAZE_DETECT_SNIFF_LEN bytes; a minimum beyond
       * that could never be checked against the sniff buffer. */
      g_assert_cmpuint(u_min, <=, GGAZE_DETECT_SNIFF_LEN);
      GError *p_err = NULL;
      g_assert_false(detect_reject_truncated(p_v->buf, p_v->u_len, &p_err));
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
      g_assert_nonnull(
         strstr(p_err->message, detect_format_name(p_v->e_format)));
      g_error_free(p_err);
      /* A NULL error out-pointer is allowed. */
      g_assert_false(detect_reject_truncated(p_v->buf, p_v->u_len, NULL));
   }
}

/* The two JXL spellings carry different minimums (a container wraps the
 * codestream in boxes), which is why the minimum is per signature and not
 * per GgazeFormat. */
static void
test_min_file_len_jxl_container_exceeds_codestream(void) {
   g_assert_cmpuint(detect_min_file_len(TRUNCATED[1].buf, TRUNCATED[1].u_len),
                    >,
                    detect_min_file_len(TRUNCATED[0].buf, TRUNCATED[0].u_len));
}

/* Exactly the minimum, or more, passes; the file is then the decoder's to
 * judge. Padding with zeros past a JXL signature is enough to pass the gate
 * (it is a length gate, not a validator). */
static void
test_reject_truncated_passes_at_minimum(void) {
   guint8 buf[GGAZE_DETECT_SNIFF_LEN] = {0xFF, 0x0A};
   gsize  u_min                       = detect_min_file_len(buf, sizeof(buf));
   g_assert_cmpuint(u_min, >, 2);
   GError *p_err = NULL;
   g_assert_true(detect_reject_truncated(buf, u_min, &p_err));
   g_assert_no_error(p_err);
   g_assert_true(detect_reject_truncated(buf, sizeof(buf), &p_err));
   g_assert_no_error(p_err);
   g_assert_false(detect_reject_truncated(buf, u_min - 1, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_error_free(p_err);
}

/* No signature, no constraint: empty, 1-byte and garbage input yield a
 * 0 minimum and pass the gate (the decoder produces the definitive error). */
static void
test_min_file_len_unknown_is_zero(void) {
   const guint8 one[]     = {0xFF};
   const guint8 garbage[] = {'h', 'e', 'l', 'l', 'o'};
   g_assert_cmpuint(detect_min_file_len(NULL, 0), ==, 0);
   g_assert_cmpuint(detect_min_file_len(one, 1), ==, 0);
   g_assert_cmpuint(detect_min_file_len(garbage, G_N_ELEMENTS(garbage)), ==, 0);
   GError *p_err = NULL;
   g_assert_true(detect_reject_truncated(one, 1, &p_err));
   g_assert_true(
      detect_reject_truncated(garbage, G_N_ELEMENTS(garbage), &p_err));
   g_assert_no_error(p_err);
}

/* The gate must not over-tighten: the smallest real 1x1 file of every
 * format (tests/helpers/tiny_images.h, 36 to 159 bytes) sniffs as its
 * format and passes through the same sniff-buffer view the loader takes.
 * A minimum that crept above one of these sizes would turn away a valid
 * file, which is the one failure mode a length gate must never have. */
static void
test_reject_truncated_accepts_tiny_images(void) {
   for (gsize u = 0; u < G_N_ELEMENTS(TINY_IMAGES); u++) {
      const TinyImage *p_t = &TINY_IMAGES[u];
      g_test_message("%s (%" G_GSIZE_FORMAT " bytes)", p_t->c_name, p_t->u_len);
      g_assert_cmpint(detect_format(p_t->p_bytes, p_t->u_len), ==,
                      p_t->e_format);
      gsize u_sniff = MIN(p_t->u_len, (gsize)GGAZE_DETECT_SNIFF_LEN);
      g_assert_cmpuint(detect_min_file_len(p_t->p_bytes, u_sniff), <=,
                       p_t->u_len);
      GError *p_err = NULL;
      g_assert_true(detect_reject_truncated(p_t->p_bytes, u_sniff, &p_err));
      g_assert_no_error(p_err);
   }
}

/* The committed fixtures are real files and must pass the gate through the
 * same sniff-buffer view the loader takes (first GGAZE_DETECT_SNIFF_LEN
 * bytes, or the whole file when shorter) -- including the three formats
 * whose decoders are optional, since the gate runs in every build. */
static void
test_reject_truncated_accepts_fixtures(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   const char *c_names[] = {"plain.jpg", "rot6.jpg",  "small.png", "rgba.png",
                            "tiny.jxl",  "tiny.avif", "tiny.heic"};
   for (gsize u = 0; u < G_N_ELEMENTS(c_names); u++) {
      gchar  *c_path = g_build_filename(c_dir, c_names[u], NULL);
      guint8 *p_buf  = NULL;
      gsize   u_len  = 0;
      g_assert_true(
         g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
      GError *p_err = NULL;
      g_assert_true(detect_reject_truncated(
         p_buf, MIN(u_len, (gsize)GGAZE_DETECT_SNIFF_LEN), &p_err));
      g_assert_no_error(p_err);
      g_free(p_buf);
      g_free(c_path);
   }
}

static void
test_format_name(void) {
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_JPEG), ==, "JPEG");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_PNG), ==, "PNG");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_GIF), ==, "GIF");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_WEBP), ==, "WebP");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_TIFF), ==, "TIFF");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_ICO), ==, "ICO");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_JXL), ==, "JXL");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_AVIF), ==, "AVIF");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_HEIF), ==, "HEIF");
   g_assert_cmpstr(detect_format_name(GGAZE_FMT_UNKNOWN), ==, "unknown");
   g_assert_cmpstr(detect_format_name((GgazeFormat)999), ==, "unknown");
}

/* detect_dims_within_bounds(): the single cap every backend applies. */
static void
test_dims_within_bounds(void) {
   GError *p_err  = NULL;
   gsize   u_rgba = 0;
   g_assert_true(detect_dims_within_bounds("t", 6, 3, &u_rgba, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(u_rgba, ==, 6 * 3 * 4);
   g_assert_false(detect_dims_within_bounds("t", 0, 3, NULL, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED);
   g_clear_error(&p_err);
   g_assert_false(detect_dims_within_bounds("t", GGAZE_IMAGE_MAX_SIDE + 1, 1,
                                            NULL, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_clear_error(&p_err);
   g_assert_false(detect_dims_within_bounds("t", 20000, 20000, NULL, NULL));
   g_assert_true(detect_dims_within_bounds("t", 10000, 10000, NULL, NULL));
}

/* --- detect_header_dims() / detect_header_within_bounds() (task sn4) ---- */

/* A 33-byte PNG head (signature + a whole IHDR chunk, CRC left zero)
 * declaring u_w x u_h, with c_type as the first chunk's type. */
static void
_png_head(guint8 *p_out, const char *c_type, guint32 u_w, guint32 u_h) {
   const guint8 sig[] = {0x89, 'P',  'N', 'G', 0x0D, 0x0A,
                         0x1A, 0x0A, 0,   0,   0,    0x0D};
   memset(p_out, 0, 33);
   memcpy(p_out, sig, sizeof(sig));
   memcpy(p_out + 12, c_type, 4);
   guint32 u_be = GUINT32_TO_BE(u_w);
   memcpy(p_out + 16, &u_be, 4);
   u_be = GUINT32_TO_BE(u_h);
   memcpy(p_out + 20, &u_be, 4);
   p_out[24] = 8; /* bit depth; colour type 0 */
}

/* A lossless WebP head of u_len bytes (25 is the least that holds the
 * size) declaring 16384x16384, the format's maximum. */
static void
_webp_lossless_max_head(guint8 *p_out, gsize u_len) {
   const guint8 head[] = {'R', 'I', 'F',  'F',  0x12, 0,    0,   0,    'W',
                          'E', 'B', 'P',  'V',  'P',  '8',  'L', 0x06, 0,
                          0,   0,   0x2F, 0xFF, 0xFF, 0xFF, 0x0F};
   g_assert_cmpuint(u_len, >=, sizeof(head));
   memset(p_out, 0, u_len);
   memcpy(p_out, head, sizeof(head));
}

/* The size is read where each format keeps it: the committed PNG fixture,
 * the real 1x1 files of tiny_images.h, a hand-built VP8X canvas. */
static void
test_header_dims_reads_each_format(void) {
   const struct {
      const guint8 *p_buf;
      gsize         u_len;
      guint32       u_w, u_h;
   } cases[] = {
      {TINY_PNG, sizeof(TINY_PNG), 1, 1},
      {TINY_GIF, sizeof(TINY_GIF), 1, 1},
      {TINY_WEBP_LOSSY, sizeof(TINY_WEBP_LOSSY), 1, 1},
      {TINY_WEBP_LOSSLESS, sizeof(TINY_WEBP_LOSSLESS), 1, 1},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(cases); u++) {
      guint32 u_w = 0, u_h = 0;
      g_test_message("case %" G_GSIZE_FORMAT, u);
      g_assert_true(
         detect_header_dims(cases[u].p_buf, cases[u].u_len, &u_w, &u_h));
      g_assert_cmpuint(u_w, ==, cases[u].u_w);
      g_assert_cmpuint(u_h, ==, cases[u].u_h);
   }
   GByteArray *p_png = ggtest_jpeg_fixture("small.png");
   guint32     u_w = 0, u_h = 0;
   g_assert_true(detect_header_dims(
      p_png->data, MIN(p_png->len, GGAZE_DETECT_SNIFF_LEN), &u_w, &u_h));
   g_assert_cmpuint(u_w, ==, 5);
   g_assert_cmpuint(u_h, ==, 2);
   g_byte_array_unref(p_png);

   /* VP8X: canvas width - 1 = 299, height - 1 = 199, 24 bits each. */
   const guint8 vp8x[30] = {'R', 'I', 'F', 'F', 0x16, 0,   0,    0,    'W', 'E',
                            'B', 'P', 'V', 'P', '8',  'X', 0x0A, 0,    0,   0,
                            0,   0,   0,   0,   0x2B, 1,   0,    0xC7, 0,   0};
   g_assert_true(detect_header_dims(vp8x, sizeof(vp8x), &u_w, &u_h));
   g_assert_cmpuint(u_w, ==, 300);
   g_assert_cmpuint(u_h, ==, 200);
}

/* No size where there is none to read: other formats, a header cut before
 * the field ends, a PNG whose first chunk is not IHDR, a lossy WebP
 * without its start code. The outputs stay untouched. */
static void
test_header_dims_none(void) {
   guint32 u_w = 0xdeadbeef, u_h = 0xdeadbeef;
   guint8  png[33];
   _png_head(png, "IHDR", 5, 2);
   g_assert_false(detect_header_dims(png, 23, &u_w, &u_h));
   g_assert_true(detect_header_dims(png, 24, &u_w, &u_h));
   u_w = u_h = 0xdeadbeef;
   _png_head(png, "CgBI", 5, 2);
   g_assert_false(detect_header_dims(png, sizeof(png), &u_w, &u_h));
   g_assert_false(detect_header_dims(TINY_GIF, 9, &u_w, &u_h));
   g_assert_false(detect_header_dims(TINY_WEBP_LOSSLESS, 24, &u_w, &u_h));
   g_assert_false(detect_header_dims(TINY_WEBP_LOSSY, 29, &u_w, &u_h));
   guint8 lossy[sizeof(TINY_WEBP_LOSSY)];
   memcpy(lossy, TINY_WEBP_LOSSY, sizeof(lossy));
   lossy[23] ^= 0xFF; /* the 9D of the start code */
   g_assert_false(detect_header_dims(lossy, sizeof(lossy), &u_w, &u_h));
   g_assert_false(detect_header_dims(TINY_JPEG, sizeof(TINY_JPEG), &u_w, &u_h));
   g_assert_false(
      detect_header_dims(TINY_TIFF_LE, sizeof(TINY_TIFF_LE), &u_w, &u_h));
   g_assert_false(detect_header_dims(NULL, 0, &u_w, &u_h));
   g_assert_cmpuint(u_w, ==, 0xdeadbeef);
   g_assert_cmpuint(u_h, ==, 0xdeadbeef);
}

/* The cap on a declared size: over it in pixels or in one side is
 * NOT_SUPPORTED, exactly at it is fine, and what is not a size (a zero
 * side, a format without a header read here) is left to the decoder. */
static void
test_header_within_bounds(void) {
   GError *p_err = NULL;
   guint8  png[33];
   _png_head(png, "IHDR", 10000, 10000); /* GGAZE_IMAGE_MAX_PIXELS exactly */
   g_assert_true(detect_header_within_bounds(png, sizeof(png), &p_err));
   _png_head(png, "IHDR", GGAZE_IMAGE_MAX_SIDE, 1);
   g_assert_true(detect_header_within_bounds(png, sizeof(png), &p_err));
   _png_head(png, "IHDR", 0, 7);
   g_assert_true(detect_header_within_bounds(png, sizeof(png), &p_err));
   g_assert_true(
      detect_header_within_bounds(TINY_TIFF_LE, sizeof(TINY_TIFF_LE), &p_err));
   g_assert_true(detect_header_within_bounds(NULL, 0, &p_err));
   g_assert_no_error(p_err);

   _png_head(png, "IHDR", 10001, 10001); /* the probe of sn4 */
   g_assert_false(detect_header_within_bounds(png, sizeof(png), &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_assert_nonnull(strstr(p_err->message, "PNG"));
   g_clear_error(&p_err);
   _png_head(png, "IHDR", GGAZE_IMAGE_MAX_SIDE + 1, 1);
   g_assert_false(detect_header_within_bounds(png, sizeof(png), &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_clear_error(&p_err);
   _png_head(png, "IHDR", 0xFFFFFFFFu, 0xFFFFFFFFu); /* no 32-bit wrap */
   g_assert_false(detect_header_within_bounds(png, sizeof(png), NULL));
}

/* Two headers that must not slip past for lack of a size: a PNG whose
 * first chunk is not IHDR (no decoder takes it; refused as invalid rather
 * than waved through unsized), and a lossless WebP as short as a complete
 * one can be -- 26 bytes -- declaring the format's 16384x16384. */
static void
test_header_within_bounds_fails_closed(void) {
   GError *p_err = NULL;
   guint8  png[33];
   _png_head(png, "CgBI", 5, 2);
   g_assert_false(detect_header_within_bounds(png, sizeof(png), &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_clear_error(&p_err);

   guint8 webp[26];
   _webp_lossless_max_head(webp, sizeof(webp));
   guint32 u_w = 0, u_h = 0;
   g_assert_true(detect_header_dims(webp, sizeof(webp), &u_w, &u_h));
   g_assert_cmpuint(u_w, ==, 16384);
   g_assert_cmpuint(u_h, ==, 16384);
   g_assert_false(detect_header_within_bounds(webp, sizeof(webp), &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_clear_error(&p_err);
}

/* Registration is split by theme so no function approaches the 50-line
 * mark (c-best-practices). */
static void
_add_format_tests(void) {
   g_test_add_func("/detect/jpeg", test_jpeg);
   g_test_add_func("/detect/dims_within_bounds", test_dims_within_bounds);
   g_test_add_func("/detect/png", test_png);
   g_test_add_func("/detect/gif", test_gif);
   g_test_add_func("/detect/webp", test_webp);
   g_test_add_func("/detect/tiff_le", test_tiff_le);
   g_test_add_func("/detect/tiff_be", test_tiff_be);
   g_test_add_func("/detect/ico", test_ico);
   g_test_add_func("/detect/jxl_codestream", test_jxl_codestream);
   g_test_add_func("/detect/jxl_container", test_jxl_container);
   g_test_add_func("/detect/avif", test_avif);
   g_test_add_func("/detect/heif", test_heif);
   g_test_add_func("/detect/unknown_garbage", test_unknown_garbage);
   g_test_add_func("/detect/empty_and_short", test_empty_and_short);
   g_test_add_func("/detect/format_name", test_format_name);
}

static void
_add_min_len_tests(void) {
   g_test_add_func("/detect/min_file_len/per_signature",
                   test_min_file_len_per_signature);
   g_test_add_func("/detect/min_file_len/jxl_container_exceeds_codestream",
                   test_min_file_len_jxl_container_exceeds_codestream);
   g_test_add_func("/detect/min_file_len/unknown_is_zero",
                   test_min_file_len_unknown_is_zero);
   g_test_add_func("/detect/reject_truncated/passes_at_minimum",
                   test_reject_truncated_passes_at_minimum);
   g_test_add_func("/detect/reject_truncated/accepts_tiny_images",
                   test_reject_truncated_accepts_tiny_images);
   g_test_add_func("/detect/reject_truncated/accepts_fixtures",
                   test_reject_truncated_accepts_fixtures);
}

static void
_add_jpeg_peek_tests(void) {
   g_test_add_func("/detect/jpeg_peek_dims/plain", test_jpeg_peek_dims_plain);
   g_test_add_func("/detect/jpeg_peek_dims/rotated_uses_raw_dims",
                   test_jpeg_peek_dims_rotated_uses_raw_dims);
   g_test_add_func("/detect/jpeg_peek_dims/oversized",
                   test_jpeg_peek_dims_oversized);
   g_test_add_func("/detect/jpeg_peek_dims/not_jpeg",
                   test_jpeg_peek_dims_not_jpeg);
   g_test_add_func("/detect/jpeg_peek_dims/truncated",
                   test_jpeg_peek_dims_truncated);
   g_test_add_func("/detect/jpeg_peek_dims_from_path/plain",
                   test_jpeg_peek_dims_from_path_plain);
   g_test_add_func("/detect/jpeg_peek_dims_from_path/oversized",
                   test_jpeg_peek_dims_from_path_oversized);
   g_test_add_func("/detect/jpeg_peek_dims_from_path/missing",
                   test_jpeg_peek_dims_from_path_missing);
   g_test_add_func("/detect/jpeg_peek_dims_from_path/null_and_empty",
                   test_jpeg_peek_dims_from_path_null_and_empty);
   g_test_add_func("/detect/jpeg_peek_dims_from_path/failed_read",
                   test_jpeg_peek_dims_from_path_failed_read);
   g_test_add_func("/detect/jpeg_dims_within_bounds/ok",
                   test_jpeg_dims_within_bounds);
   g_test_add_func("/detect/jpeg_dims_within_bounds/oversized_sets_error",
                   test_jpeg_dims_within_bounds_oversized_sets_error);
   g_test_add_func("/detect/jpeg_dims_within_bounds/null_err_ok",
                   test_jpeg_dims_within_bounds_null_err_ok);
}

static void
_add_jpeg_walk_tests(void) {
   g_test_add_func("/detect/jpeg_walk/ff00_is_not_a_segment",
                   test_jpeg_walk_ff00_is_not_a_segment);
   g_test_add_func("/detect/jpeg_walk/short_segment_length_is_no_frame",
                   test_jpeg_walk_short_segment_length_is_no_frame);
   g_test_add_func("/detect/jpeg_walk/ambiguous_marker_is_no_frame",
                   test_jpeg_walk_ambiguous_marker_is_no_frame);
   g_test_add_func("/detect/jpeg_walk/sof_decoy_is_no_frame",
                   test_jpeg_walk_sof_decoy_is_no_frame);
   g_test_add_func("/detect/jpeg_walk/lone_sof_kinds_are_sized",
                   test_jpeg_walk_lone_sof_kinds_are_sized);
   g_test_add_func("/detect/jpeg_walk/frame_header_rules",
                   test_jpeg_walk_frame_header_rules);
   g_test_add_func("/detect/jpeg_walk/short_app0_is_no_frame",
                   test_jpeg_walk_short_app0_is_no_frame);
   g_test_add_func("/detect/jpeg_walk/padded_small_is_sized",
                   test_jpeg_walk_padded_small_is_sized);
   g_test_add_func("/detect/jpeg_walk/padded_huge_is_oversized",
                   test_jpeg_walk_padded_huge_is_oversized);
   g_test_add_func("/detect/jpeg_walk/reads_past_padding",
                   test_jpeg_walk_reads_past_padding);
   g_test_add_func("/detect/jpeg_walk/no_frame", test_jpeg_walk_no_frame);
   g_test_add_func("/detect/jpeg_walk/segment_cap", test_jpeg_walk_segment_cap);
   g_test_add_func("/detect/jpeg_walk/padding_budget_is_total",
                   test_jpeg_walk_padding_budget_is_total);
   g_test_add_func("/detect/jpeg_walk/sizes_sample_corpus",
                   test_jpeg_walk_sizes_sample_corpus);
   g_test_add_func("/detect/jpeg_peek_admits", test_jpeg_peek_admits);
}

static void
_add_header_dims_tests(void) {
   g_test_add_func("/detect/header_dims/reads_each_format",
                   test_header_dims_reads_each_format);
   g_test_add_func("/detect/header_dims/none", test_header_dims_none);
   g_test_add_func("/detect/header_within_bounds/caps",
                   test_header_within_bounds);
   g_test_add_func("/detect/header_within_bounds/fails_closed",
                   test_header_within_bounds_fails_closed);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   _add_format_tests();
   _add_min_len_tests();
   _add_jpeg_peek_tests();
   _add_jpeg_walk_tests();
   _add_header_dims_tests();
   return (g_test_run());
}
