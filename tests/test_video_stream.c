/*:*
 * ggaze — video playback and poster tests. Regenerate the silent clip:
 * ffmpeg -f lavfi -i testsrc2=size=160x90:rate=24 -t 3 -an -c:v libvpx
 *        -g 24 -threads 2 -b:v 100k tests/fixtures/clip.webm
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "video-stream.h"

#include <math.h>
#include <string.h>

static GFile *
fixture(const char *c_name) {
   char *c_path =
      g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), c_name, NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);
   return (p_file);
}

static void
test_thumbnail(void) {
   GFile     *p_file     = fixture("clip.webm");
   GError    *p_err      = NULL;
   gint64     i_duration = 0;
   GdkPixbuf *p_pic =
      video_stream_thumbnail(p_file, 80, NULL, &i_duration, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_pic);
   g_assert_cmpint(gdk_pixbuf_get_width(p_pic), ==, 80);
   g_assert_cmpint(gdk_pixbuf_get_height(p_pic), ==, 45);
   g_assert_cmpint(i_duration, ==, 3 * G_USEC_PER_SEC);
   g_object_unref(p_pic);
   p_pic = video_stream_thumbnail(p_file, 1, NULL, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gdk_pixbuf_get_width(p_pic), ==, 1);
   g_assert_cmpint(gdk_pixbuf_get_height(p_pic), ==, 1);
   g_object_unref(p_pic);
   GCancellable *p_cancel = g_cancellable_new();
   g_cancellable_cancel(p_cancel);
   g_assert_null(video_stream_thumbnail(p_file, 80, p_cancel, NULL, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
   g_clear_error(&p_err);
   g_object_unref(p_cancel);
   g_object_unref(p_file);
}

static VideoState
poll_frame(VideoStream *p_stream, GdkTexture *p_previous) {
   VideoState t_state = {0};
   gint64     i_end   = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
   do {
      GError  *p_err = NULL;
      gboolean b_ok  = video_stream_poll(p_stream, &t_state, &p_err);
      g_assert_no_error(p_err);
      g_assert_true(b_ok);
      if (t_state.p_frame != NULL && t_state.p_frame != p_previous) {
         return (t_state);
      }
      g_usleep(5000);
   } while (g_get_monotonic_time() < i_end);
   g_assert_not_reached();
}

static void
test_playback(void) {
   GError      *p_err    = NULL;
   GFile       *p_file   = fixture("clip.webm");
   VideoStream *p_stream = video_stream_new(p_file, TRUE, &p_err);
   g_assert_no_error(p_err);
   VideoState t_state = poll_frame(p_stream, NULL);
   g_assert_true(t_state.b_muted);
   g_assert_false(t_state.b_playing);
   g_assert_cmpfloat(t_state.d_rate, ==, 1.0);
   g_assert_cmpint(gdk_texture_get_width(t_state.p_frame), ==, 160);
   g_assert_cmpint(gdk_texture_get_height(t_state.p_frame), ==, 90);
   g_assert_cmpint(t_state.i_duration, ==, 3 * G_USEC_PER_SEC);
   video_stream_set_muted(p_stream, FALSE);
   g_assert_true(video_stream_seek(p_stream, G_USEC_PER_SEC));
   t_state = poll_frame(p_stream, t_state.p_frame);
   g_assert_false(t_state.b_muted);
   g_assert_cmpint(ABS(t_state.i_position - G_USEC_PER_SEC), <, 2000);
   guint8 a_before[160 * 90 * 4], a_after[160 * 90 * 4];
   gdk_texture_download(t_state.p_frame, a_before, 160 * 4);
   g_assert_true(video_stream_step(p_stream, 1));
   t_state = poll_frame(p_stream, t_state.p_frame);
   g_assert_cmpint(ABS(t_state.i_position - 1041667), <, 2000);
   gdk_texture_download(t_state.p_frame, a_after, 160 * 4);
   g_assert_cmpint(memcmp(a_before, a_after, sizeof(a_after)), !=, 0);
   g_assert_true(video_stream_step(p_stream, -1));
   t_state = poll_frame(p_stream, t_state.p_frame);
   g_assert_cmpint(ABS(t_state.i_position - G_USEC_PER_SEC), <, 2000);
   gdk_texture_download(t_state.p_frame, a_after, 160 * 4);
   g_assert_cmpmem(a_before, sizeof(a_before), a_after, sizeof(a_after));
   g_assert_false(video_stream_set_rate(p_stream, NAN));
   g_assert_false(video_stream_set_rate(p_stream, -1));
   g_assert_true(video_stream_set_rate(p_stream, 2));
   video_stream_set_playing(p_stream, TRUE);
   t_state = poll_frame(p_stream, t_state.p_frame);
   g_assert_true(t_state.b_playing);
   g_assert_cmpfloat(t_state.d_rate, ==, 2.0);
   video_stream_set_playing(p_stream, FALSE);
   t_state = poll_frame(p_stream, NULL);
   g_assert_false(t_state.b_playing);
   video_stream_delete(p_stream);
   g_object_unref(p_file);
}

static void
test_consecutive_steps(void) {
   GFile       *p_file   = fixture("clip.webm");
   VideoStream *p_stream = video_stream_new(p_file, TRUE, NULL);
   VideoState   t_state  = poll_frame(p_stream, NULL);
   /* WebM timestamps round fractions of a millisecond. Get independent
    * reference frames from the middle of each 1/24 second interval. */
   guint8     *a_frames[11];
   const gsize u_size = 160 * 90 * 4;
   for (int i = 0; i <= 10; i++) {
      g_assert_true(
         video_stream_seek(p_stream, (2 * i + 1) * G_USEC_PER_SEC / 48));
      t_state     = poll_frame(p_stream, t_state.p_frame);
      a_frames[i] = g_malloc(u_size);
      gdk_texture_download(t_state.p_frame, a_frames[i], 160 * 4);
      if (i > 0) {
         g_assert_cmpint(memcmp(a_frames[i - 1], a_frames[i], u_size), !=, 0);
      }
   }
   g_assert_true(video_stream_seek(p_stream, 0));
   t_state = poll_frame(p_stream, t_state.p_frame);
   guint8 a_pixels[160 * 90 * 4];
   for (int i = 1; i <= 20; i++) {
      int i_frame = i <= 10 ? i : 20 - i;
      g_assert_true(video_stream_step(p_stream, i <= 10 ? 1 : -1));
      t_state = poll_frame(p_stream, t_state.p_frame);
      gdk_texture_download(t_state.p_frame, a_pixels, 160 * 4);
      g_test_message("step %d, expected frame %d", i, i_frame);
      g_assert_cmpmem(a_pixels, u_size, a_frames[i_frame], u_size);
      g_assert_cmpint(ABS(t_state.i_position - i_frame * G_USEC_PER_SEC / 24),
                      <=, 1);
   }
   for (int i = 0; i <= 10; i++) {
      g_free(a_frames[i]);
   }
   video_stream_delete(p_stream);
   g_object_unref(p_file);
}

