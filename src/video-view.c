/*:*
 * ggaze — video playback controls and frame export
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "video-view.h"

#include "pathutil.h"
#include "shortcuts.h"
#include "hints.h"
#include "video-stream.h"

typedef struct {
   GdkTexture   *p_frame; /* immutable, owned by worker until completion */
   VideoView    *p_view;  /* main thread only, detached on close */
   GApplication *p_app;
} FrameSave;

struct VideoView {
   GSettings   *p_settings;
   gboolean     b_muted;
   gboolean     b_auto;
   VideoStream *p_stream;
   GFile       *p_file;
   VideoState   t_state;
   guint        u_poll;
   guint        u_message;
   FrameSave   *p_save; /* borrowed from running task */
   GtkWidget   *p_root;
   GtkWidget   *p_controls;
   GtkWidget   *p_picture;
   GtkWidget   *p_message;
   GtkWidget   *p_play;
   GtkWidget   *p_mute;
   GtkWidget   *p_auto;
   GtkWidget   *p_rate;
   GtkWidget   *p_position;
   GtkWidget   *p_duration;
   GtkWidget   *p_seek;
   GtkWidget   *p_export;
   gulong       u_seek_handler;
};

static gboolean
_hide_message(gpointer p_data) {
   VideoView *p_view = p_data;
   p_view->u_message = 0;
   gtk_widget_set_visible(p_view->p_message, FALSE);
   return (G_SOURCE_REMOVE);
}

static void
_message(VideoView *p_view, const char *c_text, gboolean b_keep) {
   g_clear_handle_id(&p_view->u_message, g_source_remove);
   gtk_label_set_text(GTK_LABEL(p_view->p_message), c_text);
   gtk_widget_set_visible(p_view->p_message, TRUE);
   if (!b_keep) {
      p_view->u_message = g_timeout_add_seconds(4, _hide_message, p_view);
   }
}

/* Encode off the main thread. The texture is a snapshot of the frame on
 * screen at the instant Save was pressed, even if playback has moved on. */
static gboolean
_encode_frame(GdkTexture *p_frame, char **pc_bytes, gsize *p_size,
              GError **p_err) {
   GdkTextureDownloader *p_dl = gdk_texture_downloader_new(p_frame);
   /* JPEG has no alpha. Passing RGBA here made Fedora's GdkPixbuf
    * encoder write a grayscale JPEG for a full-colour frame. */
   gdk_texture_downloader_set_format(p_dl, GDK_MEMORY_R8G8B8);
   gsize   u_stride = 0;
   GBytes *p_bytes  = gdk_texture_downloader_download_bytes(p_dl, &u_stride);
   gdk_texture_downloader_free(p_dl);
   GdkPixbuf *p_pix = gdk_pixbuf_new_from_bytes(
      p_bytes, GDK_COLORSPACE_RGB, FALSE, 8, gdk_texture_get_width(p_frame),
      gdk_texture_get_height(p_frame), (int)u_stride);
   g_bytes_unref(p_bytes);
   gboolean b_ok = gdk_pixbuf_save_to_buffer(p_pix, pc_bytes, p_size, "jpeg",
                                             p_err, "quality", "95", NULL);
   g_object_unref(p_pix);
   return (b_ok);
}

static GFile *
_frame_file(GFile *p_clip) {
   GFile *p_dir = g_file_get_parent(p_clip);
   if (p_dir == NULL) {
      return (NULL);
   }
   char       *c_name = g_file_get_basename(p_clip);
   char       *c_stem = NULL;
   const char *c_ext  = NULL;
   pathutil_split_ext(c_name, &c_stem, &c_ext);
   char  *c_prefix = g_strconcat(c_stem, "-frame", NULL);
   GFile *p_dest   = pathutil_unique_child(p_dir, c_prefix, ".jpg", 1);
   g_free(c_prefix);
   g_free(c_stem);
   g_free(c_name);
   g_object_unref(p_dir);
   return (p_dest);
}

/* Claim the final name exclusively, even if another writer raced the
 * unique-name lookup. Remove only an incomplete file we created. */
