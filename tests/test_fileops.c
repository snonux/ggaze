/*:*
 * ggaze — fileops unit test (no display)
 *
 * Drives the trash / delete / move / undo policy over a real temp folder
 * with a fake report sink: targets are the marks else the current file; a
 * trash advances only when the victim was current and reports with the
 * undo hint; a vanished target is refused out loud; delete reports; a move
 * dims what moved, records the undo and reports partial failures; undo
 * picks the most recent engine, walks the trash batches back one `u` at a
 * time naming what it restored, and says "Nothing to undo" (or how many
 * earlier files are still in .Trash) otherwise.
 *
 * `d` and `D` are driven the way the window drives them -- the background
 * jobs (fileops_trash_async / fileops_delete_files_async), applied by
 * fileops_flush or, in one case, by the main loop's drain tick -- including
 * their failure branches: a batch with a file that cannot be binned, the
 * undo batch after a first failure, a failed undo, a folder change and a
 * teardown with a job in flight.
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
#include "temp_dir.h"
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
   guint      u_reports;
} Fx;

static void
_report(gpointer p_host, const char *c_msg) {
   Fx *p_fx = (Fx *)p_host;
   g_free(p_fx->c_last);
   p_fx->c_last = g_strdup(c_msg);
   p_fx->u_reports++;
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

/* a.jpg b.jpg c.jpg; current = a.jpg; one move destination. Both folders
 * are g_dir_make_tmp() ones and go through the asserting
 * ggtest_cleanup_temp_dir in fx_teardown: a subtest that leaves something
 * it cannot delete behind (a permission it forgot to restore) fails. */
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

/* p_fo may be NULL already: a subtest that deletes the FileOps itself. */
static void
fx_teardown(Fx *p_fx) {
   fileops_delete(p_fx->p_fo);
   undo_delete(p_fx->p_undo);
   mover_delete(p_fx->p_mover);
   trash_delete(p_fx->p_trash);
   navigator_delete(p_fx->p_nav);
   g_object_unref(p_fx->p_dir);
   ggtest_cleanup_temp_dir(p_fx->c_dir); /* frees the path too */
   ggtest_cleanup_temp_dir(p_fx->c_dest);
   g_free(p_fx->c_last);
}

static GFile *
nav_file(Fx *p_fx, guint u_idx) {
   return (navigator_get_file(p_fx->p_nav, u_idx));
}

/* `d` on one file, as the window issues it, with its result applied. */
static void
trash_now(Fx *p_fx, GFile *p_file) {
   GList t_one = {p_file, NULL, NULL};
   fileops_trash_async(p_fx->p_fo, &t_one);
   fileops_flush(p_fx->p_fo);
}

/* `D` on a captured set, with its results applied. */
static void
delete_now(Fx *p_fx, GList *p_files) {
   fileops_delete_files_async(p_fx->p_fo, p_files);
   fileops_flush(p_fx->p_fo);
}

/* --- tests --------------------------------------------------------------- */

/* The mark set can grow while a trash operation is in flight. Once the
 * filter has selected the next marked photo, do not advance a second time. */
static void
test_trash_marked_only(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = nav_file(&fx, 0);
   GFile *p_b = nav_file(&fx, 1);
   navigator_mark_all(fx.p_nav);
   navigator_set_marked_only(fx.p_nav, TRUE);
   trash_now(&fx, p_a);
   g_assert_true(g_file_equal(navigator_get_current(fx.p_nav), p_b));
   fx_teardown(&fx);
}

typedef struct {
   guint u_listing;
   guint u_cursor;
   guint u_removed;
} ChangeCount;

static void
count_changes_cb(Navigator *p_nav, guint u_flags, gpointer p_data) {
   (void)p_nav;
   ChangeCount *p_count = p_data;
   if ((u_flags & GGAZE_NAV_LISTING) != 0) {
      p_count->u_listing++;
   }
   if ((u_flags & GGAZE_NAV_CURSOR) != 0) {
      p_count->u_cursor++;
   }
   if ((u_flags & GGAZE_NAV_REMOVED) != 0) {
      p_count->u_removed++;
   }
}

static void
check_trash_all_batch(gboolean b_filter) {
   Fx fx = {0};
   fx_setup(&fx);
   if (b_filter) {
      touch(fx.c_dir, "hidden.png");
      navigator_rescan(fx.p_nav);
      navigator_set_name_filter(fx.p_nav, ".jpg");
   }
   navigator_mark_all(fx.p_nav);
   ChangeCount t_count = {0};
   g_signal_connect(fx.p_nav, "changed", G_CALLBACK(count_changes_cb),
                    &t_count);
   GList *p_files = fileops_capture_targets(fx.p_fo);
   fileops_trash_async(fx.p_fo, p_files);
   g_list_free_full(p_files, g_object_unref);
   fileops_flush(fx.p_fo);
   g_assert_cmpuint(t_count.u_removed, ==, 1);
   g_assert_cmpuint(t_count.u_cursor, ==, 1);
   g_assert_null(navigator_get_current(fx.p_nav));
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 3);
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 0);
   if (b_filter) {
      g_assert_true(exists(fx.c_dir, "hidden.png"));
      fileops_undo(fx.p_fo);
      navigator_set_name_filter(fx.p_nav, NULL);
      g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 4);
   }
   fx_teardown(&fx);
}

static void
test_trash_all_batch(void) {
   check_trash_all_batch(FALSE);
   check_trash_all_batch(TRUE);
}

/* A flush waits until all results are ready, so this is one drain.
 * The grid should reconcile once and the viewer see only the final
 * cursor, never another image that has already gone to the bin. */
