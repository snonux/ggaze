/*:*
 * ggaze — video transport and frame export tests
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "video-view.h"

#include "settings.h"
#include "temp_dir.h"
#include "wait_until.h"

static GtkWidget *
_find(GtkWidget *p_w, GType e_type, const char *c_action) {
   if (G_TYPE_CHECK_INSTANCE_TYPE(p_w, e_type) &&
       (c_action == NULL ||
        g_strcmp0(gtk_actionable_get_action_name(GTK_ACTIONABLE(p_w)),
                  c_action) == 0)) {
      return (p_w);
   }
   for (GtkWidget *p_child = gtk_widget_get_first_child(p_w); p_child != NULL;
        p_child            = gtk_widget_get_next_sibling(p_child)) {
      GtkWidget *p_match = _find(p_child, e_type, c_action);
      if (p_match != NULL) {
         return (p_match);
      }
   }
   return (NULL);
}

static void
test_controls(void) {
   GSettings *p_settings = g_settings_new(GGAZE_SETTINGS_SCHEMA_ID);
   VideoView *p_view     = video_view_new(p_settings);
   GtkWidget *p_root     = video_view_widget(p_view);
   g_assert_nonnull(_find(p_root, GTK_TYPE_PICTURE, NULL));
   GtkWidget *p_seek = _find(p_root, GTK_TYPE_SCALE, NULL);
   g_assert_nonnull(p_seek);
   g_assert_false(gtk_widget_is_sensitive(p_seek));
   const char *a_actions[] = {
      "win.video-play",       "win.video-back",         "win.video-forward",
      "win.video-back-long",  "win.video-forward-long", "win.video-mute",
      "win.video-prev-frame", "win.video-next-frame",   "win.video-autoplay",
      "win.video-faster",     "win.video-slower",       "win.video-reset-rate",
      "win.video-save"};
   for (guint u = 0; u < G_N_ELEMENTS(a_actions); u++) {
      GtkWidget *p_button = _find(p_root, GTK_TYPE_ACTIONABLE, a_actions[u]);
      g_assert_nonnull(p_button);
      g_assert_nonnull(gtk_widget_get_tooltip_text(p_button));
   }
   int i_min = 0;
   gtk_widget_measure(p_root, GTK_ORIENTATION_HORIZONTAL, -1, &i_min, NULL,
                      NULL, NULL);
   g_assert_cmpint(i_min, <=, 360);
   video_view_delete(p_view);
   g_object_unref(p_settings);
}

static GFile *
_clip(void) {
   return (g_file_new_build_filename(g_getenv("GGAZE_FIXTURES_DIR"),
                                     "clip.webm", NULL));
}

static GdkPaintable *
_frame(GtkWidget *p_root) {
   GtkWidget *p_picture = _find(p_root, GTK_TYPE_PICTURE, NULL);
   return (gtk_picture_get_paintable(GTK_PICTURE(p_picture)));
}

static gboolean
_ready(gpointer p_data) {
   return (_frame(p_data) != NULL &&
           gtk_widget_is_sensitive(_find(p_data, GTK_TYPE_SCALE, NULL)));
}

static gboolean
_moved(gpointer p_data) {
   return (gtk_range_get_value(GTK_RANGE(p_data)) > 0.01);
}

static gboolean
_rewound(gpointer p_data) {
   return (gtk_range_get_value(GTK_RANGE(p_data)) < 0.01);
}

typedef struct {
   GtkWidget    *p_root;
   GtkLabel     *p_elapsed;
   GdkPaintable *p_first;
} Scrub;

/* A slider moves even with no seek handler. Check the clock and a
 * replacement frame while the three-second clip is still paused. */
static gboolean
_scrubbed(gpointer p_data) {
   Scrub        *p_scrub = p_data;
   GdkPaintable *p_frame = _frame(p_scrub->p_root);
   return (p_frame != NULL && p_frame != p_scrub->p_first &&
           g_str_equal(gtk_label_get_text(p_scrub->p_elapsed), "0:01"));
}

static void
test_scrub(void) {
   VideoView *p_view = video_view_new(NULL);
   GtkWidget *p_root = video_view_widget(p_view);
   GtkWidget *p_seek = _find(p_root, GTK_TYPE_SCALE, NULL);
   GFile     *p_clip = _clip();
   video_view_open(p_view, p_clip);
   g_assert_true(ggtest_wait_until(_ready, p_root, 5 * G_USEC_PER_SEC));
   Scrub t_scrub = {p_root, GTK_LABEL(gtk_widget_get_prev_sibling(p_seek)),
                    g_object_ref(_frame(p_root))};
   g_assert_cmpstr(gtk_label_get_text(t_scrub.p_elapsed), ==, "0:00");
   gtk_range_set_value(GTK_RANGE(p_seek), 0.5);
   g_assert_true(ggtest_wait_until(_scrubbed, &t_scrub, 5 * G_USEC_PER_SEC));
   g_assert_cmpfloat_with_epsilon(gtk_range_get_value(GTK_RANGE(p_seek)), 0.5,
                                  0.02);
   video_view_action(p_view, "video-back");
   g_assert_true(ggtest_wait_until(_rewound, p_seek, 5 * G_USEC_PER_SEC));
   g_object_unref(t_scrub.p_first);
   video_view_delete(p_view);
   g_object_unref(p_clip);
}

