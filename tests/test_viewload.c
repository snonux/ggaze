/*:*
 * ggaze — view-load pipeline unit test (no display)
 *
 * Drives viewload.c with a fake host over a real temp folder: a cache miss
 * takes the async path and paints the current file; a load that finishes
 * after the user moved on is dropped (last-write-wins); a corrupt current
 * file clears the canvas and reports a status line instead of leaving the
 * previous picture on screen; a texture rewritten in place is decoded
 * afresh (cache staleness); dispose mid-load never calls the host again;
 * a JPEG's low-res partial reaches the host through show_partial, never
 * show_texture, and a PNG shows no partial at all; and every host call is
 * made on the main thread, from a main-loop dispatch -- a partial never
 * arrives while the main thread is not iterating (fe2), nor at all once
 * its load was superseded, even by a load of the same file (fe2 review).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "viewload.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>

#include "ggaze-config.h"
#include "loader/animation.h"
#include "navigator.h"
#include "temp_dir.h"

/* --- fake host ----------------------------------------------------------- */

typedef struct {
   GdkTexture *p_shown;    /* last texture handed to show_texture (ref'd) */
   guint       u_shows;    /* show_texture calls (incl. NULL) */
   guint       u_partials; /* show_partial calls (a progressive loader's
                            * low-res stand-in; never counted as a show) */
   guint    u_clears;      /* show_texture(NULL) calls */
   guint    u_headers;     /* update_header calls */
   char    *c_status;      /* last failure message */
   gboolean b_loading;     /* what set_loading said last */
   guint    u_load_starts; /* set_loading(TRUE) calls */
   guint    u_load_ends;   /* set_loading(FALSE) calls */
   GFile   *p_preview;     /* last synchronous thumbnail request */
   gboolean b_dead;        /* set after dispose: any call is a bug */
} FakeHost;

/* The test's main thread (set first thing in main()). The window's host
 * ops touch GTK widgets, so the pipeline may call the host from this
 * thread only; every fake op asserts it (fe2). */
static GThread *p_main_thread;

/* Every host op's entry check: on the main thread, not after dispose. */
static void
_fh_check(const FakeHost *p_h) {
   g_assert_true(g_thread_self() == p_main_thread);
   g_assert_false(p_h->b_dead);
}

static void
_fh_show_texture(gpointer p_host, GdkTexture *p_tex) {
   FakeHost *p_h = (FakeHost *)p_host;
   _fh_check(p_h);
   g_set_object(&p_h->p_shown, p_tex);
   p_h->u_shows++;
   if (p_tex == NULL) {
      p_h->u_clears++;
   }
}

/* A partial is counted apart from the shows and never remembered as
 * p_shown: the window's host op treats it the same way (it is not the
 * file's picture, and a host that learns the original from what it showed
 * must not learn a low-res stand-in), so a pipeline that handed a partial
 * to show_texture instead would count it as a show here and fail the
 * partial assertions below. */
static void
_fh_show_partial(gpointer p_host, GdkTexture *p_tex) {
   FakeHost *p_h = (FakeHost *)p_host;
   _fh_check(p_h);
   g_assert_nonnull(p_tex);
   p_h->u_partials++;
}

static void
_fh_update_header(gpointer p_host) {
   FakeHost *p_h = (FakeHost *)p_host;
   _fh_check(p_h);
   p_h->u_headers++;
}

static void
_fh_show_failure(gpointer p_host, const char *c_msg) {
   FakeHost *p_h = (FakeHost *)p_host;
   _fh_check(p_h);
   g_free(p_h->c_status);
   p_h->c_status = g_strdup(c_msg);
}

static void
_fh_set_loading(gpointer p_host, gboolean b_loading) {
   FakeHost *p_h = (FakeHost *)p_host;
   _fh_check(p_h);
   g_assert_true(b_loading != p_h->b_loading); /* only real changes */
   p_h->b_loading = b_loading;
   if (b_loading) {
      p_h->u_load_starts++;
   } else {
      p_h->u_load_ends++;
   }
}

static void
_fh_preview(gpointer p_host, GFile *p_file) {
   FakeHost *p_h = p_host;
   _fh_check(p_h);
   g_assert_true(p_h->b_loading);
   g_set_object(&p_h->p_preview, p_file);
}

