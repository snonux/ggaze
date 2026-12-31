/*:*
 * ggaze — libjpeg-turbo direct JPEG backend (progressive low-res preview)
 *
 * Two-phase decode: a 1/8-scale preview is emitted, then the full decode
 * completes and is returned. Uses libjpeg-turbo's jpeg_mem_src + scale_num/
 * scale_denom for the low-res phase; libjpeg does not rotate, so the coarse
 * frame is turned by the file's EXIF Orientation (read with libexif) before
 * it is emitted, to match the upright full decode instead of flashing
 * sideways ahead of it. Compiled when meson feature `jpeg` is
 * on; when it is off, pixbuf.c decodes JPEG through GdkPixbuf instead.
 *
 * Dispatch (loader.c): with `jpeg` on, jpeg_backend is in BACKENDS[] ahead of
 * the GdkPixbuf fallback and claims every JPEG, so BOTH the synchronous
 * loader_load() (enhancer, tests) and every async load go through this file
 * -- _jpeg_load() for sync/prefetch, _jpeg_load_progressive() for the
 * visible load with a progress callback. The pixbuf backend never sees a
 * JPEG in that build.
 *
 * Thumbnails share the preview decoder. The input bytes must pass the
 * same size checks first. The decoder also checks the scaled output
 * dimensions before allocating the RGB pixbuf and checks cancellation
 * between rows. The caller falls back for unsupported colour spaces.
 *
 * Safety, GdkPixbuf side: the full decode (_jpeg_full_decode_via_pixbuf(),
 * used by _jpeg_load() and phase 2 of the progressive load) goes through
 * gdk_pixbuf_new_from_file() for EXIF-orientation-aware decoding, which has
 * no bound of its own: gdk-pixbuf 2.44's JPEG loader (glycin) pre-allocates
 * a huge sparse memfd sized off the declared dimensions and stalls ~28s
 * before its internal 8 GB cap rejects the file (mu0 review) -- a reachable
 * unbounded-latency DoS. Both entry points therefore run
 * _jpeg_reject_if_oversized() on the file's real bytes first, using
 * detect.h's frame-header walk (no decoder invoked). The walk reports a
 * size only for a file with exactly one frame header ahead of its first
 * scan header, reached through nothing libjpeg and glycin's zune-jpeg are
 * known to read differently; every other JPEG has "no frame header" and
 * is refused like an oversized one (task rn4 and its review). That the
 * decoders then read THAT frame header is measured against the crafted
 * layouts of tests/helpers/jpeg_layouts.h, not proven (detect.h says what
 * is and is not established). The same check bounds phase 1: the
 * 1/8-scale libjpeg decode never starts on a file the walk did not size.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "jpeg.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <jpeglib.h>
#include <libexif/exif-data.h>
#include <libexif/exif-format.h>
#include <libexif/exif-tag.h>
#include <setjmp.h>
#include <string.h>

#include "../detect.h"
#include "../loader.h"
#include "../pixbuf-util.h"

#define GGAZE_JPEG_LORES_DENOM 8

struct _jerr_jmp {
   struct jpeg_error_mgr pub;
   jmp_buf               buf;
};

static void
_jerr_exit(j_common_ptr p_cinfo) {
   struct _jerr_jmp *p_ej = (struct _jerr_jmp *)p_cinfo->err;
   longjmp(p_ej->buf, 1);
}

/* The default warning handler invents pixels for missing scans. Leave
 * recovery to the same GdkPixbuf decoder used for the full picture. */
static void
_jerr_message(j_common_ptr p_cinfo, int i_level) {
   if (i_level < 0) {
      _jerr_exit(p_cinfo);
   }
}

/* Read straight into the RGB pixbuf. A decoder error can longjmp after
 * allocation, so keep its owner volatile until the last libjpeg call. */
