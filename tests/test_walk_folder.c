/*:*
 * ggaze — walk-the-folder integration test
 *
 * Drives the real window wiring: open a file (its parent folder becomes the
 * navigator), then walk prev/next/first/last and assert the viewer's texture
 * dimensions update and the header carries "n/total". Uses committed fixtures
 * copied into a temp dir; an optional ./sample-images variant skips when the
 * corpus is absent. Needs a display (integration suite; CI uses xvfb).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "viewer.h"
#include "gridview.h"
#include "window.h"
#include "temp_dir.h"
#include "gtk_helpers.h"

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <unistd.h>
#include <glib/gstdio.h>
#include <string.h>

static void
copy_fixture(const char *c_dir, const char *c_name) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char   *c_src = g_build_filename(c_fx, c_name, NULL);
   char   *c_dst = g_build_filename(c_dir, c_name, NULL);
   GFile  *p_src = g_file_new_for_path(c_src);
   GFile  *p_dst = g_file_new_for_path(c_dst);
   GError *p_err = NULL;
   g_assert_true(g_file_copy(p_src, p_dst, G_FILE_COPY_OVERWRITE, NULL, NULL,
                             NULL, &p_err));
   g_assert_no_error(p_err);
   g_object_unref(p_src);
   g_object_unref(p_dst);
   g_free(c_src);
   g_free(c_dst);
}

/* A fresh GFile handle for a file created by copy_fixture (transfer full). */
static GFile *
file_in(const char *c_dir, const char *c_name) {
   char  *c_path = g_build_filename(c_dir, c_name, NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);
   return (p_file);
}

/* Windows built here are torn down with gtk_window_destroy(), never a plain
 * g_object_unref(): GTK4 hands the caller's reference to its internal
 * toplevel list and only destroy() takes the entry back out (it drops that
 * reference too, so the window still finalizes). Full rationale in
 * tests/helpers/gtk_helpers.h, "window teardown". */
static GgazeWindow *
new_window(void) {
   return (GGAZE_WINDOW(g_object_new(GGAZE_TYPE_WINDOW, NULL)));
}

static void
assert_dims(GgazeWindow *p_win, int i_w, int i_h) {
   /* Loads are async; pump the main loop until the viewer shows i_w x i_h. */
   GtkWidget *p_child = GTK_WIDGET(ggaze_window_get_stack(p_win));
   GtkWidget *p_large =
      gtk_stack_get_child_by_name(GTK_STACK(p_child), "large");
   GdkTexture *p_tex = NULL;
   for (guint u = 0; u < 3000; u++) {
      p_tex = ggaze_viewer_get_texture(GGAZE_VIEWER(p_large));
      if (p_tex != NULL && gdk_texture_get_width(p_tex) == i_w &&
          gdk_texture_get_height(p_tex) == i_h) {
         break;
      }
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, i_w);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, i_h);
}

static void
assert_title_has(GgazeWindow *p_win, const char *c_substr) {
   const gchar *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_nonnull(c_title);
   g_assert_nonnull(g_strstr_len(c_title, -1, c_substr));
}

/* Name sort: plain.jpg (6x3), rot6.jpg (8x4 orient6 -> 4x8), small.png (5x2).
 */
static void
test_walk_temp(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-walk-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");
   copy_fixture(c_dir, "small.png");
   GFile *p_plain = file_in(c_dir, "plain.jpg");

   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_plain); /* current = plain.jpg */
   assert_dims(p_win, 6, 3);
   assert_title_has(p_win, "1/3");

   ggaze_window_next(p_win);
   assert_dims(p_win, 4, 8); /* rot6.jpg */
   assert_title_has(p_win, "2/3");

   ggaze_window_next(p_win);
   assert_dims(p_win, 5, 2); /* small.png */
   assert_title_has(p_win, "3/3");

   ggaze_window_prev(p_win);
   assert_dims(p_win, 4, 8); /* back to rot6.jpg */

   ggaze_window_first(p_win);
   assert_dims(p_win, 6, 3);
   ggaze_window_last(p_win);
   assert_dims(p_win, 5, 2);

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(500);
   g_object_unref(p_plain);
   ggtest_cleanup_temp_dir(c_dir);
}

