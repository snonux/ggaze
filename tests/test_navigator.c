/*:*
 * ggaze — navigator unit test
 *
 * Exercises the Navigator over temp directories (no display, no GTK widgets):
 * listing + image filter, name filter (`/`), RAW-sidecar hiding, sort, cursor +
 * prev/next/wrap, marks (toggle/range/all/clear/survive-resort), rescan +
 * nearest-fallback, navigator_remove, the GFileMonitor debounce path, the
 * "changed" signal, and empty-dir accessors.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "navigator.h"
#include "temp_dir.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <stdlib.h>

#include "ggaze-config.h"

/* --- helpers ------------------------------------------------------------- */
/* write_file/touch_file create a file on disk and return nothing (no GFile to
 * leak). file_ref() returns a fresh GFile handle for tests that need to keep a
 * reference (to pass to the navigator, delete, or set attributes). */

static char *
make_temp_dir(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-nav-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   return (c_dir);
}

static void
write_file(const char *c_dir, const char *c_name, const char *c_body,
           gssize i_len) {
   char          *c_path = g_build_filename(c_dir, c_name, NULL);
   GFile         *p_file = g_file_new_for_path(c_path);
   GError        *p_err  = NULL;
   GOutputStream *p_out  = (GOutputStream *)g_file_replace(
      p_file, NULL, FALSE, G_FILE_CREATE_REPLACE_DESTINATION, NULL, &p_err);
   g_assert_no_error(p_err);
   if (i_len < 0) {
      i_len = (gssize)strlen(c_body);
   }
   gsize u_written = 0;
   g_assert_true(g_output_stream_write_all(p_out, c_body, (gsize)i_len,
                                           &u_written, NULL, &p_err));
   g_assert_no_error(p_err);
   g_assert_true(g_output_stream_close(p_out, NULL, &p_err));
   g_assert_no_error(p_err);
   g_object_unref(p_out);
   g_object_unref(p_file);
   g_free(c_path);
}

static void
touch_file(const char *c_dir, const char *c_name) {
   write_file(c_dir, c_name, "x", 1);
}

static GFile *
file_ref(const char *c_dir, const char *c_name) {
   char  *c_path = g_build_filename(c_dir, c_name, NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);
   return (p_file); /* (transfer full) */
}

/* Get the basename, assert it equals c_expected, and free it (LSan-clean). */
static void
assert_name(GFile *p_file, const char *c_expected) {
   char *c_name = g_file_get_basename(p_file);
   g_assert_cmpstr(c_name, ==, c_expected);
   g_free(c_name);
}

/* pump the default main context for up to u_ms, returning TRUE if p_pred
 * became TRUE. */
static gboolean
pump_until(gboolean (*p_pred)(gpointer), gpointer p_data, guint u_ms) {
   GMainContext *p_ctx = g_main_context_default();
   for (guint u = 0; u < u_ms; u++) {
      if (p_pred != NULL && p_pred(p_data)) {
         return (TRUE);
      }
      g_main_context_iteration(p_ctx, FALSE);
      g_usleep(1000); /* 1 ms */
   }
   return (p_pred != NULL && p_pred(p_data));
}

static gboolean
_count_is(gpointer p_data) {
   return (navigator_get_count((Navigator *)p_data) ==
           GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(p_data), "want")));
}

/* --- tests --------------------------------------------------------------- */

static void
test_filter_and_listing(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "xx", 2);
   write_file(c_dir, "b.png", "yyy", 3);
   write_file(c_dir, "c.txt", "z", 1);       /* excluded: not an image */
   write_file(c_dir, ".hidden.jpg", "h", 1); /* excluded: dotfile */
   write_file(c_dir, "d.gif", "yy", 2);

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 3); /* a, b, d */
   assert_name(navigator_get_file(p_nav, 0), "a.jpg");
   assert_name(navigator_get_file(p_nav, 1), "b.png");
   assert_name(navigator_get_file(p_nav, 2), "d.gif");

   navigator_delete(p_nav);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_video_listing(void) {
   g_assert_false(navigator_is_video_file(NULL));
   const char *a_names[] = {"a.MP4",  "b.m4v", "c.MOV",
                            "d.WebM", "e.MKV", "f.avi"};
   char       *c_dir     = make_temp_dir();
   for (guint u = 0; u < G_N_ELEMENTS(a_names); u++) {
      touch_file(c_dir, a_names[u]);
      GFile *p_file = file_ref(c_dir, a_names[u]);
      g_assert_cmpint(navigator_is_video_file(p_file), ==, GGAZE_HAVE_VIDEO);
      g_assert_false(navigator_is_image_file(a_names[u], NULL));
      g_object_unref(p_file);
   }
   touch_file(c_dir, "g.mp4.jpg");
   touch_file(c_dir, "h.mp4.bak");
   touch_file(c_dir, ".hidden.mov");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   g_assert_cmpuint(navigator_get_count(p_nav), ==,
                    1 + GGAZE_HAVE_VIDEO * G_N_ELEMENTS(a_names));
   navigator_last(p_nav);
   g_assert_false(navigator_is_video_file(navigator_get_current(p_nav)));
   assert_name(navigator_get_current(p_nav), "g.mp4.jpg");
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_hide_raw_sidecars(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "img.jpg", "x", 1);
   write_file(c_dir, "img.raf", "x", 1);    /* RAW twin of img.jpg */
   write_file(c_dir, "lonely.nef", "x", 1); /* no JPEG twin -> kept */

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 2); /* img.jpg, lonely.nef */
   g_assert_true(navigator_get_hide_raw(p_nav));

   navigator_set_hide_raw(p_nav, FALSE);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 3); /* all three */

   navigator_delete(p_nav);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* navigator_is_raw_name is what window.c asks before blaming a file the
 * listing skipped: only the RAW table counts, case-insensitively, and a
 * name with no extension (or only a leading dot) is not RAW. */
static void
test_is_raw_name(void) {
   g_assert_true(navigator_is_raw_name("img.raf"));
   g_assert_true(navigator_is_raw_name("IMG_0001.CR2"));
   g_assert_true(navigator_is_raw_name("shot.Nef"));
   g_assert_false(navigator_is_raw_name("img.jpg"));
   g_assert_false(navigator_is_raw_name("notes.txt"));
   g_assert_false(navigator_is_raw_name("noext"));
   g_assert_false(navigator_is_raw_name(".cr2"));
}

