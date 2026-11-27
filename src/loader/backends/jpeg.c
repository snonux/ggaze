/*:*
 * ggaze — libjpeg-turbo direct JPEG backend (progressive low-res preview)
 *
 * Two-phase decode: a quick 1/8-scale decode (coarse frame, <50 ms for a
 * 40 MP JPEG) is emitted via the progress callback, then the full decode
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
 * Safety, libjpeg side: the low-res *direct* decode (_decode_at_scale())
 * treats libjpeg's reported dimensions as untrusted. A JPEG SOF marker can
 * declare up to 65535x65535 using only a few header bytes, so
 * _jpeg_check_dims() bounds width/height with detect_dims_within_bounds()
 * and computes the RGB/RGBA buffer sizes with checked guint64 arithmetic
 * BEFORE either g_malloc() call -- g_malloc() aborts the process on
 * failure. A bound violation yields a recoverable G_IO_ERROR, never an
 * abort. At 1/8 scale libjpeg's own JPEG_MAX_DIMENSION (65500) tops out at
 * 8188x8188 (~67M pixels), under the cap, so the guard is defense in depth
 * here; tests/test_loader_jpeg.c covers it directly.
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

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <jpeglib.h>
#include <libexif/exif-data.h>
#include <libexif/exif-format.h>
#include <libexif/exif-tag.h>
#include <setjmp.h>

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

/* Validate libjpeg's post-scale output dimensions and compute the RGB row
 * stride plus the RGB/RGBA buffer sizes with checked arithmetic. On success
 * stores the values in p_rowstride/p_rgb_len/p_rgba_len and returns TRUE; on
 * failure sets a recoverable GError and returns FALSE. Must run before
 * either g_malloc() in _decode_at_scale() below. */
static gboolean
_jpeg_check_dims(int i_w, int i_h, gsize *p_rowstride, gsize *p_rgb_len,
                 gsize *p_rgba_len, GError **p_err) {
   if (i_w <= 0 || i_h <= 0) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "jpeg: invalid dimensions (%dx%d)", i_w, i_h);
      return (FALSE);
   }
   /* Shared per-side / pixel-count caps + checked RGBA size. */
   if (!detect_dims_within_bounds("jpeg", (guint64)i_w, (guint64)i_h,
                                  p_rgba_len, p_err)) {
      return (FALSE);
   }
   /* Sides are capped, so the RGB product fits every 64-bit gsize; the check
    * stays for 32-bit portability. */
   guint64 u_rowstride = (guint64)i_w * 3u;
   guint64 u_rgb_len   = (guint64)i_h * u_rowstride;
   if (u_rgb_len > (guint64)G_MAXSIZE) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "jpeg: buffer size overflows gsize");
      return (FALSE);
   }
   *p_rowstride = (gsize)u_rowstride;
   *p_rgb_len   = (gsize)u_rgb_len;
   return (TRUE);
}

/* Convert planar RGB pixels to interleaved RGBA (alpha forced to 255).
 * u_pixels/u_rgba_len are the already-validated (_jpeg_check_dims) pixel
 * count and output byte length, so the index arithmetic below cannot
 * overflow. Caller frees the returned buffer. */
static guint8 *
_rgb_to_rgba(const guint8 *p_rgb, gsize u_pixels, gsize u_rgba_len) {
   guint8 *p_rgba = g_malloc(u_rgba_len);
   for (gsize u = 0; u < u_pixels; u++) {
      p_rgba[u * 4 + 0] = p_rgb[u * 3 + 0];
      p_rgba[u * 4 + 1] = p_rgb[u * 3 + 1];
      p_rgba[u * 4 + 2] = p_rgb[u * 3 + 2];
      p_rgba[u * 4 + 3] = 255;
   }
   return (p_rgba);
}

/* Decode JPEG data at the given scale denominator, returning RGBA pixels.
 * Caller frees *pp_pixels. Returns TRUE on success. Dimensions are bounded
 * and buffer sizes computed with checked arithmetic (_jpeg_check_dims)
 * before either allocation, so a maximum-dimension header is rejected with a
 * G_IO_ERROR instead of overflowing i_w*i_h or forcing a g_malloc abort. */
