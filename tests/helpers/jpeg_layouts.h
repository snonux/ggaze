/*:*
 * ggaze — crafted JPEG marker layouts for the size-guard tests (AGENTS.md:
 * "Shared helpers go in tests/helpers/")
 *
 * The loader's JPEG size guard (loader/detect.h, the frame-header walk) is
 * only sound while it reads the SAME frame header every decoder behind it
 * reads. These builders make the files that used to split the two (task
 * rn4): each starts from a committed fixture -- so the tables and the scan
 * are real and a decoder gets as far as it would on a hostile file -- and
 * rearranges the marker segments ahead of the frame header. "Huge" is
 * 65500x65500, the largest size libjpeg still accepts at header time and
 * far over GGAZE_IMAGE_MAX_PIXELS.
 *
 * Header-only (static inline) so the suites that do not link the helpers
 * library (test_detect) can use it too. Every builder returns a new
 * GByteArray the caller unrefs.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#ifndef GGAZE_TEST_JPEG_LAYOUTS_H
#define GGAZE_TEST_JPEG_LAYOUTS_H

#include <glib.h>
#include <string.h>

G_BEGIN_DECLS

#define GGTEST_JPEG_HUGE_SIDE 65500

/* The bytes of tests/fixtures/<c_name> (GGAZE_FIXTURES_DIR). */
static inline GByteArray *
ggtest_jpeg_fixture(const char *c_name) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar *c_path = g_build_filename(c_dir, c_name, NULL);
   gchar *c_buf  = NULL;
   gsize  u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, &c_buf, &u_len, NULL));
   g_free(c_path);
   return (g_byte_array_new_take((guint8 *)c_buf, u_len));
}

/* Overwrite the size the first baseline frame header (FF C0) of p_jpg
 * declares. Nothing else changes, so the result is a structurally valid
 * JPEG that merely lies about its size. Aborts when there is no SOF0, so a
 * fixture regenerated as progressive fails loudly. */
static inline void
ggtest_jpeg_set_sof_size(GByteArray *p_jpg, guint16 u_w, guint16 u_h) {
   for (guint u = 0; u + 8 < p_jpg->len; u++) {
      if (p_jpg->data[u] == 0xFF && p_jpg->data[u + 1] == 0xC0) {
         /* marker(2) length(2) precision(1) height(2) width(2) ... */
         p_jpg->data[u + 5] = (guint8)(u_h >> 8);
         p_jpg->data[u + 6] = (guint8)(u_h & 0xFF);
         p_jpg->data[u + 7] = (guint8)(u_w >> 8);
         p_jpg->data[u + 8] = (guint8)(u_w & 0xFF);
         return;
      }
   }
   g_assert_not_reached();
}

/* plain.jpg (6x3), declaring u_w x u_h instead. */
static inline GByteArray *
ggtest_jpeg_plain_sized(guint16 u_w, guint16 u_h) {
   GByteArray *p_jpg = ggtest_jpeg_fixture("plain.jpg");
   ggtest_jpeg_set_sof_size(p_jpg, u_w, u_h);
   return (p_jpg);
}

/* plain.jpg declaring 65500x65500. */
static inline GByteArray *
ggtest_jpeg_plain_huge(void) {
   return (
      ggtest_jpeg_plain_sized(GGTEST_JPEG_HUGE_SIDE, GGTEST_JPEG_HUGE_SIDE));
}

/* Append the marker FF <u_code> and a big-endian length u_seglen (the
 * value as written: it counts its own two bytes), no payload. */
static inline void
ggtest_jpeg_append_marker_len(GByteArray *p_out, guint8 u_code,
                              guint u_seglen) {
   const guint8 hdr[] = {0xFF, u_code, (guint8)(u_seglen >> 8),
                         (guint8)(u_seglen & 0xFF)};
   g_assert_cmpuint(u_seglen, <=, 0xFFFF);
   g_byte_array_append(p_out, hdr, sizeof(hdr));
}

/* Append a whole segment FF <u_code> with u_payload zero bytes. */
static inline void
ggtest_jpeg_append_segment(GByteArray *p_out, guint8 u_code, guint u_payload) {
   ggtest_jpeg_append_marker_len(p_out, u_code, u_payload + 2);
   g_byte_array_set_size(p_out, p_out->len + u_payload);
   memset(p_out->data + p_out->len - u_payload, 0, u_payload);
}

