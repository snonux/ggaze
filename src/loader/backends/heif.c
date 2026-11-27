/*:*
 * ggaze — HEIF/HEIC loader backend (libheif)
 *
 * Decodes HEIF/HEIC (and AVIF if libavif is absent) via libheif into RGBA
 * pixels, then wraps them in a GdkMemoryTexture. Compiled only when meson
 * feature `heif` is enabled.
 *
 * Safety, size: the shared dimension cap is applied to what the container
 * declares (the handle's size and its coded ispe size) BEFORE
 * heif_decode_image(), so an over-cap file is refused on its header instead
 * of after libheif decoded and allocated all of it; the decoded plane is
 * checked again afterwards.
 *
 * Safety: heif_image_get_plane_readonly() returns a pointer into a buffer
 * owned by the decoder's heif_image object. That buffer is only valid while
 * the heif_image is alive. The plane is copied into a buffer the GBytes
 * owns (mirrors the fix already applied to the sibling avif.c backend for
 * the identical use-after-free class) rather than freeing the heif_image
 * while a non-owning GBytes still points at its memory. Declared width/
 * height/stride are also validated before any arithmetic on them, guarding
 * against a zero, negative, or internally-inconsistent decoder result, and
 * the plane pointer itself is checked for NULL before it is read. Those
 * validators (_heif_check_plane, _heif_check_plane_data) are pure functions
 * of primitives with no heif_image dependency, so they are declared
 * non-static in heif_internal.h purely as a unit-test seam — see
 * tests/test_loader_heif.c for direct boundary-value coverage of every
 * branch.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <libheif/heif.h>

#include "../detect.h"
#include "../loader.h"
#include "heif_internal.h"

static gboolean
_heif_can_load(const guint8 *p_head, gsize u_len) {
   return (detect_format(p_head, u_len) == GGAZE_FMT_HEIF ||
           detect_format(p_head, u_len) == GGAZE_FMT_AVIF);
}

/* Validate the decoded plane's width/height/stride and compute the byte
 * length of the interleaved RGBA buffer with checked arithmetic. On success
 * stores the length in *p_len and returns TRUE; on failure sets a
 * recoverable GError and returns FALSE. Guards against a decoder returning
 * zero/negative dimensions, a zero/negative stride, or a stride too narrow
 * to hold one row of i_w RGBA pixels (any of which would make the plane-size
 * computation below read past the actual buffer).
 *
 * Not `static`: declared in heif_internal.h so tests/test_loader_heif.c can
 * call it directly with crafted boundary values (see that file for why —
 * these are decoder-metadata guards, not something a real HEIF bitstream can
 * be crafted to trip, since libheif's own decode success already implies
 * internally-consistent geometry). */
gboolean
_heif_check_plane(int i_w, int i_h, int i_stride, gsize *p_len,
                  GError **p_err) {
   if (i_w <= 0 || i_h <= 0) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "heif: invalid dimensions (%dx%d)", i_w, i_h);
      return (FALSE);
   }
   if (i_stride <= 0) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "heif: invalid stride (%d)", i_stride);
      return (FALSE);
   }
   /* Shared per-side / pixel-count caps (the copy below is sized off these
    * dimensions, so an unbounded decode must be refused before it). */
   if (!detect_dims_within_bounds("heif", (guint64)i_w, (guint64)i_h, NULL,
                                  p_err)) {
      return (FALSE);
   }
   guint64 u_row_bytes = (guint64)i_w * 4u;
   if ((guint64)i_stride < u_row_bytes) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "heif: stride %d smaller than row width %llu bytes", i_stride,
                  (unsigned long long)u_row_bytes);
      return (FALSE);
   }
   /* i_h and i_stride are `int` (max G_MAXINT32 each), so u_len's maximum
    * possible value is bounded well under 2^63 — smaller than G_MAXSIZE on
    * every 64-bit build (gsize == 64-bit, same range as u_len's guint64).
    * On such builds this comparison can never be true: it is unreachable,
    * not merely untested, and no crafted int inputs (direct-call or via a
    * real decode) can trip it. The guard is live only where gsize is
    * 32-bit (e.g. certain 32-bit targets), where i_h * i_stride can exceed
    * G_MAXSIZE; it is kept for that portability case. Verified by
    * inspection, not by test, on the 64-bit lanes this project builds. */
   guint64 u_len = (guint64)(i_h - 1) * (guint64)i_stride + u_row_bytes;
   if (u_len > (guint64)G_MAXSIZE) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "heif: buffer size overflows gsize (%llu)",
                  (unsigned long long)u_len);
      return (FALSE);
   }
   *p_len = (gsize)u_len;
   return (TRUE);
}