static void
test_sort_time_and_size(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "12345", 5);
   write_file(c_dir, "b.jpg", "0123456789ABCDEF", 16);
   GFile *p_small = file_ref(c_dir, "a.jpg");
   GFile *p_big   = file_ref(c_dir, "b.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpint(navigator_get_sort(p_nav), ==, GGAZE_SORT_NAME);
   assert_name(navigator_get_current(p_nav), "a.jpg");

   navigator_set_sort(p_nav, GGAZE_SORT_SIZE);
   assert_name(navigator_get_file(p_nav, 0), "a.jpg"); /* size 5 < 16 */

   /* Give a.jpg a newer mtime than b.jpg via a direct attribute set. */
   guint64 u_t_old  = (guint64)1000000;
   guint64 u_t_new  = (guint64)9000000;
   GError *p_seterr = NULL;
   g_assert_true(g_file_set_attribute(p_big, "time::modified",
                                      G_FILE_ATTRIBUTE_TYPE_UINT64, &u_t_old,
                                      G_FILE_QUERY_INFO_NONE, NULL, &p_seterr));
   g_assert_no_error(p_seterr);
   g_assert_true(g_file_set_attribute(p_small, "time::modified",
                                      G_FILE_ATTRIBUTE_TYPE_UINT64, &u_t_new,
                                      G_FILE_QUERY_INFO_NONE, NULL, &p_seterr));
   g_assert_no_error(p_seterr);

   navigator_set_sort(p_nav, GGAZE_SORT_TIME);
   /* ascending: b.jpg (older) first, a.jpg (newer) last. */
   assert_name(navigator_get_file(p_nav, 0), "b.jpg");
   assert_name(navigator_get_file(p_nav, navigator_get_count(p_nav) - 1),
               "a.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_small);
   g_object_unref(p_big);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_prev_next_wrap(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);

   g_assert_true(navigator_next(p_nav));
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 1);
   g_assert_true(navigator_next(p_nav));
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 2);
   g_assert_true(navigator_next(p_nav)); /* wrap to 0 */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);
   g_assert_true(navigator_prev(p_nav)); /* wrap to last */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 2);

   navigator_set_wrap(p_nav, FALSE);
   g_assert_cmpint(navigator_get_wrap(p_nav), ==, FALSE);
   navigator_last(p_nav);
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 2);
   g_assert_false(navigator_next(p_nav)); /* no wrap */
   navigator_first(p_nav);
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);
   g_assert_false(navigator_prev(p_nav)); /* no wrap */

   navigator_delete(p_nav);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_set_current_file(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   GFile *p_b = file_ref(c_dir, "b.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0); /* a.jpg */

   g_assert_true(navigator_set_current_file(p_nav, p_b)); /* b.jpg at idx 1 */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 1);
   assert_name(navigator_get_current(p_nav), "b.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_marks(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);

   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 0);
   navigator_toggle_mark(p_nav, p_b);
   g_assert_true(navigator_is_marked(p_nav, p_b));
   g_assert_false(navigator_is_marked(p_nav, p_a));
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 1);
   navigator_toggle_mark(p_nav, p_b); /* untoggle */
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 0);

   navigator_mark_range(p_nav, p_a, p_c); /* mark a, b, c */
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 3);

   /* marks survive a re-sort */
   navigator_set_sort(p_nav, GGAZE_SORT_SIZE);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 3);
   g_assert_true(navigator_is_marked(p_nav, p_a));

   GList *p_marks = navigator_get_marks(p_nav);
   g_assert_cmpint(g_list_length(p_marks), ==, 3);
   g_list_free_full(p_marks, (GDestroyNotify)g_object_unref);

   navigator_clear_marks(p_nav);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 0);

   navigator_mark_all(p_nav);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 3);

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* `v` toggle-on records the anchor used by `V` range-mark; unmarking the
 * anchor drops it. navigator_mark_removed clears the mark (decision Q) and
 * the anchor if it was the removed file, without touching unrelated marks. */
static void
test_marks_anchor_and_remove(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);

   /* No anchor until a mark is toggled on. */
   g_assert_null(navigator_get_last_mark(p_nav));
   navigator_toggle_mark(p_nav, p_a); /* mark a, anchor = a */
   g_assert_true(g_file_equal(navigator_get_last_mark(p_nav), p_a));
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 1);

   /* Range from anchor a to current c marks a, b, c. */
   navigator_set_current_file(p_nav, p_c);
   navigator_mark_range(p_nav, navigator_get_last_mark(p_nav), p_c);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 3);

   /* Unmarking the anchor drops it; the other marks remain. */
   navigator_toggle_mark(p_nav, p_a); /* unmark a (was the anchor) */
   g_assert_null(navigator_get_last_mark(p_nav));
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 2);
   g_assert_true(navigator_is_marked(p_nav, p_b));
   g_assert_true(navigator_is_marked(p_nav, p_c));

   /* Re-marking a sets the anchor again; clearing marks drops it. */
   navigator_toggle_mark(p_nav, p_a); /* mark a, anchor = a */
   g_assert_true(g_file_equal(navigator_get_last_mark(p_nav), p_a));
   navigator_clear_marks(p_nav);
   g_assert_null(navigator_get_last_mark(p_nav));
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 0);

   /* mark_removed clears that file's mark but leaves unrelated marks, and
    * drops the anchor when the removed file was the anchor. */
   navigator_toggle_mark(p_nav, p_b); /* mark b, anchor = b */
   navigator_toggle_mark(p_nav, p_c); /* mark c, anchor = c */
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 2);
   navigator_mark_removed(p_nav, p_c);
   g_assert_false(navigator_is_marked(p_nav, p_c));
   g_assert_true(navigator_is_marked(p_nav, p_b));
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 1);
   g_assert_null(navigator_get_last_mark(p_nav)); /* anchor was c -> cleared */
   /* mark_removed on the remaining (non-anchor) mark clears it too. */
   navigator_mark_removed(p_nav, p_b);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 0);

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The range anchor is dropped when its file leaves the listing via an
 * external delete + rescan (the monitor path), so `V` no-ops instead of
 * range-marking from a stale path. */