static void
test_trash_marked_only_batch(void) {
   Fx fx = {0};
   fx_setup(&fx);
   navigator_mark_all(fx.p_nav);
   navigator_set_marked_only(fx.p_nav, TRUE);
   ChangeCount t_count = {0};
   g_signal_connect(fx.p_nav, "changed", G_CALLBACK(count_changes_cb),
                    &t_count);
   GList *p_files = fileops_capture_targets(fx.p_fo);
   fileops_trash_async(fx.p_fo, p_files);
   g_list_free_full(p_files, g_object_unref);
   fileops_flush(fx.p_fo);
   g_assert_cmpuint(t_count.u_listing, ==, 1);
   g_assert_cmpuint(t_count.u_cursor, ==, 1);
   g_assert_null(navigator_get_current(fx.p_nav));
   g_assert_cmpuint(navigator_get_mark_count(fx.p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_removed_count(fx.p_nav), ==, 3);
   g_assert_cmpuint(fx.u_reports, ==, 1);
   g_assert_cmpstr(fx.c_last, ==, "Trashed 3 images — u to undo");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored 3 images from Trash");
   navigator_set_marked_only(fx.p_nav, FALSE);
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 3);
   fx_teardown(&fx);
}

/* A single drain may contain two jobs. The final result is a failure:
 * still publish the successes, and keep each report and undo separate. */
static void
test_marked_only_two_jobs(void) {
   Fx fx = {0};
   fx_setup(&fx);
   navigator_mark_all(fx.p_nav);
   navigator_set_marked_only(fx.p_nav, TRUE);
   ChangeCount t_count = {0};
   g_signal_connect(fx.p_nav, "changed", G_CALLBACK(count_changes_cb),
                    &t_count);
   GList t_a = {nav_file(&fx, 0), NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   GFile *p_missing = g_file_get_child(fx.p_dir, "missing.jpg");
   GList *p_delete  = g_list_prepend(NULL, p_missing);
   p_delete         = g_list_prepend(p_delete, nav_file(&fx, 2));
   p_delete         = g_list_prepend(p_delete, nav_file(&fx, 1));
   delete_now(&fx, p_delete);
   g_list_free(p_delete);
   g_assert_cmpuint(t_count.u_listing, ==, 2);
   g_assert_cmpuint(t_count.u_cursor, ==, 2);
   g_assert_cmpuint(fx.u_reports, ==, 2);
   g_assert_true(
      g_str_has_prefix(fx.c_last, "Deleted 2 images permanently; 1 failed: "));
   g_assert_false(navigator_is_removed(fx.p_nav, p_missing));
   g_assert_null(navigator_get_current(fx.p_nav));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored a.jpg from Trash");
   g_assert_false(exists(fx.c_dir, "b.jpg"));
   g_assert_false(exists(fx.c_dir, "c.jpg"));
   g_object_unref(p_missing);
   fx_teardown(&fx);
}

/* The window's `d` / `D`: the disk work runs on a worker and is applied
 * from the main loop -- here by the flush -- file by file: dimmed, stepped
 * off, and reported once the set is through. A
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
   g_assert_cmpstr(fx.c_last, ==, "Restored b.jpg from Trash");
   g_assert_false(navigator_is_removed(fx.p_nav, p_b));

   /* A multi-selection goes to the bin as one batch: every file dimmed,
    * and one `u` brings all of them back. */
   GList *p_both = g_list_prepend(NULL, g_object_ref(nav_file(&fx, 2)));
   p_both        = g_list_prepend(p_both, g_object_ref(p_b));
   fileops_trash_async(fx.p_fo, p_both);
   g_list_free_full(p_both, g_object_unref);
   fileops_flush(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Trashed 2 images — u to undo");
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
   g_assert_cmpstr(fx.c_last, ==, "Deleted 2 images permanently (no undo)");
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
all_jobs_applied(gpointer p_data) {
   /* A monitor rescan may already have counted every pending removal
    * before the tick moves the cursor. Only the tick reports each job. */
   Fx *p_fx = (Fx *)p_data;
   return (p_fx->u_reports == STRESS_JOBS + 3);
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
      ggtest_wait_until(all_jobs_applied, &fx, 60 * G_USEC_PER_SEC);
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 0);
   g_assert_true(b_done);

   g_assert_cmpuint(navigator_get_removed_count(fx.p_nav), ==, u_n);
   g_assert_cmpuint(trash_count(fx.p_trash), ==, u_n);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_false(exists(fx.c_dir, "s1999.jpg"));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, -1);
   /* Every job was queued before the first was applied, so when the last
    * one started the image on screen was another file: it says so. */
   g_assert_cmpstr(fx.c_last, ==,
                   "Trashed s1999.jpg (not the image on screen) — u to undo");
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

/* oo4: a RAW+JPEG shooter culls by the JPEGs, and ggaze hides the RAW
 * twins: trashing, deleting or moving a JPEG left its RAW behind without a
 * word, in a folder that then looked empty. The report says so. */
static void
test_reports_name_the_raw_twins_left_behind(void) {
   Fx fx = {0};
   fx_setup(&fx);
   touch(fx.c_dir, "a.raf");
   touch(fx.c_dir, "b.RAF");
   navigator_rescan(fx.p_nav); /* both hidden behind their JPEGs */
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 3);

   trash_now(&fx, nav_file(&fx, 0));
   g_assert_cmpstr(fx.c_last, ==,
                   "Trashed a.jpg — u to undo · RAW twin a.raf kept (hidden "
                   "by Preferences)");
   fileops_undo(fx.p_fo);

   navigator_toggle_mark(fx.p_nav, nav_file(&fx, 0));
   navigator_toggle_mark(fx.p_nav, nav_file(&fx, 1));
   GList *p_t = fileops_capture_targets(fx.p_fo);
   g_assert_true(fileops_move(fx.p_fo, 0, p_t));
   g_list_free_full(p_t, g_object_unref);
   g_assert_cmpstr(fx.c_last, ==,
                   "Moved 2 images to keep — u to undo · 2 RAW twins kept "
                   "(hidden by Preferences)");
   g_assert_true(exists(fx.c_dir, "a.raf")); /* they did stay */
   g_assert_true(exists(fx.c_dir, "b.RAF"));

   /* No twin, no note. */
   GFile *p_c = g_object_ref(nav_file(&fx, 2));
   GList  t_c = {p_c, NULL, NULL};
   fileops_delete_files_async(fx.p_fo, &t_c);
   fileops_flush(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Deleted c.jpg permanently (no undo)");
   g_object_unref(p_c);
   fx_teardown(&fx);
}

/* The undo order is the KEY order. A `d` whose result had not been applied
 * yet when `m` ran was recorded as the newer action (its undo batch is
 * noted when the worker's first result is drained, the move's at once), so
 * `u` took the trash back first although the move came last. */
static void
test_move_after_a_pending_trash_is_undone_first(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   GFile *p_b = g_object_ref(nav_file(&fx, 1));
   GList  t_a = {p_a, NULL, NULL};
   GList  t_b = {p_b, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);            /* d ... */
   g_assert_true(fileops_move(fx.p_fo, 0, &t_b)); /* ... m, right behind it */
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_true(exists(fx.c_dir, "b.jpg"));
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored a.jpg from Trash");
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_object_unref(p_a);
   g_object_unref(p_b);
   fx_teardown(&fx);
}

/* fo4: `d` acts on the marks. When the image on screen is none of them the
 * report says so -- "Trashed 2 files" read as if the image in front of the
 * user had gone, and a second `d` (which replaces nothing but adds a batch)
 * was the usual answer. */
static void
test_trash_report_says_when_the_current_image_stays(void) {
   Fx fx = {0};
   fx_setup(&fx);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 0);
   GList *p_others = g_list_prepend(NULL, g_object_ref(nav_file(&fx, 2)));
   p_others        = g_list_prepend(p_others, g_object_ref(nav_file(&fx, 1)));
   fileops_trash_async(fx.p_fo, p_others);
   g_list_free_full(p_others, g_object_unref);
   fileops_flush(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==,
                   "Trashed 2 images (not the image on screen) — u to undo");
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 0);
   fileops_undo(fx.p_fo);

   GFile *p_b = g_object_ref(nav_file(&fx, 1));
   GList  t_b = {p_b, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_b);
   fileops_flush(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==,
                   "Trashed b.jpg (not the image on screen) — u to undo");
   fileops_undo(fx.p_fo);

   /* The image on screen among the targets: the plain wording. */
   GList *p_with = g_list_prepend(NULL, g_object_ref(nav_file(&fx, 1)));
   p_with        = g_list_prepend(p_with, g_object_ref(nav_file(&fx, 0)));
   fileops_trash_async(fx.p_fo, p_with);
   g_list_free_full(p_with, g_object_unref);
   fileops_flush(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Trashed 2 images — u to undo");
   g_object_unref(p_b);
   fx_teardown(&fx);
}