/* Append p_jpg without its two SOI bytes: a complete marker stream to put
 * behind a prefix that already opened the file. */
static inline void
ggtest_jpeg_append_stream(GByteArray *p_out, const GByteArray *p_jpg) {
   g_assert_cmpuint(p_jpg->len, >, 2);
   g_byte_array_append(p_out, p_jpg->data + 2, p_jpg->len - 2);
}

static inline GByteArray *
ggtest_jpeg_new_soi(void) {
   const guint8 soi[] = {0xFF, 0xD8};
   GByteArray  *p_out = g_byte_array_new();
   g_byte_array_append(p_out, soi, sizeof(soi));
   return (p_out);
}

/* Append a baseline frame header declaring u_w x u_h (three components)
 * and a scan header: behind an SOI, the smallest stream the walk -- and a
 * decoder's header parse -- can size. No tables, no scan data: nothing
 * decodes it. */
static inline void
ggtest_jpeg_append_sof_sos(GByteArray *p_out, guint16 u_w, guint16 u_h) {
   const guint8 tail[] = {0xFF,
                          0xC0,
                          0x00,
                          0x11,
                          0x08,
                          (guint8)(u_h >> 8),
                          (guint8)(u_h & 0xFF),
                          (guint8)(u_w >> 8),
                          (guint8)(u_w & 0xFF),
                          0x03,
                          0x01,
                          0x22,
                          0x00,
                          0x02,
                          0x11,
                          0x01,
                          0x03,
                          0x11,
                          0x01,
                          0xFF,
                          0xDA,
                          0x00,
                          0x0C,
                          0x03,
                          0x01,
                          0x00,
                          0x02,
                          0x11,
                          0x03,
                          0x11,
                          0x00,
                          0x3F,
                          0x00};
   g_byte_array_append(p_out, tail, sizeof(tail));
}

/* Append one frame header FF <u_code> declaring u_w x u_h with a single
 * component (length 11 = 8 + 3 x 1, which is what both decoders require of
 * it). u_code picks the kind: C0 baseline, C2 progressive, C3 lossless, C9
 * arithmetic, ... */
static inline void
ggtest_jpeg_append_sof(GByteArray *p_out, guint8 u_code, guint16 u_w,
                       guint16 u_h) {
   const guint8 sof[] = {0xFF,
                         u_code,
                         0x00,
                         0x0B,
                         0x08,
                         (guint8)(u_h >> 8),
                         (guint8)(u_h & 0xFF),
                         (guint8)(u_w >> 8),
                         (guint8)(u_w & 0xFF),
                         0x01,
                         0x01,
                         0x11,
                         0x00};
   g_byte_array_append(p_out, sof, sizeof(sof));
}

/* Append a one-component scan header: where the walk stops. */
static inline void
ggtest_jpeg_append_sos(GByteArray *p_out) {
   const guint8 sos[] = {0xFF, 0xDA, 0x00, 0x08, 0x01,
                         0x01, 0x00, 0x00, 0x3F, 0x00};
   g_byte_array_append(p_out, sos, sizeof(sos));
}

/* SOI, one frame header of kind u_code declaring u_w x u_h, a scan header:
 * a file with exactly one frame header, of any kind. */
static inline GByteArray *
ggtest_jpeg_layout_lone_sof(guint8 u_code, guint16 u_w, guint16 u_h) {
   GByteArray *p_out = ggtest_jpeg_new_soi();
   ggtest_jpeg_append_sof(p_out, u_code, u_w, u_h);
   ggtest_jpeg_append_sos(p_out);
   return (p_out);
}

/* Append u_len stray bytes of u_byte (padding between segments). */
static inline void
ggtest_jpeg_append_fill(GByteArray *p_out, guint8 u_byte, guint u_len) {
   g_byte_array_set_size(p_out, p_out->len + u_len);
   memset(p_out->data + p_out->len - u_len, u_byte, u_len);
}