static void
test_marks_anchor_pruned_on_rescan(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);

   navigator_toggle_mark(p_nav, p_a); /* anchor = a */
   navigator_toggle_mark(p_nav, p_b);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 2);
   g_assert_true(g_file_equal(navigator_get_last_mark(p_nav), p_b));

   /* Externally delete a (the anchor's mark prunes on rescan). */
   g_assert_true(g_file_delete(p_a, NULL, NULL));
   navigator_rescan(p_nav);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 1); /* b remains */
   g_assert_false(navigator_is_marked(p_nav, p_a));

   /* Externally delete b: the anchor's file is gone, so the anchor drops. */
   g_assert_true(g_file_delete(p_b, NULL, NULL));
   navigator_rescan(p_nav);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 0);
   g_assert_null(navigator_get_last_mark(p_nav)); /* anchor pruned */

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_rescan_and_nearest_fallback(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_b = file_ref(c_dir, "b.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_current_file(p_nav, p_b); /* current = b.jpg (idx 1) */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 1);

   /* Delete b.jpg from disk and rescan: current gone -> nearest fallback. */
   g_assert_true(g_file_delete(p_b, NULL, NULL));
   navigator_rescan(p_nav);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 2);
   /* nearest by position: old idx 1 -> stays at idx 1 (now c.jpg). */
   assert_name(navigator_get_current(p_nav), "c.jpg");

   /* Adding a file via rescan keeps the current. */
   touch_file(c_dir, "d.jpg");
   navigator_rescan(p_nav);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 3);
   assert_name(navigator_get_current(p_nav), "c.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_remove_clears_mark_and_falls_back(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_b = file_ref(c_dir, "b.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_current_file(p_nav, p_b);
   navigator_mark_all(p_nav);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 3);

   g_assert_true(navigator_remove(p_nav, p_b)); /* remove current */
   g_assert_cmpint(navigator_get_count(p_nav), ==, 2);
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==,
                   2); /* b's mark cleared */
   /* nearest fallback: was idx 1 -> now c.jpg at idx 1. */
   assert_name(navigator_get_current(p_nav), "c.jpg");

   g_assert_false(navigator_remove(p_nav, p_b)); /* already gone */

   navigator_delete(p_nav);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_monitor_add(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_debounce_ms(p_nav, 5); /* fast for the test */
   g_assert_cmpint(navigator_get_count(p_nav), ==, 1);

   touch_file(c_dir, "b.jpg");
   g_object_set_data(G_OBJECT(p_nav), "want", GUINT_TO_POINTER(2));
   g_assert_true(pump_until(_count_is, p_nav, 2000));

   navigator_delete(p_nav);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* What the monitor subtests record of the "changed" emissions they see. */
typedef struct {
   guint    u_count;
   guint    u_flags;    /* every emission's flags, OR-ed */
   GFile   *p_watch;    /* borrowed: the file asked about */
   gboolean b_modified; /* p_watch was reported rewritten in some emission */
} ChangeLog;

static void
log_changed_cb(Navigator *p_nav, guint u_flags, gpointer p_data) {
   ChangeLog *p_log = (ChangeLog *)p_data;
   p_log->u_count++;
   p_log->u_flags |= u_flags;
   if (p_log->p_watch != NULL &&
       navigator_was_modified(p_nav, p_log->p_watch)) {
      p_log->b_modified = TRUE;
   }
}

static gboolean
_log_has_emission(gpointer p_data) {
   return (((ChangeLog *)p_data)->u_count > 0);
}

/* The monitor's rescans say exactly what changed, since a folder being
 * written to fires them several times a second and the views blinked on
 * every blanket "listing rebuilt": nothing for a file no view shows, LISTING
 * without CURSOR for a new picture next to the current one, and CONTENT (no
 * LISTING) naming the file for a rewrite in place -- after which the set
 * navigator_was_modified() answers from is empty again. */
static void
test_monitor_reports_exact_changes(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   GFile     *p_a    = file_ref(c_dir, "a.jpg");
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_debounce_ms(p_nav, 5);
   ChangeLog st_log = {0, 0, p_a, FALSE};
   g_signal_connect(p_nav, "changed", G_CALLBACK(log_changed_cb), &st_log);

   write_file(c_dir, "notes.txt", "x", 1); /* not listed: no emission */
   g_assert_false(pump_until(_log_has_emission, &st_log, 300));

   write_file(c_dir, "c.jpg", "x", 1);
   g_assert_true(pump_until(_log_has_emission, &st_log, 2000));
   pump_until(NULL, NULL, 100); /* the write's later events, if any */
   g_assert_cmpuint(st_log.u_flags & GGAZE_NAV_LISTING, !=, 0);
   g_assert_cmpuint(st_log.u_flags & GGAZE_NAV_CURSOR, ==, 0);
   g_assert_false(st_log.b_modified);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 3);

   st_log.u_count = 0;
   st_log.u_flags = 0;
   write_file(c_dir, "a.jpg", "yy", 2); /* the current file, rewritten */
   g_assert_true(pump_until(_log_has_emission, &st_log, 2000));
   pump_until(NULL, NULL, 100);
   g_assert_cmpuint(st_log.u_flags, ==, GGAZE_NAV_CONTENT);
   g_assert_true(st_log.b_modified);
   g_assert_false(navigator_was_modified(p_nav, p_a)); /* emission over */

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A Shift+cursor selection: everything between the anchor and the cursor is
 * marked, and moving the cursor back towards (or past) the anchor gives
 * back what only the old stretch covered. */
static void
test_extend_marks(void) {
   char       *c_dir     = make_temp_dir();
   const char *c_names[] = {"a.jpg", "b.jpg", "c.jpg", "d.jpg", "e.jpg"};
   GFile      *p_f[5];
   for (gsize u = 0; u < 5; u++) {
      touch_file(c_dir, c_names[u]);
      p_f[u] = file_ref(c_dir, c_names[u]);
   }
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);

   navigator_extend_marks(p_nav, p_f[1], p_f[1], p_f[3]); /* b -> d */
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 3);
   g_assert_true(navigator_is_marked(p_nav, p_f[2]));
   navigator_extend_marks(p_nav, p_f[1], p_f[3], p_f[2]); /* back to c */
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 2);
   g_assert_false(navigator_is_marked(p_nav, p_f[3]));
   navigator_extend_marks(p_nav, p_f[1], p_f[2], p_f[0]); /* past the anchor */
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 2);
   g_assert_true(navigator_is_marked(p_nav, p_f[0]));
   g_assert_true(navigator_is_marked(p_nav, p_f[1]));
   g_assert_false(navigator_is_marked(p_nav, p_f[2]));

   /* Reversing over an explicit mark cannot take it (or the V anchor)
    * away with the temporary part of the range. */
   navigator_clear_marks(p_nav);
   navigator_toggle_mark(p_nav, p_f[3]);
   navigator_extend_marks(p_nav, p_f[1], p_f[1], p_f[4]);
   navigator_extend_marks(p_nav, p_f[1], p_f[4], p_f[0]);
   g_assert_true(navigator_is_marked(p_nav, p_f[3]));
   g_assert_true(navigator_get_last_mark(p_nav) == p_f[3]);
   g_assert_false(navigator_is_marked(p_nav, p_f[4]));
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 3);
   navigator_finish_selection(p_nav, FALSE);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 1);
   g_assert_true(navigator_is_marked(p_nav, p_f[3]));

   /* Explicit range and mark-all also keep overlapping temporary marks. */
   navigator_extend_marks(p_nav, p_f[0], p_f[0], p_f[2]);
   navigator_mark_range(p_nav, p_f[1], p_f[3]);
   navigator_finish_selection(p_nav, FALSE);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 3);
   g_assert_false(navigator_is_marked(p_nav, p_f[0]));
   navigator_extend_marks(p_nav, p_f[3], p_f[3], p_f[4]);
   navigator_mark_all(p_nav);
   navigator_finish_selection(p_nav, FALSE);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 5);

   navigator_delete(p_nav);
   for (gsize u = 0; u < 5; u++) {
      g_object_unref(p_f[u]);
   }
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_reopen_listing(void) {
   char  *c_dir = make_temp_dir();
   GFile *p_dir = g_file_new_for_path(c_dir);
   write_file(c_dir, "img10.jpg", "1", 1);
   write_file(c_dir, "img2.jpg", "222", 3);
   write_file(c_dir, "noext", "GIF89a\001\000\001\000", 10);
   touch_file(c_dir, ".ignore.jpg");
   for (int i = 0; i < 2; i++) {
      Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
      g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
      assert_name(navigator_get_file(p_nav, 0), "img2.jpg");
      assert_name(navigator_get_file(p_nav, 2), "noext");
      navigator_set_sort(p_nav, GGAZE_SORT_SIZE);
      assert_name(navigator_get_file(p_nav, 0), i ? "img2.jpg" : "img10.jpg");
      navigator_delete(p_nav);
      write_file(c_dir, "img10.jpg", "4444", 4);
   }
   write_file(c_dir, "noext", "plain text", -1);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Sub-folders are listed apart from the images, by name, without the
 * dot-folders; one appearing later is a LISTING change for the views. */
static void
test_subdirs(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   const char *c_subs[] = {"zeta", "alpha", ".Trash"};
   for (gsize u = 0; u < G_N_ELEMENTS(c_subs); u++) {
      char *c_sub = g_build_filename(c_dir, c_subs[u], NULL);
      g_assert_cmpint(g_mkdir(c_sub, 0700), ==, 0);
      g_free(c_sub);
   }
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_debounce_ms(p_nav, 5);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 1);
   g_assert_cmpuint(navigator_get_subdir_count(p_nav), ==, 2);
   assert_name(navigator_get_subdir(p_nav, 0), "alpha");
   assert_name(navigator_get_subdir(p_nav, 1), "zeta");
   g_assert_null(navigator_get_subdir(p_nav, 2));

   ChangeLog st_log = {0, 0, NULL, FALSE};
   g_signal_connect(p_nav, "changed", G_CALLBACK(log_changed_cb), &st_log);
   char *c_new = g_build_filename(c_dir, "beta", NULL);
   g_assert_cmpint(g_mkdir(c_new, 0700), ==, 0);
   g_assert_true(pump_until(_log_has_emission, &st_log, 2000));
   g_assert_cmpuint(st_log.u_flags, ==, GGAZE_NAV_LISTING);
   g_assert_cmpuint(navigator_get_subdir_count(p_nav), ==, 3);
   assert_name(navigator_get_subdir(p_nav, 1), "beta");

   navigator_delete(p_nav);
   g_object_unref(p_dirf);
   for (gsize u = 0; u < G_N_ELEMENTS(c_subs); u++) {
      char *c_sub = g_build_filename(c_dir, c_subs[u], NULL);
      g_rmdir(c_sub);
      g_free(c_sub);
   }
   g_rmdir(c_new);
   g_free(c_new);
   ggtest_cleanup_temp_dir(c_dir);
}

typedef struct {
   guint u_n;
   guint u_flags; /* the last emission */
} NameLog;

static void
name_log_cb(Navigator *p_nav, guint u_flags, gpointer p_data) {
   (void)p_nav;
   NameLog *p_log = (NameLog *)p_data;
   p_log->u_n++;
   p_log->u_flags = u_flags;
}

/* Fragments, case, a blank query, and a NULL basename. */
static void
test_name_matches(void) {
   g_assert_true(navigator_name_matches("Cat.JPG", "cat"));
   g_assert_true(navigator_name_matches("Cat.JPG", "JPG"));
   g_assert_false(navigator_name_matches("Cat.JPG", "dog"));
   g_assert_true(navigator_name_matches("dog.png", "cat dog"));
   g_assert_true(navigator_name_matches("a.jpg", "a.jpg b"));
   g_assert_true(navigator_name_matches("b.png", "a.jpg b"));
   g_assert_false(navigator_name_matches("mid.jpg", "a.jpg b"));
   g_assert_true(navigator_name_matches("anything", NULL));
   g_assert_true(navigator_name_matches("anything", ""));
   g_assert_true(navigator_name_matches("anything", " \t "));
   g_assert_false(navigator_name_matches(NULL, "a"));
   g_assert_true(navigator_name_matches(NULL, NULL));
   g_assert_true(navigator_name_matches(NULL, "  "));
   g_assert_true(navigator_name_matches("Äpfel.jpg", "ä"));
   g_assert_true(navigator_name_matches("äpfel.jpg", "Ä"));
}

