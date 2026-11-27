/*:*
 * ggaze — unified-undo arbitration
 *
 * See undo.h: which of trash / move a press of `u` undoes.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/
#include "undo.h"

#include <glib.h>

/* The trash engine keeps a stack of batches and the mover one move, so the
 * order `u` walks back in is: the trash batches binned AFTER that move, the
 * move, then the trash batches from before it. One number says where the
 * move sits in the trash stack -- "which engine ran last" stopped being
 * enough the moment a second `u` could reach an older trash batch. */
struct Undo {
   guint u_trash_newer; /* trash batches recorded since the last move */
   /* The move undo was tried and failed, and no trash undo has failed
    * since: the trash batches from before the move go first. */
   gboolean b_move_failed;
};

Undo *
undo_new(void) {
   return (g_new0(Undo, 1));
}

void
undo_delete(Undo *p) {
   if (p == NULL) {
      return;
   }
   g_free(p);
}

/* A new action is the newest thing to undo, whatever failed before it. */
void
undo_record_trash(Undo *p) {
   g_return_if_fail(p != NULL);
   p->u_trash_newer++;
   p->b_move_failed = FALSE;
}

/* The mover holds ONE move: this one replaces whatever it held, and every
 * trash batch on the stack is now older than the move. */
void
undo_record_move(Undo *p) {
   g_return_if_fail(p != NULL);
   p->u_trash_newer = 0;
   p->b_move_failed = FALSE;
}

void
undo_reset(Undo *p) {
   g_return_if_fail(p != NULL);
   p->u_trash_newer = 0;
   p->b_move_failed = FALSE;
}

/* A trash undo takes the newest batch off the top of the trash stack either
 * way -- restored, or, when it failed, with what would not go back moved to
 * the bottom -- so one batch fewer is newer than the move. A failed trash
 * undo also gives a failed move its turn again: with both engines stuck
 * they alternate instead of one hiding the other.
 *
 * A move undo was only chosen with no newer trash batch left to restore,
 * so a count still above zero is stale (the trash stack is bounded, Empty
 * Trash) and is dropped. When it failed, the mover still holds what would
 * not go back and still "can" undo: it steps aside for the trash batches. */
void
undo_note_done(Undo *p, UndoKind e_kind, gboolean b_ok) {
   g_return_if_fail(p != NULL);
   if (e_kind == GGAZE_UNDO_TRASH) {
      if (p->u_trash_newer > 0) {
         p->u_trash_newer--;
      }
      if (!b_ok) {
         p->b_move_failed = FALSE;
      }
   } else if (e_kind == GGAZE_UNDO_MOVE) {
      p->u_trash_newer = 0;
      p->b_move_failed = !b_ok;
   }
}

/* Decision P, most recent first: the trash batches newer than the move,
 * the move, the trash batches older than it -- always subject to what the
 * engines themselves can still undo, so a within-session sequence like
 * "move then trash, undo (undoes trash), undo (undoes the move)" works
 * rather than the second `u` silently doing nothing.
 *
 * The exception is a move undo that has just FAILED: the mover still "can"
 * undo (it keeps the files that would not go back, for a retry), so it was
 * chosen again on every press and the trash batches from before it were
 * unreachable behind it. Those go first; the move is retried when the trash
 * engine has nothing more, or has itself just failed. (A stuck TRASH batch
 * needs no such rule here: the trash engine moves it to the bottom of its
 * own stack, see undo_note_done.) */
UndoKind
undo_choose(const Undo *p, gboolean b_trash_can, gboolean b_move_can) {
   g_return_val_if_fail(p != NULL, GGAZE_UNDO_NONE);
   gboolean b_trash_first = (p->u_trash_newer > 0 || p->b_move_failed);
   if (b_trash_first && b_trash_can) {
      return (GGAZE_UNDO_TRASH);
   }
   if (b_move_can) {
      return (GGAZE_UNDO_MOVE);
   }
   if (b_trash_can) {
      return (GGAZE_UNDO_TRASH);
   }
   return (GGAZE_UNDO_NONE);
}
