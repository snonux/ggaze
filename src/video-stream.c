/*:*
 * ggaze — video playback and thumbnails
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "video-stream.h"

#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <math.h>
#include <string.h>

#include "loader/detect.h"

struct VideoStream {
   GstElement *p_play;
   GstAppSink *p_sink;
   GstBus     *p_bus;
   VideoState  t_state;
   guint       u_frames;
   guint64     u_interval;    /* u_frames per interval in microseconds */
   gint64      i_frame_start; /* stepped frame's nominal position, else -1 */
};

void
video_stream_delete(VideoStream *p_stream) {
   if (p_stream == NULL) {
      return;
   }
   if (p_stream->p_play != NULL) {
      gst_element_set_state(p_stream->p_play, GST_STATE_NULL);
   }
   g_clear_object(&p_stream->p_play);
   g_clear_object(&p_stream->p_sink);
   g_clear_object(&p_stream->p_bus);
   g_clear_object(&p_stream->t_state.p_frame);
   g_free(p_stream);
}

/* Bound the queue even when the main thread is busy. A poster uses
 * videoscale in playbin to limit the pixels entering the application. */
static void
_configure_sink(VideoStream *p_stream, int i_max_px) {
   GstCaps *p_caps =
      gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA",
                          "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
   if (i_max_px > 1) {
      gst_caps_set_simple(p_caps, "width", GST_TYPE_INT_RANGE, 1, i_max_px,
                          "height", GST_TYPE_INT_RANGE, 1, i_max_px, NULL);
   } else if (i_max_px == 1) {
      gst_caps_set_simple(p_caps, "width", G_TYPE_INT, 1, "height", G_TYPE_INT,
                          1, NULL);
   }
   g_object_set(p_stream->p_sink, "caps", p_caps, "max-buffers", 1u, "drop",
                TRUE, "wait-on-eos", FALSE, "enable-last-sample", FALSE, "sync",
                TRUE, NULL);
   gst_caps_unref(p_caps);
}

static VideoStream *
_open_stream(GFile *p_file, gboolean b_muted, int i_max_px, GError **p_err) {
   if (!g_file_is_native(p_file)) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Only local videos can be opened");
      return (NULL);
   }
   if (!gst_init_check(NULL, NULL, p_err)) {
      return (NULL);
   }
   VideoStream *p_stream = g_new0(VideoStream, 1);
   p_stream->p_play      = gst_element_factory_make("playbin", NULL);
   p_stream->p_sink = GST_APP_SINK(gst_element_factory_make("appsink", NULL));
   GstElement *p_audio =
      i_max_px > 0 ? gst_element_factory_make("fakesink", NULL) : NULL;
   if (p_stream->p_play == NULL || p_stream->p_sink == NULL ||
       (i_max_px > 0 && p_audio == NULL)) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Missing GStreamer playback plugins");
      g_clear_object(&p_audio);
      video_stream_delete(p_stream);
      return (NULL);
   }
   gst_object_ref_sink(p_stream->p_sink);
   _configure_sink(p_stream, i_max_px);
   char *c_uri = g_file_get_uri(p_file);
   g_object_set(p_stream->p_play, "uri", c_uri, "video-sink", p_stream->p_sink,
                "mute", b_muted, NULL);
   g_free(c_uri);
   if (p_audio != NULL) {
      gst_util_set_object_arg(G_OBJECT(p_stream->p_play), "flags", "video");
      g_object_set(p_stream->p_play, "audio-sink", p_audio, NULL);
   }
   p_stream->t_state.b_muted = b_muted;
   p_stream->t_state.d_rate  = 1;
   p_stream->u_frames        = 30;
   p_stream->u_interval      = G_USEC_PER_SEC;
   p_stream->i_frame_start   = -1;
   p_stream->p_bus           = gst_element_get_bus(p_stream->p_play);
   if (gst_element_set_state(p_stream->p_play, GST_STATE_PAUSED) ==
       GST_STATE_CHANGE_FAILURE) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                          "Could not open video");
      video_stream_delete(p_stream);
      return (NULL);
   }
   return (p_stream);
}

VideoStream *
video_stream_new(GFile *p_file, gboolean b_muted, GError **p_err) {
   return (_open_stream(p_file, b_muted, 0, p_err));
}

static gboolean
_messages(VideoStream *p_stream, GError **p_err) {
   GstMessage *p_msg;
   while ((p_msg = gst_bus_pop(p_stream->p_bus)) != NULL) {
      if (GST_MESSAGE_TYPE(p_msg) == GST_MESSAGE_ERROR) {
         GError *p_error = NULL;
         gst_message_parse_error(p_msg, &p_error, NULL);
         gst_message_unref(p_msg);
         g_propagate_error(p_err, p_error);
         return (FALSE);
      }
      if (GST_MESSAGE_TYPE(p_msg) == GST_MESSAGE_EOS) {
         /* A later scrub must stay paused even if playback ran to the end. */
         gst_element_set_state(p_stream->p_play, GST_STATE_PAUSED);
         p_stream->t_state.b_ended   = TRUE;
         p_stream->t_state.b_playing = FALSE;
      }
      if (GST_MESSAGE_TYPE(p_msg) == GST_MESSAGE_ASYNC_DONE) {
         gint i_tracks = 0;
         g_object_get(p_stream->p_play, "n-video", &i_tracks, NULL);
         if (i_tracks == 0) {
            gst_message_unref(p_msg);
            g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                "No video track could be decoded");
            return (FALSE);
         }
      }
      gst_message_unref(p_msg);
   }
   return (TRUE);
}

