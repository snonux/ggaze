/*:*
 * ggaze — AVIF loader backend (libavif)
 *
 * Decodes AVIF via libavif. Compiled only when meson feature `avif` is enabled.
 * If libavif is absent, the heif backend (libheif) also handles AVIF (its
 * can_load accepts GGAZE_FMT_AVIF). This backend is preferred when present.
 *
 * Crop and orientation: libavif returns the coded pixels and leaves the
 * container's clap (clean aperture, a crop), irot (rotation) and imir
 * (mirror) properties to its caller, so they are applied here, in that
 * order, to the RGBA copy the texture is built from -- libheif applies
 * them itself, and a file must not turn or grow an edge depending on which
 * backend claims it. A clap libavif finds invalid is ignored (the whole
 * coded picture is shown) rather than made a decode error. pasp (pixel
 * aspect ratio) is not applied.
 *
 * Safety: the width/height the container declares are bounds-checked with
 * detect_dims_within_bounds() right after the parse, before anything is
 * decoded, and libavif is given the same cap for the decode itself --
 * its own default limits admit ~268 M pixels, i.e. a full AV1 decode plus a
 * ~1 GB copy, which is exactly the "bad file must not abort the process"
 * class the other backends guard against. The decoded image is checked
 * once more before the RGBA conversion allocates anything.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <avif/avif.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <string.h>

#include "../detect.h"
#include "../loader.h"

static gboolean
_avif_can_load(const guint8 *p_head, gsize u_len) {
   return (detect_format(p_head, u_len) == GGAZE_FMT_AVIF);
}

static void
_avif_set_error(GError **p_err, avifResult e_r) {
   g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED, "avif: %s",
               avifResultToString(e_r));
}

/* The size cap on what the container DECLARES (p_dec->image after
 * avifDecoderParse(): header data only, nothing decoded), plus the same cap
 * handed to libavif for the decode that follows. FALSE with the cap's
 * G_IO_ERROR_NOT_SUPPORTED when the declared picture is over it.
 *
 * The limits are set here, after the parse, on purpose: set before it they
 * make avifDecoderParse() itself fail on an over-cap header with a bare
 * "BMFF parsing failed", and the user would be told the file is broken
 * rather than too large. Set before avifDecoderNextImage() they still
 * bound the AV1 decoder's frame size (a payload bigger than its header
 * says) and libavif's scaling of a payload up to the declared size. */
static gboolean
_avif_cap_declared_size(avifDecoder *p_dec, GError **p_err) {
   if (!detect_dims_within_bounds("avif", p_dec->image->width,
                                  p_dec->image->height, NULL, p_err)) {
      return (FALSE);
   }
   p_dec->imageSizeLimit      = (uint32_t)GGAZE_IMAGE_MAX_PIXELS;
   p_dec->imageDimensionLimit = GGAZE_IMAGE_MAX_SIDE;
   return (TRUE);
}

/* Open c_path, parse the container, refuse it when it declares an over-cap
 * picture, and otherwise decode the first image. Returns the decoder
 * (caller destroys) or NULL with a GError. Pre-fix the cap was applied only
 * to the decoded image, i.e. after libavif had decoded and allocated up to
 * its own 268 M pixels -- once per visible load, prefetch and thumbnail.
 *
 * Of libavif's strict checks (all on by default) the one on the clap box
 * is switched off: with it an aperture libavif finds invalid fails the
 * parse ("BMFF parsing failed") and a picture whose pixels are fine is not
 * shown at all. The box is judged by the same libavif rules where it is
 * used, and an invalid one is ignored there (_avif_shown_rect). */
