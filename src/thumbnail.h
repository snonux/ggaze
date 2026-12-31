#ifndef GGAZE_THUMBNAIL_H
#define GGAZE_THUMBNAIL_H

/*:*
 * ggaze — thumbnail cache
 *
 * freedesktop Thumbnail Managing Standard: ~/.cache/thumbnails/normal (128)
 * and large (256), plus a custom x-large bucket for >256 (decision #37/T).
 * Stores PNG with Thumb::URI/MTime/Size; verifies mtime before trust. Decodes
 * asynchronously in a GTask worker; the GdkTexture is returned on the main
 * thread. See docs/tech-stack.md "Thumbnail cache".
 *
 * The cache lives on disk, so it persists across ggaze runs and is shared with
 * other TMS-compliant apps: reopening a folder re-uses the PNGs written last
 * time instead of re-decoding every picture.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

typedef struct Thumbnail Thumbnail;

/* The most bytes a cache ENTRY may have before it is treated as junk and
 * regenerated instead of read (task tb2). ~/.cache/thumbnails is written
 * by every TMS app, so an entry under ggaze's name is untrusted input like
 * a source file, and this is its size bound: the read stops the moment it
 * would exceed the cap, so a planted multi-GB entry (sparse or not) costs
 * one chunk of I/O, never a whole-file load into the pool worker. 16 MiB
 * is sixteen times the raw RGBA of the largest bucket (512 px square is
 * 1 MiB uncompressed) -- room for a foreign writer's uncompressed or
 * metadata-heavy PNG, none for a decoy. Public so the test can pin it
 * (an entry padded to exactly the cap is still served; one byte more is
 * regenerated).
 *
 * The byte bound says nothing about pixels -- a PNG of 12 KB can declare
 * 10001x10001 -- so an entry's declared size is bounded as well, by the
 * bucket it sits in (128, 256 or 512 px a side, as the TMS has it): one
 * that declares more is regenerated without being decoded (task cp4). */
#define GGAZE_THUMB_ENTRY_MAX_BYTES (16u * 1024u * 1024u)

/* Upper bound on the decode pool's worker threads (the pool takes ~half
 * the cores, at most this many). Public so the test can bound how many
 * requests can already be running when thumbnail_delete() is called. */
#define GGAZE_THUMB_MAX_WORKERS 4

Thumbnail *thumbnail_new(void);

/* Returns at once; a decode already running finishes on its own thread.
 * Every request handed to thumbnail_get_async() still completes, so each
 * caller's callback runs and releases what it holds (the grid's
 * GtkPicture ref per cell): one the pool had started ends as it would
 * have anyway (a texture, a decode error, or CANCELLED by the caller's
 * own cancellable), one it had not yet started as G_IO_ERROR_CANCELLED.
 * Pinned by test_delete_completes_queued_requests, which also caught the one
 * way a request used to go missing under load (hd2, see _thumb_pool_func). */
void thumbnail_delete(Thumbnail *p_t);

/* Asynchronously get a thumbnail for p_file at ~i_size px (the nearest TMS
 * bucket >= i_size is cached). Returns the GdkTexture via p_cb on the main
 * thread (transfer full in thumbnail_get_finish). The returned task is a
 * borrowed queue handle, valid on the calling main context until p_cb. */
GTask *thumbnail_get_async(Thumbnail *p_t, GFile *p_file, int i_size,
                           GCancellable *p_cancel, GAsyncReadyCallback p_cb,
                           gpointer p_data);

/* Move a pending request to the front of the decode queue. A request
 * that has already started simply runs to completion. */
void thumbnail_prioritize(Thumbnail *p_t, GTask *p_task);

GdkTexture *thumbnail_get_finish(GAsyncResult *p_res, GError **p_err);

/* Duration of the video behind a poster, zero for photos or unknown. */
gint64 thumbnail_get_duration_us(GdkTexture *p_tex);

/* Absolute path of the on-disk cache entry ggaze uses for p_file at ~i_size px
 * (<cache>/thumbnails/<bucket>/<md5-of-uri>.png). Stateless -- no Thumbnail
 * instance needed. Public so tests can assert on the persisted entry itself
 * (present, re-used, re-written when stale) rather than re-deriving the md5
 * naming and drifting from it. Returns a newly allocated string (g_free). */
char *thumbnail_cache_path(GFile *p_file, int i_size);

/* Check the pre-decode stamp before reusing a thumbnail for scanning. */
gboolean thumbnail_is_current(GdkTexture *p_tex, GFile *p_file);

G_END_DECLS

#endif /* GGAZE_THUMBNAIL_H */
