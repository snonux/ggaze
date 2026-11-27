#ifndef GGAZE_TRASH_H
#define GGAZE_TRASH_H

/*:*
 * ggaze — local ./Trash bin
 *
 * Moves files into <shoot_dir>/.Trash/ (created lazily, collision-suffixed
 * -1/-2/...) and keeps a bounded stack of the batches binned, so repeated
 * `u` restores walk back batch by batch. `D` permanently unlinks. Never
 * touches the system trash. Plain-C, no GtkWidget, unit-testable. See
 * docs/architecture.md "trash" + docs/PLAN.md decisions #5/#6.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct Trash Trash;

/* How many batches the undo walks back through. A batch is what one `d`
 * binned: one file, or a whole marked set. Past this the OLDEST batch is
 * forgotten -- its files stay in .Trash, only `u` no longer reaches them --
 * so a long culling session cannot grow the record without bound. */
#define GGAZE_TRASH_UNDO_MAX 64

/* .Trash lives at <p_shoot_dir>/.Trash. Refs p_shoot_dir. */
Trash *trash_new(GFile *p_shoot_dir);
void   trash_delete(Trash *p_t); /* g_object_unref-style destructor */

/* Move p_file into .Trash (lazy create, collision suffix -1/-2). Records the
 * move -- as a new undo batch of one, on top of the batches binned before
 * it -- so trash_restore_last() can undo it. Returns TRUE on success. */
gboolean trash_bin(Trash *p_t, GFile *p_file, GError **p_err);

/* The same, as one more file of the batch the last trash_bin started: the
 * undo then restores all of them (a multi-selection binned with one `d`).
 * With no such batch on top any more (a restore or an Empty Trash came in
 * between) it starts a batch of its own. */
gboolean trash_bin_more(Trash *p_t, GFile *p_file, GError **p_err);

/* Permanently delete p_file (unlink). Not undoable; stateless (no Trash). */
gboolean trash_permanently_delete(GFile *p_file, GError **p_err);

/* Move the NEWEST batch still on the undo stack (one file, or everything
 * trash_bin_more added to it) back to its original paths, and take it off
 * the stack: the next call restores the batch binned before it. Every file
 * of the batch is tried: one that will not go back (its name is taken
 * again, its binned copy is gone) does not stop the others. What would not
 * go back stays restorable, as the OLDEST batch: later calls go on with the
 * batches before it and retry it last, so one stuck file never hides them.
 *
 * TRUE iff there was a batch and all of it is back. FALSE without an error
 * when there is nothing to undo; FALSE with p_err set to the FIRST failure,
 * prefixed with that file's name, when some file would not go back.
 * *p_restored (optional) gets the original paths of the files that are back,
 * in bin order (transfer full: g_list_free_full with g_object_unref), and
 * *p_failed (optional) how many are not -- both on every return. */
gboolean trash_restore_last(Trash *p_t, GList **p_restored, guint *p_failed,
                            GError **p_err);

/* TRUE while a batch is left on the undo stack. FALSE does not mean .Trash
 * is empty: files binned in an earlier session, or pushed out of the bounded
 * stack, are still there (trash_count). */
gboolean trash_can_undo(Trash *p_t);

/* Permanently delete every file in the folder's .Trash (the "Empty Trash"
 * menu action). TRUE only when ALL of it is gone: the whole undo stack is
 * cleared then. It stops at the first failure -- a file that will not be
 * deleted, or the directory listing itself failing part-way -- and returns
 * FALSE with p_err set; *p_deleted counts the files removed either way, and
 * the undo keeps exactly the files that are still in .Trash, so `u` can
 * bring them back.
 *
 * A missing .Trash is an empty one (TRUE, 0 deleted). A .Trash that is not
 * a real directory -- a symlink above all, whose TARGET's files this would
 * delete -- is refused like trash_bin refuses it: FALSE,
 * G_IO_ERROR_NOT_DIRECTORY, nothing deleted and the undo left as it was. */
gboolean trash_empty(Trash *p_t, guint *p_deleted, GError **p_err);

/* Number of files currently in the folder's .Trash: 0 when it is absent,
 * and 0 when it is not a real directory (what trash_empty would refuse) or
 * cannot be listed. When the listing fails part-way the result is what was
 * counted until then -- a LOWER BOUND (the failure is logged): good enough
 * for a prompt or a status line, never proof that .Trash holds no more. */
guint trash_count(Trash *p_t);

G_END_DECLS

#endif /* GGAZE_TRASH_H */