static void
test_seek_bounds(void) {
   GFile       *p_file   = fixture("clip.webm");
   VideoStream *p_stream = video_stream_new(p_file, TRUE, NULL);
   VideoState   t_state  = poll_frame(p_stream, NULL);
   g_assert_true(video_stream_seek(p_stream, G_MAXINT64));
   t_state = poll_frame(p_stream, t_state.p_frame);
   g_assert_cmpint(t_state.i_position, <=, t_state.i_duration);
   g_assert_cmpint(t_state.i_position, >, t_state.i_duration - 42000);
   g_assert_true(video_stream_seek(p_stream, -5 * G_USEC_PER_SEC));
   t_state = poll_frame(p_stream, t_state.p_frame);
   g_assert_cmpint(t_state.i_position, ==, 0);
   g_assert_false(t_state.b_playing);
   video_stream_delete(p_stream);
   g_object_unref(p_file);
}

static void
test_replay(void) {
   GFile       *p_file   = fixture("clip.webm");
   VideoStream *p_stream = video_stream_new(p_file, TRUE, NULL);
   VideoState   t_state  = poll_frame(p_stream, NULL);
   g_assert_true(video_stream_seek(p_stream, 2800000));
   video_stream_set_playing(p_stream, TRUE);
   gint64 i_end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
   do {
      g_usleep(10000);
      t_state = poll_frame(p_stream, NULL);
   } while (!t_state.b_ended && g_get_monotonic_time() < i_end);
   g_assert_true(t_state.b_ended);
   g_assert_false(t_state.b_playing);
   video_stream_set_playing(p_stream, TRUE);
   t_state = poll_frame(p_stream, t_state.p_frame);
   g_assert_false(t_state.b_ended);
   g_assert_true(t_state.b_playing);
   g_assert_cmpint(t_state.i_position, <, G_USEC_PER_SEC);
   video_stream_delete(p_stream);
   g_object_unref(p_file);
}

static void
test_bad_input(void) {
   GFile  *p_file = fixture("missing.webm");
   GError *p_err  = NULL;
   g_assert_null(video_stream_thumbnail(p_file, 80, NULL, NULL, &p_err));
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);
   g_object_unref(p_file);
   p_file = g_file_new_for_uri("https://example.invalid/clip.webm");
   g_assert_null(video_stream_new(p_file, TRUE, &p_err));
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);
   g_object_unref(p_file);
   video_stream_delete(NULL);
}

static void
test_decode_error(void) {
   GError      *p_err    = NULL;
   GFile       *p_file   = fixture("gen.py");
   VideoStream *p_stream = video_stream_new(p_file, TRUE, &p_err);
   if (p_stream != NULL) {
      VideoState t_state = {0};
      gint64     i_end   = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
      while (video_stream_poll(p_stream, &t_state, &p_err)) {
         g_assert_cmpint(g_get_monotonic_time(), <, i_end);
         g_usleep(10000);
      }
      g_assert_null(t_state.p_frame);
      video_stream_delete(p_stream);
   }
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);
   g_object_unref(p_file);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/video_stream/thumbnail", test_thumbnail);
   g_test_add_func("/video_stream/playback", test_playback);
   g_test_add_func("/video_stream/seek_bounds", test_seek_bounds);
   g_test_add_func("/video_stream/consecutive_steps", test_consecutive_steps);
   g_test_add_func("/video_stream/replay", test_replay);
   g_test_add_func("/video_stream/bad_input", test_bad_input);
   g_test_add_func("/video_stream/decode_error", test_decode_error);
   return (g_test_run());
}
