#ifndef GGAZE_VIEWLOAD_H
#define GGAZE_VIEWLOAD_H

/*:*
 * ggaze — view-load pipeline (large view)
 *
 * Everything between "navigator.current changed" and "a texture is on
 * screen": the bounded texture LRU, the one visible-load GCancellable, the
 * prefetch round for up to two neighbours, the progressive low-res partial
 * marshalled from the decode thread, and the last-write-wins rule that
 * decides which result may touch the viewer. This is where AGENTS.md's
 * "one active load per window" and "viewer only shows a texture whose path
 * == navigator.current" invariants are enforced, so it lives in a plain-C
 * module that a headless unit test can drive (tests/test_viewload.c)
 * instead of inside GgazeWindow. The widget side is reached through a tiny
 * host vtable: show a texture, update the title, show a status line.
 *
 * Failure is reported, never swallowed: when the visible load of the current
 * file fails the canvas is cleared and a status line names the file and the
 * error, so the previous picture can never sit under the new file's title.
 *
 * Reference counted internally (the in-flight load contexts hold refs), so a
 * host that disposes mid-load is safe: viewload_dispose() cancels everything
 * and the callbacks then return without touching the host.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>

#include "navigator.h"

G_BEGIN_DECLS

typedef struct ViewLoad ViewLoad;

/* Host-side operations. p_host is borrowed for the duration of each call and
 * is never called after viewload_dispose(). */
typedef struct {
   /* Put p_tex -- the current file's decoded texture, from the cache or a
    * finished load -- on screen (NULL clears the canvas). The host applies
    * its own overrides here (e.g. an active enhance preview) and may
    * remember p_tex as the file's picture. */
   void (*show_texture)(gpointer p_host, GdkTexture *p_tex);
   /* Put a progressive loader's low-res partial of the file still decoding
    * on screen: a stand-in the full result replaces through show_texture,
    * never the file's picture -- the host must not remember it as such
    * (its size is not the image's). */
   void (*show_partial)(gpointer p_host, GdkTexture *p_tex);
   /* Refresh the title after the current file changed. */
   void (*update_header)(gpointer p_host);
   /* The current file could not be shown (the canvas was just cleared):
    * c_msg says why. It describes what is on screen -- nothing -- so the
    * host keeps it up until the next navigation rather than for a moment. */
   void (*show_failure)(gpointer p_host, const char *c_msg);
   /* A visible load is in flight (TRUE) or over (FALSE): between the two
    * the picture on screen is still the PREVIOUS file's, under the new
    * title. Called on real changes only; a cache hit never turns it on,
    * a superseded load keeps it on until the last one lands. Optional
    * (may be NULL). */
   void (*set_loading)(gpointer p_host, gboolean b_loading);
   /* Show an already available thumbnail for p_file while waiting for
    * a promoted prefetch or a rapid step to finish. Optional. Must not
    * block, start a decode or treat that preview as the original. */
   void (*show_cached_preview)(gpointer p_host, GFile *p_file);
} ViewLoadHostOps;

/* u_cache_cap is the texture LRU capacity (AGENTS.md: 4). */
ViewLoad *viewload_new(const ViewLoadHostOps *p_ops, gpointer p_host,
                       guint u_cache_cap);

/* Cancel every in-flight load and stop calling the host (host dispose). */
void viewload_dispose(ViewLoad *p_vl);

/* Drop the owner's reference (host finalize, after dispose). */
void viewload_delete(ViewLoad *p_vl);

/* The navigator whose current file is shown (borrowed; NULL when no folder
 * is open). Set on open, cleared before the navigator is released. */
void viewload_set_navigator(ViewLoad *p_vl, Navigator *p_nav);

/* Show navigator.current: synchronously from the cache when it is there,
 * else promote an in-flight neighbour or start a new async load. Rapid
 * steps interrupting a load coalesce cold misses for 45 ms. Updates the
 * header immediately. With no current file the canvas is cleared. */
void viewload_load_current(ViewLoad *p_vl);

/* Test seam: number of actual loader submissions, including neighbours. */
guint viewload_get_decode_count(ViewLoad *p_vl);

/* The cached decoded texture for p_file (transfer none) or NULL. */
GdkTexture *viewload_get_cached(ViewLoad *p_vl, GFile *p_file);

/* Drop every cached texture (test seam: forces the next load onto the async
 * path). */
void viewload_clear_cache(ViewLoad *p_vl);

G_END_DECLS

#endif /* GGAZE_VIEWLOAD_H */