/* A job that FAILS on a file which vanished by other hands, with a re-read
 * while it was pending: the navigator keeps the cell as a placeholder (it
 * cannot know the job will fail), and the cursor -- it was the current
 * file -- has to leave it like any other removed entry. It stayed there
 * for good: current a removed file, "0/3" in the title, and every
 * per-image key answering "the file is gone". */
static void
test_failed_vanished_file_does_not_keep_the_cursor(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 0);
   char *c_a = g_build_filename(fx.c_dir, "a.jpg", NULL);
   g_assert_cmpint(g_unlink(c_a), ==, 0); /* another program was faster */
   g_free(c_a);
   GList t_a = {p_a, NULL, NULL};
   fileops_delete_files_async(fx.p_fo, &t_a);
   navigator_rescan(fx.p_nav); /* re-read before the result is applied */
   fileops_flush(fx.p_fo);

   g_assert_true(g_str_has_prefix(fx.c_last, "Delete failed"));
   GFile *p_cur = navigator_get_current(fx.p_nav);
   g_assert_nonnull(p_cur);
   g_assert_false(navigator_is_removed(fx.p_nav, p_cur));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   g_assert_cmpuint(navigator_get_live_position(fx.p_nav), ==, 1);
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
   trash_now(&fx, p_a);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   g_assert_cmpstr(fx.c_last, ==, "Trashed a.jpg — u to undo");

   /* Trashing a non-current file does not move the cursor. */
   GFile *p_c = g_object_ref(nav_file(&fx, 2));
   trash_now(&fx, p_c);
   g_assert_false(exists(fx.c_dir, "c.jpg"));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);

   /* A target that vanished behind a prompt is refused out loud, at once:
    * nothing is queued for it. */
   GList t_a = {p_a, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   g_assert_cmpstr(fx.c_last, ==, "Nothing trashed — the file is gone");

   fileops_undo(fx.p_fo); /* restores c.jpg (most recent) */
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   g_assert_false(exists(fx.c_dir, "a.jpg")); /* an older batch: next */
   g_assert_cmpstr(fx.c_last, ==, "Restored c.jpg from Trash");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored a.jpg from Trash");
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_false(navigator_is_removed(fx.p_nav, p_a));
   g_object_unref(p_a);
   g_object_unref(p_c);
   fx_teardown(&fx);
}