static gboolean
_write_frame(GFile *p_dest, const char *c_bytes, gsize u_size, GError **p_err) {
   GFileOutputStream *p_out =
      g_file_create(p_dest, G_FILE_CREATE_NONE, NULL, p_err);
   if (p_out == NULL) {
      return (FALSE);
   }
   GOutputStream *p_stream = G_OUTPUT_STREAM(p_out);
   gboolean       b_ok =
      g_output_stream_write_all(p_stream, c_bytes, u_size, NULL, NULL, p_err);
   if (!g_output_stream_close(p_stream, NULL, b_ok ? p_err : NULL)) {
      b_ok = FALSE;
   }
   g_object_unref(p_out);
   if (!b_ok) {
      g_file_delete(p_dest, NULL, NULL);
   }
   return (b_ok);
}

static void
_save_worker(GTask *p_task, gpointer p_source, gpointer p_task_data,
             GCancellable *p_cancel) {
   (void)p_cancel;
   FrameSave *p_save  = p_task_data;
   GError    *p_err   = NULL;
   char      *c_bytes = NULL;
   gsize      u_size  = 0;
   if (!_encode_frame(p_save->p_frame, &c_bytes, &u_size, &p_err)) {
      g_task_return_error(p_task, p_err);
      return;
   }
   GFile *p_dest = _frame_file(G_FILE(p_source));
   if (p_dest == NULL) {
      g_task_return_new_error(p_task, G_IO_ERROR, G_IO_ERROR_FAILED,
                              "No available filename for this frame");
   } else if (_write_frame(p_dest, c_bytes, u_size, &p_err)) {
      g_task_return_pointer(p_task, pathutil_display_basename(p_dest), g_free);
   } else {
      g_task_return_error(p_task, p_err);
   }
   g_clear_object(&p_dest);
   g_free(c_bytes);
}

static void
_save_done(GObject *p_source, GAsyncResult *p_res, gpointer p_data) {
   (void)p_source;
   FrameSave *p_save = p_data;
   VideoView *p_view = p_save->p_view;
   GError    *p_err  = NULL;
   char      *c_name = g_task_propagate_pointer(G_TASK(p_res), &p_err);
   if (p_view != NULL) {
      p_view->p_save = NULL;
      gtk_widget_set_sensitive(p_view->p_export, TRUE);
      char *c_msg = p_err == NULL ? g_strdup_printf("Saved %s", c_name)
                                  : g_strdup_printf("Cannot save frame — %s",
                                                    p_err->message);
      _message(p_view, c_msg, FALSE);
      g_free(c_msg);
   }
   g_clear_error(&p_err);
   g_free(c_name);
   if (p_save->p_app != NULL) {
      g_application_release(p_save->p_app);
      g_object_unref(p_save->p_app);
   }
   g_object_unref(p_save->p_frame);
   g_free(p_save);
}

static void
_save_frame(VideoView *p_view) {
   GdkPaintable *p_image =
      gtk_picture_get_paintable(GTK_PICTURE(p_view->p_picture));
   if (p_view->p_save != NULL || p_image == NULL) {
      return;
   }
   FrameSave *p_save = g_new0(FrameSave, 1);
   p_save->p_frame   = g_object_ref(GDK_TEXTURE(p_image));
   p_save->p_view    = p_view;
   p_save->p_app     = g_application_get_default();
   if (p_save->p_app != NULL) {
      g_object_ref(p_save->p_app);
      g_application_hold(p_save->p_app);
   }
   p_view->p_save = p_save;
   gtk_widget_set_sensitive(p_view->p_export, FALSE);
   _message(p_view, "Saving frame…", TRUE);
   GTask *p_task = g_task_new(p_view->p_file, NULL, _save_done, p_save);
   g_task_set_task_data(p_task, p_save, NULL);
   g_task_run_in_thread(p_task, _save_worker);
   g_object_unref(p_task);
}

static void
_set_time(GtkWidget *p_label, gint64 i_us) {
   gint i_s = (gint)(MAX(i_us, 0) / G_USEC_PER_SEC);
   char c_time[32];
   if (i_s >= 3600) {
      g_snprintf(c_time, sizeof(c_time), "%d:%02d:%02d", i_s / 3600,
                 i_s / 60 % 60, i_s % 60);
   } else {
      g_snprintf(c_time, sizeof(c_time), "%d:%02d", i_s / 60, i_s % 60);
   }
   gtk_label_set_text(GTK_LABEL(p_label), c_time);
}

static void
_set_rate_label(VideoView *p_view, double d_rate) {
   char c_text[32];
   g_snprintf(c_text, sizeof(c_text), "%.3g×", d_rate);
   gtk_button_set_label(GTK_BUTTON(p_view->p_rate), c_text);
}