/* "a" keeps a.jpg and cat.jpg; a sub-folder is not narrowed; the same
 * query emits nothing; a query that hides the current file moves it. */
static void
test_name_filter_listing(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.png");
   touch_file(c_dir, "cat.jpg");
   touch_file(c_dir, "mid.jpg");
   char *c_sub = g_build_filename(c_dir, "album", NULL);
   g_assert_cmpint(g_mkdir(c_sub, 0700), ==, 0);
   g_free(c_sub);

   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 4);
   g_assert_cmpuint(navigator_get_subdir_count(p_nav), ==, 1);
   g_assert_null(navigator_get_name_filter(p_nav));
   assert_name(navigator_get_current(p_nav), "a.jpg");

   NameLog st = {0, 0};
   g_signal_connect(p_nav, "changed", G_CALLBACK(name_log_cb), &st);
   navigator_set_name_filter(p_nav, "a");
   g_assert_cmpuint(st.u_n, ==, 1);
   g_assert_cmpuint(st.u_flags & GGAZE_NAV_LISTING, !=, 0);
   g_assert_cmpuint(st.u_flags & GGAZE_NAV_CURSOR, ==, 0);
   g_assert_cmpstr(navigator_get_name_filter(p_nav), ==, "a");
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   assert_name(navigator_get_file(p_nav, 0), "a.jpg");
   assert_name(navigator_get_file(p_nav, 1), "cat.jpg");
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_cmpuint(navigator_get_subdir_count(p_nav), ==, 1);

   navigator_set_name_filter(p_nav, "a");
   navigator_set_name_filter(p_nav, "  a  "); /* strips to the same query */
   g_assert_cmpuint(st.u_n, ==, 1);

   navigator_set_name_filter(p_nav, "cat");
   g_assert_cmpuint(st.u_flags & GGAZE_NAV_CURSOR, !=, 0);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 1);
   assert_name(navigator_get_current(p_nav), "cat.jpg");
   g_assert_cmpstr(navigator_get_name_filter(p_nav), ==, "cat");

   navigator_set_name_filter(p_nav, "a.jpg b");
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   assert_name(navigator_get_file(p_nav, 0), "a.jpg");
   assert_name(navigator_get_file(p_nav, 1), "b.png");

   g_signal_handlers_disconnect_by_data(p_nav, &st);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A query that matches nothing parks the cursor; clearing it (including
 * a whitespace-only query) brings the listing and the cursor back. The
 * same clear twice emits once. A re-read keeps the query. */
static void
test_name_filter_clear(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.png");
   touch_file(c_dir, "cat.jpg");
   char *c_sub = g_build_filename(c_dir, "album", NULL);
   g_assert_cmpint(g_mkdir(c_sub, 0700), ==, 0);
   g_free(c_sub);

   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   NameLog    st    = {0, 0};
   g_signal_connect(p_nav, "changed", G_CALLBACK(name_log_cb), &st);

   navigator_set_name_filter(p_nav, "zzz");
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 0);
   g_assert_null(navigator_get_current(p_nav));
   g_assert_cmpuint(navigator_get_subdir_count(p_nav), ==, 1);

   navigator_set_name_filter(p_nav, "   ");
   g_assert_null(navigator_get_name_filter(p_nav));
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   assert_name(navigator_get_current(p_nav), "a.jpg"); /* unparked */
   guint u_cleared = st.u_n;
   navigator_set_name_filter(p_nav, NULL); /* already clear: no emission */
   g_assert_cmpuint(st.u_n, ==, u_cleared);

   navigator_set_name_filter(p_nav, "cat");
   navigator_rescan(p_nav); /* the query survives a re-read */
   g_assert_cmpstr(navigator_get_name_filter(p_nav), ==, "cat");
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 1);
   assert_name(navigator_get_current(p_nav), "cat.jpg");

   g_signal_handlers_disconnect_by_data(p_nav, &st);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A matching placeholder stays listed; one the query misses does not. */
static void
test_name_filter_placeholder(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.png");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   GFile     *p_a   = file_ref(c_dir, "a.jpg");
   navigator_set_name_filter(p_nav, "a");
   navigator_mark_removed(p_nav, p_a);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 1);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 0);
   assert_name(navigator_get_file(p_nav, 0), "a.jpg");

   navigator_set_name_filter(p_nav, "b");
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 1);
   assert_name(navigator_get_file(p_nav, 0), "b.png");
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 1);

   navigator_set_name_filter(p_nav, NULL);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 1);

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Count only live matches up to the cursor, even when the sort changes
 * where a hidden file and a matching placeholder fall. */
static void
test_name_filter_counts(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "1234", 4);
   write_file(c_dir, "b.png", "12", 2);
   write_file(c_dir, "c.jpg", "1", 1);
   write_file(c_dir, "d.jpg", "123", 3);
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_name_filter(p_nav, ".jpg");
   g_assert_true(navigator_set_current(p_nav, 1));
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 2);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 3);

   navigator_set_sort(p_nav, GGAZE_SORT_SIZE);
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 1);
   GFile *p_d = navigator_get_file(p_nav, 1);
   assert_name(p_d, "d.jpg");
   navigator_mark_removed(p_nav, p_d);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 2);
   g_assert_true(navigator_last(p_nav));
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 2);
   navigator_mark_all(p_nav);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 2);
   g_assert_false(navigator_is_marked(p_nav, p_d));

   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A mark on a hidden file stays. mark-all and a range only touch files
 * the filter is showing, so a range cannot mark (or unmark) a hidden one. */
static void
test_name_filter_marks(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a1.jpg");
   touch_file(c_dir, "a2.jpg");
   touch_file(c_dir, "a3.jpg");
   touch_file(c_dir, "hidden.png");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   GFile     *p_a1  = file_ref(c_dir, "a1.jpg");
   GFile     *p_a2  = file_ref(c_dir, "a2.jpg");
   GFile     *p_a3  = file_ref(c_dir, "a3.jpg");
   GFile     *p_hid = file_ref(c_dir, "hidden.png");

   navigator_toggle_mark(p_nav, p_hid);
   navigator_set_name_filter(p_nav, ".jpg");
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   g_assert_true(navigator_is_marked(p_nav, p_hid));
   navigator_mark_all(p_nav);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 4);
   g_assert_true(navigator_is_marked(p_nav, p_hid));
   GList *p_marks = navigator_get_marks(p_nav);
   g_assert_cmpuint(g_list_length(p_marks), ==, 4);
   g_assert_true(g_file_equal(p_marks->data, p_a1));
   g_assert_true(g_file_equal(p_marks->next->data, p_a2));
   g_assert_true(g_file_equal(p_marks->next->next->data, p_a3));
   g_assert_true(g_file_equal(g_list_last(p_marks)->data, p_hid));
   g_list_free_full(p_marks, g_object_unref);

   navigator_clear_marks(p_nav);
   navigator_set_name_filter(p_nav, "a1"); /* only a1.jpg is shown */
   navigator_mark_all(p_nav);
   g_assert_true(navigator_is_marked(p_nav, p_a1));
   g_assert_false(navigator_is_marked(p_nav, p_a2));
   g_assert_false(navigator_is_marked(p_nav, p_a3));
   g_assert_false(navigator_is_marked(p_nav, p_hid));

   navigator_delete(p_nav);
   g_object_unref(p_a1);
   g_object_unref(p_a2);
   g_object_unref(p_a3);
   g_object_unref(p_hid);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* a2.jpg sorts between a1 and a3. A range across that gap must not mark
 * it, and must not take a mark it already has. */
