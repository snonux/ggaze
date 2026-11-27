/*:*
 * ggaze — AVIF loader backend unit test (libavif lane)
 *
 * Loads a committed AVIF fixture via loader_load() and asserts the resulting
 * GdkTexture dimensions. Critically, the texture must OWN its pixel memory:
 * the AVIF backend used to wrap libavif's pixel buffer with a non-owning
 * g_bytes_new_static and then freed that buffer, leaving GdkMemoryTexture
 * backed by freed memory (use-after-free). This test drops the texture after
 * touching it so ASan catches any UAF. Only compiled/linked when the meson
 * feature `avif` is enabled (avif_dep.found()). No display needed.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "loader/loader.h"

#include <avif/avif.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <string.h>
#include <unistd.h>

static GdkTexture *
load_fixture(const gchar *c_name) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar      *c_path = g_build_filename(c_dir, c_name, NULL);
   GFile      *p_file = g_file_new_for_path(c_path);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_object_unref(p_file);
   g_free(c_path);
   return (p_tex);
}

static void
test_avif_dims(void) {
   /* tiny.avif is a 4x3 AVIF. */
   GdkTexture *p_tex = load_fixture("tiny.avif");
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 4);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 3);
   /* Touch a few bytes through a downloaded snapshot so the pixel memory is
    * actually read; if the texture backed freed memory, ASan flags it here. */
   GdkTextureDownloader *p_dl     = gdk_texture_downloader_new(p_tex);
   gsize                 u_stride = 0;
   GBytes *p_bytes = gdk_texture_downloader_download_bytes(p_dl, &u_stride);
   g_assert_nonnull(p_bytes);
   g_assert_cmpuint(u_stride, >=, (guint)4 * 4u);
   g_assert_cmpuint(g_bytes_get_size(p_bytes), >=, (guint)4 * 4u * 3u);
   g_bytes_unref(p_bytes);
   gdk_texture_downloader_free(p_dl);
   g_object_unref(p_tex);
}

static void
test_avif_corrupt(void) {
   /* Truncated AVIF: ftyp box only, no image data -> decode error. */
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar *c_path = g_build_filename(c_dir, "tiny.avif", NULL);
   gchar *c_buf  = NULL;
   gsize  u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, &c_buf, &u_len, NULL));
   g_free(c_path);
   /* Keep only the first 20 bytes (ftyp + part of meta) -> parse/decode fail.
    */
   gsize u_cut = (u_len < 20) ? u_len : 20;

   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-avif-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, c_buf, u_cut), ==, (glong)u_cut);
   close(i_fd);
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

/* A load whose cancellable is already cancelled must fail with
 * G_IO_ERROR_CANCELLED before the (expensive) decode runs: the window's
 * one-active-load cancel relies on every backend honouring it. */
