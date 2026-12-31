#ifndef GGAZE_FILEOPS_H
#define GGAZE_FILEOPS_H

/*:*
 * ggaze — destructive file-operation policy (trash / delete / move / undo)
 *
 * The rules the d / D / m / u keys share, over the plain-C engines: which
 * files an action targets (the marked set, else the current file -- decided
 * ONCE, at key-press time, because the folder monitor can prune marks behind
 * a modal prompt); the "is the target still in this folder" guard that turns
 * a vanished file into a status line instead of a silent failure; advancing
 * the cursor only when the acted-on file really was current; the unified
 * undo; and the wording of every outcome. Extracted from window.c so it is
 * unit-testable with temp folders (tests/test_fileops.c) and so the window
 * is layout + routing. The only widget-side need is "say this", which comes
 * through one host op.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gio/gio.h>
#include <glib.h>

#include "mover.h"
#include "navigator.h"
#include "trash.h"
#include "undo.h"

G_BEGIN_DECLS

typedef struct FileOps FileOps;

/* Transient status line ("Trashed a.jpg — u to undo", "Undo failed: ..."). */
typedef void (*FileOpsReportFn)(gpointer p_host, const char *c_msg);

/* p_mover and p_undo are borrowed for the FileOps' lifetime. */
FileOps *fileops_new(Mover *p_mover, Undo *p_undo, FileOpsReportFn fn_report,
                     gpointer p_host);
void     fileops_delete(FileOps *p_fo);
void     fileops_set_hints(FileOps *p_fo, gboolean b_enabled);

/* The open folder: its navigator and trash (both borrowed; NULL when no
 * folder is open). Call on every open and before the navigator is freed. */
void fileops_set_folder(FileOps *p_fo, Navigator *p_nav, Trash *p_trash);

/* The files a marks-or-current action acts on: every marked file if any are
 * marked, else the current one. (transfer full: g_list_free_full with
 * g_object_unref) */
GList *fileops_capture_targets(FileOps *p_fo);

/* TRUE iff p_file still exists inside the open folder. */
gboolean fileops_target_still_in_folder(FileOps *p_fo, GFile *p_file);

/* TRUE iff navigator.current is one of p_files. */
gboolean fileops_files_include_current(FileOps *p_fo, GList *p_files);

/* `d`: bin the captured set. `D` (after any confirm): permanently delete
 * it. The one implementation of each, and neither makes the caller wait
 * for the disk: the files are removed on a worker thread, in key-press
 * order, and each is dimmed and stepped off (if it was current) from the
 * main loop as it lands; the outcome -- successes and failures -- is
 * reported once the set is through. A file already queued is not queued
 * again. A `d` target that is no longer in the folder is refused at once
 * ("Nothing trashed — the file is gone"). The trash takes the whole
 * captured set (the marks, else the current file) as ONE undo batch: `u`
 * brings all of it back, and the `u` after that the batch before it. */
void fileops_trash_async(FileOps *p_fo, GList *p_files);
void fileops_delete_files_async(FileOps *p_fo, GList *p_files);

/* Wait for the background removals started so far and apply their results
 * now. Before anything else touches the Trash engine (the worker borrows
 * it): fileops_undo and fileops_set_folder do it themselves; the window's
 * Empty Trash must. Also how a caller that needs the outcome at once (a
 * test) gets it. Returns at once when nothing is pending. */
void fileops_flush(FileOps *p_fo);

/* `m`: move the captured set to destination u_dest_idx, dim every listed
 * target that is no longer at its path, step off the current file if it is
 * one of those, record for undo and report -- the last two by what the
 * mover says it moved, so a target that was already gone is a failure, not
 * a move. TRUE iff the mover reported overall success. */
gboolean fileops_move(FileOps *p_fo, guint u_dest_idx, GList *p_files);

/* `u`: undo ONE step, the most recent across trash and move (unified), and
 * say what came back: "Restored IMG_0003.jpg from Trash", "Restored 5 images
 * from Trash", "Move undone". Repeated calls walk back: every `d` batch
 * still on the Trash's undo stack (trash.h), and the one move the mover
 * holds, in the order they happened. With nothing left it says "Nothing to
 * undo" -- or, when .Trash still holds files `u` cannot reach (binned before
 * the folder was opened, or older than the stack is deep), "Nothing more to
 * undo — N earlier files are still in .Trash".
 *
 * Every file of a step that will go back goes back; when some will not, the
 * status says both and names the first ("Restored 2 images from Trash, 1
 * failed: c.jpg: ...", "Undo failed: c.jpg: ..."). They stay undoable, but
 * step aside: the next `u` goes on with the earlier steps and the other
 * engine, and comes back to them last. */
void fileops_undo(FileOps *p_fo);

G_END_DECLS

#endif /* GGAZE_FILEOPS_H */