static void
test_name_filter_range(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a1.jpg");
   touch_file(c_dir, "a2.jpg");
   touch_file(c_dir, "a3.jpg");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   GFile     *p_a1  = file_ref(c_dir, "a1.jpg");
   GFile     *p_a2  = file_ref(c_dir, "a2.jpg");
   GFile     *p_a3  = file_ref(c_dir, "a3.jpg");

   navigator_set_name_filter(p_nav, "a1.jpg a3.jpg");
   navigator_mark_range(p_nav, p_a1, p_a3);
   g_assert_true(navigator_is_marked(p_nav, p_a1));
   g_assert_false(navigator_is_marked(p_nav, p_a2));
   g_assert_true(navigator_is_marked(p_nav, p_a3));
   navigator_toggle_mark(p_nav, p_a2);
   navigator_unmark_range(p_nav, p_a1, p_a3);
   g_assert_false(navigator_is_marked(p_nav, p_a1));
   g_assert_true(navigator_is_marked(p_nav, p_a2));
   g_assert_false(navigator_is_marked(p_nav, p_a3));

   /* Extending backwards and shrinking again keeps the hidden mark. */
   navigator_extend_marks(p_nav, p_a3, p_a3, p_a1);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 3);
   navigator_extend_marks(p_nav, p_a3, p_a1, p_a3);
   g_assert_false(navigator_is_marked(p_nav, p_a1));
   g_assert_true(navigator_is_marked(p_nav, p_a2));
   g_assert_true(navigator_is_marked(p_nav, p_a3));

   navigator_delete(p_nav);
   g_object_unref(p_a1);
   g_object_unref(p_a2);
   g_object_unref(p_a3);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* prev/next/first/last stay inside the matches, and a hidden file cannot
 * become current. */
static void
test_name_filter_steps(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.png");
   touch_file(c_dir, "c.jpg");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   GFile     *p_b   = file_ref(c_dir, "b.png");
   navigator_set_name_filter(p_nav, ".jpg");
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);

   g_assert_true(navigator_next(p_nav));
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_true(navigator_next(p_nav)); /* wrap */
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_true(navigator_prev(p_nav));
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_true(navigator_first(p_nav));
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_true(navigator_last(p_nav));
   assert_name(navigator_get_current(p_nav), "c.jpg");

   g_assert_false(navigator_set_current_file(p_nav, p_b));
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_true(navigator_set_current(p_nav, 0)); /* shown index */
   assert_name(navigator_get_current(p_nav), "a.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_b);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The two filters intersect. Turning one off leaves the other and all
 * marks untouched, including a mark hidden by the search. */
static void
test_marked_only_listing(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.png");
   touch_file(c_dir, "c.jpg");
   char *c_sub = g_build_filename(c_dir, "album", NULL);
   g_assert_cmpint(g_mkdir(c_sub, 0700), ==, 0);
   g_free(c_sub);
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   GFile     *p_a   = navigator_get_file(p_nav, 0);
   navigator_toggle_mark(p_nav, navigator_get_file(p_nav, 1));
   navigator_toggle_mark(p_nav, navigator_get_file(p_nav, 2));
   NameLog st = {0, 0};
   g_signal_connect(p_nav, "changed", G_CALLBACK(name_log_cb), &st);
   g_assert_false(navigator_get_marked_only(p_nav));
   navigator_set_marked_only(p_nav, TRUE);
   navigator_set_marked_only(p_nav, TRUE);
   g_assert_cmpuint(st.u_n, ==, 1);
   g_assert_cmpuint(st.u_flags, ==, GGAZE_NAV_LISTING | GGAZE_NAV_CURSOR);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   g_assert_cmpuint(navigator_get_subdir_count(p_nav), ==, 0);
   g_assert_null(navigator_get_subdir(p_nav, 0));
   g_assert_false(navigator_set_current_file(p_nav, p_a));
   assert_name(navigator_get_current(p_nav), "b.png");
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);
   navigator_set_wrap(p_nav, FALSE);
   g_assert_false(navigator_prev(p_nav)); /* hidden prefix */
   navigator_set_wrap(p_nav, TRUE);
   g_assert_true(navigator_prev(p_nav)); /* wrap */
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 1);
   g_assert_true(navigator_next(p_nav)); /* wrap over the same gap */
   assert_name(navigator_get_current(p_nav), "b.png");
   g_assert_true(navigator_last(p_nav));
   navigator_set_name_filter(p_nav, ".jpg");
   g_assert_cmpuint(st.u_flags, ==, GGAZE_NAV_LISTING);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 1);
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 1);
   g_assert_false(navigator_next(p_nav));
   touch_file(c_dir, "new.jpg");
   navigator_rescan(p_nav);
   g_assert_true(navigator_get_marked_only(p_nav));
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 1);
   assert_name(navigator_get_file(p_nav, 0), "c.jpg");
   navigator_set_marked_only(p_nav, FALSE);
   g_assert_cmpuint(st.u_flags, ==, GGAZE_NAV_LISTING);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 2);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   g_assert_cmpuint(navigator_get_subdir_count(p_nav), ==, 1);
   assert_name(navigator_get_current(p_nav), "c.jpg");
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The last unmark parks the cursor. A new mark or leaving the filtered
 * view picks a live file again, even after removals. */
static void
test_marked_only_changes(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.png");
   touch_file(c_dir, "c.jpg");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   GFile     *p_a   = navigator_get_file(p_nav, 0);
   GFile     *p_b   = navigator_get_file(p_nav, 1);
   GFile     *p_c   = navigator_get_file(p_nav, 2);
   navigator_mark_all(p_nav);
   navigator_set_marked_only(p_nav, TRUE);
   NameLog st = {0, 0};
   g_signal_connect(p_nav, "changed", G_CALLBACK(name_log_cb), &st);
   navigator_toggle_mark(p_nav, p_a);
   g_assert_cmpuint(st.u_n, ==, 1);
   g_assert_cmpuint(st.u_flags, ==,
                    GGAZE_NAV_MARKS | GGAZE_NAV_LISTING | GGAZE_NAV_CURSOR);
   assert_name(navigator_get_current(p_nav), "b.png");
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);
   navigator_unmark_range(p_nav, p_b, p_c);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 0);
   g_assert_null(navigator_get_current(p_nav));
   navigator_toggle_mark(p_nav, p_c);
   assert_name(navigator_get_current(p_nav), "c.jpg");
   navigator_toggle_mark(p_nav, p_b);
   navigator_mark_removed(p_nav, p_c);
   g_assert_cmpuint(st.u_flags & GGAZE_NAV_REMOVED, !=, 0);
   assert_name(navigator_get_current(p_nav), "b.png");
   navigator_clear_marks(p_nav);
   g_assert_null(navigator_get_current(p_nav));
   navigator_set_marked_only(p_nav, FALSE);
   assert_name(navigator_get_current(p_nav), "a.jpg");
   navigator_set_marked_only(p_nav, TRUE);
   g_assert_null(navigator_get_current(p_nav));
   navigator_toggle_mark(p_nav, p_a);
   navigator_toggle_mark(p_nav, p_b);
   GList *p_marks = navigator_get_marks(p_nav);
   st.u_n         = 0;
   navigator_mark_removed_list(p_nav, p_marks);
   g_list_free_full(p_marks, g_object_unref);
   g_assert_cmpuint(st.u_n, ==, 1);
   g_assert_null(navigator_get_current(p_nav));
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 0);
   navigator_set_marked_only(p_nav, FALSE);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 0);
   g_assert_null(navigator_get_current(p_nav));
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
on_changed_cb(Navigator *p_nav, guint u_flags, gpointer p_data) {
   (void)p_nav;
   g_assert_cmpuint(u_flags, !=, 0);
   (*(gint *)p_data)++;
}