/* Validate that the decoder returned a non-NULL plane pointer. Split out of
 * _heif_build_texture() (rather than left inline) so it is a pure function
 * with no heif_image dependency, callable directly from the unit test — see
 * heif_internal.h. Whether a real successful decode with the interleaved
 * RGBA chroma we request can ever yield a NULL plane is unclear (libheif
 * does not document it as impossible), so unlike the overflow guard above,
 * this one is kept as a live, if hard-to-trigger-for-real, defensive check
 * rather than asserted unreachable. */
gboolean
_heif_check_plane_data(const uint8_t *p_data, GError **p_err) {
   if (p_data == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "heif: decoder returned no pixel data");
      return (FALSE);
   }
   return (TRUE);
}

/* Open the file as a heif_context and fetch its primary image handle: the
 * container is read, no picture is decoded yet. On success both are set and
 * owned by the caller (release the handle, then free the context). On
 * failure sets a recoverable GError, frees the context, and returns FALSE. */
static gboolean
_heif_open_primary(const char *c_path, struct heif_context **pp_ctx,
                   struct heif_image_handle **pp_handle, GError **p_err) {
   struct heif_context *p_ctx = heif_context_alloc();
   struct heif_error st_err = heif_context_read_from_file(p_ctx, c_path, NULL);
   if (st_err.code == heif_error_Ok) {
      st_err = heif_context_get_primary_image_handle(p_ctx, pp_handle);
   }
   if (st_err.code != heif_error_Ok) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED, "heif: %s",
                  st_err.message);
      heif_context_free(p_ctx);
      return (FALSE);
   }
   *pp_ctx = p_ctx;
   return (TRUE);
}

/* One declared size against the shared caps. A size the file does not
 * declare (libheif reports 0, or a negative value) is not "too large": the
 * decode and _heif_check_plane() judge that file. */
static gboolean
_heif_size_allowed(int i_w, int i_h, GError **p_err) {
   if (i_w <= 0 || i_h <= 0) {
      return (TRUE);
   }
   return (detect_dims_within_bounds("heif", (guint64)i_w, (guint64)i_h, NULL,
                                     p_err));
}

/* The size cap on what the file DECLARES, before heif_decode_image() --
 * which decodes and allocates the whole picture, up to libheif's own
 * 32768x32768, and used to run before ggaze refused anything (the check in
 * _heif_check_plane() sees only the decoded plane). Two sizes count: the
 * handle's width/height, i.e. the picture the texture would hold, and its
 * ispe size, i.e. the coded picture libheif decodes before a clap crop cuts
 * it down -- a huge coded picture cropped to a few pixels costs the full
 * decode too. FALSE with the cap's G_IO_ERROR_NOT_SUPPORTED when either is
 * over. */
static gboolean
_heif_declared_within_bounds(const struct heif_image_handle *p_handle,
                             GError                        **p_err) {
   return (_heif_size_allowed(heif_image_handle_get_width(p_handle),
                              heif_image_handle_get_height(p_handle), p_err) &&
           _heif_size_allowed(heif_image_handle_get_ispe_width(p_handle),
                              heif_image_handle_get_ispe_height(p_handle),
                              p_err));
}

/* Decode p_handle's picture to interleaved RGBA into *pp_img (caller
 * releases). FALSE with a recoverable GError when libheif cannot. */
static gboolean
_heif_decode_rgba(const struct heif_image_handle *p_handle,
                  struct heif_image **pp_img, GError **p_err) {
   struct heif_error st_err =
      heif_decode_image(p_handle, pp_img, heif_colorspace_RGB,
                        heif_chroma_interleaved_RGBA, NULL);
   if (st_err.code != heif_error_Ok) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED, "heif: %s",
                  st_err.message);
      return (FALSE);
   }
   return (TRUE);
}

