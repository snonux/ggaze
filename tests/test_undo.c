/* test_undo.c — unified-undo arbitration unit test (plain-C, no display). */
#include "undo.h"

#include <glib.h>

static void
test_undo_choose_prefers_recent(void) {
   Undo *u = undo_new();
   /* Nothing recorded yet: falls back to whichever engine can. */
   g_assert_cmpint(undo_choose(u, FALSE, FALSE), ==, GGAZE_UNDO_NONE);
   g_assert_cmpint(undo_choose(u, TRUE, FALSE), ==, GGAZE_UNDO_TRASH);
   g_assert_cmpint(undo_choose(u, FALSE, TRUE), ==, GGAZE_UNDO_MOVE);

   /* Most-recent wins when its engine can still undo. */
   undo_record_trash(u);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_record_move(u);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);

   /* Most-recent's engine exhausted -> fall back to the other. */
   undo_record_move(u);
   g_assert_cmpint(undo_choose(u, TRUE, FALSE), ==, GGAZE_UNDO_TRASH);
   undo_record_trash(u);
   g_assert_cmpint(undo_choose(u, FALSE, TRUE), ==, GGAZE_UNDO_MOVE);
   undo_delete(u);
}

static void
test_undo_reset(void) {
   Undo *u = undo_new();
   undo_record_move(u);
   undo_reset(u);
   /* After reset, neither is preferred: falls back to capability. */
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);
   g_assert_cmpint(undo_choose(u, TRUE, FALSE), ==, GGAZE_UNDO_TRASH);
   g_assert_cmpint(undo_choose(u, FALSE, FALSE), ==, GGAZE_UNDO_NONE);
   undo_delete(u);
}

/* decision P within-session sequence: move then trash, undo (trash), undo
 * (move) -- the second undo must not be silently skipped. */
static void
test_undo_move_then_trash_sequence(void) {
   Undo *u = undo_new();
   undo_record_move(u);
   undo_record_trash(u); /* trash now most recent */
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, TRUE); /* first undo (trash) done */
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);
   undo_delete(u);
}

/* ho4: the trash engine keeps a stack of batches, so "which one ran last"
 * is no longer enough -- after the newest trash batch is undone, the one
 * before it may still be newer than the move. The coordinator counts the
 * trash batches recorded since the move: those go first, then the move,
 * then the trash batches from before it. */
static void
test_undo_walks_back_in_order(void) {
   Undo *u = undo_new();
   /* Recorded as T1, M, T2, T3; undone as T3, T2, M, T1. */
   undo_record_trash(u);
   undo_record_move(u);
   undo_record_trash(u);
   undo_record_trash(u);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, TRUE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, TRUE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);
   undo_note_done(u, GGAZE_UNDO_MOVE, TRUE);
   g_assert_cmpint(undo_choose(u, TRUE, FALSE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, TRUE);
   g_assert_cmpint(undo_choose(u, FALSE, FALSE), ==, GGAZE_UNDO_NONE);

   /* A newer trash batch the engine no longer holds (its stack is bounded,
    * Empty Trash) does not block the move: the engines' own answers win. */
   undo_record_move(u);
   undo_record_trash(u);
   g_assert_cmpint(undo_choose(u, FALSE, TRUE), ==, GGAZE_UNDO_MOVE);
   undo_delete(u);
}

/* A move undo that failed steps aside for the trash batches from before
 * it -- all of them, as long as they come back -- and is retried when the
 * trash engine has nothing more, or has itself just failed. */
static void
test_undo_stuck_move_lets_older_trash_through(void) {
   Undo *u = undo_new();
   /* Recorded as T1, T2, M; M is stuck: undone as T2, T1, then M again. */
   undo_record_trash(u);
   undo_record_trash(u);
   undo_record_move(u);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);
   undo_note_done(u, GGAZE_UNDO_MOVE, FALSE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, TRUE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, TRUE);
   g_assert_cmpint(undo_choose(u, FALSE, TRUE), ==, GGAZE_UNDO_MOVE);

   /* A trash undo that fails as well gives the move its turn again, so
    * two stuck engines alternate. */
   undo_note_done(u, GGAZE_UNDO_MOVE, FALSE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, FALSE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);
   undo_delete(u);
}

/* nn4: an engine whose undo failed still "can" undo (it keeps the file that
 * would not go back), and used to be chosen again on every press, hiding
 * the other engine behind it. It steps aside once -- only for an engine
 * that can undo -- and a new action or a successful undo forgets the
 * failure. */
static void
test_undo_failed_engine_steps_aside(void) {
   Undo *u = undo_new();
   undo_record_move(u);
   undo_record_trash(u);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, FALSE); /* stuck */
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);
   /* Nothing else to undo: the stuck engine is retried, not skipped. */
   g_assert_cmpint(undo_choose(u, TRUE, FALSE), ==, GGAZE_UNDO_TRASH);

   /* Both stuck: they take turns. */
   undo_note_done(u, GGAZE_UNDO_MOVE, FALSE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_TRASH, FALSE);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);

   /* A successful undo spends the record, like undo_reset. */
   undo_note_done(u, GGAZE_UNDO_MOVE, TRUE);
   g_assert_cmpint(undo_choose(u, TRUE, FALSE), ==, GGAZE_UNDO_TRASH);

   /* A new action is the newest thing to undo, whatever failed before. */
   undo_note_done(u, GGAZE_UNDO_TRASH, FALSE);
   undo_record_trash(u);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_TRASH);
   undo_note_done(u, GGAZE_UNDO_MOVE, FALSE);
   undo_reset(u);
   g_assert_cmpint(undo_choose(u, TRUE, TRUE), ==, GGAZE_UNDO_MOVE);
   undo_delete(u);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/undo/choose_prefers_recent",
                   test_undo_choose_prefers_recent);
   g_test_add_func("/undo/reset", test_undo_reset);
   g_test_add_func("/undo/move_then_trash_sequence",
                   test_undo_move_then_trash_sequence);
   g_test_add_func("/undo/walks_back_in_order", test_undo_walks_back_in_order);
   g_test_add_func("/undo/stuck_move_lets_older_trash_through",
                   test_undo_stuck_move_lets_older_trash_through);
   g_test_add_func("/undo/failed_engine_steps_aside",
                   test_undo_failed_engine_steps_aside);
   return (g_test_run());
}