static avifDecoder *
_avif_decode(const char *c_path, GError **p_err) {
   avifDecoder *p_dec = avifDecoderCreate();
   p_dec->strictFlags &= ~(avifStrictFlags)AVIF_STRICT_CLAP_VALID;
   avifResult e_r = avifDecoderSetIOFile(p_dec, c_path);
   if (e_r == AVIF_RESULT_OK) {
      e_r = avifDecoderParse(p_dec);
   }
   if (e_r == AVIF_RESULT_OK && !_avif_cap_declared_size(p_dec, p_err)) {
      avifDecoderDestroy(p_dec);
      return (NULL);
   }
   if (e_r == AVIF_RESULT_OK) {
      e_r = avifDecoderNextImage(p_dec);
   }
   if (e_r != AVIF_RESULT_OK) {
      _avif_set_error(p_err, e_r);
      avifDecoderDestroy(p_dec);
      return (NULL);
   }
   return (p_dec);
}

/* Convert the decoded YUV image to 8-bit RGBA in a buffer libavif owns
 * (the caller frees it with avifRGBImageFreePixels). FALSE with a GError
 * when the buffer cannot be allocated or the conversion fails. */
static gboolean
_avif_to_rgba(const avifImage *p_img, avifRGBImage *p_rgb, GError **p_err) {
   avifRGBImageSetDefaults(p_rgb, p_img);
   p_rgb->format  = AVIF_RGB_FORMAT_RGBA;
   p_rgb->depth   = 8;
   avifResult e_r = avifRGBImageAllocatePixels(p_rgb);
   if (e_r != AVIF_RESULT_OK) {
      _avif_set_error(p_err, e_r);
      return (FALSE);
   }
   e_r = avifImageYUVToRGB(p_img, p_rgb);
   if (e_r != AVIF_RESULT_OK) {
      _avif_set_error(p_err, e_r);
      avifRGBImageFreePixels(p_rgb);
      return (FALSE);
   }
   return (TRUE);
}

/* The quarter turns anti-clockwise the file's irot asks for (0..3); 0 when
 * the box is absent. A box counts only when its transformFlags bit is set:
 * the struct fields of an absent box are not meaningful. */
static guint
_avif_turns(const avifImage *p_img) {
   if ((p_img->transformFlags & AVIF_TRANSFORM_IROT) == 0) {
      return (0);
   }
   return (p_img->irot.angle & 3u);
}

/* libavif's reading of the file's clap box as a pixel rectangle of the
 * coded picture: FALSE when the box is not one a reader may apply (a zero
 * or negative denominator, a fractional or empty aperture, one that
 * reaches outside the picture -- ISO/IEC 14496-12 12.1.4). The rules are
 * libavif's, not a copy of them.
 *
 * Two spellings, by version: libavif 1.3.0's header has
 * avifCropRectFromCleanApertureBox() and calls the older
 * avifCropRectConvertCleanApertureBox() deprecated; fedora:40's 1.0.4 has
 * the older one only. The older one also refuses an aperture that starts
 * on an odd row or column of a chroma-subsampled picture, which is a
 * statement about cropping the YUV planes; the crop here is taken from
 * the RGBA conversion, i.e. after the upsampling to 4:4:4 that MIAF asks
 * for ahead of the clap, so it is told 4:4:4 and the two accept the same
 * boxes. */
static gboolean
_avif_clap_to_rect(const avifImage *p_img, avifCropRect *p_rect) {
   avifDiagnostics st_diag;
   avifDiagnosticsClearError(&st_diag);
#if AVIF_VERSION >= 1030000
   return (avifCropRectFromCleanApertureBox(p_rect, &p_img->clap, p_img->width,
                                            p_img->height, &st_diag) != 0);
#else
   return (avifCropRectConvertCleanApertureBox(
              p_rect, &p_img->clap, p_img->width, p_img->height,
              AVIF_PIXEL_FORMAT_YUV444, &st_diag) != 0);
#endif
}

/* The part of the coded picture that is shown, in coded pixels: what the
 * file's clap (clean aperture) box selects, or all of it when there is no
 * such box or the box is invalid. Invalid is "no crop" rather than "no
 * picture": the pixels are sound, only the instruction for trimming them
 * is not, and libavif would otherwise refuse the whole file for it (see
 * _avif_decode). The rectangle libavif returns indexes the pixel buffer
 * below, so it is checked against the picture once more here, in 64 bits,
 * instead of being trusted as it comes. */