static const ViewLoadHostOps FAKE_OPS = {
   .show_texture        = _fh_show_texture,
   .show_partial        = _fh_show_partial,
   .update_header       = _fh_update_header,
   .show_failure        = _fh_show_failure,
   .set_loading         = _fh_set_loading,
   .show_cached_preview = _fh_preview,
};

/* --- helpers ------------------------------------------------------------- */

static void
copy_fixture(const char *c_dir, const char *c_name, const char *c_as) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char   *c_src = g_build_filename(c_fx, c_name, NULL);
   char   *c_dst = g_build_filename(c_dir, c_as, NULL);
   GFile  *p_src = g_file_new_for_path(c_src);
   GFile  *p_dst = g_file_new_for_path(c_dst);
   GError *p_err = NULL;
   g_assert_true(g_file_copy(p_src, p_dst, G_FILE_COPY_OVERWRITE, NULL, NULL,
                             NULL, &p_err));
   g_assert_no_error(p_err);
   g_object_unref(p_src);
   g_object_unref(p_dst);
   g_free(c_src);
   g_free(c_dst);
}

static void
write_bytes(const char *c_dir, const char *c_name, const char *c_body) {
   char *c_path = g_build_filename(c_dir, c_name, NULL);
   g_assert_true(g_file_set_contents(c_path, c_body, -1, NULL));
   g_free(c_path);
}

/* a.jpg, b.png, c.jpg: three decodable files in name order. */
static char *
make_folder(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-viewload-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "plain.jpg", "a.jpg");
   copy_fixture(c_dir, "small.png", "b.png");
   copy_fixture(c_dir, "rot6.jpg", "c.jpg");
   return (c_dir);
}

static void
pump(guint u_ms) {
   for (guint u = 0; u < u_ms; u++) {
      g_main_context_iteration(NULL, FALSE);
      g_usleep(1000);
   }
}

/* Pump until p_file's full decode landed in the cache (or 3 s). A JPEG's
 * progressive partial is shown first, so "shown once" is not "loaded". */
static void
pump_until_cached(ViewLoad *p_vl, GFile *p_file) {
   for (guint u = 0; u < 3000 && viewload_get_cached(p_vl, p_file) == NULL;
        u++) {
      g_main_context_iteration(NULL, FALSE);
      g_usleep(1000);
   }
}

/* Pump until the host saw u_clears show_texture(NULL) calls (or 3 s). */
static void
pump_until_clears(FakeHost *p_h, guint u_clears) {
   for (guint u = 0; u < 3000 && p_h->u_clears < u_clears; u++) {
      g_main_context_iteration(NULL, FALSE);
      g_usleep(1000);
   }
}

static void
fake_host_clear(FakeHost *p_h) {
   g_clear_object(&p_h->p_preview);
   g_clear_object(&p_h->p_shown);
   g_clear_pointer(&p_h->c_status, g_free);
}

/* --- tests --------------------------------------------------------------- */