static void
test_delete_reports(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList *p_t = fileops_capture_targets(fx.p_fo); /* a.jpg (current) */
   delete_now(&fx, p_t);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_cmpstr(fx.c_last, ==, "Deleted a.jpg permanently (no undo)");
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   /* Deleting it again fails and says so; the cursor is left alone. */
   delete_now(&fx, p_t);
   /* ... naming the file and the reason (uo4: it said "Delete failed for
    * 1 file" and nothing else). */
   g_assert_true(g_str_has_prefix(fx.c_last, "Delete failed for a.jpg: "));
   g_assert_cmpuint(strlen(fx.c_last), >, strlen("Delete failed for a.jpg: "));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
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
   g_assert_cmpstr(fx.c_last, ==, "Moved 2 images to keep — u to undo");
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
unlink_in(const char *c_dir, const char *c_name) {
   char *c_path = g_build_filename(c_dir, c_name, NULL);
   g_assert_cmpint(g_unlink(c_path), ==, 0);
   g_free(c_path);
}

/* pn4: a captured `m` target that was gone before the move ran (deleted
 * externally behind the destination popup, and already dropped from the
 * listing by the rescan). "No longer at its source" was taken for "moved":
 * the status read "Moved 1 of 1 files to keep; then failed: ...", a move
 * undo was recorded with nothing to undo, and the unlisted file entered the
 * removed set. What moved is what the MOVER says moved. */
static void
test_move_of_a_vanished_file_is_a_failure(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList *p_t = fileops_capture_targets(fx.p_fo); /* a.jpg (current) */
   unlink_in(fx.c_dir, "a.jpg");
   navigator_rescan(fx.p_nav); /* the monitor: a.jpg is no longer listed */
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 2);

   g_assert_false(fileops_move(fx.p_fo, 0, p_t));
   g_assert_nonnull(fx.c_last);
   g_assert_true(g_str_has_prefix(fx.c_last, "Move to keep failed: "));
   g_assert_false(mover_can_undo(fx.p_mover));
   g_assert_cmpuint(navigator_get_removed_count(fx.p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 2);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 0); /* b.jpg */
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Nothing to undo");
   g_list_free_full(p_t, g_object_unref);
   fx_teardown(&fx);
}

/* The same before any rescan, in a two-file move: a.jpg goes, b.jpg (the
 * current one) is gone already but still LISTED. One file moved, and the
 * status says one; b.jpg's cell is dimmed all the same -- the file is not
 * where the grid shows it -- and the cursor leaves it; `u` brings back
 * exactly the one file that was moved. */
static void
test_move_counts_what_the_mover_moved(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   GFile *p_b = g_object_ref(nav_file(&fx, 1));
   g_assert_true(navigator_set_current(fx.p_nav, 1)); /* b.jpg */
   GList *p_t = g_list_prepend(NULL, g_object_ref(p_b));
   p_t        = g_list_prepend(p_t, g_object_ref(p_a));
   unlink_in(fx.c_dir, "b.jpg");

   g_assert_false(fileops_move(fx.p_fo, 0, p_t));
   g_assert_true(exists(fx.c_dest, "a.jpg"));
   g_assert_nonnull(fx.c_last);
   g_assert_true(g_str_has_prefix(
      fx.c_last, "Moved 1 of 2 images to keep; then failed: "));
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_true(navigator_is_removed(fx.p_nav, p_b));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 2); /* c.jpg */

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_false(exists(fx.c_dir, "b.jpg"));
   g_list_free_full(p_t, g_object_unref);
   g_object_unref(p_a);
   g_object_unref(p_b);
   fx_teardown(&fx);
}

/* A failed move of a file that is still THERE moves nothing: no dimming,
 * and the cursor stays on it. The second destination is a plain file, so
 * the mover fails before it touches anything -- and keeps the record of
 * the EARLIER move, which must neither be counted as this one's ("Moved 1
 * of 1 ...") nor be lost: `u` still undoes it. */
static void
test_failed_move_leaves_the_file_and_cursor(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GPtrArray *p_dests = settings_pair_array_new();
   char      *c_file  = g_build_filename(fx.c_dest, "not-a-folder", NULL);
   g_assert_true(g_file_set_contents(c_file, "x", 1, NULL));
   g_ptr_array_add(p_dests, settings_pair_new("keep", fx.c_dest));
   g_ptr_array_add(p_dests, settings_pair_new("blocked", c_file));
   mover_set_dests(fx.p_mover, p_dests);
   g_ptr_array_unref(p_dests);
   g_free(c_file);

   GList t_c = {nav_file(&fx, 2), NULL, NULL};
   g_assert_true(fileops_move(fx.p_fo, 0, &t_c)); /* c.jpg -> keep */
   g_assert_cmpstr(fx.c_last, ==, "Moved 1 image to keep — u to undo");

   GList *p_t = fileops_capture_targets(fx.p_fo); /* a.jpg (current) */
   g_assert_false(fileops_move(fx.p_fo, 1, p_t));
   g_assert_true(g_str_has_prefix(fx.c_last, "Move to blocked failed: "));
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_false(navigator_is_removed(fx.p_nav, nav_file(&fx, 0)));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 0);
   g_list_free_full(p_t, g_object_unref);

   fileops_undo(fx.p_fo); /* the earlier move, untouched by the failure */
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   fx_teardown(&fx);
}

/* qn4: the same for a move that gets as far as its destination folder and
 * then moves nothing (its one file is gone). The mover used to drop the
 * previous move's record there: "Move to keep failed: ..." and then `u`
 * answered "Nothing to undo" with c.jpg still in the destination. */