static const char *
visible_page(GgazeWindow *p_win) {
   return (gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)));
}

/* 9o4: browsing into a sub-folder that cannot be read used to strand the
 * user on the "Cannot read ..." page: it has no ".." cell, and Backspace
 * (the parent-folder key) did nothing there because the page is not the
 * grid. The only exits were o / O, which forget where one came from. */
static void
test_unreadable_sub_folder_is_no_dead_end(void) {
   if (geteuid() == 0) {
      g_test_skip("root reads a mode-000 folder");
      return;
   }
   char *c_root = g_dir_make_tmp("ggaze-walk-XXXXXX", NULL);
   g_assert_nonnull(c_root);
   copy_fixture(c_root, "plain.jpg");
   char *c_locked = g_build_filename(c_root, "locked", NULL);
   g_assert_cmpint(g_mkdir(c_locked, 0700), ==, 0);
   g_assert_cmpint(g_chmod(c_locked, 0000), ==, 0);
   GFile *p_root   = g_file_new_for_path(c_root);
   GFile *p_locked = g_file_new_for_path(c_locked);

   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_root);
   ggtest_drain_main(200);
   g_assert_cmpstr(visible_page(p_win), ==, "grid");
   GgazeGrid *p_grid = GGAZE_GRID(
      gtk_stack_get_child_by_name(ggaze_window_get_stack(p_win), "grid"));
   g_assert_true(ggaze_grid_select_folder(p_grid, p_locked));
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.enter-large", NULL);
   ggtest_drain_main(200);
   g_assert_cmpstr(visible_page(p_win), ==, "empty");
   assert_title_has(p_win, "locked");

   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.parent-folder", NULL);
   ggtest_drain_main(200);
   g_assert_cmpstr(visible_page(p_win), ==, "grid");
   assert_title_has(p_win, "plain.jpg");

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   g_object_unref(p_locked);
   g_object_unref(p_root);
   g_assert_cmpint(g_chmod(c_locked, 0700), ==, 0);
   g_assert_cmpint(g_rmdir(c_locked), ==, 0);
   g_free(c_locked);
   ggtest_cleanup_temp_dir(c_root);
}

/* uo4: `d` on a folder cell said "Select an image to trash"; `D` there
 * did nothing and said nothing. Both say what they need. */
static void
test_trash_and_delete_on_a_folder_cell_say_so(void) {
   char *c_root = g_dir_make_tmp("ggaze-walk-XXXXXX", NULL);
   g_assert_nonnull(c_root);
   copy_fixture(c_root, "plain.jpg");
   char *c_sub = g_build_filename(c_root, "sub", NULL);
   g_assert_cmpint(g_mkdir(c_sub, 0700), ==, 0);
   GFile       *p_root = g_file_new_for_path(c_root);
   GFile       *p_sub  = g_file_new_for_path(c_sub);
   GgazeWindow *p_win  = new_window();
   ggaze_window_open(p_win, p_root);
   ggtest_drain_main(200);
   g_assert_cmpstr(visible_page(p_win), ==, "grid");
   GgazeGrid *p_grid = GGAZE_GRID(
      gtk_stack_get_child_by_name(ggaze_window_get_stack(p_win), "grid"));
   GtkLabel *p_status = GTK_LABEL(ggaze_window_get_info_label(p_win));

   g_assert_true(ggaze_grid_select_folder(p_grid, p_sub));
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.trash", NULL);
   ggtest_drain_main(50);
   g_assert_cmpstr(gtk_label_get_text(p_status), ==,
                   "Select an image to trash");
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.delete", NULL);
   ggtest_drain_main(50);
   g_assert_cmpstr(gtk_label_get_text(p_status), ==,
                   "Select an image to delete");
   g_assert_true(g_file_test(c_sub, G_FILE_TEST_IS_DIR)); /* untouched */

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   g_object_unref(p_sub);
   g_object_unref(p_root);
   g_assert_cmpint(g_rmdir(c_sub), ==, 0);
   g_free(c_sub);
   ggtest_cleanup_temp_dir(c_root);
}