/* The "hop" layouts: SOI, the two bytes FF <u_code>, then two bytes that
 * read as a segment length spanning p_first, then p_first's stream, then
 * p_second's.
 *
 *    FF D8 | FF cc | LL LL | <p_first: SOF ...> | <p_second: SOF ...>
 *
 * A walker that takes FF cc for a length-prefixed segment hops over
 * p_first and reads p_second's frame header; one that takes it for a
 * marker WITHOUT a length (or for no marker at all) skips LL LL as stray
 * bytes and reads p_first's. For cc = 00 (a stuffed zero) libjpeg and
 * glycin both read p_first; for a restart marker (D0-D7), TEM (01) or a
 * second SOI (D8) libjpeg reads p_first (or gives up) and glycin's
 * zune-jpeg hops to p_second (measured, glycin-loaders 2.2.6). */
static inline GByteArray *
ggtest_jpeg_layout_hop(guint8 u_code, const GByteArray *p_first,
                       const GByteArray *p_second) {
   GByteArray *p_out = ggtest_jpeg_new_soi();
   ggtest_jpeg_append_marker_len(p_out, u_code, p_first->len - 2 + 2);
   ggtest_jpeg_append_stream(p_out, p_first);
   ggtest_jpeg_append_stream(p_out, p_second);
   return (p_out);
}

/* Failure path A of rn4: FF 00 "hopping" over the real, huge frame header
 * to a 6x3 decoy. Every decoder reads 65500x65500. */
static inline GByteArray *
ggtest_jpeg_layout_ff00_hop(void) {
   GByteArray *p_huge  = ggtest_jpeg_plain_huge();
   GByteArray *p_decoy = ggtest_jpeg_fixture("plain.jpg");
   GByteArray *p_out   = ggtest_jpeg_layout_hop(0x00, p_huge, p_decoy);
   g_byte_array_unref(p_huge);
   g_byte_array_unref(p_decoy);
   return (p_out);
}

/* The mirror image for a marker the decoders disagree on (u_code: D0-D7,
 * 01, D8): a 6x3 frame header first, the huge one behind the "length". */
static inline GByteArray *
ggtest_jpeg_layout_marker_hop(guint8 u_code) {
   GByteArray *p_small = ggtest_jpeg_fixture("plain.jpg");
   GByteArray *p_huge  = ggtest_jpeg_plain_huge();
   GByteArray *p_out   = ggtest_jpeg_layout_hop(u_code, p_small, p_huge);
   g_byte_array_unref(p_small);
   g_byte_array_unref(p_huge);
   return (p_out);
}

/* Failure path B of rn4: a segment (u_code: COM FE, APPn E0-EF) declaring
 * the impossible length u_seglen (0 or 1; a length counts itself) ahead of
 * the huge stream. libjpeg takes it for an empty segment and reads on. */
static inline GByteArray *
ggtest_jpeg_layout_short_len(guint8 u_code, guint u_seglen) {
   GByteArray *p_huge = ggtest_jpeg_plain_huge();
   GByteArray *p_out  = ggtest_jpeg_new_soi();
   ggtest_jpeg_append_marker_len(p_out, u_code, u_seglen);
   ggtest_jpeg_append_stream(p_out, p_huge);
   g_byte_array_unref(p_huge);
   return (p_out);
}

/* Review of rn4, layout 1: a frame header of a kind one decoder does not
 * take for one, ahead of the huge stream.
 *
 *    FF D8 | FF cc 00 0B 08 hh hh ww ww 01 01 11 00 | <huge: SOF0 ...>
 *
 * zune-jpeg 0.5.15 (glycin) knows C0-C2 only and skips every other SOFn
 * (C3, C5-C7, C9-CB, CD-CF) as a length-prefixed segment, so it reads the
 * huge SOF0 behind it; libjpeg takes FF cc for THE frame header. A walk
 * that stops at the first SOFn reports the decoy's u_w x u_h. With u_h 0
 * the decoy is "height comes later", which used to send the info card's
 * peek on to gdk-pixbuf. */
static inline GByteArray *
ggtest_jpeg_layout_sof_decoy(guint8 u_code, guint16 u_w, guint16 u_h) {
   GByteArray *p_huge = ggtest_jpeg_plain_huge();
   GByteArray *p_out  = ggtest_jpeg_new_soi();
   ggtest_jpeg_append_sof(p_out, u_code, u_w, u_h);
   ggtest_jpeg_append_stream(p_out, p_huge);
   g_byte_array_unref(p_huge);
   return (p_out);
}