static void
_fail(VideoView *p_view, GError *p_err) {
   video_view_close(p_view);
   char *c_reason =
      g_strdup_printf("Cannot play video — %s",
                      p_err != NULL ? p_err->message : "Unsupported file");
   _message(p_view, c_reason, TRUE);
   g_free(c_reason);
   g_clear_error(&p_err);
}

static gboolean
_poll(gpointer p_data) {
   VideoView *p_view = p_data;
   p_view->u_poll    = 0;
   GError    *p_err  = NULL;
   VideoState t_now  = {0};
   if (!video_stream_poll(p_view->p_stream, &t_now, &p_err)) {
      _fail(p_view, p_err);
      return (G_SOURCE_REMOVE);
   }
   VideoState *p_old = &p_view->t_state;
   if (t_now.p_frame != NULL && t_now.p_frame != p_old->p_frame) {
      gtk_picture_set_paintable(GTK_PICTURE(p_view->p_picture),
                                GDK_PAINTABLE(t_now.p_frame));
      if (p_old->p_frame == NULL) {
         gtk_widget_set_visible(p_view->p_message, FALSE);
         gtk_widget_set_sensitive(p_view->p_export, TRUE);
      }
   }
   if (t_now.b_playing != p_old->b_playing) {
      gtk_button_set_icon_name(GTK_BUTTON(p_view->p_play),
                               t_now.b_playing
                                  ? "media-playback-pause-symbolic"
                                  : "media-playback-start-symbolic");
   }
   if (t_now.d_rate != p_old->d_rate) {
      _set_rate_label(p_view, t_now.d_rate);
   }
   if (t_now.i_duration != p_old->i_duration) {
      _set_time(p_view->p_duration, t_now.i_duration);
      gtk_widget_set_sensitive(p_view->p_seek, t_now.i_duration > 0);
   }
   if (t_now.i_position / G_USEC_PER_SEC !=
       p_old->i_position / G_USEC_PER_SEC) {
      _set_time(p_view->p_position, t_now.i_position);
   }
   if (t_now.i_duration > 0 && (t_now.i_position != p_old->i_position ||
                                t_now.i_duration != p_old->i_duration)) {
      g_signal_handler_block(p_view->p_seek, p_view->u_seek_handler);
      gtk_range_set_value(GTK_RANGE(p_view->p_seek),
                          (double)t_now.i_position / t_now.i_duration);
      g_signal_handler_unblock(p_view->p_seek, p_view->u_seek_handler);
   }
   *p_old = t_now;
   /* Keep paused views responsive to asynchronous seeks and bus errors
    * without waking them at playback frequency. */
   guint u_ms     = t_now.b_playing || t_now.p_frame == NULL ? 16 : 120;
   p_view->u_poll = g_timeout_add(u_ms, _poll, p_view);
   return (G_SOURCE_REMOVE);
}

static void
_refresh(VideoView *p_view) {
   g_clear_handle_id(&p_view->u_poll, g_source_remove);
   p_view->u_poll = g_timeout_add(16, _poll, p_view);
}

static void
_seek_changed(GtkRange *p_range, gpointer p_data) {
   VideoView *p_view = p_data;
   if (p_view->p_stream != NULL && p_view->t_state.i_duration > 0) {
      gint64 i_target =
         (gint64)(gtk_range_get_value(p_range) * p_view->t_state.i_duration);
      if (!video_stream_seek(p_view->p_stream, i_target)) {
         _message(p_view, "Cannot seek in this video", FALSE);
      }
      _refresh(p_view);
   }
}

static GtkWidget *
_button(GtkWidget *p_group, const char *c_action, const char *c_icon,
        const char *c_label) {
   GtkWidget *p_btn;
   if (g_str_equal(c_action, "win.video-autoplay")) {
      p_btn = gtk_toggle_button_new_with_label(c_label);
   } else if (c_icon == NULL) {
      p_btn = gtk_button_new_with_label(c_label);
   } else {
      p_btn = gtk_button_new_from_icon_name(c_icon);
   }
   gtk_actionable_set_action_name(GTK_ACTIONABLE(p_btn), c_action);
   char *c_hint = shortcuts_tooltip_for_action(c_action);
   hints_bind_text(p_btn, "tooltip-text", c_hint,
                   shortcuts_title_for_action(c_action));
   gtk_accessible_update_property(GTK_ACCESSIBLE(p_btn),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, c_hint, -1);
   g_free(c_hint);
   gtk_box_append(GTK_BOX(p_group), p_btn);
   return (p_btn);
}