/* ep5: a folder has no image to mark. The navigator still points at the
 * last image visited, which must not become the end of a range. */
static void
test_mark_range_skips_folder_cells(void) {
   char *c_root = g_dir_make_tmp("ggaze-walk-XXXXXX", NULL);
   g_assert_nonnull(c_root);
   char  *c_dir  = g_build_filename(c_root, "images", NULL);
   GFile *p_root = g_file_new_for_path(c_root);
   GFile *p_dir  = g_file_new_for_path(c_dir);
   GFile *p_sub  = g_file_get_child(p_dir, "sub");
   g_assert_true(g_file_make_directory_with_parents(p_sub, NULL, NULL));
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");

   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_root);
   ggtest_drain_main(200);
   GtkStack  *p_stack = ggaze_window_get_stack(p_win);
   GgazeGrid *p_grid = GGAZE_GRID(gtk_stack_get_child_by_name(p_stack, "grid"));
   g_assert_true(ggaze_grid_select_folder(p_grid, p_dir));
   ggtest_fire(p_win, "win.enter-large");
   ggtest_drain_main(200);
   g_assert_cmpstr(visible_page(p_win), ==, "grid");
   p_grid = GGAZE_GRID(gtk_stack_get_child_by_name(p_stack, "grid"));
   ggaze_window_first(p_win);
   ggtest_fire(p_win, "win.mark");
   assert_title_has(p_win, "✓ 1 marked");

   GFile *p_folders[] = {p_sub, p_root}; /* sub and .. */
   for (guint u = 0; u < G_N_ELEMENTS(p_folders); u++) {
      ggaze_window_last(p_win);
      assert_title_has(p_win, "rot6.jpg");
      g_assert_true(ggaze_grid_select_folder(p_grid, p_folders[u]));
      ggtest_fire(p_win, "win.mark-range");
      ggaze_window_first(p_win);
      assert_title_has(p_win, "plain.jpg");
      g_test_message("After V on %s: %s", u == 0 ? "sub" : "..",
                     gtk_window_get_title(GTK_WINDOW(p_win)));
      assert_title_has(p_win, "✓ 1 marked"); /* only plain.jpg */
   }
   ggaze_window_last(p_win);
   ggtest_fire(p_win, "win.mark-range");
   assert_title_has(p_win, "✓ 2 marked");

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   g_object_unref(p_sub);
   g_object_unref(p_dir);
   g_object_unref(p_root);
   g_free(c_dir);
   ggtest_cleanup_temp_dir(c_root);
}

/* 9o4: nothing to show, nothing to enter. The slideshow key on an empty
 * folder -- and `t` (or a tool key) in a grid that holds only folder cells
 * -- switched to a blank large view, and the page that explained the
 * folder was gone for good. */
static void
test_no_image_no_large_view(void) {
   char *c_empty = g_dir_make_tmp("ggaze-walk-XXXXXX", NULL);
   g_assert_nonnull(c_empty);
   GFile       *p_empty = g_file_new_for_path(c_empty);
   GgazeWindow *p_win   = new_window();
   ggaze_window_open(p_win, p_empty);
   ggtest_drain_main(200);
   g_assert_cmpstr(visible_page(p_win), ==, "empty");
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.slideshow", NULL);
   ggtest_drain_main(100);
   g_assert_cmpstr(visible_page(p_win), ==, "empty");

   /* A folder with a sub-folder and no image: the grid stays. */
   char *c_sub = g_build_filename(c_empty, "sub", NULL);
   g_assert_cmpint(g_mkdir(c_sub, 0700), ==, 0);
   ggaze_window_open(p_win, p_empty);
   ggtest_drain_main(200);
   g_assert_cmpstr(visible_page(p_win), ==, "grid");
   static const char *const ACTIONS[] = {"win.toggle-view", "win.slideshow",
                                         "win.crop"};
   for (gsize u = 0; u < G_N_ELEMENTS(ACTIONS); u++) {
      gtk_widget_activate_action(GTK_WIDGET(p_win), ACTIONS[u], NULL);
      ggtest_drain_main(100);
      g_assert_cmpstr(visible_page(p_win), ==, "grid");
   }

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   g_object_unref(p_empty);
   g_assert_cmpint(g_rmdir(c_sub), ==, 0);
   g_free(c_sub);
   ggtest_cleanup_temp_dir(c_empty);
}

