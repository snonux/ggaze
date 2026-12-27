/*:*
 * ggaze — DNG and RAF development through LibRaw
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "raw.h"

#include <libraw/libraw.h>
#include <string.h>

#include "loader/detect.h"
#include "loader/pixbuf-util.h"

/* Use the same libraw as GEGL's raw-load module. Mixing its symbols
 * with libraw_r breaks file identification on Fedora. Serialize all
 * decoder sessions, including header reads, on worker threads. */
static GMutex t_raw_lock;

static int
_progress(void *p_data, enum LibRaw_progress e_stage, int i_iter, int i_count) {
   (void)e_stage;
   (void)i_iter;
   (void)i_count;
   return (g_cancellable_is_cancelled(p_data));
}

static gboolean
_ok(int i_code, GCancellable *p_cancel, GError **p_err) {
   if (g_cancellable_set_error_if_cancelled(p_cancel, p_err)) {
      return (FALSE);
   }
   if (i_code != LIBRAW_SUCCESS) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "RAW: %s",
                  libraw_strerror(i_code));
      return (FALSE);
   }
   return (TRUE);
}

static void
_close_raw(libraw_data_t *p_raw) {
   libraw_close(p_raw);
   g_mutex_unlock(&t_raw_lock);
}

/* Success holds the lock until _close_raw. Check cancellation after
 * waiting to avoid opening stale thumbnails during fast navigation. */
static libraw_data_t *
_open_raw(GFile *p_file, GCancellable *p_cancel, GError **p_err) {
   const char *c_path = g_file_peek_path(p_file);
   if (c_path == NULL) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "RAW development needs a local file");
      return (NULL);
   }
   g_mutex_lock(&t_raw_lock);
   if (g_cancellable_set_error_if_cancelled(p_cancel, p_err)) {
      g_mutex_unlock(&t_raw_lock);
      return (NULL);
   }
   libraw_data_t *p_raw = libraw_init(0);
   if (p_raw == NULL) {
      g_mutex_unlock(&t_raw_lock);
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                          "Could not initialise LibRaw");
      return (NULL);
   }
   libraw_set_progress_handler(p_raw, _progress, p_cancel);
   if (!_ok(libraw_open_file(p_raw, c_path), p_cancel, p_err)) {
      _close_raw(p_raw);
      return (NULL);
   }
   if (!p_raw->idata.dng_version &&
       g_ascii_strcasecmp(p_raw->idata.make, "FUJIFILM") != 0) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Expected a DNG or Fujifilm RAF");
      _close_raw(p_raw);
      return (NULL);
   }
   const libraw_image_sizes_t *p_s = &p_raw->sizes;
   if (!detect_dims_within_bounds("RAW", p_s->raw_width, p_s->raw_height, NULL,
                                  p_err) ||
       !detect_dims_within_bounds("RAW", p_s->width, p_s->height, NULL,
                                  p_err)) {
      _close_raw(p_raw);
      return (NULL);
   }
   return (p_raw);
}

/* LibRaw expresses the inset in sensor coordinates. Its developed bitmap
 * already excludes the margins. Keep the camera's intended framing. */
static GdkRectangle
_crop(const libraw_data_t *p_raw) {
   const libraw_image_sizes_t    *p_s = &p_raw->sizes;
   const libraw_raw_inset_crop_t *p_c = &p_s->raw_inset_crops[0];

   GdkRectangle rect = {p_c->cleft - p_s->left_margin,
                        p_c->ctop - p_s->top_margin, p_c->cwidth, p_c->cheight};
   /* LibRaw 0.22.3 reports a 4155-row inset for the standard X100V
    * RAF. The camera records origin (6,13) and 6240 x 4160. */
   if (!p_raw->idata.dng_version && g_str_equal(p_raw->idata.model, "X100V") &&
       p_s->width == 6246 && p_s->height == 4170) {
      rect =
         (GdkRectangle){6 - p_s->left_margin, 13 - p_s->top_margin, 6240, 4160};
   }
   if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 ||
       rect.x + rect.width > p_s->width || rect.y + rect.height > p_s->height) {
      rect = (GdkRectangle){0, 0, p_s->width, p_s->height};
   }
   return (rect);
}

static int
_orientation(int i_flip) {
   static const int i_exif[] = {1, 2, 4, 3, 5, 8, 6, 7};
   return (i_exif[i_flip & 7]);
}