static void
test_playback(void) {
   GSettings *p_settings = g_settings_new(GGAZE_SETTINGS_SCHEMA_ID);
   VideoView *p_view     = video_view_new(p_settings);
   GtkWidget *p_root     = video_view_widget(p_view);
   GtkWidget *p_seek     = _find(p_root, GTK_TYPE_SCALE, NULL);
   GtkWidget *p_play     = _find(p_root, GTK_TYPE_BUTTON, "win.video-play");
   GtkWidget *p_rate = _find(p_root, GTK_TYPE_BUTTON, "win.video-reset-rate");
   GtkWidget *p_mute = _find(p_root, GTK_TYPE_BUTTON, "win.video-mute");
   GFile     *p_clip = _clip();
   video_view_open(p_view, p_clip);
   g_assert_true(ggtest_wait_until(_ready, p_root, 5 * G_USEC_PER_SEC));
   g_assert_true(_rewound(p_seek));
   g_assert_cmpstr(gtk_button_get_icon_name(GTK_BUTTON(p_play)), ==,
                   "media-playback-start-symbolic");
   video_view_action(p_view, "video-mute");
   g_assert_false(g_settings_get_boolean(p_settings, "video-muted"));
   g_assert_cmpstr(gtk_button_get_icon_name(GTK_BUTTON(p_mute)), ==,
                   "audio-volume-high-symbolic");
   video_view_action(p_view, "video-mute");
   video_view_action(p_view, "video-faster");
   char *c_rate = g_strdup_printf("%.2f×", 1.25);
   g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(p_rate)), ==, c_rate);
   g_free(c_rate);
   video_view_action(p_view, "video-slower");
   g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(p_rate)), ==, "1×");
   video_view_action(p_view, "video-next-frame");
   g_assert_true(ggtest_wait_until(_moved, p_seek, 5 * G_USEC_PER_SEC));
   video_view_action(p_view, "video-prev-frame");
   g_assert_true(ggtest_wait_until(_rewound, p_seek, 5 * G_USEC_PER_SEC));
   video_view_action(p_view, "video-play");
   g_assert_true(ggtest_wait_until(_moved, p_seek, 5 * G_USEC_PER_SEC));
   video_view_action(p_view, "video-play");
   video_view_action(p_view, "video-autoplay");
   g_assert_true(g_settings_get_boolean(p_settings, "video-autoplay"));
   video_view_open(p_view, p_clip);
   g_assert_true(ggtest_wait_until(_moved, p_seek, 5 * G_USEC_PER_SEC));
   g_assert_cmpstr(gtk_button_get_icon_name(GTK_BUTTON(p_play)), ==,
                   "media-playback-pause-symbolic");
   video_view_action(p_view, "video-autoplay");
   video_view_close(p_view);
   g_assert_null(_frame(p_root));
   g_assert_false(gtk_widget_is_sensitive(p_seek));
   video_view_close(p_view);
   video_view_delete(p_view);
   g_object_unref(p_clip);
   g_object_unref(p_settings);
}

static gboolean
_frame_released(gpointer p_data) {
   return (*(gpointer *)p_data == NULL);
}

/* Compare every channel to the displayed frame. A JPEG can preserve size
 * and brightness perfectly while discarding all the source chroma. */
static void
_assert_colour(const char *c_path, GBytes *p_frame, gsize u_stride) {
   GError    *p_err   = NULL;
   GdkPixbuf *p_image = gdk_pixbuf_new_from_file(c_path, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_image);
   const guint8 *p_src      = g_bytes_get_data(p_frame, NULL);
   const guint8 *p_jpg      = gdk_pixbuf_read_pixels(p_image);
   int           i_channels = gdk_pixbuf_get_n_channels(p_image);
   guint         u_diff[3]  = {0};
   for (int y = 0; y < 90; y++) {
      for (int x = 0; x < 160; x++) {
         for (int c = 0; c < 3; c++) {
            u_diff[c] += ABS(p_src[x * 4 + c] - p_jpg[x * i_channels + c]);
         }
      }
      p_src += u_stride;
      p_jpg += gdk_pixbuf_get_rowstride(p_image);
   }
   for (int c = 0; c < 3; c++) {
      g_assert_cmpuint(u_diff[c] / (160 * 90), <, 16);
   }
   g_object_unref(p_image);
}

