#ifndef GGAZE_BATCH_EXPORT_H
#define GGAZE_BATCH_EXPORT_H

/*:*
 * ggaze — selection to JPEG dialog
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gtk/gtk.h>

#include "enhance-ctrl.h"

G_BEGIN_DECLS

/* Snapshot the eligible files and current preset strengths. The returned
 * toplevel is GTK-owned. NULL when no selected photo matches the input type. */
GtkWindow *batch_export_new(GtkWindow *p_parent, GList *p_files,
                            EnhanceCtrl *p_ctrl, gboolean b_raw);

G_END_DECLS

#endif /* GGAZE_BATCH_EXPORT_H */