static void
test_miss_then_hit(void) {
   char      *c_dir = make_folder();
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   viewload_load_current(p_vl); /* miss: async */
   g_assert_cmpuint(st_h.u_headers, ==, 1);
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_nonnull(st_h.p_shown);
   g_assert_nonnull(viewload_get_cached(p_vl, navigator_get_current(p_nav)));
   /* The JPEG backend's low-res first pass went through show_partial, and
    * what the host was left showing is the full decode -- the very object
    * the cache holds -- not the stand-in. Without the direct JPEG backend
    * (the minimal lane) GdkPixbuf decodes it in one go and shows none. */
#if GGAZE_HAVE_JPEG
   g_assert_cmpuint(st_h.u_partials, >=, 1);
#else
   g_assert_cmpuint(st_h.u_partials, ==, 0);
#endif
   g_assert_true(st_h.p_shown ==
                 viewload_get_cached(p_vl, navigator_get_current(p_nav)));

   guint u_before = st_h.u_shows;
   viewload_load_current(p_vl); /* hit: synchronous */
   g_assert_cmpuint(st_h.u_shows, ==, u_before + 1);
   pump(100); /* let the prefetch round finish */

   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A PNG has no progressive pass: its load shows no partial, whatever the
 * lane, and what is shown is again the cached object. */
static void
test_png_shows_no_partial(void) {
   char      *c_dir = make_folder();
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 1);
   viewload_set_navigator(p_vl, p_nav);

   g_assert_true(navigator_next(p_nav)); /* b.png */
   viewload_load_current(p_vl);
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_cmpuint(st_h.u_partials, ==, 0);
   g_assert_nonnull(st_h.p_shown);
   g_assert_true(st_h.p_shown ==
                 viewload_get_cached(p_vl, navigator_get_current(p_nav)));
   pump(100); /* the neighbour prefetch: no partials from it either */
   g_assert_cmpuint(st_h.u_partials, ==, 0);
   /* With only one slot the neighbours must not evict the visible file. */
   g_assert_true(st_h.p_shown ==
                 viewload_get_cached(p_vl, navigator_get_current(p_nav)));

   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* fe2: the decode thread's partial reaches the host only when the main
 * thread dispatches it, never from the decode thread itself. The main
 * thread here sleeps WITHOUT iterating -- the default context is then
 * owned by nobody, which is exactly when g_main_context_invoke() (the old
 * hop) ran the callback on the calling decode thread. Nothing may reach
 * the host during the sleep (and the fake host's main-thread assertion
 * catches a call from elsewhere); once the loop runs, the partial and the
 * full decode land as usual. The sleep is far longer than a 6x3 JPEG
 * decode on an idle machine; a machine too loaded to finish it in time
 * makes the check vacuous, never a false failure. */
static void
test_partial_waits_for_main_loop(void) {
   char      *c_dir = make_folder();
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   viewload_load_current(p_vl); /* a.jpg: a miss, decoding on a worker */
   for (guint u = 0; u < 300; u++) {
      g_usleep(1000); /* no g_main_context_iteration() */
      g_assert_cmpuint(st_h.u_partials, ==, 0);
      g_assert_cmpuint(st_h.u_shows, ==, 0);
   }
   pump_until_cached(p_vl, navigator_get_current(p_nav));
#if GGAZE_HAVE_JPEG
   g_assert_cmpuint(st_h.u_partials, >=, 1);
#endif
   g_assert_nonnull(st_h.p_shown);
   pump(100); /* the neighbour prefetch */

   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Stop dispatching as soon as a.jpg lands. Its neighbour is in flight on
 * the default context. A fresh request for it should reuse the worker,
 * unless a writer just replaced its source. */
static void
check_promotion(gboolean b_rewrite) {
   char      *c_dir = make_folder();
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);
   viewload_load_current(p_vl);
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_true(navigator_next(p_nav));
   GFile *p_b = navigator_get_current(p_nav);
   g_assert_null(viewload_get_cached(p_vl, p_b));
   g_assert_cmpuint(viewload_get_decode_count(p_vl), ==, 2);
   if (b_rewrite) {
      copy_fixture(c_dir, "plain.jpg", "b.png");
   }
   viewload_load_current(p_vl);
   g_assert_true(st_h.b_loading);
   g_assert_cmpuint(viewload_get_decode_count(p_vl), ==, b_rewrite ? 3 : 2);
   if (b_rewrite) {
      g_assert_null(st_h.p_preview);
   } else {
      g_assert_true(g_file_equal(st_h.p_preview, p_b));
   }
   pump_until_cached(p_vl, p_b);
   g_assert_false(st_h.b_loading);
   g_assert_cmpuint(st_h.u_shows, ==, 2);
   g_assert_true(st_h.p_shown == viewload_get_cached(p_vl, p_b));
   if (b_rewrite) {
      g_assert_cmpint(gdk_texture_get_width(st_h.p_shown), ==, 6);
   }
   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   pump(100);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_promote_prefetch(void) {
   check_promotion(FALSE);
}

static void
test_reject_rewritten_prefetch(void) {
   check_promotion(TRUE);
}

/* A failed prefetch is normally silent. Once promoted it must report
 * the error and clear the previous picture, just like a visible miss. */
static void
test_promoted_failure(void) {
   char *c_dir = make_folder();
   write_bytes(c_dir, "b.png", "corrupt");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);
   viewload_load_current(p_vl);
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_true(navigator_next(p_nav));
   viewload_load_current(p_vl);
   pump_until_clears(&st_h, 1);
   g_assert_cmpuint(viewload_get_decode_count(p_vl), ==, 2);
   g_assert_false(st_h.b_loading);
   g_assert_null(st_h.p_shown);
   g_assert_true(g_str_has_prefix(st_h.c_status, "Cannot show b.png"));
   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* After stepping to b.png, both c and d should be ready for the next
 * two forward steps. A reversal should similarly prefetch behind. */
static void
test_prefetch_ahead(void) {
   char *c_dir = make_folder();
   copy_fixture(c_dir, "small.png", "d.png");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);
   viewload_load_current(p_vl);
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_true(navigator_next(p_nav));
   viewload_load_current(p_vl);
   GFile *p_d = navigator_get_file(p_nav, 3);
   pump_until_cached(p_vl, p_d);
   g_assert_nonnull(viewload_get_cached(p_vl, p_d));
   g_assert_cmpuint(st_h.u_shows, ==, 2);
   g_assert_true(st_h.p_shown ==
                 viewload_get_cached(p_vl, navigator_get_current(p_nav)));
   g_assert_true(navigator_last(p_nav));
   viewload_load_current(p_vl);
   viewload_clear_cache(p_vl);
   g_assert_true(navigator_prev(p_nav));
   viewload_load_current(p_vl);
   GFile *p_a = navigator_get_file(p_nav, 0);
   pump_until_cached(p_vl, p_a);
   g_assert_nonnull(viewload_get_cached(p_vl, p_a));
   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   pump(100);
   ggtest_cleanup_temp_dir(c_dir);
}

#if GGAZE_HAVE_JPEG /* partials exist only with the direct JPEG backend */

/* Start the visible load of the current file with p_ctx as the thread's
 * default main context, so that load's partials and finish are queued on
 * p_ctx and nowhere else: the test then decides exactly when they
 * dispatch, independently of everything on the default context. */
static void
load_current_on(ViewLoad *p_vl, GMainContext *p_ctx) {
   g_main_context_push_thread_default(p_ctx);
   viewload_load_current(p_vl);
   g_main_context_pop_thread_default(p_ctx);
}

/* Wait (5 s max), WITHOUT dispatching, until something is queued on p_ctx.
 * For a JPEG load the first thing queued is its partial: the backend emits
 * it before the full decode even starts. */
static void
wait_pending(GMainContext *p_ctx) {
   for (guint u = 0; u < 5000 && !g_main_context_pending(p_ctx); u++) {
      g_usleep(1000);
   }
   g_assert_true(g_main_context_pending(p_ctx));
}

/* Dispatch whatever p_ctx holds until it stayed empty for 500 ms (5 s
 * max). The superseded load is cancelled or long done by the time this
 * runs, so its finish is queued well within the quiet period; dispatching
 * it matters, as it frees the load's context (a leak under ASan if not). */
static void
drain(GMainContext *p_ctx) {
   guint u_quiet = 0;
   for (guint u = 0; u < 5000 && u_quiet < 500; u++) {
      gboolean b_any = FALSE;
      while (g_main_context_iteration(p_ctx, FALSE)) {
         b_any = TRUE;
      }
      u_quiet = b_any ? 0 : u_quiet + 1;
      g_usleep(1000);
   }
}

/* fe2 review: A's load queued a partial, then the user went
 * A -> B -> A and A came back from the cache, full size. The stale
 * partial still passes the file check (A is current again), so it may
 * reach the host only if the check also asks whether ITS LOAD was
 * superseded -- which the cache hit did. The fake host records partials
 * only, so any partial here is the stale one. */
static void
test_stale_partial_after_cache_hit(void) {
   char         *c_dir = make_folder();
   GFile        *p_dir = g_file_new_for_path(c_dir);
   Navigator    *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost      st_h  = {0};
   ViewLoad     *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   GMainContext *p_old = g_main_context_new();
   viewload_set_navigator(p_vl, p_nav);

   load_current_on(p_vl, p_old); /* a.jpg: the soon-stale load */
   wait_pending(p_old);          /* its partial is queued, undispatched */
   g_assert_true(navigator_next(p_nav)); /* b.png, a PNG: no partials */
   viewload_load_current(p_vl);
   GFile *p_a = navigator_get_file(p_nav, 0);
   pump_until_cached(p_vl, p_a); /* b shown, then a prefetched */
   g_assert_nonnull(viewload_get_cached(p_vl, p_a));
   g_assert_true(navigator_prev(p_nav)); /* back to a.jpg */
   viewload_load_current(p_vl);          /* a cache hit */
   GdkTexture *p_full = viewload_get_cached(p_vl, p_a);
   g_assert_true(st_h.p_shown == p_full);
   g_assert_cmpuint(st_h.u_partials, ==, 0);

   drain(p_old); /* the stale partial dispatches now */
   g_assert_cmpuint(st_h.u_partials, ==, 0);
   g_assert_true(st_h.p_shown == viewload_get_cached(p_vl, p_a));

   viewload_delete(p_vl);
   drain(p_old);
   g_main_context_unref(p_old);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* fe2 review: a reload of the SAME file supersedes the load
 * that already queued a partial. The new load's own partials and texture
 * go to the default context, which is not iterated until the old one's
 * queue is drained, so any partial seen here is the old load's. */
static void
test_stale_partial_after_same_file_reload(void) {
   char         *c_dir = make_folder();
   GFile        *p_dir = g_file_new_for_path(c_dir);
   Navigator    *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost      st_h  = {0};
   ViewLoad     *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   GMainContext *p_old = g_main_context_new();
   viewload_set_navigator(p_vl, p_nav);

   load_current_on(p_vl, p_old); /* a.jpg, the soon-stale load */
   wait_pending(p_old);
   viewload_load_current(p_vl); /* a.jpg again: still a miss, new load */
   guint u_shows = st_h.u_shows;
   drain(p_old); /* its partial AND its full result are both superseded */
   g_assert_cmpuint(st_h.u_partials, ==, 0);
   g_assert_cmpuint(st_h.u_shows, ==, u_shows);

   /* The new load itself still shows its partial and then the full
    * decode, which is what ends up on screen. */
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_cmpuint(st_h.u_partials, >=, 1);
   g_assert_true(st_h.p_shown ==
                 viewload_get_cached(p_vl, navigator_get_current(p_nav)));
   pump(100); /* the neighbour prefetch */

   viewload_delete(p_vl);
   drain(p_old);
   g_main_context_unref(p_old);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

#endif /* GGAZE_HAVE_JPEG */

/* The result of a superseded load must never reach the viewer. */
static void
test_last_write_wins(void) {
   char      *c_dir = make_folder();
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   viewload_load_current(p_vl); /* a.jpg starts loading */
   g_assert_cmpuint(viewload_get_decode_count(p_vl), ==, 1);
   g_assert_null(st_h.p_preview);
   navigator_next(p_nav);       /* user moved on before it finished */
   viewload_load_current(p_vl); /* b.png deferred; a.jpg cancelled */
   g_assert_cmpuint(viewload_get_decode_count(p_vl), ==, 1);
   g_assert_true(g_file_equal(st_h.p_preview, navigator_get_current(p_nav)));
   navigator_next(p_nav);
   viewload_load_current(p_vl); /* c.jpg deferred; b.png never submitted */
   g_assert_true(navigator_prev(p_nav));
   viewload_load_current(p_vl); /* only the final b.png should start */
   g_assert_cmpuint(viewload_get_decode_count(p_vl), ==, 1);
   g_assert_cmpuint(st_h.u_headers, ==, 4);
   g_assert_true(g_file_equal(st_h.p_preview, navigator_get_current(p_nav)));
   pump(500);
   /* Whatever is shown is b.png (the current), never a.jpg -- which may
    * still land in the cache, but only through b's neighbour prefetch.
    * And it was shown ONCE: looking only at what is left on screen let a
    * stale a.jpg that was shown first, and then replaced, pass (2p4). */
   g_assert_cmpuint(st_h.u_shows, ==, 1);
   g_assert_nonnull(st_h.p_shown);
   GFile *p_a = navigator_get_file(p_nav, 0);
   GFile *p_b = navigator_get_file(p_nav, 1);
   g_assert_nonnull(viewload_get_cached(p_vl, p_b));
   g_assert_true(st_h.p_shown == viewload_get_cached(p_vl, p_b));
   g_assert_true(st_h.p_shown != viewload_get_cached(p_vl, p_a));

   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A current file that fails to decode clears the canvas and reports it. */
/* no4: the host is told while a visible load is in flight, so it can say
 * "Loading..." instead of leaving the previous picture under the new
 * title with no sign that it is not the file named there. A cache miss
 * turns it on and its result (the picture, or a failure) turns it off; a
 * load superseded by the next one keeps it on until the LAST one lands; a
 * cache hit never turns it on. */
static void
test_host_is_told_while_a_load_is_in_flight(void) {
   char *c_dir = make_folder();
   write_bytes(c_dir, "zz-bad.jpg", "\xff\xd8\xff garbage");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   viewload_load_current(p_vl); /* a.jpg: a miss */
   g_assert_true(st_h.b_loading);
   navigator_next(p_nav);
   viewload_load_current(p_vl); /* b.png supersedes it: still loading */
   g_assert_true(st_h.b_loading);
   g_assert_cmpuint(st_h.u_load_starts, ==, 1);
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_false(st_h.b_loading);
   g_assert_cmpuint(st_h.u_load_ends, ==, 1);

   pump(300); /* the prefetch round: not a visible load, says nothing */
   viewload_load_current(p_vl); /* a hit */
   g_assert_false(st_h.b_loading);
   g_assert_cmpuint(st_h.u_load_starts, ==, 1);

   g_assert_true(navigator_last(p_nav)); /* zz-bad.jpg: a miss that fails */
   viewload_load_current(p_vl);
   g_assert_true(st_h.b_loading);
   pump_until_clears(&st_h, 1);
   g_assert_false(st_h.b_loading);
   g_assert_true(g_str_has_prefix(st_h.c_status, "Cannot show zz-bad.jpg"));

   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_failure_clears_and_reports(void) {
   char *c_dir = make_folder();
   write_bytes(c_dir, "bad.jpg", "\xff\xd8\xff garbage");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   viewload_load_current(p_vl); /* a.jpg */
   pump_until_cached(p_vl, navigator_get_current(p_nav));
   g_assert_nonnull(st_h.p_shown);
   char  *c_bad = g_build_filename(c_dir, "bad.jpg", NULL);
   GFile *p_bad = g_file_new_for_path(c_bad);
   g_assert_true(navigator_set_current_file(p_nav, p_bad));
   g_object_unref(p_bad);
   g_free(c_bad);
   viewload_load_current(p_vl);
   pump_until_clears(&st_h, 1);
   g_assert_cmpuint(st_h.u_clears, ==, 1);
   g_assert_null(st_h.p_shown);
   g_assert_nonnull(st_h.c_status);
   g_assert_true(g_str_has_prefix(st_h.c_status, "Cannot show bad.jpg"));

   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A file rewritten in place (different size) is not served from the cache. */
static void
test_rewritten_file_is_reloaded(void) {
   char      *c_dir = make_folder();
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   GFile *p_a = navigator_get_current(p_nav);
   viewload_load_current(p_vl);
   pump_until_cached(p_vl, p_a);
   GdkTexture *p_first = st_h.p_shown;
   g_assert_nonnull(p_first);
   g_object_ref(p_first);
   copy_fixture(c_dir, "rot6.jpg", "a.jpg");      /* rewrite in place */
   g_assert_null(viewload_get_cached(p_vl, p_a)); /* stale: evicted */
   viewload_load_current(p_vl);                   /* misses, reloads */
   pump_until_cached(p_vl, p_a);
   g_assert_nonnull(st_h.p_shown);
   g_assert_true(st_h.p_shown != p_first);
   g_object_unref(p_first);

   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Dispose while a load is in flight: the host is never called again. */
static void
test_dispose_mid_load(void) {
   char      *c_dir = make_folder();
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   viewload_load_current(p_vl);
   g_assert_true(navigator_next(p_nav));
   viewload_load_current(p_vl); /* both the worker and the timer are live */
   viewload_dispose(p_vl);
   st_h.b_dead = TRUE;
   pump(300); /* the cancelled load completes without touching the host */
   g_assert_cmpuint(viewload_get_decode_count(p_vl), ==, 1);
   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

/* An animated GIF goes through the pipeline as one texture -- its first
 * frame with the animation attached -- and nothing about the pipeline
 * changes for it (yb2): the miss shows the object the cache holds, the
 * animation is on that object, a neighbour prefetch caches it the same
 * way, and a hit hands back the same object, animation still attached.
 * The still next to it carries none. */
static void
test_animation_rides_with_the_texture(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-viewload-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "anim.gif", "a.gif");
   copy_fixture(c_dir, "small.png", "b.png");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, TRUE);
   FakeHost   st_h  = {0};
   ViewLoad  *p_vl  = viewload_new(&FAKE_OPS, &st_h, 4);
   viewload_set_navigator(p_vl, p_nav);

   viewload_load_current(p_vl); /* a.gif: miss */
   GFile *p_a = navigator_get_current(p_nav);
   pump_until_cached(p_vl, p_a);
   g_assert_nonnull(st_h.p_shown);
   g_assert_true(st_h.p_shown == viewload_get_cached(p_vl, p_a));
   g_assert_nonnull(animation_lookup(st_h.p_shown));
   g_assert_cmpint(gdk_texture_get_width(st_h.p_shown), ==, 8);
   GdkTexture *p_first = (GdkTexture *)g_object_ref(st_h.p_shown);

   /* b.png: a hit if a.gif's neighbour prefetch landed, else promoted. */
   g_assert_true(navigator_next(p_nav));
   viewload_load_current(p_vl);
   GFile *p_b = navigator_get_current(p_nav);
   for (guint u = 0; u < 3000 && st_h.p_shown != viewload_get_cached(p_vl, p_b);
        u++) {
      g_main_context_iteration(NULL, FALSE);
      g_usleep(1000);
   }
   g_assert_true(st_h.p_shown == viewload_get_cached(p_vl, p_b));
   g_assert_null(animation_lookup(st_h.p_shown)); /* a still */

   g_assert_true(navigator_prev(p_nav)); /* a.gif: hit, same object */
   viewload_load_current(p_vl);
   g_assert_true(st_h.p_shown == p_first);
   g_assert_nonnull(animation_lookup(st_h.p_shown));
   pump(100);

   g_object_unref(p_first);
   viewload_delete(p_vl);
   fake_host_clear(&st_h);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

int
main(int i_argc, char **c_argv) {
   p_main_thread = g_thread_self();
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/viewload/miss_then_hit", test_miss_then_hit);
   g_test_add_func("/viewload/promote_prefetch", test_promote_prefetch);
   g_test_add_func("/viewload/promoted_failure", test_promoted_failure);
   g_test_add_func("/viewload/reject_rewritten_prefetch",
                   test_reject_rewritten_prefetch);
   g_test_add_func("/viewload/prefetch_ahead", test_prefetch_ahead);
   g_test_add_func("/viewload/animation_rides_with_the_texture",
                   test_animation_rides_with_the_texture);
   g_test_add_func("/viewload/png_shows_no_partial", test_png_shows_no_partial);
   g_test_add_func("/viewload/partial_waits_for_main_loop",
                   test_partial_waits_for_main_loop);
#if GGAZE_HAVE_JPEG
   g_test_add_func("/viewload/stale_partial_after_cache_hit",
                   test_stale_partial_after_cache_hit);
   g_test_add_func("/viewload/stale_partial_after_same_file_reload",
                   test_stale_partial_after_same_file_reload);
#endif
   g_test_add_func("/viewload/last_write_wins", test_last_write_wins);
   g_test_add_func("/viewload/host_is_told_while_a_load_is_in_flight",
                   test_host_is_told_while_a_load_is_in_flight);
   g_test_add_func("/viewload/failure_clears_and_reports",
                   test_failure_clears_and_reports);
   g_test_add_func("/viewload/rewritten_file_is_reloaded",
                   test_rewritten_file_is_reloaded);
   g_test_add_func("/viewload/dispose_mid_load", test_dispose_mid_load);
   return (g_test_run());
}