static void
test_avif_cancelled(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar        *c_path   = g_build_filename(c_dir, "tiny.avif", NULL);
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

/* --- the size cap comes before the decode (task wn4) ---------------------- */

/* How many bytes write_avif_declaring() cuts off the end of tiny.avif: part
 * of its 26-byte AV1 payload, which is the last thing in the file. */
#define AVIF_PAYLOAD_CUT 8

/* A temp copy of tiny.avif whose ispe box declares u_w x u_h instead of
 * 4x3 and whose AV1 payload is cut short (caller unlinks and frees the
 * path). The container still parses -- the payload starts inside the file
 * -- but the picture cannot be decoded, so a backend that gets as far as
 * avifDecoderNextImage() fails there with libavif's "Truncated data": that
 * is how the tests below tell "refused on the header" from "went on to
 * decode". (An intact payload would not do: libavif 1.3 scales a 4x3
 * picture up to whatever the ispe declares, and the load of a 144 M pixel
 * claim ends in the cap's error either way -- after allocating it.) */
static gchar *
write_avif_declaring(guint32 u_w, guint32 u_h) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar  *c_path = g_build_filename(c_dir, "tiny.avif", NULL);
   guint8 *p_buf  = NULL;
   gsize   u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   g_free(c_path);
   /* ispe: size(4) "ispe" version+flags(4) width(4) height(4), big-endian.
    * (A byte search: the file is full of NULs, which end a string one.) */
   guint8 *p_ispe = NULL;
   for (gsize u = 0; u + 16 <= u_len && p_ispe == NULL; u++) {
      if (memcmp(p_buf + u, "ispe", 4) == 0) {
         p_ispe = p_buf + u;
      }
   }
   g_assert_nonnull(p_ispe);
   guint32 u_be_w = GUINT32_TO_BE(u_w);
   guint32 u_be_h = GUINT32_TO_BE(u_h);
   memcpy(p_ispe + 8, &u_be_w, 4);
   memcpy(p_ispe + 12, &u_be_h, 4);

   gchar  *c_tmp = NULL;
   GError *p_err = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-avif-XXXXXX", &c_tmp, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpuint(u_len, >, AVIF_PAYLOAD_CUT);
   u_len -= AVIF_PAYLOAD_CUT;
   g_assert_cmpint((glong)write(i_fd, p_buf, u_len), ==, (glong)u_len);
   close(i_fd);
   g_free(p_buf);
   return (c_tmp);
}

/* Load a tiny.avif copy declaring u_w x u_h; the load must fail, and the
 * error is returned (caller frees). */
static GError *
load_avif_declaring(guint32 u_w, guint32 u_h) {
   gchar      *c_tmp  = write_avif_declaring(u_w, u_h);
   GFile      *p_file = g_file_new_for_path(c_tmp);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
   return (p_err);
}

/* A header declaring more than ggaze's 100 M pixel cap -- 12000x12000 is
 * 144 M, inside libavif's own 268 M default -- must be refused on the
 * header, with the cap's error. Pre-fix the cap was checked only after
 * avifDecoderNextImage(), i.e. after the AV1 decode had allocated the whole
 * picture; here that showed as the decoder's error (the payload is cut
 * short) instead of the cap's. */
static void
test_avif_oversized_header(void) {
   GError *p_err = load_avif_declaring(12000, 12000);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_assert_nonnull(strstr(p_err->message, "too large"));
   g_error_free(p_err);
}

/* The cap is not over-eager: 10000x10000 is exactly 100 M pixels, which is
 * allowed, so the same crafted file reaches the decoder and fails there
 * (the payload is cut short) -- with a decode error, not the cap's. */
static void
test_avif_at_cap_reaches_decoder(void) {
   GError *p_err = load_avif_declaring(10000, 10000);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED);
   g_error_free(p_err);
}

/* --- irot / imir (task tn4) ------------------------------------------------
 *
 * libavif hands the caller the coded pixels and leaves the container's
 * transformative properties to it. The cases below encode a 64x32 picture
 * with ONE bright 16x16 corner (top-left as coded) under an irot and/or
 * imir, load it through the backend and ask which corner of the texture is
 * bright: the marker's position pins the direction of the rotation, the
 * axis of the mirror and the order of the two, which the size alone cannot
 * (a 90 and a 270 degree turn give the same 32x64). The expected corners
 * are what libheif 1.23, which applies the properties itself, shows for the
 * same files -- the two backends must agree, since either may claim an
 * AVIF. */

enum {
   MARK_W     = 64,
   MARK_H     = 32,
   MARK_BLOCK = 16
};

/* Which corner of a picture the bright block is in. */
typedef enum {
   CORNER_TOP_LEFT,
   CORNER_TOP_RIGHT,
   CORNER_BOTTOM_LEFT,
   CORNER_BOTTOM_RIGHT,
   CORNER_NONE /* no corner, or more than one: not a marked picture */
} Corner;