gboolean
raw_read_info(GFile *p_file, int *p_w, int *p_h, GgazeInfo *p_info) {
   libraw_data_t *p_raw = _open_raw(p_file, NULL, NULL);
   if (p_raw == NULL) {
      return (FALSE);
   }
   GdkRectangle rect = _crop(p_raw);
   *p_w              = rect.width;
   *p_h              = rect.height;
   if (p_info != NULL) {
      const libraw_imgother_t *p_meta = &p_raw->other;
      g_free(p_info->c_format);
      p_info->c_format =
         g_strdup(p_raw->idata.dng_version ? "DNG (RAW)" : "RAF (RAW)");
      p_info->c_camera =
         g_strdup_printf("%s %s", p_raw->idata.make, p_raw->idata.model);
      p_info->i_orientation = _orientation(p_raw->sizes.flip);
      if (p_raw->lens.Lens[0] != 0) {
         p_info->c_lens = g_strdup(p_raw->lens.Lens);
      }
      if (p_meta->timestamp > 0) {
         GDateTime *p_date = g_date_time_new_from_unix_local(p_meta->timestamp);
         if (p_date != NULL) {
            p_info->c_datetime =
               g_date_time_format(p_date, "%Y:%m:%d %H:%M:%S");
            g_date_time_unref(p_date);
         }
      }
      if (p_meta->iso_speed > 0) {
         p_info->c_iso = g_strdup_printf("%.0f", p_meta->iso_speed);
      }
      if (p_meta->aperture > 0) {
         p_info->c_aperture = g_strdup_printf("f/%.1f", p_meta->aperture);
      }
      if (p_meta->shutter > 0) {
         p_info->c_shutter =
            p_meta->shutter < 1
               ? g_strdup_printf("1/%.0f s", 1.0 / p_meta->shutter)
               : g_strdup_printf("%.2g s", p_meta->shutter);
      }
      if (p_meta->focal_len > 0) {
         p_info->c_focal = g_strdup_printf("%.1f mm", p_meta->focal_len);
      }
   }
   _close_raw(p_raw);
   return (TRUE);
}

/* Copy just the compressed preview. Release the decoder lock before
 * feeding the JPEG decoder or notifying the progressive load callback. */
static GBytes *
_embedded_jpeg(GFile *p_file, GCancellable *p_cancel, int *p_orientation) {
   libraw_data_t *p_raw = _open_raw(p_file, p_cancel, NULL);
   if (p_raw == NULL) {
      return (NULL);
   }
   const libraw_thumbnail_t *p_t     = &p_raw->thumbnail;
   GBytes                   *p_bytes = NULL;
   if (libraw_unpack_thumb(p_raw) == LIBRAW_SUCCESS &&
       p_t->tformat == LIBRAW_THUMBNAIL_JPEG && p_t->thumb != NULL) {
      *p_orientation = _orientation(p_raw->sizes.flip);
      p_bytes        = g_bytes_new(p_t->thumb, p_t->tlength);
   }
   _close_raw(p_raw);
   return (p_bytes);
}

GdkPixbuf *
raw_preview(GFile *p_file, int i_max_px, GCancellable *p_cancel) {
   int     i_exif  = 1;
   GBytes *p_bytes = _embedded_jpeg(p_file, p_cancel, &i_exif);
   if (p_bytes == NULL) {
      return (NULL);
   }
   guint32             u_w = 0, u_h = 0;
   GgazeJpegPeekStatus e_status = detect_jpeg_peek_dims_from_bytes(
      g_bytes_get_data(p_bytes, NULL), g_bytes_get_size(p_bytes), &u_w, &u_h);
   if (e_status != GGAZE_JPEG_PEEK_OK ||
       !detect_jpeg_peek_admits(e_status, u_w, u_h, NULL)) {
      g_bytes_unref(p_bytes);
      return (NULL);
   }
   GInputStream *p_in = g_memory_input_stream_new_from_bytes(p_bytes);
   g_bytes_unref(p_bytes);
   GdkPixbuf *p_pix =
      pixbuf_util_decode_stream_to_fit(p_in, i_max_px, p_cancel, NULL);
   g_object_unref(p_in);
   if (p_pix == NULL) {
      return (NULL);
   }
   char c_exif[] = {'0' + i_exif, 0};
   gdk_pixbuf_remove_option(p_pix, "orientation");
   gdk_pixbuf_set_option(p_pix, "orientation", c_exif);
   GdkPixbuf *p_upright = pixbuf_util_upright(p_pix);
   g_object_unref(p_pix);
   return (p_upright);
}

