#ifndef GGAZE_JPEG_H
#define GGAZE_JPEG_H

/*:*
 * ggaze — scaled JPEG decoding
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>

G_BEGIN_DECLS

/* Owned upright thumbnail, or NULL to fall back to the guarded stream path. */
GdkPixbuf *jpeg_thumbnail(const guint8 *p_buf, gsize u_len, int i_max_px,
                          GCancellable *p_cancel);

G_END_DECLS
#endif /* GGAZE_JPEG_H */