typedef struct {
   const gchar *c_name;
   guint32      u_flags;  /* avifTransformFlags to encode */
   guint8       u_angle;  /* irot.angle: x 90 degrees anti-clockwise */
   guint8       u_axis;   /* imir.axis: 0 top<->bottom, 1 left<->right */
   gint         i_w;      /* expected texture width */
   gint         i_h;      /* expected texture height */
   Corner       e_corner; /* expected corner of the marker */
} TransformCase;

static const TransformCase g_a_transform_cases[] = {
   /* The control: no transform, the marker stays where it was coded. */
   {"none", AVIF_TRANSFORM_NONE, 0, 0, 64, 32, CORNER_TOP_LEFT},
   {"irot_90", AVIF_TRANSFORM_IROT, 1, 0, 32, 64, CORNER_BOTTOM_LEFT},
   {"irot_180", AVIF_TRANSFORM_IROT, 2, 0, 64, 32, CORNER_BOTTOM_RIGHT},
   {"irot_270", AVIF_TRANSFORM_IROT, 3, 0, 32, 64, CORNER_TOP_RIGHT},
   {"imir_axis0", AVIF_TRANSFORM_IMIR, 0, 0, 64, 32, CORNER_BOTTOM_LEFT},
   {"imir_axis1", AVIF_TRANSFORM_IMIR, 0, 1, 64, 32, CORNER_TOP_RIGHT},
   /* Rotation first, then the mirror (MIAF 7.3.6.7): 90 degrees puts the
    * marker bottom-left, the left<->right mirror then bottom-right. The
    * other order would end top-left. */
   {"irot_90_then_imir_axis1", AVIF_TRANSFORM_IROT | AVIF_TRANSFORM_IMIR, 1, 1,
    32, 64, CORNER_BOTTOM_RIGHT},
   /* The same for the top<->bottom mirror, whose "bottom" is the rotated
    * picture's (64 rows down, not 32): top-left; the other order would end
    * bottom-right. */
   {"irot_90_then_imir_axis0", AVIF_TRANSFORM_IROT | AVIF_TRANSFORM_IMIR, 1, 0,
    32, 64, CORNER_TOP_LEFT},
};

/* A MARK_W x MARK_H 4:4:4 picture: dark grey, the top-left MARK_BLOCK
 * square bright. (transfer full) */
static avifImage *
marked_image_new(void) {
   avifImage *p_img =
      avifImageCreate(MARK_W, MARK_H, 8, AVIF_PIXEL_FORMAT_YUV444);
   g_assert_nonnull(p_img);
   g_assert_cmpint(avifImageAllocatePlanes(p_img, AVIF_PLANES_YUV), ==,
                   AVIF_RESULT_OK);
   for (guint y = 0; y < MARK_H; y++) {
      guint8 *p_y = p_img->yuvPlanes[AVIF_CHAN_Y] +
                    (gsize)y * p_img->yuvRowBytes[AVIF_CHAN_Y];
      memset(p_y, 30, MARK_W);
      if (y < MARK_BLOCK) {
         memset(p_y, 230, MARK_BLOCK);
      }
      memset(p_img->yuvPlanes[AVIF_CHAN_U] +
                (gsize)y * p_img->yuvRowBytes[AVIF_CHAN_U],
             128, MARK_W);
      memset(p_img->yuvPlanes[AVIF_CHAN_V] +
                (gsize)y * p_img->yuvRowBytes[AVIF_CHAN_V],
             128, MARK_W);
   }
   return (p_img);
}

/* Encode p_img, with whatever transformative properties it carries, into a
 * new temp file. Returns its path (caller unlinks and frees), or NULL when
 * this libavif was built without an AV1 encoder. */