static void
_free_image(gpointer p_data) {
   libraw_dcraw_clear_mem(p_data);
}

/* LibRaw flips the output pixels. Mirror the crop in the original axes,
 * then transpose it, just as dcraw's output index does. */
static GdkTexture *
_wrap(libraw_processed_image_t *p_img, GdkRectangle rect,
      const libraw_image_sizes_t *p_s, GError **p_err) {
   if (p_s->flip & 1) {
      rect.x = p_s->width - rect.x - rect.width;
   }
   if (p_s->flip & 2) {
      rect.y = p_s->height - rect.y - rect.height;
   }
   if (p_s->flip & 4) {
      rect = (GdkRectangle){rect.y, rect.x, rect.height, rect.width};
   }
   if (p_img->type != LIBRAW_IMAGE_BITMAP || p_img->colors != 3 ||
       p_img->bits != 16 || rect.x < 0 || rect.y < 0 ||
       rect.x + rect.width > p_img->width ||
       rect.y + rect.height > p_img->height ||
       p_img->data_size != (gsize)p_img->width * p_img->height * 6) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                          "Unexpected RAW output dimensions or pixel format");
      _free_image(p_img);
      return (NULL);
   }
   gsize u_stride = (gsize)rect.width * 6;
   for (int y = 0; y < rect.height; y++) {
      gsize u_src = ((gsize)(rect.y + y) * p_img->width + rect.x) * 6;
      memmove(p_img->data + y * u_stride, p_img->data + u_src, u_stride);
   }
   GBytes *p_bytes = g_bytes_new_with_free_func(
      p_img->data, u_stride * rect.height, _free_image, p_img);
   GdkTexture *p_tex = gdk_memory_texture_new(
      rect.width, rect.height, GDK_MEMORY_R16G16B16, p_bytes, u_stride);
   g_bytes_unref(p_bytes);
   return (p_tex);
}

static GdkTexture *
_develop(libraw_data_t *p_raw, GCancellable *p_cancel, GError **p_err) {
   GdkRectangle         rect  = _crop(p_raw);
   libraw_image_sizes_t sizes = p_raw->sizes;
   /* Preserve a deliberately dark scene. Histogram auto-brightening
    * can raise a night exposure by several stops before any edits. */
   p_raw->params.no_auto_bright = 1;
   p_raw->params.output_bps     = 16;
   p_raw->params.output_color   = 1;
   p_raw->params.use_camera_wb  = 1;
   p_raw->params.gamm[0]        = 1.0 / 2.4;
   p_raw->params.gamm[1]        = 12.92;
   if (g_cancellable_set_error_if_cancelled(p_cancel, p_err) ||
       !_ok(libraw_unpack(p_raw), p_cancel, p_err) ||
       !_ok(libraw_dcraw_process(p_raw), p_cancel, p_err)) {
      return (NULL);
   }
   int                       i_code = 0;
   libraw_processed_image_t *p_img =
      libraw_dcraw_make_mem_image(p_raw, &i_code);
   if (p_img == NULL) {
      _ok(i_code ? i_code : LIBRAW_UNSPECIFIED_ERROR, p_cancel, p_err);
      return (NULL);
   }
   if (!_ok(i_code, p_cancel, p_err)) {
      _free_image(p_img);
      return (NULL);
   }
   return (_wrap(p_img, rect, &sizes, p_err));
}

GdkTexture *
raw_load(GFile *p_file, GCancellable *p_cancel, LoaderProgressCb p_progress,
         gpointer p_progress_data, GError **p_err) {
   if (p_progress != NULL) {
      GdkPixbuf *p_pix = raw_preview(p_file, 1280, p_cancel);
      if (p_pix != NULL) {
         GdkTexture *p_partial = pixbuf_util_to_texture(p_pix);
         if (p_partial != NULL && !g_cancellable_is_cancelled(p_cancel)) {
            p_progress(p_partial, p_progress_data);
         }
         g_clear_object(&p_partial);
         g_object_unref(p_pix);
      }
   }
   libraw_data_t *p_raw = _open_raw(p_file, p_cancel, p_err);
   if (p_raw == NULL) {
      return (NULL);
   }
   GdkTexture *p_tex = _develop(p_raw, p_cancel, p_err);
   _close_raw(p_raw);
   return (p_tex);
}
