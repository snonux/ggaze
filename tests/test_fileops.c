/*:*
 * ggaze — fileops unit test (no display)
 *
 * Drives the trash / delete / move / undo policy over a real temp folder
 * with a fake report sink: targets are the marks else the current file; a
 * trash advances only when the victim was current and reports with the
 * undo hint; a vanished target is refused out loud; delete reports; a move
 * dims what moved, records the undo and reports partial failures; undo
 * picks the most recent engine and says "Nothing to undo" otherwise.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "fileops.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>

#include "mover.h"
#include "navigator.h"
#include "trash.h"
#include "undo.h"
#include "wait_until.h"

/* --- fixture ------------------------------------------------------------- */

typedef struct {
   char      *c_dir;
   char      *c_dest;
   GFile     *p_dir;
   Navigator *p_nav;
   Trash     *p_trash;
   Mover     *p_mover;
   Undo      *p_undo;
   FileOps   *p_fo;
   char      *c_last; /* last reported status */
} Fx;

static void
_report(gpointer p_host, const char *c_msg) {
   Fx *p_fx = (Fx *)p_host;
   g_free(p_fx->c_last);
   p_fx->c_last = g_strdup(c_msg);
}

static void
touch(const char *c_dir, const char *c_name) {
   char *c_path = g_build_filename(c_dir, c_name, NULL);
   g_assert_true(g_file_set_contents(c_path, "x", 1, NULL));
   g_free(c_path);
}

static gboolean
exists(const char *c_dir, const char *c_name) {
   char    *c_path = g_build_filename(c_dir, c_name, NULL);
   gboolean b      = g_file_test(c_path, G_FILE_TEST_EXISTS);
   g_free(c_path);
   return (b);
}

static void
rm_rf(const char *c_dir) {
   GDir *p_d = g_dir_open(c_dir, 0, NULL);
   if (p_d != NULL) {
      const char *c_n;
      while ((c_n = g_dir_read_name(p_d)) != NULL) {
         char *c_p = g_build_filename(c_dir, c_n, NULL);
         if (g_file_test(c_p, G_FILE_TEST_IS_DIR)) {
            rm_rf(c_p);
         } else {
            g_unlink(c_p);
         }
         g_free(c_p);
      }
      g_dir_close(p_d);
   }
   g_rmdir(c_dir);
}