static gboolean
_decode_at_scale(const guint8 *p_data, gsize u_len, int i_denom, int *p_w,
                 int *p_h, guint8 **pp_pixels, GError **p_err) {
   struct jpeg_decompress_struct cinfo;
   struct _jerr_jmp              jerr;
   cinfo.err           = jpeg_std_error(&jerr.pub);
   jerr.pub.error_exit = _jerr_exit;
   /* p_rgb is allocated after setjmp and freed on the success path; on a
    * libjpeg longjmp during decode it must be freed here too, so it is
    * volatile (read after longjmp) and starts NULL (g_free(NULL) is safe on
    * the initial setjmp entry). */
   guint8 *volatile p_rgb = NULL;
   if (setjmp(jerr.buf)) {
      jpeg_destroy_decompress(&cinfo);
      g_free((gpointer)p_rgb);
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED, "jpeg: decode error");
      return (FALSE);
   }
   jpeg_create_decompress(&cinfo);
   jpeg_mem_src(&cinfo, (const unsigned char *)p_data, (unsigned long)u_len);
   jpeg_read_header(&cinfo, TRUE);
   cinfo.scale_num       = 1;
   cinfo.scale_denom     = (unsigned int)i_denom;
   cinfo.out_color_space = JCS_RGB;
   jpeg_start_decompress(&cinfo);

   int   i_w = (int)cinfo.output_width;
   int   i_h = (int)cinfo.output_height;
   gsize u_rowstride, u_rgb_len, u_rgba_len;
   if (!_jpeg_check_dims(i_w, i_h, &u_rowstride, &u_rgb_len, &u_rgba_len,
                         p_err)) {
      jpeg_destroy_decompress(&cinfo);
      return (FALSE);
   }
   p_rgb = g_malloc(u_rgb_len);

   while (cinfo.output_scanline < (JDIMENSION)i_h) {
      guint8 *p_rows[1] = {p_rgb + (gsize)cinfo.output_scanline * u_rowstride};
      jpeg_read_scanlines(&cinfo, p_rows, 1);
   }
   jpeg_finish_decompress(&cinfo);
   jpeg_destroy_decompress(&cinfo);

   gsize u_pixels = (gsize)i_w * (gsize)i_h;
   *pp_pixels     = _rgb_to_rgba(p_rgb, u_pixels, u_rgba_len);
   g_free(p_rgb);
   p_rgb = NULL;
   *p_w  = i_w;
   *p_h  = i_h;
   return (TRUE);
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

static void
_free_partial_pixels(guchar *p_pixels, gpointer p_data) {
   (void)p_data;
   g_free(p_pixels);
}

/* The low-res partial as an upright texture: the i_w x i_h RGBA pixels of
 * _decode_at_scale() (ownership taken) turned by i_orientation (EXIF 1-8;
 * 0 = none) the way the full decode will be -- through a GdkPixbuf carrying
 * the "orientation" option and pixbuf_util_to_upright_texture(), i.e. the
 * very code phase 2 ends with. Without it every rotated camera photo
 * flashed sideways until the full decode landed. An unrotated partial is
 * not copied (the texture shares the pixbuf's pixels). If the upright copy
 * cannot be made, pixbuf_util falls back to the pixels as decoded: the
 * partial is then shown unrotated rather than not at all. */
static GdkTexture *
_jpeg_partial_texture(int i_w, int i_h, guint8 *p_pixels, int i_orientation) {
   GdkPixbuf *p_pix =
      gdk_pixbuf_new_from_data(p_pixels, GDK_COLORSPACE_RGB, TRUE, 8, i_w, i_h,
                               i_w * 4, _free_partial_pixels, NULL);
   if (i_orientation > 1) {
      const char c_value[2] = {(char)('0' + i_orientation), '\0'};
      gdk_pixbuf_set_option(p_pix, "orientation", c_value);
   }
   GdkTexture *p_tex = pixbuf_util_to_upright_texture(p_pix);
   g_object_unref(p_pix);
   return (p_tex);
}

/* Phase 1 of the progressive load: decode p_buf at 1/8 scale and hand the
 * upright result to p_progress. Emits nothing when the load is already
 * cancelled, the decode fails (phase 2 reports the error) or there is no
 * callback. */
static void
_jpeg_emit_partial(const guint8 *p_buf, gsize u_len, GCancellable *p_cancel,
                   LoaderProgressCb p_progress, gpointer p_progress_data) {
   int     i_lw = 0;
   int     i_lh = 0;
   guint8 *p_lp = NULL;
   if (g_cancellable_is_cancelled(p_cancel) ||
       !_decode_at_scale(p_buf, u_len, GGAZE_JPEG_LORES_DENOM, &i_lw, &i_lh,
                         &p_lp, NULL)) {
      return;
   }
   GdkTexture *p_partial = _jpeg_partial_texture(
      i_lw, i_lh, p_lp, _jpeg_exif_orientation(p_buf, u_len));
   if (p_partial == NULL) {
      return;
   }
   if (!g_cancellable_is_cancelled(p_cancel) && p_progress != NULL) {
      p_progress(p_partial, p_progress_data);
   }
   g_object_unref(p_partial);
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
    * #26). The libjpeg _decode_at_scale() fast path is only used for the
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