/* Review of rn4, layout 2: an APP0 declaring length 6 ahead of a 16x16
 * frame header, the huge stream behind that.
 *
 *    FF D8 | FF E0 00 06 41 41 41 41 | FF C0 ... 16x16 | <huge: SOF0 ...>
 *
 * By its length the APP0 holds four bytes. zune-jpeg 0.5.15 reads five
 * whenever the length is over 5 (it looks for "AVI1\0") and then skips
 * (length - 5) - 2 saturating at 0: for length 6 -- and only 6 -- it eats
 * the FF of the next marker, never sees the 16x16 frame header and
 * resyncs onto the huge one. libjpeg and a walk that trusts the length
 * read 16x16. */
static inline GByteArray *
ggtest_jpeg_layout_app0_len6(void) {
   const guint8 app0[] = {0xFF, 0xE0, 0x00, 0x06, 0x41, 0x41, 0x41, 0x41};
   GByteArray  *p_huge = ggtest_jpeg_plain_huge();
   GByteArray  *p_out  = ggtest_jpeg_new_soi();
   g_byte_array_append(p_out, app0, sizeof(app0));
   ggtest_jpeg_append_sof(p_out, 0xC0, 16, 16);
   ggtest_jpeg_append_stream(p_out, p_huge);
   g_byte_array_unref(p_huge);
   return (p_out);
}

/* An SOI, one stray 00, then the huge stream.
 *
 *    FF D8 | 00 | <huge: FF E0 ... SOF0 ...>
 *
 * The third byte is not FF, so ggaze's sniffer (FF D8 FF) does not call
 * this a JPEG. The decoders do: libjpeg skips the stray byte, and glycin
 * goes by the file's name as well -- as "x.jpg" this stalled
 * gdk_pixbuf_get_file_info() for 60 s (measured, glycin-loaders 2.2.6). */
static inline GByteArray *
ggtest_jpeg_layout_stray_byte_huge(void) {
   const guint8 stray[] = {0x00};
   GByteArray  *p_huge  = ggtest_jpeg_plain_huge();
   GByteArray  *p_out   = ggtest_jpeg_new_soi();
   g_byte_array_append(p_out, stray, sizeof(stray));
   ggtest_jpeg_append_stream(p_out, p_huge);
   g_byte_array_unref(p_huge);
   return (p_out);
}

/* Failure path C of rn4, as a camera writes it: a 40 KiB APP1 and a 40 KiB
 * APP2 (EXIF with a full-size preview, then an MPF / ICC block) ahead of
 * p_jpg's stream, which puts the frame header past 80 KiB. */
#define GGTEST_JPEG_PAD_PAYLOAD 40000u

static inline GByteArray *
ggtest_jpeg_layout_padded(const GByteArray *p_jpg) {
   GByteArray *p_out = ggtest_jpeg_new_soi();
   ggtest_jpeg_append_segment(p_out, 0xE1, GGTEST_JPEG_PAD_PAYLOAD);
   ggtest_jpeg_append_segment(p_out, 0xE2, GGTEST_JPEG_PAD_PAYLOAD);
   ggtest_jpeg_append_stream(p_out, p_jpg);
   return (p_out);
}

/* plain.jpg (6x3) behind the padding. */
static inline GByteArray *
ggtest_jpeg_layout_padded_small(void) {
   GByteArray *p_jpg = ggtest_jpeg_fixture("plain.jpg");
   GByteArray *p_out = ggtest_jpeg_layout_padded(p_jpg);
   g_byte_array_unref(p_jpg);
   return (p_out);
}

/* The huge stream behind the same padding. */
static inline GByteArray *
ggtest_jpeg_layout_padded_huge(void) {
   GByteArray *p_jpg = ggtest_jpeg_plain_huge();
   GByteArray *p_out = ggtest_jpeg_layout_padded(p_jpg);
   g_byte_array_unref(p_jpg);
   return (p_out);
}

G_END_DECLS

#endif /* GGAZE_TEST_JPEG_LAYOUTS_H */