/* a.jpg b.jpg c.jpg; current = a.jpg; one move destination. */
static void
fx_setup(Fx *p_fx) {
   p_fx->c_dir  = g_dir_make_tmp("ggaze-fileops-XXXXXX", NULL);
   p_fx->c_dest = g_dir_make_tmp("ggaze-fileops-dest-XXXXXX", NULL);
   touch(p_fx->c_dir, "a.jpg");
   touch(p_fx->c_dir, "b.jpg");
   touch(p_fx->c_dir, "c.jpg");
   p_fx->p_dir   = g_file_new_for_path(p_fx->c_dir);
   p_fx->p_nav   = navigator_new(p_fx->p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   p_fx->p_trash = trash_new(p_fx->p_dir);
   p_fx->p_mover = mover_new();
   p_fx->p_undo  = undo_new();
   GPtrArray *p_dests = settings_pair_array_new();
   g_ptr_array_add(p_dests, settings_pair_new("keep", p_fx->c_dest));
   mover_set_dests(p_fx->p_mover, p_dests);
   g_ptr_array_unref(p_dests);
   p_fx->p_fo = fileops_new(p_fx->p_mover, p_fx->p_undo, _report, p_fx);
   fileops_set_folder(p_fx->p_fo, p_fx->p_nav, p_fx->p_trash);
}

static void
fx_teardown(Fx *p_fx) {
   fileops_delete(p_fx->p_fo);
   undo_delete(p_fx->p_undo);
   mover_delete(p_fx->p_mover);
   trash_delete(p_fx->p_trash);
   navigator_delete(p_fx->p_nav);
   g_object_unref(p_fx->p_dir);
   rm_rf(p_fx->c_dir);
   rm_rf(p_fx->c_dest);
   g_free(p_fx->c_dir);
   g_free(p_fx->c_dest);
   g_free(p_fx->c_last);
}

static GFile *
nav_file(Fx *p_fx, guint u_idx) {
   return (navigator_get_file(p_fx->p_nav, u_idx));
}

/* --- tests --------------------------------------------------------------- */

/* The window's `d` / `D`: the disk work runs on a worker and is applied
 * from the main loop -- here by the flush -- file by file, with the same
 * outcome as the synchronous calls: dimmed, advanced past, reported. A
 * file already queued is not queued twice, `u` waits for a trash still in
 * flight, and a removed entry keeps its place in the listing across a
 * rescan until a refresh forgets it. */
static void
test_async_trash_and_delete(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   GFile *p_b = g_object_ref(nav_file(&fx, 1));
   GList  t_a = {p_a, NULL, NULL};
   GList  t_b = {p_b, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   fileops_trash_async(fx.p_fo, &t_a); /* key repeat: ignored */
   fileops_flush(fx.p_fo);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   g_assert_cmpstr(fx.c_last, ==, "Trashed a.jpg — u to undo");

   /* The placeholder stays first across a rescan (it used to move to the
    * end of the listing). */
   navigator_rescan(fx.p_nav);
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 3);
   g_assert_true(g_file_equal(nav_file(&fx, 0), p_a));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);

   fileops_trash_async(fx.p_fo, &t_b);
   fileops_undo(fx.p_fo); /* flushes, then restores b.jpg */
   g_assert_true(exists(fx.c_dir, "b.jpg"));
   g_assert_cmpstr(fx.c_last, ==, "Restored from Trash");
   g_assert_false(navigator_is_removed(fx.p_nav, p_b));

   /* A multi-selection goes to the bin as one batch: every file dimmed,
    * and one `u` brings all of them back. */
   GList *p_both = g_list_prepend(NULL, g_object_ref(nav_file(&fx, 2)));
   p_both        = g_list_prepend(p_both, g_object_ref(p_b));
   fileops_trash_async(fx.p_fo, p_both);
   g_list_free_full(p_both, g_object_unref);
   fileops_flush(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Trashed 2 files — u to undo");
   g_assert_false(exists(fx.c_dir, "b.jpg"));
   g_assert_false(exists(fx.c_dir, "c.jpg"));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 0);
   fileops_undo(fx.p_fo);
   g_assert_true(exists(fx.c_dir, "b.jpg"));
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 2);

   GList *p_files = g_list_prepend(NULL, g_object_ref(p_b));
   p_files        = g_list_prepend(p_files, g_object_ref(nav_file(&fx, 2)));
   fileops_delete_files_async(fx.p_fo, p_files);
   g_list_free_full(p_files, g_object_unref);
   fileops_flush(fx.p_fo);
   g_assert_false(exists(fx.c_dir, "b.jpg"));
   g_assert_false(exists(fx.c_dir, "c.jpg"));
   g_assert_cmpstr(fx.c_last, ==, "Deleted 2 files permanently (no undo)");
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 3); /* placeholders */
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 0);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, -1);

   navigator_refresh(fx.p_nav); /* Ctrl+r: the placeholders go */
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 0);
   g_object_unref(p_a);
   g_object_unref(p_b);
   fx_teardown(&fx);
}

/* How many single-file jobs the drain-tick stress queues (kn4). */
#define STRESS_JOBS 2000

static gboolean
nothing_remains(gpointer p_data) {
   Fx *p_fx = (Fx *)p_data;
   return (navigator_get_remaining(p_fx->p_nav) == 0);
}

/* kn4: what the running app does and no other case here did -- results
 * applied by the 10 ms drain tick from the main loop, never by
 * fileops_flush. The flush waits for the worker to leave its loop before it
 * frees anything; the tick does not, so it is the only path on which a job
 * is freed while the worker may still be inside _job_run. That used to be a
 * use-after-free: after pushing a job's LAST result the worker stepped its
 * loop with p_it->next, a node the main thread had by then freed. Every job
 * here has one file, so every push is a last one.
 *
 * The window is a few instructions wide, so this is a probabilistic guard
 * for the sanitizer lane rather than a deterministic one: what it pins on
 * every lane is that 2000 jobs applied by the tick all land -- each file in
 * the bin, each cell dimmed, nothing left running. */
static void
test_async_jobs_applied_by_the_drain_tick(void) {
   Fx fx = {0};
   fx_setup(&fx);
   for (guint u = 0; u < STRESS_JOBS; u++) {
      char *c_name = g_strdup_printf("s%04u.jpg", u);
      touch(fx.c_dir, c_name);
      g_free(c_name);
   }
   navigator_rescan(fx.p_nav);
   guint u_n = navigator_get_count(fx.p_nav);
   g_assert_cmpuint(u_n, ==, STRESS_JOBS + 3);

   for (guint u = 0; u < u_n; u++) {
      GList t_one = {nav_file(&fx, u), NULL, NULL};
      fileops_trash_async(fx.p_fo, &t_one); /* one job per file */
   }
   gboolean b_done =
      ggtest_wait_until(nothing_remains, &fx, 60 * G_USEC_PER_SEC);
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 0);
   g_assert_true(b_done);

   g_assert_cmpuint(navigator_get_removed_count(fx.p_nav), ==, u_n);
   g_assert_cmpuint(trash_count(fx.p_trash), ==, u_n);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_false(exists(fx.c_dir, "s1999.jpg"));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, -1);
   g_assert_cmpstr(fx.c_last, ==, "Trashed s1999.jpg — u to undo");
   fx_teardown(&fx);
}

