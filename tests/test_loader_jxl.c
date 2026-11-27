/*:*
 * ggaze — JPEG XL loader backend unit test (libjxl lane)
 *
 * Loads a committed JXL fixture via loader_load() and asserts the resulting
 * GdkTexture dimensions, then exercises the safety paths the backend hardened
 * for task nu0:
 *   - corrupt/truncated JXL must return a recoverable GError, not crash;
 *   - a hand-crafted codestream whose SizeHeader declares enormous xsize/
 *     ysize must be rejected (GError) before any allocation — the decoder
 *     rule: bad files never crash, never abort on OOM.
 * The oversized codestream is built in-test with a LSB-first bit writer so no
 * binary fixture is required for it. An animated JXL (encoded in-test with
 * libjxl's encoder) must open as its first frame (task un4). Only
 * compiled/linked when the meson feature `jxl` is enabled
 * (jxl_dep.found()). No display needed.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "loader/loader.h"

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <jxl/encode.h>
#include <string.h>
#include <unistd.h>

/* --- LSB-first bit writer for crafting a JXL codestream header ------------ */

typedef struct {
   guint8 *p_buf;
   gsize   u_cap;
   gsize   u_bit;
} BitWriter;

static void
bw_put(BitWriter *p_w, guint64 u_val, guint u_nbits) {
   for (guint i = 0; i < u_nbits; i++) {
      gsize u_byte = p_w->u_bit / 8;
      gsize u_off  = p_w->u_bit % 8;
      g_assert_cmpuint(u_byte, <, p_w->u_cap);
      if ((u_val >> i) & 1u) {
         p_w->p_buf[u_byte] |= (guint8)(1u << u_off);
      }
      p_w->u_bit++;
   }
}

/* Build a JXL codestream whose SizeHeader declares huge xsize/ysize (1<<28
 * each), followed by an all-default ImageMetadata and garbage padding. The
 * decoder emits BASIC_INFO with the huge dims; the backend must reject them
 * before allocating. Returns the stream length and writes into *pp_buf (the
 * caller must g_free it). */
static gsize
_build_oversized_jxl(guint8 **pp_buf) {
   gsize     u_cap = 64;
   guint8   *p_buf = g_malloc0(u_cap);
   BitWriter st_w  = {p_buf, u_cap, 0};
   /* Codestream signature: 0xFF 0x0A. */
   bw_put(&st_w, 0xff, 8);
   bw_put(&st_w, 0x0a, 8);
   /* SizeHeader: small = 0 (1 bit). */
   bw_put(&st_w, 0, 1);
   /* ysize_minus_1 via U32(BitsOffset(9,1),BitsOffset(13,1),BitsOffset(18,1),
    * BitsOffset(30,1)); selector 3 -> 30 bits, ysize = value + 1. */
   bw_put(&st_w, 3, 2);
   bw_put(&st_w, (1u << 28) - 1u, 30);
   /* ratio = 0 -> explicit xsize follows. */
   bw_put(&st_w, 0, 3);
   /* xsize_minus_1, same distribution. */
   bw_put(&st_w, 3, 2);
   bw_put(&st_w, (1u << 28) - 1u, 30);
   /* ImageMetadata: all_default = 1 (defaults, no preview/animation). */
   bw_put(&st_w, 1, 1);
   /* Garbage padding so the stream is not prematurely empty. */
   gsize u_head = (st_w.u_bit + 7) / 8;
   for (gsize i = u_head; i < u_head + 8; i++) {
      g_assert_cmpuint(i, <, u_cap);
      p_buf[i] = 0xff;
   }
   *pp_buf = p_buf;
   return (u_head + 8);
}

/* Write p_len bytes to a unique temp file and return its path (caller frees).*/
static gchar *
_write_tmp(const guint8 *p_data, gsize u_len) {
   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-jxl-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_data, u_len), ==, (glong)u_len);
   close(i_fd);
   return (c_tmp);
}

static void
test_jxl_dims(void) {
   /* tiny.jxl is a 4x3 JXL. */
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar *c_path = g_build_filename(c_dir, "tiny.jxl", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);
   GError     *p_err = NULL;
   GdkTexture *p_tex = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 4);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 3);
   /* Touch the pixel memory through a downloaded snapshot so ASan catches a
    * UAF if the texture is backed by freed memory. */
   GdkTextureDownloader *p_dl     = gdk_texture_downloader_new(p_tex);
   gsize                 u_stride = 0;
   GBytes *p_bytes = gdk_texture_downloader_download_bytes(p_dl, &u_stride);
   g_assert_nonnull(p_bytes);
   g_assert_cmpuint(u_stride, >=, (guint)4 * 4u);
   g_assert_cmpuint(g_bytes_get_size(p_bytes), >=, (guint)4 * 4u * 3u);
   g_bytes_unref(p_bytes);
   gdk_texture_downloader_free(p_dl);
   g_object_unref(p_tex);
   g_object_unref(p_file);
}

