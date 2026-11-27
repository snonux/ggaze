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
   undo_reset(u); /* first undo (trash) done; move still undoable */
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
   g_test_add_func("/undo/failed_engine_steps_aside",
                   test_undo_failed_engine_steps_aside);
   return (g_test_run());
}