/* Open the file, refuse it when it declares an over-cap picture, and
 * otherwise decode its primary image to interleaved RGB(A). On success
 * pp_ctx, pp_handle, and pp_img are all set and owned by the caller
 * (release in that order: image, handle, context). On failure sets a
 * recoverable GError, releases whatever it already opened, and returns
 * FALSE. */
static gboolean
_heif_open_and_decode(const char *c_path, struct heif_context **pp_ctx,
                      struct heif_image_handle **pp_handle,
                      struct heif_image **pp_img, GError **p_err) {
   struct heif_context      *p_ctx    = NULL;
   struct heif_image_handle *p_handle = NULL;
   if (!_heif_open_primary(c_path, &p_ctx, &p_handle, p_err)) {
      return (FALSE);
   }
   if (!_heif_declared_within_bounds(p_handle, p_err) ||
       !_heif_decode_rgba(p_handle, pp_img, p_err)) {
      heif_image_handle_release(p_handle);
      heif_context_free(p_ctx);
      return (FALSE);
   }
   *pp_ctx    = p_ctx;
   *pp_handle = p_handle;
   return (TRUE);
}

/* Extract the interleaved RGBA plane from a decoded heif_image, validate its
 * dimensions/stride, copy it into a buffer the returned texture's GBytes
 * owns, and build the texture. Unconditionally releases p_img/p_handle/p_ctx
 * (success or error) — ownership of the decoder's pixel buffer never crosses
 * out of this call, only the copy does. */
static GdkTexture *
_heif_build_texture(struct heif_context      *p_ctx,
                    struct heif_image_handle *p_handle,
                    struct heif_image *p_img, GError **p_err) {
   int            i_stride = 0;
   const uint8_t *p_data =
      heif_image_get_plane_readonly(p_img, heif_channel_interleaved, &i_stride);
   int i_w = heif_image_get_width(p_img, heif_channel_interleaved);
   int i_h = heif_image_get_height(p_img, heif_channel_interleaved);

   GdkTexture *p_tex = NULL;
   gsize       u_len = 0;
   if (_heif_check_plane_data(p_data, p_err) &&
       _heif_check_plane(i_w, i_h, i_stride, &u_len, p_err)) {
      /* Copy before releasing p_img below: p_data points into memory owned
       * by p_img, so it must never be read (or referenced by a non-owning
       * GBytes) once p_img is released. */
      guint8 *p_own   = g_memdup2(p_data, u_len);
      GBytes *p_bytes = g_bytes_new_take(p_own, u_len);
      p_tex = gdk_memory_texture_new(i_w, i_h, GDK_MEMORY_R8G8B8A8, p_bytes,
                                     (gsize)i_stride);
      g_bytes_unref(p_bytes);
   }

   heif_image_release(p_img);
   heif_image_handle_release(p_handle);
   heif_context_free(p_ctx);
   return (p_tex);
}

static GdkTexture *
_heif_load(GFile *p_file, GCancellable *p_cancel, GError **p_err) {
   char *c_path = g_file_get_path(p_file);
   if (c_path == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED, "heif: non-local file");
      return (NULL);
   }
   /* Honour a cancel before the expensive decode (superseded load). */
   if (g_cancellable_set_error_if_cancelled(p_cancel, p_err)) {
      g_free(c_path);
      return (NULL);
   }

   struct heif_context      *p_ctx    = NULL;
   struct heif_image_handle *p_handle = NULL;
   struct heif_image        *p_img    = NULL;
   gboolean                  b_ok =
      _heif_open_and_decode(c_path, &p_ctx, &p_handle, &p_img, p_err);
   g_free(c_path);
   if (!b_ok) {
      return (NULL);
   }

   return (_heif_build_texture(p_ctx, p_handle, p_img, p_err));
}

const GgazeLoaderBackend heif_backend = {
   .can_load = _heif_can_load,
   .load     = _heif_load,
};