static void
test_move_that_moves_nothing_keeps_the_undo(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList t_c = {nav_file(&fx, 2), NULL, NULL};
   g_assert_true(fileops_move(fx.p_fo, 0, &t_c)); /* c.jpg -> keep */

   GList *p_t = fileops_capture_targets(fx.p_fo); /* a.jpg (current) */
   unlink_in(fx.c_dir, "a.jpg");
   g_assert_false(fileops_move(fx.p_fo, 0, p_t));
   g_assert_true(g_str_has_prefix(fx.c_last, "Move to keep failed: "));
   g_list_free_full(p_t, g_object_unref);

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   g_assert_false(exists(fx.c_dest, "c.jpg"));
   fx_teardown(&fx);
}

static void
test_no_folder_is_noop(void) {
   Fx fx = {0};
   fx_setup(&fx);
   fileops_set_folder(fx.p_fo, NULL, NULL);
   g_assert_null(fileops_capture_targets(fx.p_fo));
   g_assert_false(fileops_target_still_in_folder(fx.p_fo, nav_file(&fx, 0)));
   GList t_a = {nav_file(&fx, 0), NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   fileops_delete_files_async(fx.p_fo, &t_a);
   fileops_flush(fx.p_fo);
   g_assert_false(fileops_move(fx.p_fo, 0, &t_a));
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_null(fx.c_last);
   fx_teardown(&fx);
}

/* --- the shipped path's failure branches (yo4) -----------------------------
 *
 * A target the worker cannot bin, deterministically and without racing it:
 * the folder's own .Trash directory. It exists in the open folder, so it
 * passes the "still there" check at key-press time, and renaming a
 * directory into itself fails on every filesystem and for every user (root
 * included, unlike a permission bit). */
static GFile *
unbinnable_target(Fx *p_fx) {
   GFile *p_td = g_file_get_child(p_fx->p_dir, ".Trash");
   g_assert_true(g_file_make_directory(p_td, NULL, NULL));
   return (p_td);
}

/* One file of a multi-selection fails: the status counts it and carries
 * the worker's error, the files that DID reach the bin are dimmed, the
 * failed one is not, and `u` restores exactly the binned ones. */
static void
test_trash_batch_partial_failure(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a   = g_object_ref(nav_file(&fx, 0));
   GFile *p_c   = g_object_ref(nav_file(&fx, 2));
   GFile *p_bad = unbinnable_target(&fx);
   GList *p_t   = g_list_prepend(NULL, g_object_ref(p_c));
   p_t          = g_list_prepend(p_t, g_object_ref(p_bad));
   p_t          = g_list_prepend(p_t, g_object_ref(p_a));
   fileops_trash_async(fx.p_fo, p_t);
   fileops_flush(fx.p_fo);
   g_assert_nonnull(fx.c_last);
   g_assert_true(
      g_str_has_prefix(fx.c_last, "Trash failed for 1 of 3 images: "));
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_false(exists(fx.c_dir, "c.jpg"));
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_true(navigator_is_removed(fx.p_nav, p_c));
   g_assert_false(navigator_is_removed(fx.p_nav, p_bad));
   g_assert_cmpuint(navigator_get_removed_count(fx.p_nav), ==, 2);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1); /* b.jpg */

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored 2 images from Trash");
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   g_assert_cmpuint(navigator_get_removed_count(fx.p_nav), ==, 0);
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 0);
   g_list_free_full(p_t, g_object_unref);
   g_object_unref(p_a);
   g_object_unref(p_c);
   g_object_unref(p_bad);
   fx_teardown(&fx);
}

/* The job's FIRST file fails: the undo batch must then start with the first
 * file that does reach the bin -- a fresh batch, not an extension of the
 * previous `d`'s -- so `u` restores this selection's files and leaves the
 * earlier one in the Trash for the NEXT `u` (ho4: the batches are a stack).
 * A lone failing file reports by name. */
static void
test_trash_batch_starts_after_a_first_failure(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a   = g_object_ref(nav_file(&fx, 0));
   GFile *p_c   = g_object_ref(nav_file(&fx, 2));
   GFile *p_bad = unbinnable_target(&fx);
   trash_now(&fx, nav_file(&fx, 1)); /* an earlier `d`: b.jpg, with a.jpg
                                      * the image on screen */
   g_assert_cmpstr(fx.c_last, ==,
                   "Trashed b.jpg (not the image on screen) — u to undo");

   trash_now(&fx, p_bad);
   g_assert_true(g_str_has_prefix(fx.c_last, "Trash failed for .Trash: "));

   GList *p_t = g_list_prepend(NULL, g_object_ref(p_c));
   p_t        = g_list_prepend(p_t, g_object_ref(p_a));
   p_t        = g_list_prepend(p_t, g_object_ref(p_bad));
   fileops_trash_async(fx.p_fo, p_t);
   fileops_flush(fx.p_fo);
   g_assert_true(
      g_str_has_prefix(fx.c_last, "Trash failed for 1 of 3 images: "));
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 3);

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored 2 images from Trash");
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   g_assert_false(exists(fx.c_dir, "b.jpg")); /* the earlier batch: not yet */
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored b.jpg from Trash");
   g_assert_true(exists(fx.c_dir, "b.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Nothing to undo");
   g_list_free_full(p_t, g_object_unref);
   g_object_unref(p_a);
   g_object_unref(p_c);
   g_object_unref(p_bad);
   fx_teardown(&fx);
}