static void
test_changed_signal(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.jpg");
   GFile     *p_dirf  = g_file_new_for_path(c_dir);
   Navigator *p_nav   = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   gint       i_count = 0;
   g_signal_connect(p_nav, "changed", G_CALLBACK(on_changed_cb), &i_count);

   navigator_emit_changed(p_nav);
   g_assert_cmpint(i_count, ==, 1);
   navigator_next(p_nav);
   g_assert_cmpint(i_count, ==, 2);
   navigator_set_sort(p_nav, GGAZE_SORT_SIZE);
   g_assert_cmpint(i_count, ==, 3);
   navigator_clear_marks(p_nav);
   g_assert_cmpint(i_count, ==, 4);

   navigator_delete(p_nav);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_empty_dir(void) {
   char      *c_dir  = make_temp_dir();
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);

   g_assert_cmpint(navigator_get_count(p_nav), ==, 0);
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, -1);
   g_assert_null(navigator_get_current(p_nav));
   g_assert_false(navigator_prev(p_nav));
   g_assert_false(navigator_next(p_nav));
   g_assert_false(navigator_first(p_nav));
   g_assert_false(navigator_last(p_nav));
   g_assert_cmpint(navigator_get_mark_count(p_nav), ==, 0);
   g_assert_null(navigator_get_marks(p_nav));
   g_assert_cmpint(navigator_get_remaining(p_nav), ==, 0);
   g_assert_true(g_file_equal(navigator_get_dir(p_nav), p_dirf));

   navigator_delete(p_nav);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_remove_before_cursor(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_current_file(p_nav, p_c); /* current = c.jpg (idx 2) */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 2);
   g_assert_true(navigator_remove(p_nav, p_a)); /* remove idx 0 */
   /* cursor decrements: c.jpg stays current, now at idx 1. */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 1);
   assert_name(navigator_get_current(p_nav), "c.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Removing a hidden file shifts both matches in the underlying listing. */
static void
test_remove_hidden(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.png");
   touch_file(c_dir, "b.jpg");
   touch_file(c_dir, "c.jpg");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   GFile     *p_a   = file_ref(c_dir, "a.png");
   navigator_toggle_mark(p_nav, navigator_get_file(p_nav, 2));
   navigator_toggle_mark(p_nav, p_a);
   navigator_set_name_filter(p_nav, ".jpg");

   g_assert_true(navigator_remove(p_nav, p_a));
   g_assert_false(navigator_remove(p_nav, p_a));
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   assert_name(navigator_get_file(p_nav, 0), "b.jpg");
   assert_name(navigator_get_file(p_nav, 1), "c.jpg");
   assert_name(navigator_get_current(p_nav), "b.jpg");
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 1);
   g_assert_true(navigator_is_marked(p_nav, navigator_get_file(p_nav, 1)));
   g_assert_null(navigator_get_last_mark(p_nav));

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Fall forward past a hidden neighbour and a placeholder, then back. */
static void
test_remove_filtered_current(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.jpg");
   touch_file(c_dir, "c.png");
   touch_file(c_dir, "d.jpg");
   touch_file(c_dir, "e.jpg");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_name_filter(p_nav, ".jpg");
   navigator_mark_removed(p_nav, navigator_get_file(p_nav, 2));
   g_assert_true(navigator_set_current(p_nav, 1));

   g_assert_true(navigator_remove(p_nav, navigator_get_current(p_nav)));
   assert_name(navigator_get_current(p_nav), "e.jpg");
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 2);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 2);
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 2);

   g_assert_true(navigator_remove(p_nav, navigator_get_current(p_nav)));
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 1);
   assert_name(navigator_get_file(p_nav, 1), "d.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_remove_only_match(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.png");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_name_filter(p_nav, ".jpg");

   g_assert_true(navigator_remove(p_nav, navigator_get_current(p_nav)));
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 0);
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, -1);
   g_assert_null(navigator_get_current(p_nav));
   g_assert_false(navigator_next(p_nav));
   navigator_set_name_filter(p_nav, NULL);
   assert_name(navigator_get_current(p_nav), "b.png");

   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* --- navigation over removed/dimmed entries (fu0) --------------------- */

/* next/prev skip removed (dimmed) entries and land on a live one. With three
 * files and the middle one removed, next from the first lands on the third,
 * and prev from the third lands on the first. */