static void
_avif_shown_rect(const avifImage *p_img, avifCropRect *p_shown) {
   avifCropRect st_crop = {0, 0, 0, 0};
   p_shown->x           = 0;
   p_shown->y           = 0;
   p_shown->width       = p_img->width;
   p_shown->height      = p_img->height;
   if ((p_img->transformFlags & AVIF_TRANSFORM_CLAP) == 0 ||
       !_avif_clap_to_rect(p_img, &st_crop)) {
      return;
   }
   if (st_crop.width >= 1 && st_crop.height >= 1 &&
       (guint64)st_crop.x + st_crop.width <= p_img->width &&
       (guint64)st_crop.y + st_crop.height <= p_img->height) {
      *p_shown = st_crop;
   }
}

/* Which coded pixel is shown at (i_dx, i_dy) of the upright picture. The
 * file's transforms apply in the order clap, then irot, then imir (MIAF,
 * ISO/IEC 23000-22 7.3.6.7), so going back from the display the mirror is
 * undone first -- in the frame the rotation produced, whose sides are
 * swapped by an odd number of turns -- the rotation second, both within
 * the shown rectangle p_shown (_avif_shown_rect), and the crop last: the
 * rectangle's offset in the coded picture is added. The mapping is affine;
 * coordinates outside the picture map to coordinates outside it, which
 * _avif_upright_pixels uses to read off the per-column and per-row steps. */
static void
_avif_source_of(const avifImage *p_img, const avifCropRect *p_shown, int i_dx,
                int i_dy, int *p_sx, int *p_sy) {
   int   i_w     = (int)p_shown->width;
   int   i_h     = (int)p_shown->height;
   guint u_turns = _avif_turns(p_img);
   if (p_img->transformFlags & AVIF_TRANSFORM_IMIR) {
      if (p_img->imir.axis == 0) { /* top and bottom exchanged */
         i_dy = ((u_turns & 1u) ? i_w : i_h) - 1 - i_dy;
      } else { /* left and right exchanged */
         i_dx = ((u_turns & 1u) ? i_h : i_w) - 1 - i_dx;
      }
   }
   switch (u_turns) {
   case 1: /* 90 degrees anti-clockwise: the coded right edge is on top */
      *p_sx = i_w - 1 - i_dy;
      *p_sy = i_dx;
      break;
   case 2:
      *p_sx = i_w - 1 - i_dx;
      *p_sy = i_h - 1 - i_dy;
      break;
   case 3: /* 270 anti-clockwise: the coded left edge is on top */
      *p_sx = i_dy;
      *p_sy = i_h - 1 - i_dx;
      break;
   default:
      *p_sx = i_dx;
      *p_sy = i_dy;
      break;
   }
   *p_sx += (int)p_shown->x;
   *p_sy += (int)p_shown->y;
}

/* Copy the shown part of p_rgb's pixels (p_shown, the clap's rectangle or
 * the whole picture), in display orientation, into a new tightly packed
 * RGBA buffer the caller owns (g_free): *p_w x *p_h pixels, *p_w * 4 bytes
 * a row. libavif decodes the coded picture and leaves clap/irot/imir to
 * the caller ("images won't be pre-cropped or mirrored upon decode"),
 * whereas libheif applies them itself -- so without this a rotated AVIF
 * came up sideways here, and one with a clean aperture with the rows and
 * columns its encoder meant to hide (task ap4), while a build where the
 * heif backend claims the file showed it as intended. The walk steps
 * through the source by a fixed byte offset per destination column and
 * per row, read off _avif_source_of at three points; a row that runs
 * forwards through a source row (no turn or mirror, or only a top<->bottom
 * mirror) is copied whole. */