/* `D` over a set with one file that is not there (it has no "still there"
 * check of its own): the failure is counted, the others are deleted and
 * dimmed, and the cursor leaves the deleted current file. */
static void
test_delete_partial_failure(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a     = g_object_ref(nav_file(&fx, 0));
   GFile *p_ghost = g_file_get_child(fx.p_dir, "ghost.jpg");
   GList *p_t     = g_list_prepend(NULL, g_object_ref(nav_file(&fx, 2)));
   p_t            = g_list_prepend(p_t, g_object_ref(p_ghost));
   p_t            = g_list_prepend(p_t, g_object_ref(p_a));
   delete_now(&fx, p_t);
   /* Both halves are said, with the reason (uo4): "Delete failed for 1
    * file" left open what had happened to the other two. */
   g_assert_true(
      g_str_has_prefix(fx.c_last, "Deleted 2 images permanently; 1 failed: "));
   g_assert_cmpuint(strlen(fx.c_last), >,
                    strlen("Deleted 2 images permanently; 1 failed: "));
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_false(exists(fx.c_dir, "c.jpg"));
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_false(navigator_is_removed(fx.p_nav, p_ghost));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 1);
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1); /* b.jpg */
   g_list_free_full(p_t, g_object_unref);
   g_object_unref(p_a);
   g_object_unref(p_ghost);
   fx_teardown(&fx);
}

/* "Undo failed", for both engines: the original path is taken again, so the
 * file cannot go back. The status carries the reason and the undo stays
 * available -- once the path is free, the same `u` succeeds. */
static void
test_undo_failure_is_reported_and_retried(void) {
   Fx fx = {0};
   fx_setup(&fx);
   trash_now(&fx, nav_file(&fx, 0));
   touch(fx.c_dir, "a.jpg"); /* something else took the name */
   fileops_undo(fx.p_fo);
   g_assert_true(g_str_has_prefix(fx.c_last, "Undo failed: "));
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 1); /* still binned */
   unlink_in(fx.c_dir, "a.jpg");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored a.jpg from Trash");
   g_assert_true(exists(fx.c_dir, "a.jpg"));

   GList t_c = {nav_file(&fx, 2), NULL, NULL};
   g_assert_true(fileops_move(fx.p_fo, 0, &t_c));
   touch(fx.c_dir, "c.jpg");
   fileops_undo(fx.p_fo);
   g_assert_true(g_str_has_prefix(fx.c_last, "Undo failed: "));
   g_assert_true(exists(fx.c_dest, "c.jpg")); /* still moved */
   unlink_in(fx.c_dir, "c.jpg");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_false(exists(fx.c_dest, "c.jpg"));
   fx_teardown(&fx);
}

/* nn4: a three-file batch whose newest file cannot go back (its name is
 * taken again). `u` used to stop at that file: "Undo failed: ..." with a.jpg
 * and b.jpg left in .Trash behind it, on every press. The two that can go
 * back do, their cells come back, and the status counts both outcomes and
 * names the file that failed. */
static void
test_undo_restores_what_it_can(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList *p_t = NULL;
   for (guint u = 0; u < 3; u++) {
      p_t = g_list_append(p_t, g_object_ref(nav_file(&fx, u)));
   }
   fileops_trash_async(fx.p_fo, p_t);
   fileops_flush(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Trashed 3 images — u to undo");
   touch(fx.c_dir, "c.jpg"); /* something else took the name */

   fileops_undo(fx.p_fo);
   g_assert_true(exists(fx.c_dir, "a.jpg"));
   g_assert_true(exists(fx.c_dir, "b.jpg"));
   g_assert_nonnull(fx.c_last);
   g_assert_true(g_str_has_prefix(
      fx.c_last, "Restored 2 images from Trash, 1 failed: c.jpg: "));
   g_assert_false(navigator_is_removed(fx.p_nav, G_FILE(p_t->data)));
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 3);
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 1); /* c's binned copy */

   unlink_in(fx.c_dir, "c.jpg");
   fileops_undo(fx.p_fo); /* the one left over, now that its name is free */
   g_assert_cmpstr(fx.c_last, ==, "Restored c.jpg from Trash");
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 0);
   g_list_free_full(p_t, g_object_unref);
   fx_teardown(&fx);
}

/* nn4: a trash undo that cannot succeed must not pin `u` on itself. The
 * move made before it is still undoable; the press after the failure used
 * to try the same stuck file again, for ever. It goes to the other engine,
 * and comes back to the stuck one after that. */
static void
test_failed_undo_does_not_hide_the_other_engine(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList t_c = {nav_file(&fx, 2), NULL, NULL};
   g_assert_true(fileops_move(fx.p_fo, 0, &t_c)); /* c.jpg -> keep */
   trash_now(&fx, nav_file(&fx, 0));              /* then `d` on a.jpg */
   touch(fx.c_dir, "a.jpg");                      /* its name is taken */

   fileops_undo(fx.p_fo);
   g_assert_nonnull(fx.c_last);
   g_assert_true(g_str_has_prefix(fx.c_last, "Undo failed: a.jpg: "));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_true(exists(fx.c_dir, "c.jpg"));
   fileops_undo(fx.p_fo); /* nothing else left: the stuck file again */
   g_assert_true(g_str_has_prefix(fx.c_last, "Undo failed: a.jpg: "));

   unlink_in(fx.c_dir, "a.jpg");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored a.jpg from Trash");
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 0);
   fx_teardown(&fx);
}

/* --- repeated `u` (ho4) -----------------------------------------------------
 */