/* Once submitted, a save survives closing the view. The worker must
 * release its snapshot and never replace the photo already in the way. */
static void
test_save(void) {
   char *c_dir = g_dir_make_tmp("ggaze-frame-XXXXXX", NULL);
   g_assert_nonnull(c_dir);
   GFile *p_src  = _clip();
   GFile *p_file = g_file_new_build_filename(c_dir, "50%.webm", NULL);
   g_assert_true(
      g_file_copy(p_src, p_file, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL));
   char *c_existing = g_build_filename(c_dir, "50%-frame.jpg", NULL);
   char *c_out      = g_build_filename(c_dir, "50%-frame-1.jpg", NULL);
   g_assert_true(g_file_set_contents(c_existing, "original", -1, NULL));
   VideoView *p_view = video_view_new(NULL);
   GtkWidget *p_root = video_view_widget(p_view);
   video_view_open(p_view, p_file);
   g_assert_true(ggtest_wait_until(_ready, p_root, 5 * G_USEC_PER_SEC));
   gpointer              p_snapshot = _frame(p_root);
   GdkTextureDownloader *p_dl       = gdk_texture_downloader_new(p_snapshot);
   gdk_texture_downloader_set_format(p_dl, GDK_MEMORY_R8G8B8A8);
   gsize   u_stride = 0;
   GBytes *p_frame  = gdk_texture_downloader_download_bytes(p_dl, &u_stride);
   gdk_texture_downloader_free(p_dl);
   g_object_add_weak_pointer(G_OBJECT(p_snapshot), &p_snapshot);
   video_view_action(p_view, "video-save");
   video_view_delete(p_view);
   g_assert_nonnull(p_snapshot);
   g_assert_true(
      ggtest_wait_until(_frame_released, &p_snapshot, 5 * G_USEC_PER_SEC));
   char *c_content = NULL;
   g_assert_true(g_file_get_contents(c_existing, &c_content, NULL, NULL));
   g_assert_cmpstr(c_content, ==, "original");
   g_free(c_content);
   int              i_w, i_h;
   GdkPixbufFormat *p_fmt = gdk_pixbuf_get_file_info(c_out, &i_w, &i_h);
   g_assert_nonnull(p_fmt);
   char *c_format = gdk_pixbuf_format_get_name(p_fmt);
   g_assert_cmpstr(c_format, ==, "jpeg");
   g_assert_cmpint(i_w, ==, 160);
   g_assert_cmpint(i_h, ==, 90);
   _assert_colour(c_out, p_frame, u_stride);
   g_bytes_unref(p_frame);
   g_free(c_format);
   g_object_unref(p_src);
   g_object_unref(p_file);
   g_free(c_existing);
   g_free(c_out);
   ggtest_cleanup_temp_dir(c_dir);
}

static gboolean
_failed(gpointer p_data) {
   GtkWidget *p_label = _find(p_data, GTK_TYPE_LABEL, NULL);
   return (gtk_widget_get_visible(p_label) &&
           g_str_has_prefix(gtk_label_get_text(GTK_LABEL(p_label)),
                            "Cannot play video"));
}

static void
test_error(void) {
   VideoView *p_view = video_view_new(NULL);
   GtkWidget *p_root = video_view_widget(p_view);
   GFile     *p_bad =
      g_file_new_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), "gen.py", NULL);
   video_view_open(p_view, p_bad);
   g_assert_true(ggtest_wait_until(_failed, p_root, 5 * G_USEC_PER_SEC));
   video_view_action(p_view, "video-play");
   video_view_action(p_view, "video-save");
   g_assert_null(_frame(p_root));
   GFile *p_clip = _clip();
   video_view_open(p_view, p_clip);
   g_assert_true(ggtest_wait_until(_ready, p_root, 5 * G_USEC_PER_SEC));
   g_assert_false(_failed(p_root));
   video_view_action(p_view, "video-autoplay");
   GtkWidget *p_auto =
      _find(p_root, GTK_TYPE_TOGGLE_BUTTON, "win.video-autoplay");
   g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(p_auto)));
   video_view_delete(p_view);
   g_object_unref(p_clip);
   g_object_unref(p_bad);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_log_set_always_fatal(G_LOG_LEVEL_ERROR | G_LOG_LEVEL_CRITICAL);
   if (!gtk_init_check()) {
      return (77);
   }
   g_test_add_func("/video_view/controls", test_controls);
   g_test_add_func("/video_view/playback", test_playback);
   g_test_add_func("/video_view/scrub", test_scrub);
   g_test_add_func("/video_view/save", test_save);
   g_test_add_func("/video_view/error", test_error);
   return (g_test_run());
}