static void
test_nav_skips_removed(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_mark_removed(p_nav, p_b); /* b dimmed; current still a (idx 0) */
   g_assert_cmpint(navigator_get_remaining(p_nav), ==, 2);

   /* next from a skips b -> c. */
   g_assert_true(navigator_next(p_nav));
   assert_name(navigator_get_current(p_nav), "c.jpg");
   /* prev from c skips b -> a. */
   g_assert_true(navigator_prev(p_nav));
   assert_name(navigator_get_current(p_nav), "a.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
count_changed_cb(Navigator *p_nav, guint u_flags, gpointer p_data) {
   (void)p_nav;
   (void)u_flags;
   (*(guint *)p_data)++;
}

/* 9p4: removing a whole selection is ONE change. A move of N marked files
 * dimmed them one navigator_mark_removed at a time: N "changed" emissions,
 * each of which makes the grid walk all of its cells -- N x N work on the
 * main thread for a selection the size of the folder. Files that are not
 * listed are ignored (the listing must never gain a removed entry it does
 * not list). */
static void
test_mark_removed_list_is_one_change(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a     = file_ref(c_dir, "a.jpg");
   GFile *p_b     = file_ref(c_dir, "b.jpg");
   GFile *p_other = file_ref(c_dir, "not-listed.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_toggle_mark(p_nav, p_a);
   guint u_changes = 0;
   g_signal_connect(p_nav, "changed", G_CALLBACK(count_changed_cb), &u_changes);
   GList *p_list = g_list_prepend(NULL, p_other);
   p_list        = g_list_prepend(p_list, p_b);
   p_list        = g_list_prepend(p_list, p_a);
   navigator_mark_removed_list(p_nav, p_list);
   g_assert_cmpuint(u_changes, ==, 1);
   g_assert_true(navigator_is_removed(p_nav, p_a));
   g_assert_true(navigator_is_removed(p_nav, p_b));
   g_assert_false(navigator_is_removed(p_nav, p_other));
   g_assert_false(navigator_is_marked(p_nav, p_a)); /* marks go with it */
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 1);

   navigator_mark_removed_list(p_nav, p_list); /* nothing new: no change */
   g_assert_cmpuint(u_changes, ==, 1);
   g_list_free(p_list);
   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_other);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* oo4: the navigator knows which RAW it hides behind a JPEG, so that an
 * action on the JPEG can say that its twin stays behind. */
static void
test_hidden_raw_twin(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "A.RAF", "x", 1); /* a.jpg's twin, hidden */
   write_file(c_dir, "b.jpg", "x", 1); /* no twin */
   write_file(c_dir, "c.cr2", "x", 1); /* a RAW without a JPEG: listed */
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.cr2");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   g_assert_cmpstr(navigator_get_hidden_raw_twin(p_nav, p_a), ==, "A.RAF");
   g_assert_null(navigator_get_hidden_raw_twin(p_nav, p_b));
   g_assert_null(navigator_get_hidden_raw_twin(p_nav, p_c));

   /* Shown, it is no hidden twin: it is a listed image like any other. */
   navigator_set_hide_raw(p_nav, FALSE);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 4);
   g_assert_null(navigator_get_hidden_raw_twin(p_nav, p_a));

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* on4: a removed entry (a grey placeholder) can be neither the cursor nor
 * marked, whoever asks: the grid could put its highlight on one and so
 * make it current, and `v` then marked a file no action can act on. */
static void
test_removed_is_never_current_or_marked(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_mark_removed(p_nav, p_b); /* current stays a (index 0) */

   g_assert_false(navigator_set_current_file(p_nav, p_b));
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_false(navigator_set_current(p_nav, 1));
   assert_name(navigator_get_current(p_nav), "a.jpg");
   navigator_toggle_mark(p_nav, p_b);
   g_assert_false(navigator_is_marked(p_nav, p_b));
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 0);

   /* A live entry is unaffected. */
   navigator_toggle_mark(p_nav, p_a);
   g_assert_true(navigator_is_marked(p_nav, p_a));
   g_assert_true(navigator_set_current(p_nav, 2));
   assert_name(navigator_get_current(p_nav), "c.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Wrap skips removed entries: with a, c live and b removed, next from c wraps
 * to a (not b), and prev from a wraps to c (not b). */
static void
test_nav_wrap_skips_removed(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_mark_removed(p_nav, p_b);

   navigator_set_current_file(p_nav, p_c); /* current = c (idx 2) */
   g_assert_true(navigator_next(p_nav));   /* wrap: c -> a (skip b) */
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_true(navigator_prev(p_nav)); /* wrap: a -> c (skip b) */
   assert_name(navigator_get_current(p_nav), "c.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* With wrap off, next/prev stop at the listing edge rather than wrap, and
 * still skip removed entries in-bounds. */
static void
test_nav_nowrap_stops_at_edge(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, FALSE, TRUE);
   navigator_mark_removed(p_nav, p_b);

   navigator_set_current_file(p_nav, p_a); /* current = a (idx 0) */
   g_assert_true(navigator_next(p_nav));   /* a -> c (skip b, in-bounds) */
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_false(navigator_next(p_nav)); /* at edge, no wrap */
   assert_name(navigator_get_current(p_nav), "c.jpg");
   g_assert_true(navigator_prev(p_nav)); /* c -> a (skip b, in-bounds) */
   assert_name(navigator_get_current(p_nav), "a.jpg");
   g_assert_false(navigator_prev(p_nav)); /* at edge, no wrap */

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* mn4: with wrap off, stepping off a REMOVED current entry at the listing
 * edge must not park the cursor while live images remain. next only scans
 * forward and found nothing behind the last entry, saw that current was
 * removed and parked at -1 -- the large view blanked and the title read
 * "0/3" with two images left (`m` on the last image did this). It now
 * falls back to the nearest live entry, in either direction. */
static void
test_nav_nowrap_removed_edge_falls_back(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   GFile     *p_a    = file_ref(c_dir, "a.jpg");
   GFile     *p_c    = file_ref(c_dir, "c.jpg");
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, FALSE, TRUE);

   navigator_set_current_file(p_nav, p_c); /* the last entry */
   navigator_mark_removed(p_nav, p_c);
   g_assert_true(navigator_next(p_nav)); /* nothing behind it: back to b */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 1);
   assert_name(navigator_get_current(p_nav), "b.jpg");
   g_assert_cmpuint(navigator_get_live_position(p_nav), ==, 2);

   /* The mirror image at the front: prev from a removed first entry. */
   navigator_set_current_file(p_nav, p_a);
   navigator_mark_removed(p_nav, p_a);
   g_assert_true(navigator_prev(p_nav));
   assert_name(navigator_get_current(p_nav), "b.jpg");
   /* On the only live entry now: nowhere to go, and it stays put. */
   g_assert_false(navigator_next(p_nav));
   g_assert_false(navigator_prev(p_nav));
   assert_name(navigator_get_current(p_nav), "b.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* When every entry is removed, next/prev park the cursor at -1 (no live
 * target) so the viewer clears; the entries stay listed for grid dimming. */
static void
test_nav_all_removed_parks(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_mark_removed(p_nav, p_a);
   navigator_mark_removed(p_nav, p_b);
   g_assert_cmpint(navigator_get_count(p_nav), ==, 2); /* still listed */
   g_assert_cmpint(navigator_get_remaining(p_nav), ==, 0);

   /* current was a (removed): next parks at -1. */
   g_assert_true(navigator_next(p_nav));
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, -1);
   g_assert_null(navigator_get_current(p_nav));
   /* Further navigation is a no-op (already no live target). */
   g_assert_false(navigator_next(p_nav));
   g_assert_false(navigator_prev(p_nav));
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, -1);

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* first/last skip removed entries and land on the first/last live one; with
 * all removed they park at -1. */
static void
test_first_last_skip_removed(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   write_file(c_dir, "d.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");
   GFile *p_d = file_ref(c_dir, "d.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_mark_removed(p_nav, p_b); /* middle block removed */
   navigator_mark_removed(p_nav, p_c);
   g_assert_cmpint(navigator_get_remaining(p_nav), ==, 2); /* a, d live */

   /* current is a (the first live): last skips b,c -> d, then first skips
    * b,c -> a. */
   g_assert_true(navigator_last(p_nav));
   assert_name(navigator_get_current(p_nav), "d.jpg");
   g_assert_true(navigator_first(p_nav));
   assert_name(navigator_get_current(p_nav), "a.jpg");

   /* Remove the last two live entries: first/last park at -1. */
   navigator_mark_removed(p_nav, p_a);
   navigator_mark_removed(p_nav, p_d);
   g_assert_cmpint(navigator_get_remaining(p_nav), ==, 0);
   g_assert_true(navigator_first(p_nav));
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, -1);
   g_assert_null(navigator_get_current(p_nav));

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_d);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Bulk-remove a contiguous block (the bulk-delete scenario from fu0): mark b
 * and c removed while current is b, then a single next lands on a live entry
 * (d), not on the adjacent removed c. */
static void
test_bulk_remove_then_next(void) {
   char *c_dir = make_temp_dir();
   write_file(c_dir, "a.jpg", "x", 1);
   write_file(c_dir, "b.jpg", "x", 1);
   write_file(c_dir, "c.jpg", "x", 1);
   write_file(c_dir, "d.jpg", "x", 1);
   GFile *p_a = file_ref(c_dir, "a.jpg");
   GFile *p_b = file_ref(c_dir, "b.jpg");
   GFile *p_c = file_ref(c_dir, "c.jpg");
   GFile *p_d = file_ref(c_dir, "d.jpg");

   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_current_file(p_nav, p_b); /* current = b (idx 1) */
   navigator_mark_removed(p_nav, p_b);     /* current now on a removed file */
   navigator_mark_removed(p_nav, p_c);     /* adjacent removed block */
   g_assert_cmpint(navigator_get_remaining(p_nav), ==, 2); /* a, d live */

   /* A single next must skip c and land on d (live), not c (removed). */
   g_assert_true(navigator_next(p_nav));
   assert_name(navigator_get_current(p_nav), "d.jpg");
   g_assert_false(navigator_is_removed(p_nav, navigator_get_current(p_nav)));

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_d);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* ln4: "remaining" is the number of LIVE LISTED entries. It used to be
 * count - removed, and navigator_mark_removed accepts a file that is not in
 * the listing (dropped by a rescan before its removal was applied), so the
 * difference came out one too low -- and wrapped to 4294967295 for a folder
 * with nothing listed, which kept the "All images trashed" page away. */
static void
test_remaining_ignores_unlisted_removed(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.jpg");
   GFile     *p_a    = file_ref(c_dir, "a.jpg");
   GFile     *p_gone = file_ref(c_dir, "never-listed.jpg");
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);

   navigator_mark_removed(p_nav, p_gone);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 2);
   navigator_mark_removed(p_nav, p_a); /* a listed one does count */
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 1);
   navigator_delete(p_nav);

   /* Nothing listed at all: 0, not UINT_MAX. */
   char      *c_empty = make_temp_dir();
   GFile     *p_edir  = g_file_new_for_path(c_empty);
   Navigator *p_enav  = navigator_new(p_edir, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_mark_removed(p_enav, p_gone);
   g_assert_cmpuint(navigator_get_remaining(p_enav), ==, 0);
   navigator_delete(p_enav);

   g_object_unref(p_edir);
   g_object_unref(p_a);
   g_object_unref(p_gone);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_empty);
   ggtest_cleanup_temp_dir(c_dir);
}

/* ln4: a file announced as "removal pending" that is gone at the next
 * re-read stays listed, as a removed placeholder where it was -- the worker
 * took it off the disk and the main thread has not dimmed it yet. Pending
 * alone changes nothing while the file is still there. */
static void
test_pending_removal_keeps_placeholder(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.jpg");
   touch_file(c_dir, "c.jpg");
   GFile     *p_b    = file_ref(c_dir, "b.jpg");
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);
   navigator_set_current_file(p_nav, p_b);

   navigator_toggle_mark(p_nav, p_b); /* range anchor */
   navigator_mark_all(p_nav);
   navigator_set_removal_pending(p_nav, p_b, TRUE);
   navigator_rescan(p_nav); /* still on disk: listed like any other */
   g_assert_false(navigator_is_removed(p_nav, p_b));
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 3);
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 3);
   g_assert_true(g_file_equal(navigator_get_last_mark(p_nav), p_b));

   g_assert_true(g_file_delete(p_b, NULL, NULL)); /* the worker got to it */
   navigator_rescan(p_nav);                       /* ... and a re-read first */
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   assert_name(navigator_get_file(p_nav, 1), "b.jpg"); /* where it was */
   g_assert_true(navigator_is_removed(p_nav, p_b));
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 2);
   /* Reinstating a placeholder must never keep it in the target set. */
   g_assert_cmpuint(navigator_get_mark_count(p_nav), ==, 2);
   g_assert_false(navigator_is_marked(p_nav, p_b));
   g_assert_null(navigator_get_last_mark(p_nav));
   /* The cursor is left for whoever applies the removal to move. */
   g_assert_cmpint(navigator_get_current_index(p_nav), ==, 1);

   navigator_set_removal_pending(p_nav, p_b, FALSE); /* applied */
   navigator_mark_removed(p_nav, p_b);
   navigator_rescan(p_nav);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   assert_name(navigator_get_file(p_nav, 1), "b.jpg");

   navigator_delete(p_nav);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The negatives of the above: a file that is NOT pending and vanishes is an
 * external delete as before -- its cell goes -- and so is one whose
 * announcement was taken back before it left. */
