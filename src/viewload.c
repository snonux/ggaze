/*:*
 * ggaze — view-load pipeline (large view)
 *
 * See viewload.h. Extracted from window.c's _show_texture/_prefetch/
 * _load_current family so the last-write-wins logic is unit-testable.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "viewload.h"

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>

#include "loader/loader.h"
#include "pathutil.h"
#include "texturecache.h"

typedef struct LoadCtx LoadCtx;

struct ViewLoad {
   gatomicrefcount        u_refs;
   const ViewLoadHostOps *p_ops;
   gpointer               p_host;
   Navigator             *p_nav;    /* borrowed, may be NULL */
   TextureCache          *p_cache;  /* bounded LRU of decoded textures */
   GCancellable          *p_cancel; /* visible load; cancelled on each nav */
   GList   *p_prefetch; /* up to two LoadCtx, borrowed until completion */
   gint     i_previous; /* last requested index, or -1 */
   gint     i_direction;
   gint64   i_requested;
   GSource *p_delay;   /* owned while coalescing rapid misses */
   LoadCtx *p_waiting; /* owned until submitted or superseded */
   guint    u_submitted;
   gboolean b_disposed;
   gboolean b_loading; /* a visible load is in flight and the host
                        * was told so (_set_loading) */
};

/* One per loader_load_async call. Carries the source GFile identity so the
 * main-thread progress/finish callbacks can enforce last-write-wins: a
 * result whose file no longer equals navigator.current is dropped instead
 * of overwriting the viewer. It also carries the file's stamp as the cache
 * miss read it, BEFORE the decode started: the finished texture is cached
 * under that stamp, so a rewrite that lands mid-decode makes the next get
 * miss instead of stamping the old pixels as the new file (texturecache.h
 * texturecache_put_stamped). It carries the main context the load was
 * started from, which the decode thread queues its partials on, and the
 * cancellable the load was started with, which tells a queued partial
 * whether its load was superseded by the time it is dispatched (see
 * _load_progress_cb and _on_progress_main). The GTask always invokes the
 * finish callback (even on cancellation, and after the last progress
 * callback), which owns the ctx from submission until _load_ctx_free. */
struct LoadCtx {
   ViewLoad     *p_vl;     /* ref'd; outlives the load */
   GFile        *p_file;   /* ref'd; the file being loaded */
   TextureStamp  t_stamp;  /* p_file's state before the decode began */
   GMainContext *p_main;   /* ref'd; the starting thread's main context */
   GCancellable *p_cancel; /* ref'd; the load's own cancellable */
};

/* A partial texture hopping from the decode thread to the main thread on
 * an idle source. Owns a ref on everything it holds; _progress_idle_free
 * (the source's destroy notify) releases them whether or not the source
 * ever dispatched. */
typedef struct {
   ViewLoad     *p_vl;
   GFile        *p_file;
   GdkTexture   *p_tex;
   GCancellable *p_cancel; /* the visible load's; cancelled = superseded */
} ProgressIdle;

static void _prefetch(ViewLoad *p_vl);
static void _cancel_visible(ViewLoad *p_vl);
static void _cancel_prefetch(GList *p_pending);
static void _set_loading(ViewLoad *p_vl, gboolean b_loading);
static void _load_finish_cb(GObject *p_src, GAsyncResult *p_res,
                            gpointer p_data);

static ViewLoad *
_ref(ViewLoad *p_vl) {
   g_atomic_ref_count_inc(&p_vl->u_refs);
   return (p_vl);
}

static void
_unref(ViewLoad *p_vl) {
   if (g_atomic_ref_count_dec(&p_vl->u_refs)) {
      g_clear_object(&p_vl->p_cancel);
      g_clear_pointer(&p_vl->p_cache, texturecache_delete);
      g_free(p_vl);
   }
}

/* A LoadCtx for p_file, owning refs on p_vl, p_file and p_cancel (the
 * cancellable the load is started with); p_stamp is the miss stamp
 * texturecache_lookup() read (the one query this load costs). Built on the
 * main thread, so the context it captures is the same one the GTask
 * returns its result to. */
