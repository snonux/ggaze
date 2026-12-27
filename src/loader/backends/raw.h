#ifndef GGAZE_RAW_H
#define GGAZE_RAW_H

/*:*
 * ggaze — camera RAW backend
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "info.h"
#include "loader/loader.h"

G_BEGIN_DECLS

/* Only the progress callback and thumbnail callers see the embedded JPEG.
 * The final texture is always developed from sensor data. */
GdkTexture *raw_load(GFile *p_file, GCancellable *p_cancel,
                     LoaderProgressCb p_progress, gpointer p_progress_data,
                     GError **p_err);
GdkPixbuf  *raw_preview(GFile *p_file, int i_max_px, GCancellable *p_cancel);

/* Stored crop dimensions before orientation, optionally filling a new
 * info card. Does not unpack the sensor data. */
gboolean raw_read_info(GFile *p_file, int *p_w, int *p_h, GgazeInfo *p_info);

G_END_DECLS

#endif /* GGAZE_RAW_H */
