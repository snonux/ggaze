#ifndef GGAZE_UNDO_H
#define GGAZE_UNDO_H

/*:*
 * ggaze — unified-undo arbitration
 *
 * Decides which destructive engine (Trash or Mover) a press of `u`
 * (win.undo) should undo, so a single key walks back through the trashes
 * and the move, most recent first, without the caller knowing either
 * engine. The engines keep their own undo state -- trash.c a bounded stack
 * of batches, mover.c the one last move; this coordinator only owns the
 * ORDER between them: how many trash batches are newer than the move
 * (decision P: one unified undo, no shared engine module).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
   GGAZE_UNDO_NONE = 0, /* neither engine has anything to undo */
   GGAZE_UNDO_TRASH,    /* restore the newest trash batch (`d`) */
   GGAZE_UNDO_MOVE      /* take the last move back (`m`) */
} UndoKind;

typedef struct Undo Undo;

Undo *undo_new(void);
void  undo_delete(Undo *p);

/* Record that a trash BATCH (one `d`: a file or a whole marked set -- once
 * per batch, not per file) or a move just reached the disk, or clear the
 * record (on folder (re)open, which resets both engines' undo state
 * together, and after Empty Trash). */
void undo_record_trash(Undo *p);
void undo_record_move(Undo *p);
void undo_reset(Undo *p);

/* Tell the coordinator how the undo it chose went: e_kind's engine put
 * everything back (b_ok) or kept something it could not (!b_ok; the engine
 * can still undo, for a retry). Every undo_choose() that is acted on must
 * be followed by this: it is what moves the order on to the next step, and
 * what keeps one unrestorable file from hiding the other engine's undo
 * behind it. */
void undo_note_done(Undo *p, UndoKind e_kind, gboolean b_ok);

/* Decide which engine a `u` should undo, most recent first: the trash
 * batches recorded after the move, then the move, then the trash batches
 * from before it -- whichever of those its engine can still undo. A move
 * whose undo failed steps aside for the older trash batches and is retried
 * after them. Returns GGAZE_UNDO_NONE when neither engine can.
 * b_trash_can / b_move_can are the engines' own can_undo() results. */
UndoKind undo_choose(const Undo *p, gboolean b_trash_can, gboolean b_move_can);

G_END_DECLS

#endif /* GGAZE_UNDO_H */