static GtkWidget *
_time_label(GtkWidget *p_row) {
   GtkWidget *p_label = gtk_label_new("0:00");
   gtk_widget_add_css_class(p_label, "numeric");
   gtk_box_append(GTK_BOX(p_row), p_label);
   return (p_label);
}

static void
_build_timeline(VideoView *p_view) {
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_box_append(GTK_BOX(p_view->p_controls), p_row);
   p_view->p_play =
      _button(p_row, "win.video-play", "media-playback-start-symbolic", NULL);
   gtk_widget_add_css_class(p_view->p_play, "circular");
   gtk_widget_add_css_class(p_view->p_play, "suggested-action");
   p_view->p_position = _time_label(p_row);
   p_view->p_seek =
      gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 0.001);
   gtk_widget_set_hexpand(p_view->p_seek, TRUE);
   gtk_accessible_update_property(GTK_ACCESSIBLE(p_view->p_seek),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  "Video position", -1);
   gtk_box_append(GTK_BOX(p_row), p_view->p_seek);
   p_view->u_seek_handler = g_signal_connect(p_view->p_seek, "value-changed",
                                             G_CALLBACK(_seek_changed), p_view);
   p_view->p_duration     = _time_label(p_row);
   p_view->p_mute =
      _button(p_row, "win.video-mute", "audio-volume-muted-symbolic", NULL);
   gtk_widget_add_css_class(p_view->p_mute, "flat");
}

static GtkWidget *
_group(GtkFlowBox *p_flow) {
   GtkWidget *p_group = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
   gtk_widget_add_css_class(p_group, "linked");
   gtk_widget_set_halign(p_group, GTK_ALIGN_CENTER);
   gtk_flow_box_append(p_flow, p_group);
   return (p_group);
}

/* Wrap whole groups on narrow windows so paired controls stay together. */
static void
_build_buttons(VideoView *p_view) {
   GtkFlowBox *p_flow = GTK_FLOW_BOX(gtk_flow_box_new());
   gtk_flow_box_set_selection_mode(p_flow, GTK_SELECTION_NONE);
   gtk_flow_box_set_min_children_per_line(p_flow, 1);
   gtk_flow_box_set_max_children_per_line(p_flow, 4);
   gtk_flow_box_set_column_spacing(p_flow, 8);
   gtk_widget_set_halign(GTK_WIDGET(p_flow), GTK_ALIGN_CENTER);
   gtk_box_append(GTK_BOX(p_view->p_controls), GTK_WIDGET(p_flow));

   GtkWidget *p_skip = _group(p_flow);
   _button(p_skip, "win.video-back-long", NULL, "−30s");
   _button(p_skip, "win.video-back", NULL, "−5s");
   _button(p_skip, "win.video-forward", NULL, "+5s");
   _button(p_skip, "win.video-forward-long", NULL, "+30s");
   GtkWidget *p_step = _group(p_flow);
   _button(p_step, "win.video-prev-frame", "media-skip-backward-symbolic",
           NULL);
   _button(p_step, "win.video-next-frame", "media-skip-forward-symbolic", NULL);
   GtkWidget *p_speed = _group(p_flow);
   _button(p_speed, "win.video-slower", NULL, "−");
   p_view->p_rate = _button(p_speed, "win.video-reset-rate", NULL, "1×");
   gtk_widget_set_size_request(p_view->p_rate, 76, -1);
   _button(p_speed, "win.video-faster", NULL, "+");
   GtkWidget *p_options = _group(p_flow);
   p_view->p_auto = _button(p_options, "win.video-autoplay", NULL, "Autoplay");
   p_view->p_export = _button(p_options, "win.video-save", NULL, "Save frame");
}

static void
_sync_settings(GSettings *p_settings, const char *c_key, gpointer p_data) {
   VideoView *p_view = p_data;
   if (p_settings != NULL) {
      p_view->b_auto  = g_settings_get_boolean(p_settings, "video-autoplay");
      p_view->b_muted = g_settings_get_boolean(p_settings, "video-muted");
   }
   if (c_key == NULL || g_str_equal(c_key, "video-muted")) {
      gboolean b_mute = p_view->b_muted;
      gtk_button_set_icon_name(GTK_BUTTON(p_view->p_mute),
                               b_mute ? "audio-volume-muted-symbolic"
                                      : "audio-volume-high-symbolic");
      if (p_view->p_stream != NULL) {
         video_stream_set_muted(p_view->p_stream, b_mute);
      }
   }
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(p_view->p_auto),
                                p_view->b_auto);
}

