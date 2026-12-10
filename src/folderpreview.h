#ifndef GGAZE_FOLDERPREVIEW_H
#define GGAZE_FOLDERPREVIEW_H

/*:*
 * ggaze — which image a folder cell previews
 *
 * A folder cell shows one image from inside the folder: the first image
 * directly in it, in the same sort (and with the same RAW-sidecar hiding)
 * as the grid. When the folder has no image of its own, its sub-folders
 * are walked depth-first, in name order, until one is found. Dot-folders
 * (.Trash) and dotfiles are left out, the same as the navigator's listing.
 *
 * The walk is bounded. A directory is never entered twice (device + inode,
 * so a symlink cycle ends), and it stops after GGAZE_FOLDERPREVIEW_MAX_DEPTH
 * levels below the folder or GGAZE_FOLDERPREVIEW_MAX_DIRS directories,
 * counting the folder itself. Past either bound the preview is simply
 * absent: the cell keeps its folder icon.
 *
 * Call off the main thread. It only enumerates; the thumbnail of the file
 * it returns is the ordinary per-image thumbnail.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "ggaze-enums.h"

#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

/* How many levels BELOW the folder a search still enters. The folder
 * itself is level 0; an image in a sub-folder nested this deep is still
 * a preview, one level further is not. */
#define GGAZE_FOLDERPREVIEW_MAX_DEPTH 8

/* How many directories one search will enter, the folder itself included.
 * The next one is left alone, so a very wide tree keeps the folder icon
 * rather than walking the disk. */
#define GGAZE_FOLDERPREVIEW_MAX_DIRS 256

/* The preview image of p_dir (transfer full), or NULL when the folder has
 * none, cannot be read, is not a directory, or p_cancel (nullable) fires.
 * e_sort and b_hide_raw are the navigator's: the image a folder cell
 * shows is the one opening that folder would put first. */
GFile *folderpreview_find(GFile *p_dir, GgazeSort e_sort, gboolean b_hide_raw,
                          GCancellable *p_cancel);

G_END_DECLS

#endif /* GGAZE_FOLDERPREVIEW_H */