/* Copy only the active RGBA rows, excluding a decoder's alignment padding.
 * The UI can keep the pixels after the decoder recycles its buffer. */
static GdkPixbuf *
_pixels(VideoStream *p_stream, GstSample *p_sample, GError **p_err) {
   GstVideoInfo  t_info;
   GstVideoFrame t_frame;
   GstBuffer    *p_buf = gst_sample_get_buffer(p_sample);
   if (!gst_video_info_from_caps(&t_info, gst_sample_get_caps(p_sample)) ||
       !gst_video_frame_map(&t_frame, &t_info, p_buf, GST_MAP_READ)) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                          "Unreadable video frame");
      return (NULL);
   }
   gint       i_w   = t_info.width;
   gint       i_h   = t_info.height;
   GdkPixbuf *p_pic = NULL;
   if (!detect_dims_within_bounds("video", i_w, i_h, NULL, p_err)) {
      gst_video_frame_unmap(&t_frame);
      return (NULL);
   }
   p_pic = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, i_w, i_h);
   if (p_pic == NULL) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                          "Cannot allocate video frame");
   } else {
      guint8       *p_out = gdk_pixbuf_get_pixels(p_pic);
      const guint8 *p_in  = GST_VIDEO_FRAME_PLANE_DATA(&t_frame, 0);
      for (int i = 0; i < i_h; i++) {
         memcpy(p_out, p_in, i_w * 4);
         p_out += gdk_pixbuf_get_rowstride(p_pic);
         p_in += GST_VIDEO_FRAME_PLANE_STRIDE(&t_frame, 0);
      }
      if (t_info.fps_n > 0 && t_info.fps_d > 0) {
         p_stream->u_frames   = t_info.fps_n;
         p_stream->u_interval = (guint64)G_USEC_PER_SEC * t_info.fps_d;
      }
   }
   gst_video_frame_unmap(&t_frame);
   return (p_pic);
}

static gint64
_duration(VideoStream *p_stream) {
   gint64 i_ns;
   if (gst_element_query_duration(p_stream->p_play, GST_FORMAT_TIME, &i_ns) &&
       i_ns > 0) {
      return (i_ns / GST_USECOND);
   }
   return (0);
}

static gboolean
_show_frame(VideoStream *p_stream, GstSample *p_sample, GError **p_err) {
   GdkPixbuf *p_pic = _pixels(p_stream, p_sample, p_err);
   gst_sample_unref(p_sample);
   if (p_pic == NULL) {
      return (FALSE);
   }
   /* Transfer the pixbuf to the texture instead of copying a second time. */
   GBytes *p_bytes = g_bytes_new_with_free_func(
      gdk_pixbuf_get_pixels(p_pic), gdk_pixbuf_get_byte_length(p_pic),
      g_object_unref, p_pic);
   GdkTexture *p_tex = gdk_memory_texture_new(
      gdk_pixbuf_get_width(p_pic), gdk_pixbuf_get_height(p_pic),
      GDK_MEMORY_R8G8B8A8, p_bytes, gdk_pixbuf_get_rowstride(p_pic));
   g_bytes_unref(p_bytes);
   g_clear_object(&p_stream->t_state.p_frame);
   p_stream->t_state.p_frame = p_tex;
   return (TRUE);
}

gboolean
video_stream_poll(VideoStream *p_stream, VideoState *p_state, GError **p_err) {
   if (!_messages(p_stream, p_err)) {
      return (FALSE);
   }
   VideoState *p_now = &p_stream->t_state;
   /* Trying a playing sample can discard the paused preroll. */
   GstSample *p_sample =
      p_now->b_playing || p_now->b_ended
         ? gst_app_sink_try_pull_sample(p_stream->p_sink, 0)
         : gst_app_sink_try_pull_preroll(p_stream->p_sink, 0);
   if (p_sample != NULL && !_show_frame(p_stream, p_sample, p_err)) {
      return (FALSE);
   }
   if (p_now->p_frame != NULL) {
      if (p_now->i_duration == 0) {
         p_now->i_duration = _duration(p_stream);
      }
      gint64 i_ns;
      if (p_stream->i_frame_start < 0 &&
          gst_element_query_position(p_stream->p_play, GST_FORMAT_TIME,
                                     &i_ns) &&
          i_ns >= 0) {
         p_now->i_position = i_ns / GST_USECOND;
      }
   }
   *p_state = *p_now;
   if (p_stream->i_frame_start >= 0) {
      p_state->i_position = p_stream->i_frame_start;
   }
   return (TRUE);
}