/* A local build may find an older installed schema. Fall back to the
 * same per-window defaults as when no schema was available at all. */
static gboolean
_has_video_keys(GSettings *p_settings) {
   if (p_settings == NULL) {
      return (FALSE);
   }
   GSettingsSchema *p_schema = NULL;
   g_object_get(p_settings, "settings-schema", &p_schema, NULL);
   gboolean b_ok = g_settings_schema_has_key(p_schema, "video-muted") &&
                   g_settings_schema_has_key(p_schema, "video-autoplay");
   g_settings_schema_unref(p_schema);
   return (b_ok);
}

VideoView *
video_view_new(GSettings *p_settings) {
   VideoView *p_view = g_new0(VideoView, 1);
   p_view->b_muted   = TRUE;
   p_view->p_root = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
   GtkWidget *p_screen = gtk_overlay_new();
   gtk_widget_set_vexpand(p_screen, TRUE);
   gtk_box_append(GTK_BOX(p_view->p_root), p_screen);
   p_view->p_picture = gtk_picture_new();
   gtk_picture_set_content_fit(GTK_PICTURE(p_view->p_picture),
                               GTK_CONTENT_FIT_CONTAIN);
   gtk_overlay_set_child(GTK_OVERLAY(p_screen), p_view->p_picture);
   GtkWidget *p_msg  = gtk_label_new(NULL);
   p_view->p_message = p_msg;
   gtk_label_set_wrap(GTK_LABEL(p_msg), TRUE);
   gtk_label_set_wrap_mode(GTK_LABEL(p_msg), PANGO_WRAP_WORD_CHAR);
   gtk_label_set_max_width_chars(GTK_LABEL(p_msg), 48);
   gtk_label_set_justify(GTK_LABEL(p_msg), GTK_JUSTIFY_CENTER);
   gtk_widget_add_css_class(p_msg, "osd");
   gtk_widget_add_css_class(p_msg, "toolbar");
   gtk_widget_set_halign(p_msg, GTK_ALIGN_CENTER);
   gtk_widget_set_valign(p_msg, GTK_ALIGN_CENTER);
   gtk_overlay_add_overlay(GTK_OVERLAY(p_screen), p_msg);

   p_view->p_controls = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_widget_set_margin_start(p_view->p_controls, 12);
   gtk_widget_set_margin_end(p_view->p_controls, 12);
   gtk_widget_set_margin_top(p_view->p_controls, 6);
   gtk_widget_set_margin_bottom(p_view->p_controls, 6);
   gtk_box_append(GTK_BOX(p_view->p_root), p_view->p_controls);
   _build_timeline(p_view);
   _build_buttons(p_view);
   if (_has_video_keys(p_settings)) {
      p_view->p_settings = g_object_ref(p_settings);
      g_signal_connect(p_settings, "changed::video-muted",
                       G_CALLBACK(_sync_settings), p_view);
      g_signal_connect(p_settings, "changed::video-autoplay",
                       G_CALLBACK(_sync_settings), p_view);
   }
   _sync_settings(p_view->p_settings, NULL, p_view);
   video_view_close(p_view);
   return (p_view);
}

GtkWidget *
video_view_widget(VideoView *p_view) {
   return (p_view->p_root);
}

void
video_view_close(VideoView *p_view) {
   g_clear_handle_id(&p_view->u_poll, g_source_remove);
   g_clear_handle_id(&p_view->u_message, g_source_remove);
   if (p_view->p_save != NULL) {
      p_view->p_save->p_view = NULL;
      p_view->p_save         = NULL;
   }
   g_clear_pointer(&p_view->p_stream, video_stream_delete);
   g_clear_object(&p_view->p_file);
   p_view->t_state = (VideoState){.d_rate = 1.0};
   gtk_picture_set_paintable(GTK_PICTURE(p_view->p_picture), NULL);
   gtk_widget_set_visible(p_view->p_message, FALSE);
   gtk_widget_set_sensitive(p_view->p_controls, FALSE);
   gtk_widget_set_sensitive(p_view->p_seek, FALSE);
   gtk_widget_set_sensitive(p_view->p_export, FALSE);
   gtk_range_set_value(GTK_RANGE(p_view->p_seek), 0);
   gtk_button_set_icon_name(GTK_BUTTON(p_view->p_play),
                            "media-playback-start-symbolic");
   _set_rate_label(p_view, 1);
   _set_time(p_view->p_position, 0);
   _set_time(p_view->p_duration, 0);
}

