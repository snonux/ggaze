#ifndef GGAZE_VIDEO_STREAM_H
#define GGAZE_VIDEO_STREAM_H

/*:*
 * ggaze — local video playback and thumbnail decoding
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gdk/gdk.h>
#include <gio/gio.h>

G_BEGIN_DECLS

typedef struct VideoStream VideoStream;

typedef struct {
   gboolean    b_playing;
   gboolean    b_ended;
   gboolean    b_muted;
   double      d_rate;
   gint64      i_position; /* microseconds */
   gint64      i_duration; /* microseconds, 0 until known */
   GdkTexture *p_frame;    /* borrowed until next poll or delete */
} VideoState;

/* Starts paused. Poll without blocking for the first frame and later
 * updates. A NULL frame is normal during opening. FALSE means failure. */
VideoStream *video_stream_new(GFile *p_file, gboolean b_muted, GError **p_err);
void         video_stream_delete(VideoStream *p_stream);
gboolean     video_stream_poll(VideoStream *p_stream, VideoState *p_state,
                               GError **p_err);
void     video_stream_set_playing(VideoStream *p_stream, gboolean b_playing);
void     video_stream_set_muted(VideoStream *p_stream, gboolean b_muted);
gboolean video_stream_seek(VideoStream *p_stream, gint64 i_position);
gboolean video_stream_set_rate(VideoStream *p_stream, double d_rate);
gboolean video_stream_step(VideoStream *p_stream, int i_dir);

/* Worker only. Returns a new pixbuf, preserving aspect ratio. */
GdkPixbuf *video_stream_thumbnail(GFile *p_file, int i_max_px,
                                  GCancellable *p_cancel, gint64 *p_duration_us,
                                  GError **p_err);

G_END_DECLS

#endif /* GGAZE_VIDEO_STREAM_H */