static void
test_not_pending_removal_drops_the_cell(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "a.jpg");
   touch_file(c_dir, "b.jpg");
   touch_file(c_dir, "c.jpg");
   GFile     *p_a    = file_ref(c_dir, "a.jpg");
   GFile     *p_c    = file_ref(c_dir, "c.jpg");
   GFile     *p_dirf = g_file_new_for_path(c_dir);
   Navigator *p_nav  = navigator_new(p_dirf, GGAZE_SORT_NAME, TRUE, TRUE);

   g_assert_true(g_file_delete(p_c, NULL, NULL)); /* never announced */
   navigator_rescan(p_nav);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 2);
   g_assert_false(navigator_is_removed(p_nav, p_c));

   navigator_set_removal_pending(p_nav, p_a, TRUE);
   navigator_set_removal_pending(p_nav, p_a, FALSE); /* taken back */
   g_assert_true(g_file_delete(p_a, NULL, NULL));
   navigator_rescan(p_nav);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 1); /* b.jpg only */
   g_assert_cmpuint(navigator_get_removed_count(p_nav), ==, 0);
   g_assert_cmpuint(navigator_get_remaining(p_nav), ==, 1);

   navigator_delete(p_nav);
   g_object_unref(p_a);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Regression: a Latin-1 (non-UTF-8) file name used to crash the name sort
 * (g_utf8_collate on raw bytes). The listing must sort without crashing and
 * still address the file by its raw name. */
static void
test_sort_non_utf8_name(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "b.jpg");
   touch_file(c_dir, "caf\xe9.jpg"); /* Latin-1 e-acute, invalid UTF-8 */
   touch_file(c_dir, "a.jpg");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   g_assert_cmpuint(navigator_get_count(p_nav), ==, 3);
   assert_name(navigator_get_file(p_nav, 0), "a.jpg");
   assert_name(navigator_get_file(p_nav, 1), "b.jpg");
   assert_name(navigator_get_file(p_nav, 2), "caf\xe9.jpg");
   navigator_set_sort(p_nav, GGAZE_SORT_TIME);
   navigator_set_sort(p_nav, GGAZE_SORT_NAME);
   assert_name(navigator_get_file(p_nav, 2), "caf\xe9.jpg");
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Natural ("img2" before "img10") ordering of the name sort. */
static void
test_sort_name_natural(void) {
   char *c_dir = make_temp_dir();
   touch_file(c_dir, "img10.jpg");
   touch_file(c_dir, "img2.jpg");
   touch_file(c_dir, "img1.jpg");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, TRUE, TRUE);
   assert_name(navigator_get_file(p_nav, 0), "img1.jpg");
   assert_name(navigator_get_file(p_nav, 1), "img2.jpg");
   assert_name(navigator_get_file(p_nav, 2), "img10.jpg");
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The removed/dimmed-set group, registered apart so main() stays short. */
static void
add_removed_tests(void) {
   g_test_add_func("/navigator/nav_skips_removed", test_nav_skips_removed);
   g_test_add_func("/navigator/hidden_raw_twin", test_hidden_raw_twin);
   g_test_add_func("/navigator/mark_removed_list_is_one_change",
                   test_mark_removed_list_is_one_change);
   g_test_add_func("/navigator/removed_is_never_current_or_marked",
                   test_removed_is_never_current_or_marked);
   g_test_add_func("/navigator/nav_wrap_skips_removed",
                   test_nav_wrap_skips_removed);
   g_test_add_func("/navigator/nav_nowrap_stops_at_edge",
                   test_nav_nowrap_stops_at_edge);
   g_test_add_func("/navigator/nav_nowrap_removed_edge_falls_back",
                   test_nav_nowrap_removed_edge_falls_back);
   g_test_add_func("/navigator/nav_all_removed_parks",
                   test_nav_all_removed_parks);
   g_test_add_func("/navigator/first_last_skip_removed",
                   test_first_last_skip_removed);
   g_test_add_func("/navigator/bulk_remove_then_next",
                   test_bulk_remove_then_next);
   g_test_add_func("/navigator/remaining_ignores_unlisted_removed",
                   test_remaining_ignores_unlisted_removed);
   g_test_add_func("/navigator/pending_removal_keeps_placeholder",
                   test_pending_removal_keeps_placeholder);
   g_test_add_func("/navigator/not_pending_removal_drops_the_cell",
                   test_not_pending_removal_drops_the_cell);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/navigator/filter_and_listing", test_filter_and_listing);
   g_test_add_func("/navigator/video_listing", test_video_listing);
   g_test_add_func("/navigator/name_matches", test_name_matches);
   g_test_add_func("/navigator/name_filter_listing", test_name_filter_listing);
   g_test_add_func("/navigator/name_filter_clear", test_name_filter_clear);
   g_test_add_func("/navigator/name_filter_placeholder",
                   test_name_filter_placeholder);
   g_test_add_func("/navigator/name_filter_counts", test_name_filter_counts);
   g_test_add_func("/navigator/name_filter_marks", test_name_filter_marks);
   g_test_add_func("/navigator/name_filter_range", test_name_filter_range);
   g_test_add_func("/navigator/name_filter_steps", test_name_filter_steps);
   g_test_add_func("/navigator/marked_only_listing", test_marked_only_listing);
   g_test_add_func("/navigator/marked_only_changes", test_marked_only_changes);
   g_test_add_func("/navigator/hide_raw_sidecars", test_hide_raw_sidecars);
   g_test_add_func("/navigator/is_raw_name", test_is_raw_name);
   g_test_add_func("/navigator/sort_time_and_size", test_sort_time_and_size);
   g_test_add_func("/navigator/sort_non_utf8_name", test_sort_non_utf8_name);
   g_test_add_func("/navigator/sort_name_natural", test_sort_name_natural);
   g_test_add_func("/navigator/prev_next_wrap", test_prev_next_wrap);
   g_test_add_func("/navigator/set_current_file", test_set_current_file);
   g_test_add_func("/navigator/marks", test_marks);
   g_test_add_func("/navigator/marks_anchor_and_remove",
                   test_marks_anchor_and_remove);
   g_test_add_func("/navigator/marks_anchor_pruned_on_rescan",
                   test_marks_anchor_pruned_on_rescan);
   g_test_add_func("/navigator/rescan_fallback",
                   test_rescan_and_nearest_fallback);
   g_test_add_func("/navigator/remove", test_remove_clears_mark_and_falls_back);
   g_test_add_func("/navigator/remove_before_cursor",
                   test_remove_before_cursor);
   g_test_add_func("/navigator/remove_hidden", test_remove_hidden);
   g_test_add_func("/navigator/remove_filtered_current",
                   test_remove_filtered_current);
   g_test_add_func("/navigator/remove_only_match", test_remove_only_match);
   g_test_add_func("/navigator/monitor_add", test_monitor_add);
   g_test_add_func("/navigator/subdirs", test_subdirs);
   g_test_add_func("/navigator/reopen_listing", test_reopen_listing);
   g_test_add_func("/navigator/extend_marks", test_extend_marks);
   g_test_add_func("/navigator/monitor_reports_exact_changes",
                   test_monitor_reports_exact_changes);
   g_test_add_func("/navigator/changed_signal", test_changed_signal);
   g_test_add_func("/navigator/empty_dir", test_empty_dir);
   add_removed_tests();
   return (g_test_run());
}