void
video_view_delete(VideoView *p_view) {
   if (p_view == NULL) {
      return;
   }
   video_view_close(p_view);
   g_signal_handler_disconnect(p_view->p_seek, p_view->u_seek_handler);
   if (p_view->p_settings != NULL) {
      g_signal_handlers_disconnect_by_data(p_view->p_settings, p_view);
      g_object_unref(p_view->p_settings);
   }
   g_object_unref(p_view->p_root);
   g_free(p_view);
}

void
video_view_open(VideoView *p_view, GFile *p_file) {
   video_view_close(p_view);
   GError *p_err    = NULL;
   p_view->p_stream = video_stream_new(p_file, p_view->b_muted, &p_err);
   if (p_view->p_stream == NULL) {
      _fail(p_view, p_err);
      return;
   }
   p_view->p_file = g_object_ref(p_file);
   _message(p_view, "Opening video…", TRUE);
   gtk_widget_set_sensitive(p_view->p_controls, TRUE);
   if (p_view->b_auto) {
      video_stream_set_playing(p_view->p_stream, TRUE);
   }
   _poll(p_view);
}

static double
_rate_for(double d_rate, const char *c_name) {
   if (g_str_equal(c_name, "video-reset-rate")) {
      return (1.0);
   }
   if (g_str_equal(c_name, "video-faster")) {
      return (d_rate >= 1.5 ? 2 : d_rate + 0.25);
   }
   return (d_rate > 1.5 ? 1.5 : MAX(0.25, d_rate - 0.25));
}

void
video_view_action(VideoView *p_view, const char *c_name) {
   VideoStream *p_stream = p_view->p_stream;
   if (p_stream == NULL) {
      return;
   }
   gboolean b_ok = TRUE;
   if (g_str_equal(c_name, "video-play")) {
      video_stream_set_playing(p_stream, !p_view->t_state.b_playing);
   } else if (g_str_equal(c_name, "video-mute") ||
              g_str_equal(c_name, "video-autoplay")) {
      const char *c_key =
         g_str_equal(c_name, "video-mute") ? "video-muted" : "video-autoplay";
      gboolean *p_value =
         g_str_equal(c_name, "video-mute") ? &p_view->b_muted : &p_view->b_auto;
      if (p_view->p_settings != NULL) {
         b_ok = g_settings_set_boolean(p_view->p_settings, c_key, !*p_value);
      } else {
         *p_value = !*p_value;
         _sync_settings(NULL, c_key, p_view);
      }
   } else if (g_str_equal(c_name, "video-prev-frame") ||
              g_str_equal(c_name, "video-next-frame")) {
      b_ok = video_stream_step(
         p_stream, g_str_equal(c_name, "video-prev-frame") ? -1 : 1);
   } else if (g_str_equal(c_name, "video-slower") ||
              g_str_equal(c_name, "video-faster") ||
              g_str_equal(c_name, "video-reset-rate")) {
      b_ok = video_stream_set_rate(p_stream,
                                   _rate_for(p_view->t_state.d_rate, c_name));
   } else if (g_str_equal(c_name, "video-save")) {
      _save_frame(p_view);
      return;
   } else if (g_str_equal(c_name, "video-back") ||
              g_str_equal(c_name, "video-forward") ||
              g_str_equal(c_name, "video-forward-long") ||
              g_str_equal(c_name, "video-back-long")) {
      gint64 i_step =
         (g_str_has_suffix(c_name, "-long") ? 30 : 5) * G_USEC_PER_SEC;
      if (g_str_has_prefix(c_name, "video-back")) {
         i_step = -i_step;
      }
      b_ok = video_stream_seek(p_stream, p_view->t_state.i_position + i_step);
   } else {
      return;
   }
   if (!b_ok) {
      _message(p_view, "This control is unavailable for this video", FALSE);
   }
   g_clear_handle_id(&p_view->u_poll, g_source_remove);
   _poll(p_view);
}