static LoadCtx *
_load_ctx_new(ViewLoad *p_vl, GFile *p_file, const TextureStamp *p_stamp,
              GCancellable *p_cancel) {
   LoadCtx *p_ctx  = g_new(LoadCtx, 1);
   p_ctx->p_vl     = _ref(p_vl);
   p_ctx->p_file   = (GFile *)g_object_ref(p_file);
   p_ctx->t_stamp  = *p_stamp;
   p_ctx->p_cancel = (GCancellable *)g_object_ref(p_cancel);
   /* Only a visible load reports partials, so only its ctx uses p_main; a
    * prefetch ctx refs it too, which is harmless and keeps one shape. */
   p_ctx->p_main = g_main_context_ref_thread_default();
   return (p_ctx);
}

/* Release everything a LoadCtx owns (each finish callback's last step). */
static void
_load_ctx_free(LoadCtx *p_ctx) {
   g_object_unref(p_ctx->p_file);
   g_object_unref(p_ctx->p_cancel);
   g_main_context_unref(p_ctx->p_main);
   _unref(p_ctx->p_vl);
   g_free(p_ctx);
}

/* TRUE iff p_file is still navigator.current (last-write-wins). */
static gboolean
_is_current(ViewLoad *p_vl, GFile *p_file) {
   if (p_vl->b_disposed || p_vl->p_nav == NULL) {
      return (FALSE);
   }
   GFile *p_cur = navigator_get_current(p_vl->p_nav);
   return (p_cur != NULL && g_file_equal(p_cur, p_file));
}

ViewLoad *
viewload_new(const ViewLoadHostOps *p_ops, gpointer p_host, guint u_cache_cap) {
   g_return_val_if_fail(p_ops != NULL, NULL);
   ViewLoad *p_vl = g_new0(ViewLoad, 1);
   g_atomic_ref_count_init(&p_vl->u_refs);
   p_vl->p_ops      = p_ops;
   p_vl->p_host     = p_host;
   p_vl->p_cache    = texturecache_new(u_cache_cap);
   p_vl->i_previous = -1;
   return (p_vl);
}

void
viewload_set_navigator(ViewLoad *p_vl, Navigator *p_nav) {
   g_return_if_fail(p_vl != NULL);
   if (p_vl->p_nav != p_nav) {
      _cancel_visible(p_vl);
      texturecache_set_current(p_vl->p_cache, NULL);
      _cancel_prefetch(g_steal_pointer(&p_vl->p_prefetch));
      p_vl->i_previous  = -1;
      p_vl->i_direction = 0;
      if (!p_vl->b_disposed) {
         _set_loading(p_vl, FALSE);
      }
   }
   p_vl->p_nav = p_nav;
}

guint
viewload_get_decode_count(ViewLoad *p_vl) {
   return (p_vl->u_submitted);
}

GdkTexture *
viewload_get_cached(ViewLoad *p_vl, GFile *p_file) {
   g_return_val_if_fail(p_vl != NULL, NULL);
   if (p_file == NULL || p_vl->p_cache == NULL) {
      return (NULL);
   }
   return (texturecache_get(p_vl->p_cache, p_file));
}

void
viewload_clear_cache(ViewLoad *p_vl) {
   g_return_if_fail(p_vl != NULL);
   if (p_vl->p_cache != NULL) {
      texturecache_clear(p_vl->p_cache);
   }
}

/* --- prefetch ------------------------------------------------------------ */

static void
_cancel_prefetch(GList *p_pending) {
   for (GList *p_it = p_pending; p_it != NULL; p_it = p_it->next) {
      LoadCtx *p_ctx = p_it->data;
      g_cancellable_cancel(p_ctx->p_cancel);
   }
   g_list_free(p_pending);
}

/* A pending decode belongs to the new request only if the file still
 * has its pre-decode stamp. Never promote old pixels after a rewrite. */
static LoadCtx *
_take_pending(GList **pp_pending, GFile *p_file) {
   for (GList *p_it = *pp_pending; p_it != NULL; p_it = p_it->next) {
      LoadCtx *p_ctx = p_it->data;
      if (g_file_equal(p_ctx->p_file, p_file)) {
         *pp_pending = g_list_delete_link(*pp_pending, p_it);
         if (texturecache_stamp_matches(p_file, &p_ctx->t_stamp)) {
            return (p_ctx);
         }
         g_cancellable_cancel(p_ctx->p_cancel);
         break;
      }
   }
   return (NULL);
}

/* A promoted neighbour is now the visible load, including its failure
 * reporting. Otherwise only populate the cache. */