static gchar *
encode_to_temp(const avifImage *p_img) {
   avifEncoder *p_enc  = avifEncoderCreate();
   avifRWData   st_out = AVIF_DATA_EMPTY;
   gchar       *c_path = NULL;
   p_enc->speed        = AVIF_SPEED_FASTEST;

   avifResult e_r = avifEncoderWrite(p_enc, p_img, &st_out);
   if (e_r != AVIF_RESULT_NO_CODEC_AVAILABLE) {
      g_assert_cmpstr(avifResultToString(e_r), ==, "OK");
      GError *p_err = NULL;
      gint    i_fd = g_file_open_tmp("ggaze-avif-XXXXXX.avif", &c_path, &p_err);
      g_assert_no_error(p_err);
      close(i_fd);
      g_file_set_contents(c_path, (const gchar *)st_out.data,
                          (gssize)st_out.size, &p_err);
      g_assert_no_error(p_err);
   }
   avifRWDataFree(&st_out);
   avifEncoderDestroy(p_enc);
   return (c_path);
}

/* Encode the marked picture with p_case's transform into a new temp file
 * (encode_to_temp(): NULL without an encoder). */
static gchar *
write_marked_avif(const TransformCase *p_case) {
   avifImage *p_img      = marked_image_new();
   p_img->transformFlags = p_case->u_flags;
   p_img->irot.angle     = p_case->u_angle;
   p_img->imir.axis      = p_case->u_axis;
   gchar *c_path         = encode_to_temp(p_img);
   avifImageDestroy(p_img);
   return (c_path);
}

/* The corner of p_tex whose MARK_BLOCK square is bright, sampled at the
 * square's centre; CORNER_NONE unless exactly one is. */
static Corner
marked_corner(GdkTexture *p_tex) {
   gint    i_w  = gdk_texture_get_width(p_tex);
   gint    i_h  = gdk_texture_get_height(p_tex);
   guchar *p_px = g_malloc0((gsize)i_w * (gsize)i_h * 4u);
   gdk_texture_download(p_tex, p_px, (gsize)i_w * 4u);
   const gint a_x[]   = {MARK_BLOCK / 2, i_w - MARK_BLOCK / 2};
   const gint a_y[]   = {MARK_BLOCK / 2, i_h - MARK_BLOCK / 2};
   Corner     e_found = CORNER_NONE;
   guint      u_found = 0;
   for (guint i = 0; i < 4; i++) {
      gsize u_off = ((gsize)a_y[i / 2] * (gsize)i_w + (gsize)a_x[i % 2]) * 4u;
      if (p_px[u_off] > 128) {
         e_found = (Corner)i;
         u_found++;
      }
   }
   g_free(p_px);
   return (u_found == 1 ? e_found : CORNER_NONE);
}

static void
test_avif_transform(gconstpointer p_data) {
   const TransformCase *p_case = p_data;
   gchar               *c_path = write_marked_avif(p_case);
   if (c_path == NULL) {
      g_test_skip("this libavif has no AV1 encoder");
      return;
   }
   GFile      *p_file = g_file_new_for_path(c_path);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, p_case->i_w);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, p_case->i_h);
   g_assert_cmpint(marked_corner(p_tex), ==, p_case->e_corner);
   g_object_unref(p_tex);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);
}

/* --- clap (task ap4) -------------------------------------------------------
 *
 * The third transformative property: a clean aperture, i.e. the part of the
 * coded picture that is to be shown. libavif leaves it to the caller like
 * irot and imir, and the backend used to ignore it -- the whole coded
 * picture came up, where libheif (which crops) showed the aperture. The
 * cases encode the marked 64x32 picture with a clap of CLAP_W x CLAP_H at
 * (CLAP_X, CLAP_Y) and ask for the texture's size and for the exact box
 * its bright pixels fill. The aperture is off-centre on both axes and cuts
 * the 16x16 marker down to 12x8 -- columns 4..15 and rows 8..15 of the
 * coded picture, the aperture's top-left corner -- so an offset on the
 * wrong axis, a centred crop or a crop from the origin each give another
 * box. With an irot / imir on top the box also pins the order: the crop
 * first, in the coded picture's frame, then the turn, then the mirror
 * (MIAF, ISO/IEC 23000-22 7.3.6.7). */

enum {
   CLAP_X = 4,
   CLAP_Y = 8,
   CLAP_W = 40,
   CLAP_H = 16
};