static guint8 *
_avif_upright_pixels(const avifImage *p_img, const avifCropRect *p_shown,
                     const avifRGBImage *p_rgb, int *p_w, int *p_h) {
   gboolean b_swap = (_avif_turns(p_img) & 1u) != 0;
   int      i_w    = (int)(b_swap ? p_shown->height : p_shown->width);
   int      i_h    = (int)(b_swap ? p_shown->width : p_shown->height);
   gssize   i_line = (gssize)p_rgb->rowBytes;
   int      i_ox, i_oy, i_cx, i_cy, i_rx, i_ry;
   _avif_source_of(p_img, p_shown, 0, 0, &i_ox, &i_oy);
   _avif_source_of(p_img, p_shown, 1, 0, &i_cx, &i_cy);
   _avif_source_of(p_img, p_shown, 0, 1, &i_rx, &i_ry);
   gssize i_origin = i_oy * i_line + i_ox * 4;
   gssize i_col    = (i_cy - i_oy) * i_line + (i_cx - i_ox) * 4;
   gssize i_row    = (i_ry - i_oy) * i_line + (i_rx - i_ox) * 4;

   guint8 *p_out = g_malloc((gsize)i_w * (gsize)i_h * 4u);
   guint8 *p_dst = p_out;
   for (int y = 0; y < i_h; y++) {
      gssize i_src = i_origin + y * i_row;
      if (i_col == 4) {
         memcpy(p_dst, p_rgb->pixels + i_src, (gsize)i_w * 4u);
         p_dst += (gsize)i_w * 4u;
         continue;
      }
      for (int x = 0; x < i_w; x++, p_dst += 4, i_src += i_col) {
         memcpy(p_dst, p_rgb->pixels + i_src, 4);
      }
   }
   *p_w = i_w;
   *p_h = i_h;
   return (p_out);
}

/* Convert the decoded image to RGBA and build a texture from an upright
 * copy of the shown pixels (clap, then irot/imir applied, see
 * _avif_shown_rect and _avif_upright_pixels). The whole coded picture is
 * converted and the cap is on its size, as before: the clap only makes
 * the copy smaller. The texture owns that copy: libavif's pixel buffer is
 * freed here, and a non-owning g_bytes_new_static would leave the texture
 * backed by freed memory (use-after-free). */
static GdkTexture *
_avif_to_texture(avifDecoder *p_dec, GError **p_err) {
   /* p_dec->image is already an avifImage *, so pass it (not &p_dec->image)
    * to the RGB conversion APIs. */
   const avifImage *p_img = p_dec->image;
   if (!detect_dims_within_bounds("avif", p_img->width, p_img->height, NULL,
                                  p_err)) {
      return (NULL);
   }
   avifRGBImage st_rgb;
   if (!_avif_to_rgba(p_img, &st_rgb, p_err)) {
      return (NULL);
   }
   avifCropRect st_shown;
   _avif_shown_rect(p_img, &st_shown);
   int     i_w   = 0;
   int     i_h   = 0;
   guint8 *p_own = _avif_upright_pixels(p_img, &st_shown, &st_rgb, &i_w, &i_h);
   avifRGBImageFreePixels(&st_rgb);

   gsize   u_stride = (gsize)i_w * 4u;
   GBytes *p_bytes  = g_bytes_new_take(p_own, u_stride * (gsize)i_h);

   GdkTexture *p_tex =
      gdk_memory_texture_new(i_w, i_h, GDK_MEMORY_R8G8B8A8, p_bytes, u_stride);
   g_bytes_unref(p_bytes);
   return (p_tex);
}

static GdkTexture *
_avif_load(GFile *p_file, GCancellable *p_cancel, GError **p_err) {
   char *c_path = g_file_get_path(p_file);
   if (c_path == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED, "avif: non-local file");
      return (NULL);
   }
   /* Honour a cancel before the expensive decode (superseded load). */
   if (g_cancellable_set_error_if_cancelled(p_cancel, p_err)) {
      g_free(c_path);
      return (NULL);
   }
   avifDecoder *p_dec = _avif_decode(c_path, p_err);
   g_free(c_path);
   if (p_dec == NULL) {
      return (NULL);
   }
   GdkTexture *p_tex = _avif_to_texture(p_dec, p_err);
   avifDecoderDestroy(p_dec);
   return (p_tex);
}

const GgazeLoaderBackend avif_backend = {
   .can_load = _avif_can_load,
   .load     = _avif_load,
};