/* ho4: `d d d`, the documented culling rhythm, then `u u u`. Every toast
 * promised "u to undo", and only the last `d` could be: "Restored from
 * Trash" (which file?), then "Nothing to undo" twice with two files left
 * in a folder the grid never lists. Each `u` walks one batch back and
 * names what came back. */
static void
test_repeated_undo_walks_back_and_names(void) {
   Fx fx = {0};
   fx_setup(&fx);
   trash_now(&fx, nav_file(&fx, 0));
   trash_now(&fx, nav_file(&fx, 1));
   trash_now(&fx, nav_file(&fx, 2));
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 3);

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored c.jpg from Trash");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored b.jpg from Trash");
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored a.jpg from Trash");
   g_assert_cmpuint(navigator_get_remaining(fx.p_nav), ==, 3);
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 0);
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Nothing to undo");
   fx_teardown(&fx);
}

/* What reopening the folder does to the undo: a new Trash engine for the
 * same folder (the window frees the old one) and a reset coordinator. The
 * files binned so far stay in .Trash. */
static void
fx_fresh_trash(Fx *p_fx) {
   fileops_set_folder(p_fx->p_fo, NULL, NULL);
   trash_delete(p_fx->p_trash);
   p_fx->p_trash = trash_new(p_fx->p_dir);
   undo_reset(p_fx->p_undo);
   fileops_set_folder(p_fx->p_fo, p_fx->p_nav, p_fx->p_trash);
}

/* Nothing left to walk back to, but .Trash is not empty: files binned
 * before this folder was opened (a fresh Trash engine, as after a reopen).
 * "Nothing to undo" alone hid them; the status says they are there, in the
 * singular and the plural. */
static void
test_nothing_more_to_undo_counts_the_trash(void) {
   Fx fx = {0};
   fx_setup(&fx);
   trash_now(&fx, nav_file(&fx, 0));
   fx_fresh_trash(&fx);

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==,
                   "Nothing more to undo — 1 earlier image is still in .Trash");

   trash_now(&fx, nav_file(&fx, 1));
   trash_now(&fx, nav_file(&fx, 2));
   fileops_undo(fx.p_fo);
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored b.jpg from Trash");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==,
                   "Nothing more to undo — 1 earlier image is still in .Trash");

   touch(fx.c_dir, "a.jpg"); /* a second a.jpg joins the first in .Trash */
   navigator_rescan(fx.p_nav);
   trash_now(&fx, nav_file(&fx, 0));
   fx_fresh_trash(&fx);
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(
      fx.c_last, ==,
      "Nothing more to undo — 2 earlier images are still in .Trash");
   fx_teardown(&fx);
}

/* The unified choice across both engines, newest first: move b, `d` a,
 * `d` c -- both trash batches are newer than the move, so `u` restores c,
 * then a, and only then takes the move back. One level of trash undo used
 * to end after c; and "move first whenever it can" would have undone the
 * move before a. */
static void
test_undo_order_trash_batches_then_older_move(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GList t_b = {nav_file(&fx, 1), NULL, NULL};
   g_assert_true(fileops_move(fx.p_fo, 0, &t_b)); /* b.jpg -> keep */
   trash_now(&fx, nav_file(&fx, 0));
   trash_now(&fx, nav_file(&fx, 2));

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored c.jpg from Trash");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored a.jpg from Trash");
   g_assert_true(exists(fx.c_dest, "b.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_true(exists(fx.c_dir, "b.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Nothing to undo");
   fx_teardown(&fx);
}

/* And with the move in the middle: `d` c, move b, `d` on a marked set of
 * three undo as the set, the move, c. The set is ONE step in that order --
 * the record is per batch, not per file: counted per file, two "newer"
 * trash steps would be left after the set came back and c would be
 * restored before the move was undone. */
static void
test_undo_order_move_between_trash_batches(void) {
   Fx fx = {0};
   fx_setup(&fx);
   touch(fx.c_dir, "d.jpg");
   touch(fx.c_dir, "e.jpg");
   navigator_rescan(fx.p_nav);
   trash_now(&fx, nav_file(&fx, 2)); /* c.jpg */
   GList t_b = {nav_file(&fx, 1), NULL, NULL};
   g_assert_true(fileops_move(fx.p_fo, 0, &t_b)); /* b.jpg -> keep */
   GList *p_set = NULL;                           /* a, d, e as one `d` */
   p_set        = g_list_append(p_set, g_object_ref(nav_file(&fx, 0)));
   p_set        = g_list_append(p_set, g_object_ref(nav_file(&fx, 3)));
   p_set        = g_list_append(p_set, g_object_ref(nav_file(&fx, 4)));
   fileops_trash_async(fx.p_fo, p_set);
   fileops_flush(fx.p_fo);
   g_list_free_full(p_set, g_object_unref);
   g_assert_cmpstr(fx.c_last, ==, "Trashed 3 images — u to undo");

   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored 3 images from Trash");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Move undone");
   g_assert_false(exists(fx.c_dir, "c.jpg"));
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Restored c.jpg from Trash");
   fileops_undo(fx.p_fo);
   g_assert_cmpstr(fx.c_last, ==, "Nothing to undo");
   fx_teardown(&fx);
}

static void
add_repeated_undo_tests(void) {
   g_test_add_func("/fileops/repeated_undo_walks_back_and_names",
                   test_repeated_undo_walks_back_and_names);
   g_test_add_func("/fileops/nothing_more_to_undo_counts_the_trash",
                   test_nothing_more_to_undo_counts_the_trash);
   g_test_add_func("/fileops/undo_order_trash_batches_then_older_move",
                   test_undo_order_trash_batches_then_older_move);
   g_test_add_func("/fileops/undo_order_move_between_trash_batches",
                   test_undo_order_move_between_trash_batches);
}

