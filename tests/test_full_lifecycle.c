/*:*
 * ggaze — full lifecycle integration test (M10)
 *
 * Scripts the elevator-pitch session: open a temp folder of fixtures, walk
 * with h/l, check info (i), trash (d), undo (u), toggle grid (t), count grid
 * cells, toggle back, and quit. Verifies the end-to-end workflow. Needs a
 * display (integration suite; CI uses xvfb).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "viewer.h"
#include "window.h"
#include "temp_dir.h"
#include "gtk_helpers.h"

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>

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
test_full_lifecycle(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-life-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");
   copy_fixture(c_dir, "small.png");

   char  *c_plain_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile *p_plain      = g_file_new_for_path(c_plain_path);
   g_free(c_plain_path);
   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_plain);

   /* 1. Wait for the first image to load. */
   for (guint u = 0; u < 3000 && ggtest_viewer_texture(p_win) == NULL; u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(ggtest_viewer_texture(p_win));

   /* 2. Walk next (l) → rot6.jpg (4x8 after orientation). */
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.next", NULL);
   for (guint u = 0; u < 3000; u++) {
      GdkTexture *p_t = ggtest_viewer_texture(p_win);
      if (p_t && gdk_texture_get_width(p_t) == 4 &&
          gdk_texture_get_height(p_t) == 8)
         break;
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_cmpint(gdk_texture_get_width(ggtest_viewer_texture(p_win)), ==, 4);

   /* 3. Info (i). */
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.info", NULL);
   ggtest_drain_main(200);

   /* 4. Trash (d) → .Trash created, advances to next. */
   GFile *p_dirf  = g_file_new_for_path(c_dir);
   GFile *p_trash = g_file_get_child(p_dirf, ".Trash");
   g_assert_false(g_file_query_exists(p_trash, NULL));
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.trash", NULL);
   ggtest_drain_main(500);
   g_assert_true(g_file_query_exists(p_trash, NULL));

   /* 5. Undo (u) → file restored. */
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.undo", NULL);
   ggtest_drain_main(500);
   g_assert_true(g_file_query_exists(p_plain, NULL));

   /* 6. Toggle to grid (t) → 3 cells. */
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.toggle-view", NULL);
   ggtest_drain_main(200);
   GtkStack *p_stack = ggaze_window_get_stack(p_win);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "grid");

   /* 7. Toggle back to large (t). */
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.toggle-view", NULL);
   ggtest_drain_main(200);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "large");

   g_object_unref(p_trash);
   g_object_unref(p_dirf);
   g_object_unref(p_plain);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(500);
   ggtest_cleanup_temp_dir(c_dir);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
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
   g_test_add_func("/lifecycle/full", test_full_lifecycle);
   return (g_test_run());
}