static void
test_jxl_corrupt(void) {
   /* Truncated tiny.jxl: signature + a few bytes, no image data -> error. */
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar *c_path = g_build_filename(c_dir, "tiny.jxl", NULL);
   gchar *c_buf  = NULL;
   gsize  u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, &c_buf, &u_len, NULL));
   g_free(c_path);
   gsize  u_cut = (u_len < 8) ? u_len : 8;
   gchar *c_tmp = _write_tmp((const guint8 *)c_buf, u_cut);
   g_free(c_buf);
   GFile      *p_file = g_file_new_for_path(c_tmp);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   g_error_free(p_err);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

static void
test_jxl_oversized(void) {
   /* Codestream declaring 1<<28 x 1<<28 pixels must be rejected with a
    * recoverable GError, never an abort or huge allocation. */
   guint8 *p_data = NULL;
   gsize   u_len  = _build_oversized_jxl(&p_data);
   gchar  *c_tmp  = _write_tmp(p_data, u_len);
   g_free(p_data);
   GFile      *p_file = g_file_new_for_path(c_tmp);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   g_error_free(p_err);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* A load whose cancellable is already cancelled must fail with
 * G_IO_ERROR_CANCELLED before the (expensive) decode runs: the window's
 * one-active-load cancel relies on every backend honouring it. */
static void
test_jxl_cancelled(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar        *c_path   = g_build_filename(c_dir, "tiny.jxl", NULL);
   GFile        *p_file   = g_file_new_for_path(c_path);
   GCancellable *p_cancel = g_cancellable_new();
   g_cancellable_cancel(p_cancel);
   GError     *p_err = NULL;
   GdkTexture *p_tex = loader_load(p_file, p_cancel, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
   g_error_free(p_err);
   g_object_unref(p_cancel);
   g_object_unref(p_file);
   g_free(c_path);
}

/* loader_peek_dimensions() must size a JXL through THIS backend, never
 * through gdk_pixbuf_get_file_info(): on a glycin desktop that call hangs
 * forever on a garbage JXL and spawns a sandboxed loader even for a valid
 * one. Pre-fix the dispatcher asked gdk-pixbuf first and only fell back to
 * the backend, so the info worker hung on garbage even with libjxl built
 * in. Real fixture -> 4x3 (upright; the backend decodes); 8- and 60-byte
 * garbage that clears the length gate -> FALSE within the budget. */
static void
test_jxl_peek_dimensions(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar *c_path = g_build_filename(c_dir, "tiny.jxl", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   int    i_w = 0, i_h = 0;
   g_assert_true(loader_peek_dimensions(p_file, &i_w, &i_h));
   g_assert_cmpint(i_w, ==, 4);
   g_assert_cmpint(i_h, ==, 3);
   g_object_unref(p_file);
   g_free(c_path);

   const gsize u_lens[] = {8, 60};
   for (gsize u = 0; u < G_N_ELEMENTS(u_lens); u++) {
      guint8 garbage[60] = {0xFF, 0x0A};
      gchar *c_tmp       = _write_tmp(garbage, u_lens[u]);
      p_file             = g_file_new_for_path(c_tmp);
      gint64 i_start     = g_get_monotonic_time();
      g_assert_false(loader_peek_dimensions(p_file, &i_w, &i_h));
      gdouble d_secs = (g_get_monotonic_time() - i_start) / 1e6;
      g_assert_cmpfloat(d_secs, <, 5.0);
      g_object_unref(p_file);
      unlink(c_tmp);
      g_free(c_tmp);
   }
}

/* --- animated JXL (task un4) ---------------------------------------------- */

enum {
   ANIM_SIDE   = 16,  /* the frames are ANIM_SIDE x ANIM_SIDE */
   ANIM_GREY_0 = 40,  /* frame 0 is solid this grey ... */
   ANIM_GREY_1 = 200, /* ... and frame 1 this one */
};

/* Queue the two solid grey frames of the animation on p_enc. */
static void
_anim_add_frames(JxlEncoder *p_enc) {
   const guint8   a_grey[] = {ANIM_GREY_0, ANIM_GREY_1};
   JxlPixelFormat st_fmt   = {3, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
   guint8         a_px[ANIM_SIDE * ANIM_SIDE * 3];
   for (guint u = 0; u < G_N_ELEMENTS(a_grey); u++) {
      JxlFrameHeader st_head;
      JxlEncoderInitFrameHeader(&st_head);
      st_head.duration = 5;

      JxlEncoderFrameSettings *p_fs =
         JxlEncoderFrameSettingsCreate(p_enc, NULL);
      g_assert_cmpint(JxlEncoderSetFrameHeader(p_fs, &st_head), ==,
                      JXL_ENC_SUCCESS);
      memset(a_px, a_grey[u], sizeof(a_px));
      g_assert_cmpint(
         JxlEncoderAddImageFrame(p_fs, &st_fmt, a_px, sizeof(a_px)), ==,
         JXL_ENC_SUCCESS);
   }
   JxlEncoderCloseInput(p_enc);
}

/* Encode a two-frame animated JXL (ANIM_SIDE square, frame 0 solid
 * ANIM_GREY_0, frame 1 solid ANIM_GREY_1) with libjxl's own encoder, which
 * the library the backend links always carries. (transfer full) */
static GByteArray *
_build_animated_jxl(void) {
   JxlEncoder *p_enc = JxlEncoderCreate(NULL);
   g_assert_nonnull(p_enc);
   JxlBasicInfo st_info;
   JxlEncoderInitBasicInfo(&st_info);
   st_info.xsize                     = ANIM_SIDE;
   st_info.ysize                     = ANIM_SIDE;
   st_info.have_animation            = JXL_TRUE;
   st_info.animation.tps_numerator   = 10;
   st_info.animation.tps_denominator = 1;
   st_info.uses_original_profile     = JXL_FALSE;
   g_assert_cmpint(JxlEncoderSetBasicInfo(p_enc, &st_info), ==,
                   JXL_ENC_SUCCESS);
   JxlColorEncoding st_color;
   JxlColorEncodingSetToSRGB(&st_color, JXL_FALSE);
   g_assert_cmpint(JxlEncoderSetColorEncoding(p_enc, &st_color), ==,
                   JXL_ENC_SUCCESS);
   _anim_add_frames(p_enc);

   GByteArray      *p_out = g_byte_array_new();
   JxlEncoderStatus e_st  = JXL_ENC_NEED_MORE_OUTPUT;
   while (e_st == JXL_ENC_NEED_MORE_OUTPUT) {
      guint8  a_buf[4096];
      guint8 *p_next  = a_buf;
      size_t  u_avail = sizeof(a_buf);
      e_st            = JxlEncoderProcessOutput(p_enc, &p_next, &u_avail);
      g_byte_array_append(p_out, a_buf, (guint)(sizeof(a_buf) - u_avail));
   }
   g_assert_cmpint(e_st, ==, JXL_ENC_SUCCESS);
   JxlEncoderDestroy(p_enc);
   return (p_out);
}

/* An animated JXL is shown as its first frame, like every format ggaze does
 * not play. Pre-fix the backend kept driving the decoder after frame 0,
 * libjxl asked for an output buffer for frame 1 and the load failed with
 * "jxl: unexpected decoder status 5": no picture, and no dimensions for the
 * info card either. The pixels must be frame 0's, not the last frame's. */
static void
test_jxl_animated_first_frame(void) {
   GByteArray *p_jxl = _build_animated_jxl();
   gchar      *c_tmp = _write_tmp(p_jxl->data, p_jxl->len);
   g_byte_array_unref(p_jxl);
   GFile      *p_file = g_file_new_for_path(c_tmp);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, ANIM_SIDE);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, ANIM_SIDE);
   guchar a_px[ANIM_SIDE * ANIM_SIDE * 4];
   gdk_texture_download(p_tex, a_px, ANIM_SIDE * 4);
   const gsize u_mid = (ANIM_SIDE / 2 * ANIM_SIDE + ANIM_SIDE / 2) * 4;
   for (guint u = 0; u < 3; u++) { /* lossy: near frame 0's grey */
      g_assert_cmpint(a_px[u_mid + u], >, ANIM_GREY_0 - 20);
      g_assert_cmpint(a_px[u_mid + u], <, ANIM_GREY_0 + 20);
   }
   int i_w = 0, i_h = 0;
   g_assert_true(loader_peek_dimensions(p_file, &i_w, &i_h));
   g_assert_cmpint(i_w, ==, ANIM_SIDE);
   g_assert_cmpint(i_h, ==, ANIM_SIDE);
   g_object_unref(p_tex);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/loader/jxl/dims", test_jxl_dims);
   g_test_add_func("/loader/jxl/corrupt", test_jxl_corrupt);
   g_test_add_func("/loader/jxl/oversized", test_jxl_oversized);
   g_test_add_func("/loader/jxl/cancelled", test_jxl_cancelled);
   g_test_add_func("/loader/jxl/peek_dimensions", test_jxl_peek_dimensions);
   g_test_add_func("/loader/jxl/animated_first_frame",
                   test_jxl_animated_first_frame);
   return (g_test_run());
}