/* Leaving the folder with a `d` still in flight: fileops_set_folder waits
 * for it and applies it to the folder being LEFT, before it switches -- the
 * file is binned, its cell dimmed, the status given. */
static void
test_folder_change_applies_the_job_first(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   GList  t_a = {p_a, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   fileops_set_folder(fx.p_fo, NULL, NULL);
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_cmpstr(fx.c_last, ==, "Trashed a.jpg — u to undo");
   g_assert_true(navigator_is_removed(fx.p_nav, p_a));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 1);
   g_object_unref(p_a);
   fx_teardown(&fx);
}

/* The FileOps itself going away with a `d` in flight (the window closing):
 * the file is removed on disk all the same, but there is no folder left to
 * update and nobody to tell -- the results are dropped, the job freed. The
 * navigator is told the removal is no longer pending, so a later re-read
 * treats the file like any other that is gone. */
static void
test_delete_mid_job_drops_the_results(void) {
   Fx fx = {0};
   fx_setup(&fx);
   GFile *p_a = g_object_ref(nav_file(&fx, 0));
   GList  t_a = {p_a, NULL, NULL};
   fileops_trash_async(fx.p_fo, &t_a);
   fileops_delete(fx.p_fo);
   fx.p_fo = NULL;
   g_assert_false(exists(fx.c_dir, "a.jpg"));
   g_assert_cmpuint(trash_count(fx.p_trash), ==, 1);
   g_assert_null(fx.c_last);
   g_assert_false(navigator_is_removed(fx.p_nav, p_a));
   g_assert_cmpint(navigator_get_current_index(fx.p_nav), ==, 0);
   navigator_rescan(fx.p_nav);
   g_assert_cmpuint(navigator_get_count(fx.p_nav), ==, 2); /* no placeholder */
   g_object_unref(p_a);
   fx_teardown(&fx);
}

/* Registered apart so main() stays short. */
static void
add_failure_branch_tests(void) {
   g_test_add_func("/fileops/trash_batch_partial_failure",
                   test_trash_batch_partial_failure);
   g_test_add_func("/fileops/trash_batch_starts_after_a_first_failure",
                   test_trash_batch_starts_after_a_first_failure);
   g_test_add_func("/fileops/delete_partial_failure",
                   test_delete_partial_failure);
   g_test_add_func("/fileops/undo_failure_is_reported_and_retried",
                   test_undo_failure_is_reported_and_retried);
   g_test_add_func("/fileops/undo_restores_what_it_can",
                   test_undo_restores_what_it_can);
   g_test_add_func("/fileops/failed_undo_does_not_hide_the_other_engine",
                   test_failed_undo_does_not_hide_the_other_engine);
   g_test_add_func("/fileops/folder_change_applies_the_job_first",
                   test_folder_change_applies_the_job_first);
   g_test_add_func("/fileops/delete_mid_job_drops_the_results",
                   test_delete_mid_job_drops_the_results);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/fileops/capture_targets", test_capture_targets);
   g_test_add_func("/fileops/trash_advances_and_reports",
                   test_trash_advances_and_reports);
   g_test_add_func("/fileops/trash_marked_only", test_trash_marked_only);
   g_test_add_func("/fileops/trash_marked_only_batch",
                   test_trash_marked_only_batch);
   g_test_add_func("/fileops/trash_all_batch", test_trash_all_batch);
   g_test_add_func("/fileops/marked_only_two_jobs", test_marked_only_two_jobs);
   g_test_add_func("/fileops/delete_reports", test_delete_reports);
   g_test_add_func("/fileops/async_trash_and_delete",
                   test_async_trash_and_delete);
   g_test_add_func("/fileops/async_jobs_applied_by_the_drain_tick",
                   test_async_jobs_applied_by_the_drain_tick);
   g_test_add_func("/fileops/rescan_before_apply_keeps_placeholder",
                   test_rescan_before_apply_keeps_placeholder);
   g_test_add_func("/fileops/reports_name_the_raw_twins_left_behind",
                   test_reports_name_the_raw_twins_left_behind);
   g_test_add_func("/fileops/move_after_a_pending_trash_is_undone_first",
                   test_move_after_a_pending_trash_is_undone_first);
   g_test_add_func("/fileops/trash_report_says_when_the_current_image_stays",
                   test_trash_report_says_when_the_current_image_stays);
   g_test_add_func("/fileops/failed_vanished_file_does_not_keep_the_cursor",
                   test_failed_vanished_file_does_not_keep_the_cursor);
   g_test_add_func("/fileops/rescan_before_apply_last_image",
                   test_rescan_before_apply_last_image);
   g_test_add_func("/fileops/move_and_undo", test_move_and_undo);
   g_test_add_func("/fileops/move_last_image_keeps_a_cursor",
                   test_move_last_image_keeps_a_cursor);
   g_test_add_func("/fileops/move_of_a_vanished_file_is_a_failure",
                   test_move_of_a_vanished_file_is_a_failure);
   g_test_add_func("/fileops/move_counts_what_the_mover_moved",
                   test_move_counts_what_the_mover_moved);
   g_test_add_func("/fileops/failed_move_leaves_the_file_and_cursor",
                   test_failed_move_leaves_the_file_and_cursor);
   g_test_add_func("/fileops/move_that_moves_nothing_keeps_the_undo",
                   test_move_that_moves_nothing_keeps_the_undo);
   g_test_add_func("/fileops/no_folder_is_noop", test_no_folder_is_noop);
   add_failure_branch_tests();
   add_repeated_undo_tests();
   return (g_test_run());
}