static void
_prefetch_finish_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   LoadCtx  *p_ctx = (LoadCtx *)p_data;
   ViewLoad *p_vl  = p_ctx->p_vl;
   if (p_ctx->p_cancel == p_vl->p_cancel) {
      _load_finish_cb(p_src, p_res, p_data);
      return;
   }
   p_vl->p_prefetch  = g_list_remove(p_vl->p_prefetch, p_ctx);
   GError     *p_err = NULL;
   GdkTexture *p_tex = loader_load_finish(p_res, &p_err);
   if (p_tex != NULL) {
      if (!p_vl->b_disposed && !g_cancellable_is_cancelled(p_ctx->p_cancel)) {
         texturecache_put_stamped(p_ctx->p_vl->p_cache, p_ctx->p_file, p_tex,
                                  &p_ctx->t_stamp);
      }
      g_object_unref(p_tex);
   } else {
      g_clear_error(&p_err); /* a neighbour that fails to decode is not
                              * worth a message; the visible load reports */
   }
   _load_ctx_free(p_ctx);
}

static void
_queue_neighbour(ViewLoad *p_vl, GList **pp_old, gint i_index) {
   if (i_index < 0 || (guint)i_index >= navigator_get_count(p_vl->p_nav)) {
      return;
   }
   GFile *p_file = navigator_get_file(p_vl->p_nav, (guint)i_index);
   /* Do not queue costly sensor development ahead of the visible load. */
   if (p_file == NULL || navigator_is_removed(p_vl->p_nav, p_file) ||
       navigator_is_video_file(p_file) ||
       loader_raw_name(g_file_peek_path(p_file))) {
      return;
   }
   LoadCtx *p_ctx = _take_pending(pp_old, p_file);
   if (p_ctx == NULL) {
      TextureStamp t_stamp;
      if (texturecache_lookup(p_vl->p_cache, p_file, &t_stamp) != NULL) {
         return;
      }
      GCancellable *p_cancel = g_cancellable_new();
      p_ctx                  = _load_ctx_new(p_vl, p_file, &t_stamp, p_cancel);
      p_vl->u_submitted++;
      loader_load_async(p_file, p_cancel, NULL, NULL, _prefetch_finish_cb,
                        p_ctx);
      g_object_unref(p_cancel);
   }
   p_vl->p_prefetch = g_list_prepend(p_vl->p_prefetch, p_ctx);
}

/* Prefetch both neighbours on open. After a step, look two files ahead
 * in that direction, reusing any work still relevant from the last round.
 * The file just left is normally cached. Near the end keep both neighbours.
 *
 * An animated neighbour is prefetched with ALL its frames, deliberately
 * (task yb2, second review): the loader has no first-frame-only mode, and
 * one would put an entry in the cache that a hit could not play, so the
 * visible load would have to decode the file again on arrival -- no
 * saving, plus a second kind of cache entry to tell apart. What that
 * costs is bounded by the playback budget (loader/animation.h
 * GGAZE_ANIM_MAX_PIXELS: at most 128 MiB held per animation, about twice
 * that at the decode's peak), and a superseded round stops at the next
 * frame boundary, where the walk checks its cancellable. */
static void
_prefetch(ViewLoad *p_vl) {
   if (p_vl->p_nav == NULL) {
      return;
   }
   GList *p_old    = g_steal_pointer(&p_vl->p_prefetch);
   gint   i_idx    = navigator_get_current_index(p_vl->p_nav);
   gint   i_step   = p_vl->i_direction < 0 ? -1 : 1;
   gint   i_second = i_idx + 2 * i_step;
   if (p_vl->i_direction == 0 || i_second < 0 ||
       (guint)i_second >= navigator_get_count(p_vl->p_nav)) {
      i_second = i_idx - i_step;
   }
   _queue_neighbour(p_vl, &p_old, i_idx + i_step);
   _queue_neighbour(p_vl, &p_old, i_second);
   _cancel_prefetch(p_old);
}

/* --- visible load -------------------------------------------------------- */

/* The partial's idle source destroy notify: drop every ref it holds. Runs
 * after the dispatch, or on its own if the source is destroyed unrun. */
static void
_progress_idle_free(gpointer p_data) {
   ProgressIdle *p_pi = (ProgressIdle *)p_data;
   g_object_unref(p_pi->p_tex);
   g_object_unref(p_pi->p_file);
   g_object_unref(p_pi->p_cancel);
   _unref(p_pi->p_vl);
   g_free(p_pi);
}

