/*:*
 * ggaze — AVIF loader backend (libavif)
 *
 * Decodes AVIF via libavif. Compiled only when meson feature `avif` is enabled.
 * If libavif is absent, the heif backend (libheif) also handles AVIF (its
 * can_load accepts GGAZE_FMT_AVIF). This backend is preferred when present.
 *
 * Orientation: libavif returns the coded pixels and leaves the container's
 * irot (rotation) and imir (mirror) properties to its caller, so they are
 * applied here to the RGBA copy the texture is built from -- libheif applies
 * them itself, and a file must not turn depending on which backend claims
 * it. clap (clean aperture, a crop) and pasp are not applied.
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
 * its own 268 M pixels -- once per visible load, prefetch and thumbnail. */
static avifDecoder *
_avif_decode(const char *c_path, GError **p_err) {
   avifDecoder *p_dec = avifDecoderCreate();
   avifResult   e_r   = avifDecoderSetIOFile(p_dec, c_path);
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

/* Which coded pixel is shown at (i_dx, i_dy) of the upright picture. The
 * file's transforms apply in the order irot, then imir (MIAF, ISO/IEC
 * 23000-22 7.3.6.7), so going back from the display the mirror is undone
 * first -- in the frame the rotation produced, whose sides are swapped by
 * an odd number of turns -- and the rotation second. The mapping is affine;
 * coordinates outside the picture map to coordinates outside it, which
 * _avif_upright_pixels uses to read off the per-column and per-row steps. */
static void
_avif_source_of(const avifImage *p_img, int i_dx, int i_dy, int *p_sx,
                int *p_sy) {
   int   i_w     = (int)p_img->width;
   int   i_h     = (int)p_img->height;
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
}

/* Copy p_rgb's pixels, in display orientation, into a new tightly packed
 * RGBA buffer the caller owns (g_free): *p_w x *p_h pixels, *p_w * 4 bytes
 * a row. libavif decodes the coded picture and leaves irot/imir to the
 * caller ("images won't be pre-cropped or mirrored upon decode"), whereas
 * libheif applies them itself -- so without this a rotated AVIF came up
 * sideways here and upright in a build where the heif backend claims the
 * file. The walk steps through the source by a fixed byte offset per
 * destination column and per row, read off _avif_source_of at three
 * points; a row that runs forwards through a source row (no transform, or
 * only a top<->bottom mirror) is copied whole. */
static guint8 *
_avif_upright_pixels(const avifImage *p_img, const avifRGBImage *p_rgb,
                     int *p_w, int *p_h) {
   gboolean b_swap = (_avif_turns(p_img) & 1u) != 0;
   int      i_w    = (int)(b_swap ? p_rgb->height : p_rgb->width);
   int      i_h    = (int)(b_swap ? p_rgb->width : p_rgb->height);
   gssize   i_line = (gssize)p_rgb->rowBytes;
   int      i_ox, i_oy, i_cx, i_cy, i_rx, i_ry;
   _avif_source_of(p_img, 0, 0, &i_ox, &i_oy);
   _avif_source_of(p_img, 1, 0, &i_cx, &i_cy);
   _avif_source_of(p_img, 0, 1, &i_rx, &i_ry);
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
 * copy of the pixels (irot/imir applied, see _avif_upright_pixels). The
 * texture owns that copy: libavif's pixel buffer is freed here, and a
 * non-owning g_bytes_new_static would leave the texture backed by freed
 * memory (use-after-free). */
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
   int     i_w   = 0;
   int     i_h   = 0;
   guint8 *p_own = _avif_upright_pixels(p_img, &st_rgb, &i_w, &i_h);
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