static GdkPixbuf *
_decode_at_scale(const guint8 *p_data, gsize u_len, int i_denom,
                 GCancellable *p_cancel) {
   struct jpeg_decompress_struct cinfo = {0};
   struct _jerr_jmp              jerr;
   cinfo.err                 = jpeg_std_error(&jerr.pub);
   jerr.pub.error_exit       = _jerr_exit;
   jerr.pub.emit_message     = _jerr_message;
   GdkPixbuf *volatile p_pix = NULL;
   if (setjmp(jerr.buf)) {
      jpeg_destroy_decompress(&cinfo);
      if (p_pix != NULL) {
         g_object_unref(p_pix);
      }
      return (NULL);
   }
   jpeg_create_decompress(&cinfo);
   jpeg_mem_src(&cinfo, p_data, u_len);
   /* Keep only the APP2 signature, never the whole profile. Let the
    * normal decoder handle colour profiles just as in large view. */
   jpeg_save_markers(&cinfo, JPEG_APP0 + 2, sizeof("ICC_PROFILE"));
   jpeg_read_header(&cinfo, TRUE);
   for (jpeg_saved_marker_ptr p = cinfo.marker_list; p != NULL; p = p->next) {
      if (p->data_length >= sizeof("ICC_PROFILE") &&
          memcmp(p->data, "ICC_PROFILE", sizeof("ICC_PROFILE")) == 0) {
         jpeg_destroy_decompress(&cinfo);
         return (NULL);
      }
   }
   cinfo.scale_num       = 1;
   cinfo.scale_denom     = (unsigned int)i_denom;
   cinfo.out_color_space = JCS_RGB;
   jpeg_start_decompress(&cinfo);
   int i_w = (int)cinfo.output_width;
   int i_h = (int)cinfo.output_height;
   if (cinfo.output_components == 3 &&
       detect_dims_within_bounds("jpeg", i_w, i_h, NULL, NULL)) {
      p_pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, i_w, i_h);
   }
   if (p_pix == NULL) {
      jpeg_destroy_decompress(&cinfo);
      return (NULL);
   }
   gsize   u_stride   = gdk_pixbuf_get_rowstride(p_pix);
   guchar *p_data_out = gdk_pixbuf_get_pixels(p_pix);
   while (cinfo.output_scanline < cinfo.output_height) {
      JSAMPROW p_row = p_data_out + cinfo.output_scanline * u_stride;
      if (g_cancellable_is_cancelled(p_cancel) ||
          jpeg_read_scanlines(&cinfo, &p_row, 1) != 1) {
         jpeg_destroy_decompress(&cinfo);
         g_object_unref(p_pix);
         return (NULL);
      }
   }
   jpeg_finish_decompress(&cinfo);
   jpeg_destroy_decompress(&cinfo);
   return (p_pix);
}

/* The EXIF Orientation (1-8) of the JPEG in p_data, or 0 when it carries
 * none or the entry is malformed. Read with libexif from the bytes the
 * progressive load already holds, for the low-res partial: libjpeg does not
 * rotate, and the GdkPixbuf that will apply the tag to the full decode does
 * not exist yet. Only IFD0 counts (IFD1's tag describes the embedded
 * thumbnail). exif_get_short() reads two bytes unchecked, so the entry must
 * be exactly one SHORT first -- the same guard as info.c's
 * _get_orientation(), against a crafted entry with a shorter allocation. */
static int
_jpeg_exif_orientation(const guint8 *p_data, gsize u_len) {
   ExifData *p_exif =
      exif_data_new_from_data(p_data, (unsigned int)MIN(u_len, G_MAXUINT));
   if (p_exif == NULL) {
      return (0);
   }
   int i_orient = 0;

   ExifEntry *p_entry =
      exif_content_get_entry(p_exif->ifd[EXIF_IFD_0], EXIF_TAG_ORIENTATION);
   if (p_entry != NULL && p_entry->data != NULL &&
       p_entry->format == EXIF_FORMAT_SHORT && p_entry->components == 1 &&
       p_entry->size >= exif_format_get_size(EXIF_FORMAT_SHORT)) {
      i_orient =
         (int)exif_get_short(p_entry->data, exif_data_get_byte_order(p_exif));
   }
   exif_data_unref(p_exif);
   return ((i_orient >= 1 && i_orient <= 8) ? i_orient : 0);
}

/* Rotate only after the final resize. Both callers own p_pix. */
static GdkPixbuf *
_upright(GdkPixbuf *p_pix, const guint8 *p_buf, gsize u_len) {
   int i_orientation = _jpeg_exif_orientation(p_buf, u_len);
   if (i_orientation <= 1) {
      return (p_pix);
   }
   const char c_value[2] = {(char)('0' + i_orientation), 0};
   gdk_pixbuf_set_option(p_pix, "orientation", c_value);
   GdkPixbuf *p_out = pixbuf_util_upright(p_pix);
   g_object_unref(p_pix);
   return (p_out);
}