static void
test_walk_sample(void) {
   const gchar *c_dir = g_getenv("GGAZE_SAMPLE_DIR");
   if (c_dir == NULL || *c_dir == '\0' ||
       !g_file_test(c_dir, G_FILE_TEST_IS_DIR)) {
      g_test_skip("GGAZE_SAMPLE_DIR unset/absent (./sample-images)");
      return;
   }
   /* Pick the first JPEG. */
   GError *p_err = NULL;
   GDir   *p_d   = g_dir_open(c_dir, 0, &p_err);
   g_assert_no_error(p_err);
   const gchar *c_name = NULL;
   while ((c_name = g_dir_read_name(p_d)) != NULL) {
      if (g_str_has_suffix(c_name, ".jpg") ||
          g_str_has_suffix(c_name, ".JPG") ||
          g_str_has_suffix(c_name, ".png")) {
         break;
      }
   }
   /* c_name is borrowed from p_d; build the path before closing the dir. */
   char *c_path =
      (c_name != NULL) ? g_build_filename(c_dir, c_name, NULL) : NULL;
   g_dir_close(p_d);
   if (c_path == NULL) {
      g_test_skip("no sample image found in corpus");
      return;
   }
   GgazeWindow *p_win  = new_window();
   GFile       *p_file = g_file_new_for_path(c_path);
   ggaze_window_open(p_win, p_file);
   g_object_unref(p_file);
   /* wait for the async load to land a texture */
   for (guint u = 0; u < 3000 && ggtest_viewer_texture(p_win) == NULL; u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(ggtest_viewer_texture(p_win));

   /* Walk a few; each step must produce a (possibly new) texture. */
   for (int i = 0; i < 5; i++) {
      ggaze_window_next(p_win);
   }
   for (guint u = 0; u < 3000 && ggtest_viewer_texture(p_win) == NULL; u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(ggtest_viewer_texture(p_win));

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(500);
   g_free(c_path);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   /* Tolerate host GTK WARNINGs; keep CRITICALs fatal. */
   g_log_set_always_fatal(G_LOG_LEVEL_ERROR | G_LOG_LEVEL_CRITICAL);

   if (!gtk_init_check()) {
      /* Exit 77 is meson's "skipped". Returning g_test_run() here
       * instead exits 0 after a "1..0" plan -- a lane that reports OK
       * while running nothing, which is how displayless runs used to
       * hide the GDK backend leaks. See tests/meson.build "Lane
       * determinism" (1w0). */
      g_print("1..0 # SKIP no display available (run under xvfb)\n");
      return (77);
   }
   g_test_add_func("/walk/temp", test_walk_temp);
   g_test_add_func("/walk/unreadable_sub_folder_is_no_dead_end",
                   test_unreadable_sub_folder_is_no_dead_end);
   g_test_add_func("/walk/no_image_no_large_view", test_no_image_no_large_view);
   g_test_add_func("/walk/trash_and_delete_on_a_folder_cell_say_so",
                   test_trash_and_delete_on_a_folder_cell_say_so);
   g_test_add_func("/walk/mark_range_skips_folder_cells",
                   test_mark_range_skips_folder_cells);
   g_test_add_func("/walk/sample", test_walk_sample);
   return (g_test_run());
}