/* Block until the worker has taken c_name off the disk, WITHOUT iterating
 * the main context: the drain tick must not get to apply the result, which
 * is the gap ln4 is about. */
static void
wait_gone_unapplied(const char *c_dir, const char *c_name) {
   gint64 i_deadline = g_get_monotonic_time() +
                       (gint64)(30 * G_USEC_PER_SEC * ggtest_wait_scale());
   while (exists(c_dir, c_name) && g_get_monotonic_time() < i_deadline) {
      g_usleep(200);
   }
   g_assert_false(exists(c_dir, c_name));
}

/* ln4: the folder is re-read (the monitor's debounced rescan, a script
 * finishing) in the gap after the worker renamed a file into the bin and
 * before the main thread applied that result. The file was then neither on
 * disk nor in the removed set, so the rescan dropped its cell -- the grid
 * reflowed, against "trash / delete keep the grid in place" -- and the
 * apply added a file that was no longer listed to the removed set: 3 files
 * read "count 2, removed 1, remaining 1", with a.jpg back at the END of the
 * listing after the next rescan. The navigator now knows which files are on
 * their way out and keeps such a one as a placeholder where it was. */
static void
test_rescan_before_apply_keeps_placeholder(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   GList  t_a = {p_a, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   wait_gone_unapplied(fx.c_dir, "a.jpg");
   navigator_rescan(fx.p_nav); /* in the gap */
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 3);
   g_assert_true(g_file_equal(nav_file(&fx, 0), p_a));
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 2);

   fileops_flush(fx.p_fo); /* the apply: same outcome as without a rescan */
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 3);
   g_assert_true(g_file_equal(nav_file(&fx, 0), p_a));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 2);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   g_assert_cmpstr(fx.c_last, ==, "Trashed a.jpg — u to undo");
   navigator_rescan(fx.p_nav); /* and it stays put from here on */
   g_assert_true(g_file_equal(nav_file(&fx, 0), p_a));

   fileops_undo(fx.p_fo);
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_false(navigator_is_removed(fx.p_nav, p_a));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 3);
   g_object_unref(p_a);
   fx_teardown(&fx);
}

/* The one-image folder of the same race: "count 0, removed 1" made the
 * remaining count 4294967295, so the window never showed its "All images
 * trashed" page. */
static void
test_rescan_before_apply_last_image(void) {
   Fx fx = {0};
   fx_setup(&fx);
   char *c_b = g_build_filename(fx.c_dir, "b.jpg", NULL);
   char *c_c = g_build_filename(fx.c_dir, "c.jpg", NULL);
   g_assert_cmpint(g_unlink(c_b), ==, 0);
   g_assert_cmpint(g_unlink(c_c), ==, 0);
   g_free(c_b);
   g_free(c_c);
   navigator_rescan(fx.p_nav); /* a.jpg is the folder's only image */
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 1);

   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   GList  t_a = {p_a, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   wait_gone_unapplied(fx.c_dir, "a.jpg");
   navigator_rescan(fx.p_nav); /* in the gap */
   fileops_flush(fx.p_fo);
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 1); /* placeholder */
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, -1);
   g_object_unref(p_a);
   fx_teardown(&fx);
}

static void
test_capture_targets(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList *p_t = fileops_capture_targets(fx.p_fo);
   g_assert_cmpuint(g_list_length(p_t), ==, 1);
   g_assert_true(g_file_equal(G_FILE(p_t->data), nav_file(&fx, 0)));
   g_list_free_full(p_t, g_object_unref);
   navigator_toggle_mark(fx.p_nav, nav_file(&fx, 1));
   navigator_toggle_mark(fx.p_nav, nav_file(&fx, 2));
   p_t = fileops_capture_targets(fx.p_fo);
   g_assert_cmpuint(g_list_length(p_t), ==, 2);
   g_assert_true(fileops_files_include_current(fx.p_fo, p_t) == FALSE);
   g_list_free_full(p_t, g_object_unref);
   fx_teardown(&fx);
}