GdkPixbuf *
jpeg_thumbnail(const guint8 *p_buf, gsize u_len, int i_max_px,
               GCancellable *p_cancel) {
   guint32             u_w = 0, u_h = 0;
   GgazeJpegPeekStatus e_status =
      detect_jpeg_peek_dims_from_bytes(p_buf, u_len, &u_w, &u_h);
   if (e_status != GGAZE_JPEG_PEEK_OK ||
       !detect_jpeg_peek_admits(e_status, u_w, u_h, NULL) ||
       g_cancellable_is_cancelled(p_cancel)) {
      return (NULL);
   }
   /* Pick the coarsest native DCT scale still covering the requested
    * box. Use the original dimensions for rounding odd aspect ratios. */
   int i_side  = (int)MAX(u_w, u_h);
   int i_denom = GGAZE_JPEG_LORES_DENOM;
   while (i_denom > 1 && i_side / i_denom < i_max_px) {
      i_denom /= 2;
   }
   GdkPixbuf *p_pix = _decode_at_scale(p_buf, u_len, i_denom, p_cancel);
   if (p_pix == NULL) {
      return (NULL);
   }
   int i_target = MIN(i_max_px, i_side);
   int i_w      = MAX(1, (int)((guint64)u_w * i_target / i_side));
   int i_h      = MAX(1, (int)((guint64)u_h * i_target / i_side));
   if (i_w != gdk_pixbuf_get_width(p_pix) ||
       i_h != gdk_pixbuf_get_height(p_pix)) {
      GdkPixbuf *p_small =
         gdk_pixbuf_scale_simple(p_pix, i_w, i_h, GDK_INTERP_BILINEAR);
      g_object_unref(p_pix);
      p_pix = p_small;
   }
   return (p_pix == NULL ? NULL : _upright(p_pix, p_buf, u_len));
}

static void
_jpeg_emit_partial(const guint8 *p_buf, gsize u_len, GCancellable *p_cancel,
                   LoaderProgressCb p_progress, gpointer p_progress_data) {
   if (p_progress == NULL || g_cancellable_is_cancelled(p_cancel)) {
      return;
   }
   GdkPixbuf *p_pix =
      _decode_at_scale(p_buf, u_len, GGAZE_JPEG_LORES_DENOM, p_cancel);
   if (p_pix == NULL) {
      return;
   }
   p_pix                 = _upright(p_pix, p_buf, u_len);
   GdkTexture *p_partial = pixbuf_util_to_texture(p_pix);
   g_object_unref(p_pix);
   if (p_partial != NULL && !g_cancellable_is_cancelled(p_cancel)) {
      p_progress(p_partial, p_progress_data);
   }
   g_clear_object(&p_partial);
}

static gboolean    _jpeg_reject_if_oversized(const guint8 *p_buf, gsize u_len,
                                             GError **p_err);
static GdkTexture *_jpeg_full_decode_via_pixbuf(GFile *p_file, GError **p_err);

static gboolean
_jpeg_can_load(const guint8 *p_head, gsize u_len) {
   return (detect_format(p_head, u_len) == GGAZE_FMT_JPEG);
}

static GdkTexture *
_jpeg_load(GFile *p_file, GCancellable *p_cancel, GError **p_err) {
   /* Sync / prefetch load: the orientation-aware GdkPixbuf path the
    * progressive backend uses for its full-decode phase, so a sync
    * loader_load() of a JPEG (e.g. the GEGL enhancer) is upright (decision
    * #26). The libjpeg _decode_at_scale() fast path is used for the
    * progressive low-res preview (_jpeg_emit_partial, which turns it
    * upright itself). Reject
    * an oversized header before the GdkPixbuf call -- see
    * _jpeg_load_progressive(). */
   gchar *c_buf = NULL;
   gsize  u_len = 0;
   if (!g_file_load_contents(p_file, p_cancel, &c_buf, &u_len, NULL, p_err)) {
      return (NULL);
   }
   gboolean b_ok =
      _jpeg_reject_if_oversized((const guint8 *)c_buf, u_len, p_err);
   g_free(c_buf);
   if (!b_ok) {
      return (NULL);
   }
   /* A superseded prefetch/visible load stops here instead of paying for
    * the full decode it would only throw away. */
   if (g_cancellable_set_error_if_cancelled(p_cancel, p_err)) {
      return (NULL);
   }
   return (_jpeg_full_decode_via_pixbuf(p_file, p_err));
}