/* Last-write-wins, per LOAD and not only per file: show the partial only
 * if its load was not superseded AND its file is still the current one;
 * the full result replaces it in _load_finish_cb. The file check alone let
 * a stale partial through whenever the superseding step left the same file
 * current: A->B->A answered from the cache (the full picture shown, then
 * the old load's queued partial replaced it with a low-res one that
 * stayed), or a reload of the same file (the old load's partial, emitted
 * just before it saw the cancel, landing after the new load's full
 * texture). Every superseding step cancels the load's cancellable, always
 * on this thread: a new load and a cache hit through
 * _cancel_visible, also used at dispose. So a cancelled one here means
 * a stale partial. A host that remembers what it showed must never take
 * a low-res stand-in for the file's picture. The source's destroy notify
 * frees p_data. */
static gboolean
_on_progress_main(gpointer p_data) {
   ProgressIdle *p_pi = (ProgressIdle *)p_data;
   if (!g_cancellable_is_cancelled(p_pi->p_cancel) &&
       _is_current(p_pi->p_vl, p_pi->p_file)) {
      p_pi->p_vl->p_ops->show_partial(p_pi->p_vl->p_host, p_pi->p_tex);
   }
   return (G_SOURCE_REMOVE);
}

/* Decode-thread progress callback: hop to the main thread, ALWAYS through
 * an idle source on the load's main context. Not g_main_context_invoke():
 * that runs the function right here, on the decode thread, whenever it can
 * acquire the context -- i.e. whenever no thread owns it at that instant.
 * g_application_run() owns the default context for its whole run, so the
 * app itself never hit that; but a caller that iterates the context by
 * hand (every integration test's drain loop) leaves it unowned between
 * iterations, and a partial then reached the viewer from the decode
 * thread: a GTK call off the main thread (AGENTS.md), and a picture change
 * the main thread never iterated for (task fe2: in
 * /window/info_no_plot_while_loading B's partial replaced A in the middle
 * of the synchronous `win.next`). Queued, a partial lands only when the
 * main thread dispatches it. */
static void
_load_progress_cb(GdkTexture *p_partial, gpointer p_data) {
   LoadCtx      *p_ctx = (LoadCtx *)p_data;
   ProgressIdle *p_pi  = g_new(ProgressIdle, 1);
   p_pi->p_vl          = _ref(p_ctx->p_vl);
   p_pi->p_file        = (GFile *)g_object_ref(p_ctx->p_file);
   p_pi->p_tex         = (GdkTexture *)g_object_ref(p_partial);
   p_pi->p_cancel      = (GCancellable *)g_object_ref(p_ctx->p_cancel);
   GSource *p_src      = g_idle_source_new();
   g_source_set_priority(p_src, G_PRIORITY_DEFAULT);
   g_source_set_callback(p_src, _on_progress_main, p_pi, _progress_idle_free);
   g_source_set_static_name(p_src, "[ggaze] viewload partial");
   g_source_attach(p_src, p_ctx->p_main);
   g_source_unref(p_src);
}

/* The visible load of a still-current file failed: clear the canvas and say
 * so. Leaving the previous picture under the new title violated the
 * "viewer only shows navigator.current" invariant -- and did so silently. */
static void
_report_failure(ViewLoad *p_vl, GFile *p_file, const GError *p_err) {
   char *c_name = pathutil_display_basename(p_file);

   char *c_msg = g_strdup_printf("Cannot show %s: %s", c_name,
                                 p_err != NULL ? p_err->message : "?");
   g_debug("ggaze: failed to load %s: %s", c_name,
           p_err != NULL ? p_err->message : "?");
   p_vl->p_ops->show_texture(p_vl->p_host, NULL);
   p_vl->p_ops->show_failure(p_vl->p_host, c_msg);
   g_free(c_msg);
   g_free(c_name);
}

/* Tell the host that a visible load is in flight, or over -- on a real
 * change only. Until it lands the screen still shows the previous file's
 * picture under the new title, and the host says so ("Loading..."). */
static void
_set_loading(ViewLoad *p_vl, gboolean b_loading) {
   if (p_vl->b_loading == b_loading) {
      return;
   }
   p_vl->b_loading = b_loading;
   if (p_vl->p_ops->set_loading != NULL) {
      p_vl->p_ops->set_loading(p_vl->p_host, b_loading);
   }
}