static void
test_trash_advances_and_reports(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   fileops_trash(fx.p_fo, p_a);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   g_assert_cmpstr(fx.c_last, ==, "Trashed a.jpg — u to undo");

   /* Trashing a non-current file does not move the cursor. */
   GFile *p_c = g_object_ref(nav_file(&fx, 2));
   fileops_trash(fx.p_fo, p_c);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);

   /* A target that vanished behind a prompt is refused out loud. */
   fileops_trash(fx.p_fo, p_a);
   g_assert_cmpstr(fx.c_last, ==, "Nothing trashed — the file is gone");

   fileops_undo(fx.p_fo); /* restores c.jpg (most recent) */
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   g_assert_cmpstr(fx.c_last, ==, "Restored from Trash");
   g_object_unref(p_a);
   g_object_unref(p_c);
   fx_teardown(&fx);
}

static void
test_delete_reports(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList *p_t = fileops_capture_targets(fx.p_fo); /* a.jpg (current) */
   fileops_delete_files(fx.p_fo, p_t);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_cmpstr(fx.c_last, ==, "Deleted a.jpg permanently (no undo)");
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   /* Deleting it again fails and says so. */
   fileops_delete_files(fx.p_fo, p_t);
   g_assert_cmpstr(fx.c_last, ==, "Delete failed for 1 file");
   g_list_free_full(p_t, g_object_unref);
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Nothing to undo");
   fx_teardown(&fx);
}

static void
test_move_and_undo(void) {
   Fx fx = {0};
   fx_setup(&fx);
   navigator_toggle_mark(fx.p_nav, nav_file(&fx, 0));
   navigator_toggle_mark(fx.p_nav, nav_file(&fx, 1));
   GList *p_t = fileops_capture_targets(fx.p_fo);
   g_assert_true(fileops_move(fx.p_fo, 0, p_t));
   g_assert_true(exists(fx.c_dest, "a.jpg"));
   g_assert_true(exists(fx.c_dest, "b.jpg"));
   g_assert_cmpstr(fx.c_last, ==, "Moved 2 files to keep");
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 2);
   g_assert_false(fileops_move(fx.p_fo, 5, p_t)); /* bad destination */
   g_list_free_full(p_t, g_object_unref);
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_false(exists(fx.c_dest, "a.jpg"));
   fx_teardown(&fx);
}

/* mn4: `m` on the LAST image with wrap off (the fixture's setting, and the
 * preference's off position). The move dims c.jpg and steps to "next";
 * there is nothing behind it, and the cursor used to park at -1 with a.jpg
 * and b.jpg still there -- a blank large view titled "0/3". It lands on
 * the nearest image that is left. */
static void
test_move_last_image_keeps_a_cursor(void) {
   Fx fx = {0};
   fx_setup(&fx);
   g_assert_false(navigator_get_wrap(fx.p_nav));
   g_assert_true(navigator_set_current(fx.p_nav, 2)); /* c.jpg */
   GList *p_t = fileops_capture_targets(fx.p_fo);
   g_assert_true(fileops_move(fx.p_fo, 0, p_t));
   g_list_free_full(p_t, g_object_unref);
   g_assert_true(exists(fx.c_dest, "c.jpg"));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 2);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1); /* b.jpg */
   fx_teardown(&fx);
}

static void
test_no_folder_is_noop(void) {
   Fx fx = {0};
   fx_setup(&fx);
   fileops_set_folder(fx.p_fo, NULL, NULL);
   g_assert_null(fileops_capture_targets(fx.p_fo));
   g_assert_false(fileops_target_still_in_folder(fx.p_fo, nav_file(&fx, 0)));
   fileops_trash(fx.p_fo, nav_file(&fx, 0));
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_null(fx.c_last);
   fx_teardown(&fx);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/fileops/capture_targets", test_capture_targets);
   g_test_add_func("/fileops/trash_advances_and_reports",
                   test_trash_advances_and_reports);
   g_test_add_func("/fileops/delete_reports", test_delete_reports);
   g_test_add_func("/fileops/async_trash_and_delete",
                   test_async_trash_and_delete);
   g_test_add_func("/fileops/async_jobs_applied_by_the_drain_tick",
                   test_async_jobs_applied_by_the_drain_tick);
   g_test_add_func("/fileops/rescan_before_apply_keeps_placeholder",
                   test_rescan_before_apply_keeps_placeholder);
   g_test_add_func("/fileops/rescan_before_apply_last_image",
                   test_rescan_before_apply_last_image);
   g_test_add_func("/fileops/move_and_undo", test_move_and_undo);
   g_test_add_func("/fileops/move_last_image_keeps_a_cursor",
                   test_move_last_image_keeps_a_cursor);
   g_test_add_func("/fileops/no_folder_is_noop", test_no_folder_is_noop);
   return (g_test_run());
}