/* A rectangle of texture pixels. */
typedef struct {
   gint i_x, i_y, i_w, i_h;
} Box;

typedef struct {
   const gchar *c_name;
   guint32      u_flags;   /* irot / imir on top of the clap */
   guint8       u_angle;   /* irot.angle */
   guint8       u_axis;    /* imir.axis */
   guint32      u_width_n; /* 0, or a cleanApertureWidthN to patch in */
   gint         i_w;       /* expected texture width */
   gint         i_h;       /* expected texture height */
   Box          st_bright; /* expected box of the bright pixels */
} ClapCase;

/* An irot and an imir together (one name, so every row of the table below
 * stays on one line, which is the only layout clang-format 18 and 22 agree
 * on for a row with a nested initializer). */
#define CLAP_ROT_MIR (AVIF_TRANSFORM_IROT | AVIF_TRANSFORM_IMIR)

static const ClapCase g_a_clap_cases[] = {
   {"alone", AVIF_TRANSFORM_NONE, 0, 0, 0, 40, 16, {0, 0, 12, 8}},
   /* 90 degrees anti-clockwise: the aperture's top-left corner goes to
    * the bottom-left, its 12 columns become the last 12 rows. */
   {"then_irot_90", AVIF_TRANSFORM_IROT, 1, 0, 0, 16, 40, {0, 28, 8, 12}},
   {"then_imir_axis1", AVIF_TRANSFORM_IMIR, 0, 1, 0, 40, 16, {28, 0, 12, 8}},
   /* All three: the turned aperture, its left and right exchanged. */
   {"then_irot_90_imir_axis1", CLAP_ROT_MIR, 1, 1, 0, 16, 40, {8, 28, 8, 12}},
   /* An aperture wider than the picture (1000 columns of 64) is no
    * aperture: the whole coded picture is shown, marker and all, and the
    * file is not refused for it. */
   {"invalid_box", AVIF_TRANSFORM_NONE, 0, 0, 1000, 64, 32, {0, 0, 16, 16}},
};

/* Overwrite cleanApertureWidthN in the clap box of the file at c_path
 * (8 unsigned 32-bit big-endian fields behind the box type, the width's
 * numerator first). The encoder refuses to write an aperture it finds
 * invalid, so the invalid one is made from a valid one; the field is
 * checked to hold what the encoder was given before it is replaced, so a
 * "clap" that is not the box cannot be patched by mistake. */
static void
patch_clap_width_n(const gchar *c_path, guint32 u_width_n) {
   guint8 *p_buf = NULL;
   gsize   u_len = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   guint8 *p_clap = NULL;
   for (gsize u = 0; u + 12 <= u_len && p_clap == NULL; u++) {
      if (memcmp(p_buf + u, "clap", 4) == 0) {
         p_clap = p_buf + u;
      }
   }
   g_assert_nonnull(p_clap);
   guint32 u_be = 0;
   memcpy(&u_be, p_clap + 4, 4);
   g_assert_cmpuint(GUINT32_FROM_BE(u_be), ==, CLAP_W);
   u_be = GUINT32_TO_BE(u_width_n);
   memcpy(p_clap + 4, &u_be, 4);
   g_assert_true(
      g_file_set_contents(c_path, (const gchar *)p_buf, (gssize)u_len, NULL));
   g_free(p_buf);
}

/* Encode the marked picture with the clap above and p_case's irot / imir
 * into a new temp file (encode_to_temp(): NULL without an encoder). */
static gchar *
write_clap_avif(const ClapCase *p_case) {
   avifImage      *p_img   = marked_image_new();
   avifCropRect    st_crop = {CLAP_X, CLAP_Y, CLAP_W, CLAP_H};
   avifDiagnostics st_diag;
   avifDiagnosticsClearError(&st_diag);
   g_assert_true(avifCleanApertureBoxConvertCropRect(
      &p_img->clap, &st_crop, MARK_W, MARK_H, AVIF_PIXEL_FORMAT_YUV444,
      &st_diag));
   p_img->transformFlags = AVIF_TRANSFORM_CLAP | p_case->u_flags;
   p_img->irot.angle     = p_case->u_angle;
   p_img->imir.axis      = p_case->u_axis;
   gchar *c_path         = encode_to_temp(p_img);
   avifImageDestroy(p_img);
   if (c_path != NULL && p_case->u_width_n != 0) {
      patch_clap_width_n(c_path, p_case->u_width_n);
   }
   return (c_path);
}