static gint64
_half_frame(VideoStream *p_stream) {
   return (MAX(1, p_stream->u_interval / p_stream->u_frames / 2));
}

static gboolean
_seek(VideoStream *p_stream, gint64 i_position, double d_rate) {
   VideoState *p_now = &p_stream->t_state;
   /* Duration is exclusive. Scrubbing to the end of a paused video must
    * still show its last frame, even when timestamps are rounded to ms. */
   gint64 i_max = G_MAXINT64 / GST_USECOND;
   if (p_now->i_duration > 0) {
      i_max = MAX(0, p_now->i_duration - _half_frame(p_stream));
   }
   gint64 i_target = CLAMP(i_position, 0, i_max);
   if (!gst_element_seek(p_stream->p_play, d_rate, GST_FORMAT_TIME,
                         GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE,
                         GST_SEEK_TYPE_SET, i_target * GST_USECOND,
                         GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE)) {
      return (FALSE);
   }
   p_now->b_ended    = FALSE;
   p_now->i_position = i_target;
   p_now->d_rate     = d_rate;
   return (TRUE);
}

gboolean
video_stream_seek(VideoStream *p_stream, gint64 i_position) {
   if (!_seek(p_stream, i_position, p_stream->t_state.d_rate)) {
      return (FALSE);
   }
   p_stream->i_frame_start = -1;
   return (TRUE);
}

void
video_stream_set_playing(VideoStream *p_stream, gboolean b_playing) {
   if (b_playing && p_stream->t_state.b_ended &&
       !video_stream_seek(p_stream, 0)) {
      return;
   }
   gst_element_set_state(p_stream->p_play,
                         b_playing ? GST_STATE_PLAYING : GST_STATE_PAUSED);
   p_stream->t_state.b_playing = b_playing;
   if (b_playing) {
      p_stream->i_frame_start = -1;
   }
}

void
video_stream_set_muted(VideoStream *p_stream, gboolean b_muted) {
   g_object_set(p_stream->p_play, "mute", b_muted, NULL);
   p_stream->t_state.b_muted = b_muted;
}

gboolean
video_stream_set_rate(VideoStream *p_stream, double d_rate) {
   return (isfinite(d_rate) && d_rate > 0 &&
           _seek(p_stream, p_stream->t_state.i_position, d_rate));
}

gboolean
video_stream_step(VideoStream *p_stream, int i_dir) {
   video_stream_set_playing(p_stream, FALSE);
   /* WebM timestamps can round to milliseconds. Seeking to the exact
    * boundary may return the preceding frame. Seek inside the frame,
    * but report its start. Scale the index afresh to avoid drift. */
   VideoState *p_now   = &p_stream->t_state;
   guint       u_n     = p_stream->u_frames;
   guint64     u_d     = p_stream->u_interval;
   gint64      i_frame = gst_util_uint64_scale(p_now->i_position, u_n, u_d);
   gint64      i_last  = G_MAXINT64;
   if (p_now->i_duration > 0) {
      i_last = gst_util_uint64_scale_round(p_now->i_duration, u_n, u_d);
      i_last = MAX(0, i_last - 1);
   }
   i_frame = MIN(i_frame, i_last) + (i_dir < 0 ? -1 : 1);
   gint64 i_start =
      gst_util_uint64_scale_round(CLAMP(i_frame, 0, i_last), u_d, u_n);
   if (!video_stream_seek(p_stream, i_start + _half_frame(p_stream))) {
      return (FALSE);
   }
   p_stream->i_frame_start = i_start;
   return (TRUE);
}

GdkPixbuf *
video_stream_thumbnail(GFile *p_file, int i_max_px, GCancellable *p_cancel,
                       gint64 *p_duration_us, GError **p_err) {
   if (g_cancellable_set_error_if_cancelled(p_cancel, p_err)) {
      return (NULL);
   }
   VideoStream *p_stream = _open_stream(p_file, TRUE, MAX(i_max_px, 1), p_err);
   if (p_stream == NULL) {
      return (NULL);
   }
   GdkPixbuf *p_pic = NULL;
   gint64     i_end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
   while (!g_cancellable_set_error_if_cancelled(p_cancel, p_err) &&
          _messages(p_stream, p_err)) {
      GstSample *p_sample =
         gst_app_sink_try_pull_preroll(p_stream->p_sink, 20 * GST_MSECOND);
      if (p_sample != NULL) {
         p_pic = _pixels(p_stream, p_sample, p_err);
         gst_sample_unref(p_sample);
         if (p_duration_us != NULL) {
            *p_duration_us = _duration(p_stream);
         }
         break;
      }
      if (g_get_monotonic_time() >= i_end) {
         g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                             "Timed out waiting for a video frame");
         break;
      }
   }
   video_stream_delete(p_stream);
   return (p_pic);
}