/* Visible-load callback: only if this is still the current file
 * (last-write-wins), cache it, show it and prefetch neighbours. The cache
 * put comes BEFORE the show on purpose: the host's show_texture consults
 * viewload_get_cached() to decide whether the texture on screen provably
 * belongs to navigator.current (window.c _info_texture_for, which feeds the
 * info card's histogram), so the entry has to exist by the time the host
 * sees the texture, or a decode landing under an open card could never be
 * plotted. */
static void
_load_finish_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   LoadCtx    *p_ctx = (LoadCtx *)p_data;
   ViewLoad   *p_vl  = p_ctx->p_vl;
   GError     *p_err = NULL;
   GdkTexture *p_tex = loader_load_finish(p_res, &p_err);
   /* The load the user is waiting for is over, whichever way: a superseded
    * one (its cancellable is not the live one any more) says nothing --
    * the load that replaced it is still on its way. */
   if (p_ctx->p_cancel == p_vl->p_cancel && !p_vl->b_disposed) {
      _set_loading(p_vl, FALSE);
   }
   /* GTask's default check-cancellable already turns a result that lost
    * the race with a cancel into CANCELLED; checking the load's own
    * cancellable too keeps a superseded same-file load's older pixels off
    * the screen and out of the cache even if that default ever changes. */
   if (p_tex != NULL && g_cancellable_is_cancelled(p_ctx->p_cancel)) {
      g_clear_object(&p_tex);
      p_err =
         g_error_new_literal(G_IO_ERROR, G_IO_ERROR_CANCELLED, "superseded");
   }
   if (p_tex == NULL) {
      if (p_ctx->p_cancel == p_vl->p_cancel &&
          !g_error_matches(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED) &&
          _is_current(p_vl, p_ctx->p_file)) {
         _report_failure(p_vl, p_ctx->p_file, p_err);
      }
      g_clear_error(&p_err);
   } else {
      if (_is_current(p_vl, p_ctx->p_file)) {
         texturecache_put_stamped(p_vl->p_cache, p_ctx->p_file, p_tex,
                                  &p_ctx->t_stamp);
         p_vl->p_ops->show_texture(p_vl->p_host, p_tex);
         _prefetch(p_vl);
      }
      g_object_unref(p_tex);
   }
   _load_ctx_free(p_ctx);
}

/* Cancel any deferred submission as well as a running decode. */
static void
_cancel_visible(ViewLoad *p_vl) {
   if (p_vl->p_delay != NULL) {
      g_source_destroy(p_vl->p_delay);
      g_clear_pointer(&p_vl->p_delay, g_source_unref);
      g_clear_pointer(&p_vl->p_waiting, _load_ctx_free);
   }
   if (p_vl->p_cancel != NULL) {
      g_cancellable_cancel(p_vl->p_cancel);
      g_clear_object(&p_vl->p_cancel);
   }
}

static gboolean
_submit_visible(gpointer p_data) {
   ViewLoad *p_vl  = p_data;
   LoadCtx  *p_ctx = g_steal_pointer(&p_vl->p_waiting);
   /* A timer can dispatch without its context being the thread default.
    * Keep the GTask result on the same context as its partials. */
   gboolean b_delayed = p_vl->p_delay != NULL;
   if (b_delayed) {
      g_main_context_push_thread_default(p_ctx->p_main);
   }
   g_clear_pointer(&p_vl->p_delay, g_source_unref);
   p_vl->u_submitted++;
   loader_load_async(p_ctx->p_file, p_ctx->p_cancel, _load_progress_cb, p_ctx,
                     _load_finish_cb, p_ctx);
   if (b_delayed) {
      g_main_context_pop_thread_default(p_ctx->p_main);
   }
   return (G_SOURCE_REMOVE);
}

/* A first frame or a deliberate step must start immediately. If another
 * step interrupts a cold load within 80 ms, wait just past a typical
 * key-repeat interval before spending a worker on the latest miss. */