/* The smallest box holding every bright pixel of p_tex (all zero when no
 * pixel is bright). The marker is a filled rectangle under every transform
 * here, so its box is the marker. */
static Box
bright_box(GdkTexture *p_tex) {
   gint    i_w  = gdk_texture_get_width(p_tex);
   gint    i_h  = gdk_texture_get_height(p_tex);
   guchar *p_px = g_malloc0((gsize)i_w * (gsize)i_h * 4u);
   gdk_texture_download(p_tex, p_px, (gsize)i_w * 4u);
   gint i_x0 = i_w, i_y0 = i_h, i_x1 = -1, i_y1 = -1;
   for (gint y = 0; y < i_h; y++) {
      for (gint x = 0; x < i_w; x++) {
         if (p_px[((gsize)y * (gsize)i_w + (gsize)x) * 4u] > 128) {
            i_x0 = MIN(i_x0, x);
            i_y0 = MIN(i_y0, y);
            i_x1 = MAX(i_x1, x);
            i_y1 = MAX(i_y1, y);
         }
      }
   }
   g_free(p_px);
   Box st_box = {0, 0, 0, 0};
   if (i_x1 >= 0) {
      st_box = (Box){i_x0, i_y0, i_x1 - i_x0 + 1, i_y1 - i_y0 + 1};
   }
   return (st_box);
}

static void
test_avif_clap(gconstpointer p_data) {
   const ClapCase *p_case = p_data;
   gchar          *c_path = write_clap_avif(p_case);
   if (c_path == NULL) {
      g_test_skip("this libavif has no AV1 encoder");
      return;
   }
   GFile      *p_file = g_file_new_for_path(c_path);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, p_case->i_w);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, p_case->i_h);
   Box st_box = bright_box(p_tex);
   g_test_message("%s: bright box %dx%d at (%d, %d)", p_case->c_name,
                  st_box.i_w, st_box.i_h, st_box.i_x, st_box.i_y);
   g_assert_cmpint(st_box.i_x, ==, p_case->st_bright.i_x);
   g_assert_cmpint(st_box.i_y, ==, p_case->st_bright.i_y);
   g_assert_cmpint(st_box.i_w, ==, p_case->st_bright.i_w);
   g_assert_cmpint(st_box.i_h, ==, p_case->st_bright.i_h);
   g_object_unref(p_tex);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/loader/avif/dims", test_avif_dims);
   g_test_add_func("/loader/avif/corrupt", test_avif_corrupt);
   g_test_add_func("/loader/avif/cancelled", test_avif_cancelled);
   g_test_add_func("/loader/avif/oversized_header", test_avif_oversized_header);
   g_test_add_func("/loader/avif/at_cap_reaches_decoder",
                   test_avif_at_cap_reaches_decoder);
   for (guint i = 0; i < G_N_ELEMENTS(g_a_transform_cases); i++) {
      gchar *c_test = g_strdup_printf("/loader/avif/transform/%s",
                                      g_a_transform_cases[i].c_name);
      g_test_add_data_func(c_test, &g_a_transform_cases[i],
                           test_avif_transform);
      g_free(c_test);
   }
   for (guint i = 0; i < G_N_ELEMENTS(g_a_clap_cases); i++) {
      gchar *c_test =
         g_strdup_printf("/loader/avif/clap/%s", g_a_clap_cases[i].c_name);
      g_test_add_data_func(c_test, &g_a_clap_cases[i], test_avif_clap);
      g_free(c_test);
   }
   return (g_test_run());
}