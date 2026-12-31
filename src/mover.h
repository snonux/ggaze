#ifndef GGAZE_MOVER_H
#define GGAZE_MOVER_H

/*:*
 * ggaze — configurable move destinations with undo
 *
 * Holds an ordered list of destinations (SettingsPair: name + folder path)
 * read from GSettings, and a one-level undo of the last move. Plain-C.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "settings-pair.h"

#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct Mover Mover;

Mover *mover_new(void);
void   mover_delete(Mover *p_m);

void             mover_set_dests(Mover *p_m, const GPtrArray *p_dests);
const GPtrArray *mover_get_dests(Mover *p_m);

/* Move p_files into p_dest->c_value (creating it if needed), stopping at the
 * first file that will not move. Absolute paths are shared destinations.
 * ./subfolder paths resolve below each source file's parent, refusing
 * symlinks in the subfolder path. Records the move for mover_undo_last() --
 * what it moved, as soon as it moved at least one file, also when it then
 * failed. A call that moves NOTHING (refused destination, a file that will
 * not move) leaves the record of the previous move as it was: that move is
 * still what mover_undo_last() undoes. */
gboolean mover_move(Mover *p_m, GList *p_files, const SettingsPair *p_dest,
                    GError **p_err);

/* How many files the most recent mover_move() call actually moved: all of
 * them on success, those before the failing one otherwise, 0 before any
 * call. The one source for "what moved" -- a source file that is no longer
 * at its path proves nothing (it may have been gone before the call). */
guint mover_get_moved_count(Mover *p_m);

/* Move the files of the recorded move back to their original paths. Every
 * file is tried: one that will not go back (its name is taken again, it is
 * gone from the destination) does not stop the others, and stays recorded
 * for a later call.
 *
 * TRUE iff there was a recorded move and all of it is back. FALSE without
 * an error when there is nothing to undo; FALSE with p_err set to the FIRST
 * failure, prefixed with that file's name, when some file would not go
 * back. *p_undone / *p_failed (both optional) count the files that are back
 * and the ones that are not, on every return. */
gboolean mover_undo_last(Mover *p_m, guint *p_undone, guint *p_failed,
                         GError **p_err);
gboolean mover_can_undo(Mover *p_m);

/* Drop the recorded last-move undo state (so mover_can_undo() becomes FALSE)
 * without touching the configured destinations. Callers reopening a folder
 * use this to invalidate a move recorded against the folder just left, the
 * same way trash_new() gives that folder's Trash a fresh undo state. */
void mover_clear_last(Mover *p_m);

G_END_DECLS

#endif /* GGAZE_MOVER_H */
