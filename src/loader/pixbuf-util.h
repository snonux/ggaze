#ifndef GGAZE_PIXBUF_UTIL_H
#define GGAZE_PIXBUF_UTIL_H

/*:*
 * ggaze — GdkPixbuf -> GdkTexture helpers (shared by every pixbuf consumer)
 *
 * The pixbuf backend, the libjpeg backend's full-decode phase and the
 * thumbnail generator all end with the same two steps: apply the embedded
 * EXIF Orientation so the result is upright (decision #26) and wrap the
 * pixels in a GdkMemoryTexture without the deprecated
 * gdk_texture_new_for_pixbuf(). They used to carry three private copies of
 * that code, which had already begun to drift (one copy lacked the NULL
 * guards); this is the single home. The bytes -> GdkPixbuf decode through
 * a GdkPixbufLoader lives here too, since the pixbuf backend and the
 * thumbnail cache read both decode a buffer they gated first (task tb2),
 * and so does its bytes -> GdkPixbufAnimation twin plus the step that
 * turns such an animation into one texture per frame, which the pixbuf
 * backend uses for a multi-frame GIF/WebP (task yb2).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>

#include "animation.h"

G_BEGIN_DECLS

/* Return an upright copy of p_pix (EXIF Orientation applied), or a new ref on
 * p_pix itself when it carries no orientation. Never returns NULL for a valid
 * pixbuf. (transfer full) */
GdkPixbuf *pixbuf_util_upright(GdkPixbuf *p_pix);

/* Wrap p_pix's pixels in a GdkMemoryTexture (R8G8B8A8, non-premultiplied).
 * Adds an alpha channel first when the source has none. The texture keeps
 * its own ref on the pixel owner, so the caller keeps ownership of p_pix.
 * An alpha pixbuf is NOT copied: the texture shares its pixels, so nothing
 * may write p_pix afterwards (a GdkTexture is immutable, and the renderer,
 * the histogram and enhance workers read it on other threads). A buffer a
 * decoder reuses -- a GdkPixbufAnimationIter's -- must be copied first.
 * Returns NULL for an empty pixbuf or when the alpha copy cannot be
 * allocated. (transfer full) */
GdkTexture *pixbuf_util_to_texture(GdkPixbuf *p_pix);

/* Convenience: pixbuf_util_upright + pixbuf_util_to_texture. */
GdkTexture *pixbuf_util_to_upright_texture(GdkPixbuf *p_pix);

/* The dimension caps (loader/detect.h), applied to a pixbuf a decoder
 * handed back: TRUE when both sides are positive and within
 * GGAZE_IMAGE_MAX_SIDE / GGAZE_IMAGE_MAX_PIXELS; FALSE with p_err set
 * (may be NULL; G_IO_ERROR_NOT_SUPPORTED for "too large") otherwise. This
 * is the check of last resort -- the decode has been paid for by then --
 * for the formats whose declared size is not read up front (TIFF, ICO,
 * BMP, whatever else gdk-pixbuf knows; task sn4), and what keeps
 * pixbuf_util_to_texture()'s alpha copy from doubling an over-cap image.
 * Reads the pixbuf's size only, never its pixels. */
gboolean pixbuf_util_within_bounds(GdkPixbuf *p_pix, GError **p_err);

/* Decode a whole file's bytes through a GdkPixbufLoader, so the caller
 * decodes exactly the buffer it inspected (no path is reopened). The
 * loader keeps the module's options (a PNG's tEXt chunks come back through
 * gdk_pixbuf_get_option() as "tEXt::Key", exactly as they do from
 * gdk_pixbuf_new_from_file()). Returns a new ref on the pixbuf, or NULL
 * with p_err set -- also when the decoded size is over the caps
 * (pixbuf_util_within_bounds()). Not orientation-applied. (transfer
 * full) */
GdkPixbuf *pixbuf_util_decode_bytes(const guchar *p_buf, gsize u_len,
                                    GError **p_err);

/* Decode the image p_in delivers to a pixbuf that FITS i_max_px on both
 * sides: scaled down by the decoder when it is larger (aspect kept, the
 * long side exactly i_max_px, the short one rounded to nearest and at
 * least 1), left at its own size when it is not -- never enlarged, which
 * is where this differs from gdk_pixbuf_new_from_file_at_scale() and why
 * the thumbnail path uses it (task xn4: a 5x2 PNG was cached as 128x51).
 * The size is requested from a "size-prepared" handler, so a JPEG module
 * still decodes at a reduced DCT scale. The same handler sees the declared
 * size of EVERY format before the pixels and refuses one over detect.h's
 * caps (G_IO_ERROR_NOT_SUPPORTED) -- before the decode where the module
 * announces its size while it is still being fed (gdk-pixbuf 2.42's
 * incremental modules), after it where the decode happens in one piece at
 * the end (glycin, TIFF). The stream is read in chunks with p_cancel, so a
 * cancelled request stops at the next chunk; once the bytes are in, the
 * decode cannot be interrupted. Returns a new ref, or NULL with p_err set.
 * Not orientation-applied. (transfer full) */
GdkPixbuf *pixbuf_util_decode_stream_to_fit(GInputStream *p_in, int i_max_px,
                                            GCancellable *p_cancel,
                                            GError      **p_err);

/* The same decode, keeping the loader's GdkPixbufAnimation instead of its
 * pixbuf: every frame of a multi-frame GIF/WebP, with the timing. A still
 * comes back as a static animation (gdk_pixbuf_animation_is_static_image),
 * and so does an animated file whose gdk-pixbuf module cannot do frames;
 * the caller decides what to make of that. Returns a new ref, or NULL with
 * p_err set. (transfer full) */
GdkPixbufAnimation *pixbuf_util_decode_animation_bytes(const guchar *p_buf,
                                                       gsize         u_len,
                                                       GError      **p_err);

/* The frames of p_anim as textures, decoded here and now (call it from a
 * worker thread): returns the first frame, with a GgazeAnimation holding
 * the others, every frame's delay and the play count attached
 * (loader/animation.h), or -- when the decoder made a still of it after
 * all (a webp module without frame support, frames it could not read) --
 * that still with nothing attached. p_probe is what animation_probe() read
 * from the same bytes, checked against the budget by the caller
 * (animation_within_budget): its u_frames is how many frames to take and
 * its u_plays how many times they play -- read from the container rather
 * than from the iterator, because glycin's iterator loops for ever
 * whatever the file says, and so does webp-pixbuf-loader 0.2.7's
 * (measured; only gdk-pixbuf 2.42's own GIF iterator ends a play-once
 * file, and the walk never samples past the first play anyway).
 * Every texture owns its pixels (see pixbuf_util_to_texture). p_cancel is
 * checked between frames. Returns NULL with p_err set on cancel or when a
 * frame cannot be wrapped. (transfer full) */
GdkTexture *pixbuf_util_animation_to_texture(GdkPixbufAnimation   *p_anim,
                                             const GgazeAnimProbe *p_probe,
                                             GCancellable         *p_cancel,
                                             GError              **p_err);

G_END_DECLS

#endif /* GGAZE_PIXBUF_UTIL_H */