static gboolean
_note_step(ViewLoad *p_vl) {
   gint     i_idx  = navigator_get_current_index(p_vl->p_nav);
   gint     i_prev = p_vl->i_previous;
   gint64   i_now  = g_get_monotonic_time();
   gboolean b_step = i_idx >= 0 && i_prev >= 0 && i_prev != i_idx;
   gboolean b_rapid =
      b_step && p_vl->b_loading && i_now - p_vl->i_requested < 80 * 1000;
   if (b_step) {
      p_vl->i_direction = i_idx > i_prev ? 1 : -1;
   } else if (i_idx < 0) {
      p_vl->i_direction = 0;
   }
   p_vl->i_previous  = i_idx;
   p_vl->i_requested = i_now;
   return (b_rapid);
}

static void
_start_miss(ViewLoad *p_vl, GFile *p_cur, LoadCtx *p_promoted,
            const TextureStamp *p_stamp, gboolean b_rapid) {
   if (p_promoted != NULL) {
      p_vl->p_cancel = g_object_ref(p_promoted->p_cancel);
   } else {
      _cancel_prefetch(g_steal_pointer(&p_vl->p_prefetch));
      p_vl->p_cancel  = g_cancellable_new();
      p_vl->p_waiting = _load_ctx_new(p_vl, p_cur, p_stamp, p_vl->p_cancel);
      if (b_rapid) {
         p_vl->p_delay = g_timeout_source_new(45);
         g_source_set_callback(p_vl->p_delay, _submit_visible, p_vl, NULL);
         g_source_attach(p_vl->p_delay, p_vl->p_waiting->p_main);
      } else {
         _submit_visible(p_vl);
      }
   }
   _set_loading(p_vl, TRUE);
   if ((p_promoted != NULL || b_rapid) &&
       p_vl->p_ops->show_cached_preview != NULL) {
      p_vl->p_ops->show_cached_preview(p_vl->p_host, p_cur);
   }
   p_vl->p_ops->update_header(p_vl->p_host);
}

void
viewload_load_current(ViewLoad *p_vl) {
   g_return_if_fail(p_vl != NULL);
   if (p_vl->b_disposed || p_vl->p_nav == NULL) {
      return;
   }
   GFile *p_cur = navigator_get_current(p_vl->p_nav);
   texturecache_set_current(p_vl->p_cache, p_cur);
   gboolean b_rapid = _note_step(p_vl);
   _cancel_visible(p_vl);
   if (p_cur == NULL) {
      _cancel_prefetch(g_steal_pointer(&p_vl->p_prefetch));
      _set_loading(p_vl, FALSE);
      p_vl->p_ops->show_texture(p_vl->p_host, NULL);
      p_vl->p_ops->update_header(p_vl->p_host);
      return;
   }
   /* Cache hit: show immediately, no async load. The lookup validates the
    * file's stamp (mtime to the nanosecond, size, inode), so a file
    * rewritten in place (external editor, script) -- even within the same
    * second to the same byte count, clock tick permitting -- misses and is
    * decoded afresh; a miss hands out the stamp it read, which the decode
    * below is cached under (read before the decode, never after). */
   LoadCtx     *p_promoted = _take_pending(&p_vl->p_prefetch, p_cur);
   TextureStamp t_stamp    = {0};
   GdkTexture  *p_cached   = NULL;
   if (p_promoted == NULL) {
      p_cached = texturecache_lookup(p_vl->p_cache, p_cur, &t_stamp);
   }
   if (p_cached != NULL) {
      /* An in-flight load is now stale: cancelling it also drops a partial
       * it already queued, which would otherwise pass _is_current (same
       * file) and replace this full picture (_on_progress_main). */
      _set_loading(p_vl, FALSE);
      p_vl->p_ops->show_texture(p_vl->p_host, p_cached);
      p_vl->p_ops->update_header(p_vl->p_host);
      _prefetch(p_vl);
      return;
   }
   _start_miss(p_vl, p_cur, p_promoted, &t_stamp, b_rapid);
}

/* --- lifecycle ----------------------------------------------------------- */

void
viewload_dispose(ViewLoad *p_vl) {
   if (p_vl == NULL) {
      return;
   }
   p_vl->b_disposed = TRUE;
   p_vl->p_nav      = NULL;
   _cancel_visible(p_vl);
   _cancel_prefetch(g_steal_pointer(&p_vl->p_prefetch));
}

void
viewload_delete(ViewLoad *p_vl) {
   if (p_vl == NULL) {
      return;
   }
   viewload_dispose(p_vl);
   _unref(p_vl);
}
