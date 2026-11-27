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

struct Undo {
   UndoKind e_last;   /* the engine that acted most recently */
   UndoKind e_failed; /* the engine whose undo was tried last and failed */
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
   p->e_last   = GGAZE_UNDO_TRASH;
   p->e_failed = GGAZE_UNDO_NONE;
}

void
undo_record_move(Undo *p) {
   g_return_if_fail(p != NULL);
   p->e_last   = GGAZE_UNDO_MOVE;
   p->e_failed = GGAZE_UNDO_NONE;
}

void
undo_reset(Undo *p) {
   g_return_if_fail(p != NULL);
   p->e_last   = GGAZE_UNDO_NONE;
   p->e_failed = GGAZE_UNDO_NONE;
}

/* A successful undo spends the "most recent" record, as undo_reset does;
 * a failed one keeps it (the engine still holds what would not go back)
 * and is remembered, so undo_choose can step past that engine once. */
void
undo_note_done(Undo *p, UndoKind e_kind, gboolean b_ok) {
   g_return_if_fail(p != NULL);
   if (b_ok) {
      undo_reset(p);
   } else {
      p->e_failed = e_kind;
   }
}

/* Decision P: honour the most-recent kind when its engine can still undo;
 * otherwise fall back to whichever engine can, so a within-session sequence
 * like "move then trash, undo (undoes trash), undo (undoes the move)" works
 * rather than the second `u` silently doing nothing.
 *
 * The exception is an engine whose undo has just FAILED: it still "can"
 * undo (it keeps the files that would not go back, for a retry), so it was
 * chosen again on every press and the other engine's undo was unreachable
 * behind it. The other engine goes first once; if that fails as well the
 * two take turns, and with nothing else to undo the failed one is simply
 * retried. */
UndoKind
undo_choose(const Undo *p, gboolean b_trash_can, gboolean b_move_can) {
   g_return_val_if_fail(p != NULL, GGAZE_UNDO_NONE);
   gboolean b_trash_first = (p->e_last == GGAZE_UNDO_TRASH);
   if (p->e_failed == GGAZE_UNDO_TRASH && b_move_can) {
      b_trash_first = FALSE;
   } else if (p->e_failed == GGAZE_UNDO_MOVE && b_trash_can) {
      b_trash_first = TRUE;
   }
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
