/*:*
 * ggaze — mixed folder routing
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gtk/gtk.h>

#include "window.h"
#include "gtk_helpers.h"
#include "temp_dir.h"

static GFile *
copy_fixture(const char *c_dir, const char *c_name) {
   GFile *p_src =
      g_file_new_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), c_name, NULL);
   GFile *p_dst = g_file_new_build_filename(c_dir, c_name, NULL);
   g_assert_true(
      g_file_copy(p_src, p_dst, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL));
   g_object_unref(p_src);
   return (p_dst);
}

static void
assert_video(GgazeWindow *p_win) {
   GtkStack *p_stack = ggaze_window_get_stack(p_win);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "video");
   g_assert_cmpint(ggaze_window_get_key_mode(p_win), ==, GGAZE_KEY_MODE_VIDEO);
   g_assert_null(ggtest_viewer_texture(p_win));
   g_assert_false(
      g_action_group_get_action_enabled(G_ACTION_GROUP(p_win), "enhance"));
   g_assert_true(
      g_action_group_get_action_enabled(G_ACTION_GROUP(p_win), "video-play"));
   GdkContentProvider *p_copy = ggaze_window_get_copy_provider(p_win);
   g_assert_nonnull(p_copy);
   GdkContentFormats *p_fmt = gdk_content_provider_ref_formats(p_copy);
   g_assert_true(gdk_content_formats_contain_mime_type(p_fmt, "text/uri-list"));
   gdk_content_formats_unref(p_fmt);
   g_object_unref(p_copy);
}

static void
test_mixed_folder(void) {
   char        *c_dir   = g_dir_make_tmp("ggaze-video-XXXXXX", NULL);
   GFile       *p_photo = copy_fixture(c_dir, "plain.jpg");
   GFile       *p_clip  = copy_fixture(c_dir, "clip.webm");
   GgazeWindow *p_win   = g_object_new(GGAZE_TYPE_WINDOW, NULL);
   ggaze_window_open(p_win, p_clip);
   assert_video(p_win);
   ggtest_fire(p_win, "win.video-play");
   ggtest_fire(p_win, "win.mark");
   ggtest_fire(p_win, "win.next");
   GGTEST_WAIT_FOR_TEXTURE(p_win, 6, 3);
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "large");
   g_assert_true(
      g_action_group_get_action_enabled(G_ACTION_GROUP(p_win), "enhance"));
   ggtest_fire(p_win, "win.marked-only");
   assert_video(p_win);
   ggtest_fire(p_win, "win.toggle-view");
   g_assert_false(
      g_action_group_get_action_enabled(G_ACTION_GROUP(p_win), "video-play"));
   ggtest_fire(p_win, "win.toggle-view");
   assert_video(p_win);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   g_object_unref(p_clip);
   g_object_unref(p_photo);
   ggtest_cleanup_temp_dir(c_dir);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   if (!gtk_init_check()) {
      return (77);
   }
   g_log_set_always_fatal(G_LOG_LEVEL_ERROR | G_LOG_LEVEL_CRITICAL);
   g_test_add_func("/video/mixed_folder", test_mixed_folder);
   return (g_test_run());
}
