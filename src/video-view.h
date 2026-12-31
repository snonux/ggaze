#ifndef GGAZE_VIDEO_VIEW_H
#define GGAZE_VIDEO_VIEW_H

/*:*
 * ggaze — video playback controls and frame export
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gtk/gtk.h>

G_BEGIN_DECLS

typedef struct VideoView VideoView;

/* NULL settings keep mute and autoplay local to this view. */
VideoView *video_view_new(GSettings *p_settings);
void       video_view_delete(VideoView *p_view);

/* Borrowed. Add to the window's view stack once and reuse across clips. */
GtkWidget *video_view_widget(VideoView *p_view);
void       video_view_open(VideoView *p_view, GFile *p_file);
void       video_view_close(VideoView *p_view);

/* Window action name without the win. prefix. */
void video_view_action(VideoView *p_view, const char *c_name);

G_END_DECLS

#endif /* GGAZE_VIDEO_VIEW_H */