/* Reject p_buf/u_len (the full JPEG file, still in memory) unless
 * detect.h's dependency-free marker walk -- no decoder invoked -- finds
 * exactly one frame header ahead of the first scan header AND it declares
 * a size within GGAZE_JPEG_MAX_SIDE/GGAZE_JPEG_MAX_PIXELS. Must run before
 * either decoder sees the file (see this file's top-of-file "Safety"
 * comments for why). TRUE to proceed; FALSE with *p_err set to a
 * G_IO_ERROR when the declared size is over the caps or when the walk
 * reports no frame header (task rn4: that used to mean "proceed", and a
 * COM segment of length 0 was enough to get that answer in front of a
 * 65500x65500 frame header libjpeg then decoded; its review: two frame
 * headers, or an APP0 too short to be one, are "none" as well, because
 * glycin's decoder was steered past the first to a huge second one). The
 * walk's agreement with the decoders is measured, not proven: detect.h
 * says how far it goes. The one remaining TRUE without a size is
 * for bytes that do not begin with an SOI at all, which the dispatcher's
 * sniff rules out unless the file changed between its open and this
 * backend's read. */
static gboolean
_jpeg_reject_if_oversized(const guint8 *p_buf, gsize u_len, GError **p_err) {
   guint32             u_w = 0, u_h = 0;
   GgazeJpegPeekStatus e_status =
      detect_jpeg_peek_dims_from_bytes(p_buf, u_len, &u_w, &u_h);
   return (detect_jpeg_peek_admits(e_status, u_w, u_h, p_err));
}

/* Phase 2 of the progressive load: full decode via GdkPixbuf, which applies
 * EXIF orientation (something _decode_at_scale()/libjpeg does not do here).
 * Caller (_jpeg_load_progressive) must already have run
 * _jpeg_reject_if_oversized() on this file's bytes -- this function trusts
 * that check happened and does not repeat it. */
static GdkTexture *
_jpeg_full_decode_via_pixbuf(GFile *p_file, GError **p_err) {
   char *c_path = g_file_get_path(p_file);
   if (c_path == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED, "jpeg: non-local file");
      return (NULL);
   }
   GError    *p_sub = NULL;
   GdkPixbuf *p_pix = gdk_pixbuf_new_from_file(c_path, &p_sub);
   g_free(c_path);
   if (p_pix == NULL) {
      g_propagate_error(p_err, p_sub);
      return (NULL);
   }
   GdkTexture *p_tex = pixbuf_util_to_upright_texture(p_pix);
   g_object_unref(p_pix);
   if (p_tex == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "jpeg: could not build texture from decoded pixels");
   }
   return (p_tex);
}

static GdkTexture *
_jpeg_load_progressive(GFile *p_file, GCancellable *p_cancel,
                       LoaderProgressCb p_progress, gpointer p_progress_data,
                       GError **p_err) {
   gchar *c_buf = NULL;
   gsize  u_len = 0;
   if (!g_file_load_contents(p_file, p_cancel, &c_buf, &u_len, NULL, p_err)) {
      return (NULL);
   }
   /* Reject an oversized declared header before either phase below touches
    * it: phase 1 already has its own libjpeg-driven bound (currently unable
    * to trigger at 1/8 scale, see top-of-file comment) but phase 2's
    * GdkPixbuf call has none of its own short of a ~28s internal stall. */
   if (!_jpeg_reject_if_oversized((const guint8 *)c_buf, u_len, p_err)) {
      g_free(c_buf);
      return (NULL);
   }
   /* Phase 1: low-res (1/8 scale). Skip once the load was superseded, to
    * save the work of a partial nobody wants. The check is best effort (a
    * cancel can land right after it): the caller must still drop a stale
    * partial when it arrives, which viewload does by checking the load's
    * cancellable on the main thread (viewload.c _on_progress_main). The
    * partial is EXIF-oriented like the full decode that follows it. */
   _jpeg_emit_partial((const guint8 *)c_buf, u_len, p_cancel, p_progress,
                      p_progress_data);
   g_free(c_buf);
   /* Bail before the expensive full decode if the load was cancelled (e.g. by
    * a rapid navigation to a different file). The GTask reports the
    * cancellation; _load_finish_cb treats G_IO_ERROR_CANCELLED as benign. */
   if (g_cancellable_is_cancelled(p_cancel)) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                  "jpeg: progressive load cancelled");
      return (NULL);
   }
   return (_jpeg_full_decode_via_pixbuf(p_file, p_err));
}

const GgazeLoaderBackend jpeg_backend = {
   .can_load         = _jpeg_can_load,
   .load             = _jpeg_load,
   .load_progressive = _jpeg_load_progressive,
};