/*:*
 * ggaze — libjpeg-turbo progressive loader unit test (feature-gated)
 *
 * Tests the progressive JPEG path: loader_load_async with a progress callback
 * fires the callback (low-res partial) and returns the full texture. Only
 * compiled when libjpeg-turbo is found (HAVE_JPEG).
 *
 * mu0 review coverage: an initial fix bounded jpeg.c's own libjpeg-driven
 * _decode_at_scale() allocations (test_jpeg_oversized below), but a fresh-
 * context review found that guard unreachable via any real dispatch path --
 * the actual full decode users see when browsing (window.c's
 * _load_current(), which always supplies a progress callback) resolves via
 * _jpeg_load_progressive()'s phase 2, a direct gdk_pixbuf_new_from_file()
 * call that never went through _decode_at_scale() at all. Empirically,
 * GdkPixbuf's JPEG loader (glycin, gdk-pixbuf 2.44) does not crash on a
 * maximum-dimension declared header, but it does stall ~28s (pre-allocating
 * a huge sparse memfd off the declared size before its own internal cap
 * rejects it) -- a real, reachable unbounded-latency DoS. jpeg.c now peeks
 * the declared dimensions (detect.h's frame-header walk, no decoder invoked)
 * before either phase runs; test_progressive_oversized below exercises that
 * fix through loader_load_async(), the actual public API window.c calls.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "loader/loader.h"
#include "loader/backends/jpeg.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <string.h>
#include <unistd.h>

#include "jpeg_layouts.h"
#include "wait_until.h"

/* tests/fixtures/plain.jpg's SOF dimensions. */
#define PLAIN_JPG_W 6
#define PLAIN_JPG_H 3

static volatile int g_progress_fired = 0;
static GMainLoop   *g_loop           = NULL;
static GdkTexture  *g_result         = NULL;
static GError      *g_last_err       = NULL;

static void
progress_cb(GdkTexture *p_partial, gpointer p_data) {
   (void)p_partial;
   (void)p_data;
   g_atomic_int_set(&g_progress_fired, 1);
}

static void
finish_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   (void)p_data;
   GError *p_err = NULL;
   g_result      = loader_load_finish(p_res, &p_err);
   g_assert_no_error(p_err);
   g_main_loop_quit(g_loop);
}

/* Like finish_cb, but for tests that expect the load to fail: stores the
 * GError in g_last_err (caller frees) instead of asserting success. */
static void
finish_err_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   (void)p_data;
   g_result = loader_load_finish(p_res, &g_last_err);
   g_main_loop_quit(g_loop);
}

static void
test_progressive_jpeg(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char  *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);

   g_progress_fired = 0;
   g_result         = NULL;
   g_loop           = g_main_loop_new(NULL, FALSE);
   loader_load_async(p_file, NULL, progress_cb, NULL, finish_cb, NULL);
   g_main_loop_run(g_loop);
   g_main_loop_unref(g_loop);
   g_loop = NULL;

   g_assert_nonnull(g_result);
   g_assert_cmpint(gdk_texture_get_width(g_result), ==, 6);
   g_assert_cmpint(gdk_texture_get_height(g_result), ==, 3);
   g_assert_cmpint(g_atomic_int_get(&g_progress_fired), ==, 1);
   g_object_unref(g_result);
   g_object_unref(p_file);
}

static gchar *_write_tmp(const guint8 *p_data, gsize u_len); /* below */

/* --- the low-res partial is upright too (task vn4) ------------------------
 *
 * rot6-corner.jpg is 64x32 as stored, black with its top-left quadrant
 * white, EXIF Orientation 6. Where that one white quadrant ends up, with
 * the size, tells all eight orientations apart, so each case patches the
 * fixture's Orientation value, loads the copy progressively and requires
 * the 1/8-scale partial to be the final texture in small: an eighth of its
 * size and the marker in the same quadrant. The final texture is
 * GdkPixbuf's reading of the tag, the partial ggaze's own (libexif), so the
 * test also fails should the two ever disagree about a file. Pre-fix the
 * partial was the stored 8x4 whatever the tag said. */

static GdkTexture *g_partial = NULL; /* the partial partial_cb saw (owned) */

/* Runs on the loader's worker; the test reads g_partial only after the
 * load's finish callback, which the worker's return precedes. */
static void
partial_cb(GdkTexture *p_partial, gpointer p_data) {
   (void)p_data;
   g_set_object(&g_partial, p_partial);
}

/* The quadrant of p_tex that is white, sampled at each quadrant's centre:
 * 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right; -1 unless
 * exactly one is. */
static gint
_white_quadrant(GdkTexture *p_tex) {
   gint    i_w  = gdk_texture_get_width(p_tex);
   gint    i_h  = gdk_texture_get_height(p_tex);
   guchar *p_px = g_malloc0((gsize)i_w * (gsize)i_h * 4u);
   gdk_texture_download(p_tex, p_px, (gsize)i_w * 4u);
   gint i_found = -1;
   gint i_count = 0;
   for (gint i = 0; i < 4; i++) {
      gint i_x = i_w / 4 + (i % 2) * (i_w / 2);
      gint i_y = i_h / 4 + (i / 2) * (i_h / 2);
      if (p_px[((gsize)i_y * (gsize)i_w + (gsize)i_x) * 4u] > 128) {
         i_found = i;
         i_count++;
      }
   }
   g_free(p_px);
   return (i_count == 1 ? i_found : -1);
}

/* A temp copy of rot6-corner.jpg whose EXIF Orientation is u_orientation
 * (caller unlinks and frees the path). The fixture's EXIF is big-endian
 * with the value inline in the IFD entry: tag 0x0112, type SHORT, count 1,
 * value 6 -- found by that byte pattern, so a regenerated fixture that
 * lays its EXIF out differently fails here instead of testing nothing. */
static gchar *
_write_corner_copy(guint8 u_orientation) {
   static const guint8 a_entry[] = {0x01, 0x12, 0x00, 0x03, 0x00,
                                    0x00, 0x00, 0x01, 0x00, 0x06};

   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar  *c_path = g_build_filename(c_dir, "rot6-corner.jpg", NULL);
   guint8 *p_buf  = NULL;
   gsize   u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   g_free(c_path);
   gsize u_at = 0;
   for (gsize u = 0; u + sizeof(a_entry) <= u_len && u_at == 0; u++) {
      if (memcmp(p_buf + u, a_entry, sizeof(a_entry)) == 0) {
         u_at = u;
      }
   }
   g_assert_cmpuint(u_at, !=, 0);
   p_buf[u_at + sizeof(a_entry) - 1] = u_orientation;

   gchar *c_tmp = _write_tmp(p_buf, u_len);
   g_free(p_buf);
   return (c_tmp);
}

/* Load c_path progressively; g_result is the final texture and g_partial
 * the low-res partial (NULL when none was emitted). Caller unrefs both. */
static void
_load_with_partial(const gchar *c_path) {
   GFile *p_file = g_file_new_for_path(c_path);
   g_clear_object(&g_partial);
   g_result = NULL;
   g_loop   = g_main_loop_new(NULL, FALSE);
   loader_load_async(p_file, NULL, partial_cb, NULL, finish_cb, NULL);
   g_main_loop_run(g_loop);
   g_main_loop_unref(g_loop);
   g_loop = NULL;
   g_object_unref(p_file);
   g_assert_nonnull(g_result);
}

static void
test_progressive_rotated(gconstpointer p_data) {
   guint8 u_orientation = (guint8)GPOINTER_TO_UINT(p_data);
   gchar *c_tmp         = _write_corner_copy(u_orientation);
   _load_with_partial(c_tmp);
   unlink(c_tmp);
   g_free(c_tmp);

   /* The final texture: upright by GdkPixbuf. Orientations 5-8 transpose. */
   gint i_w = gdk_texture_get_width(g_result);
   gint i_h = gdk_texture_get_height(g_result);
   g_assert_cmpint(i_w, ==, u_orientation >= 5 ? 32 : 64);
   g_assert_cmpint(i_h, ==, u_orientation >= 5 ? 64 : 32);
   /* Where the stored top-left quadrant is shown under orientation 1..8:
    * as is, mirrored, turned 180, flipped, transposed, turned 90 clockwise
    * (the fixture as committed), transversed, turned 90 anti-clockwise. */
   static const gint a_quadrant[] = {-1, 0, 1, 3, 2, 0, 1, 3, 2};
   gint              i_quadrant   = _white_quadrant(g_result);
   g_assert_cmpint(i_quadrant, ==, a_quadrant[u_orientation]);

   /* The partial: the same picture at 1/8, not the stored 8x4. */
   g_assert_nonnull(g_partial);
   g_assert_cmpint(gdk_texture_get_width(g_partial), ==, i_w / 8);
   g_assert_cmpint(gdk_texture_get_height(g_partial), ==, i_h / 8);
   g_assert_cmpint(_white_quadrant(g_partial), ==, i_quadrant);
   g_clear_object(&g_partial);
   g_object_unref(g_result);
}

/* The 8x4 rot6.jpg: its partial is a single pixel, so only the final
 * texture says anything -- upright 4x8 via GdkPixbuf. */
static void
test_progressive_rotated_tiny(void) {
   const char *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   char *c_path = g_build_filename(c_dir, "rot6.jpg", NULL);
   _load_with_partial(c_path);
   g_free(c_path);
   g_assert_cmpint(gdk_texture_get_width(g_result), ==, 4);
   g_assert_cmpint(gdk_texture_get_height(g_result), ==, 8);
   g_clear_object(&g_partial);
   g_object_unref(g_result);
}

/* Locate the baseline SOF0 marker (0xFF 0xC0) in a JPEG byte buffer and
 * overwrite its declared height/width with 65500 (0xFFDC), the largest value
 * libjpeg's own JPEG_MAX_DIMENSION check still accepts at header-read time.
 * The quantization tables, component data, and scan (entropy-coded) data are
 * left untouched, so the result is a structurally valid JPEG that merely
 * lies about its size — exactly what a malicious "maximum-dimension header"
 * looks like: two rewritten bytes, no huge pixel payload required. Aborts
 * the test via g_assert if no SOF0 marker is found (so a future fixture
 * regenerated as progressive/SOF2 fails loudly instead of silently
 * no-op'ing this test). */
static void
_patch_sof_dims_huge(guint8 *p_buf, gsize u_len) {
   for (gsize u = 0; u + 8 < u_len; u++) {
      if (p_buf[u] == 0xff && p_buf[u + 1] == 0xc0) {
         /* marker(2) length(2) precision(1) height(2) width(2) ... */
         p_buf[u + 5] = 0xff;
         p_buf[u + 6] = 0xdc;
         p_buf[u + 7] = 0xff;
         p_buf[u + 8] = 0xdc;
         return;
      }
   }
   g_assert_not_reached();
}

/* Write p_len bytes to a unique temp file and return its path (caller frees
 * with g_free and removes with unlink). Mirrors the helper used by
 * test_loader_jxl.c for its crafted-header test. */
static gchar *
_write_tmp(const guint8 *p_data, gsize u_len) {
   gchar  *c_tmp = NULL;
   GError *p_sub = NULL;
   gint    i_fd  = g_file_open_tmp("ggaze-jpeg-XXXXXX", &c_tmp, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint((glong)write(i_fd, p_data, u_len), ==, (glong)u_len);
   close(i_fd);
   return (c_tmp);
}

/* jpeg_backend is registered with the loader dispatcher only via the special-
 * cased progressive path in loader.c (_load_task_thread's HAVE_JPEG branch);
 * the synchronous BACKENDS[] list omits it, so plain loader_load() routes
 * JPEGs to the GdkPixbuf fallback instead, and loader_load_async()'s overall
 * result is decided by _jpeg_load_progressive()'s phase-2 GdkPixbuf call, not
 * by the phase-1 _decode_at_scale() call this test targets. Call the backend
 * directly (as loader.c itself does) to exercise _decode_at_scale()'s "full"
 * (scale_denom=1) path deterministically, matching the extern-declare pattern
 * loader.c already uses for the same struct. */
extern const GgazeLoaderBackend jpeg_backend;

static void
test_jpeg_oversized(void) {
   /* Start from the real plain.jpg fixture (valid quant/huffman tables and
    * scan data) and only lie about the declared SOF0 dimensions, so libjpeg
    * itself accepts the header at jpeg_read_header()/jpeg_start_decompress()
    * time — the new GGAZE_JPEG_MAX_SIDE/GGAZE_JPEG_MAX_PIXELS bound in
    * jpeg.c is what must reject it, not libjpeg's own 65500-per-side cap.
    * Pre-fix, this same input drove _decode_at_scale() straight into
    * g_malloc((gsize)65500 * (gsize)196500) (~12.9 GB) with no bound check;
    * on any machine without that much free (or overcommittable) memory,
    * GLib's g_malloc() aborts the process. */
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar  *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   guint8 *p_buf  = NULL;
   gsize   u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   g_free(c_path);

   _patch_sof_dims_huge(p_buf, u_len);
   gchar *c_tmp = _write_tmp(p_buf, u_len);
   g_free(p_buf);

   GFile      *p_file = g_file_new_for_path(c_tmp);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = jpeg_backend.load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   g_assert_cmpuint(p_err->domain, ==, (guint)G_IO_ERROR);
   g_error_free(p_err);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* Real-dispatch coverage (mu0 review): the same crafted 65500x65500 header,
 * but driven through loader_load_async() -- the public API window.c's
 * _load_current() calls with a progress callback, which resolves via
 * jpeg_backend.load_progressive()'s phase 2 (gdk_pixbuf_new_from_file()),
 * not the jpeg_backend.load() call test_jpeg_oversized exercises directly.
 * Asserts both a clean G_IO_ERROR and a tight wall-clock budget: pre-fix,
 * this call observed a ~28s stall (GdkPixbuf/glycin pre-allocating off the
 * declared size before its own internal cap rejected it) rather than a
 * crash, so only a timing assertion actually catches a regression here. */
static void
test_progressive_oversized(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar  *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   guint8 *p_buf  = NULL;
   gsize   u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   g_free(c_path);

   _patch_sof_dims_huge(p_buf, u_len);
   gchar *c_tmp = _write_tmp(p_buf, u_len);
   g_free(p_buf);

   GFile *p_file    = g_file_new_for_path(c_tmp);
   g_progress_fired = 0;
   g_result         = NULL;
   g_last_err       = NULL;
   g_loop           = g_main_loop_new(NULL, FALSE);
   gint64 i_start   = g_get_monotonic_time();
   loader_load_async(p_file, NULL, progress_cb, NULL, finish_err_cb, NULL);
   g_main_loop_run(g_loop);
   g_main_loop_unref(g_loop);
   g_loop         = NULL;
   gdouble d_secs = (g_get_monotonic_time() - i_start) / 1e6;

   g_assert_null(g_result);
   g_assert_nonnull(g_last_err);
   g_assert_cmpuint(g_last_err->domain, ==, (guint)G_IO_ERROR);
   g_error_free(g_last_err);
   g_last_err = NULL;
   /* No valid SOF-bounded dimensions means _decode_at_scale() never gets far
    * enough to report a low-res partial either, so progress_cb should not
    * have fired -- both phases are rejected by the same up-front peek. */
   g_assert_cmpint(g_atomic_int_get(&g_progress_fired), ==, 0);
   /* 5s leaves generous headroom above the microsecond-scale header peek
    * while catching a regression back to the ~28s stall long before any CI
    * per-test timeout would. */
   g_assert_cmpfloat(d_secs, <, 5.0);

   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* Write a copy of plain.jpg truncated right after its SOS marker -- header,
 * SOF, quant and Huffman tables intact, entropy-coded scan incomplete -- to
 * a temp file and return its path (caller unlinks and frees). */
static gchar *
_write_truncated_scan_copy(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar  *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   guint8 *p_buf  = NULL;
   gsize   u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   g_free(c_path);

   /* Find the SOS marker (0xFF 0xDA) and cut a few bytes past it. */
   gsize u_sos = 0;
   for (gsize i = 2; i + 1 < u_len; i++) {
      if (p_buf[i] == 0xFF && p_buf[i + 1] == 0xDA) {
         u_sos = i;
         break;
      }
   }
   g_assert_cmpuint(u_sos, !=, 0);
   gchar *c_tmp = _write_tmp(p_buf, MIN(u_sos + 12, u_len));
   g_free(p_buf);
   return (c_tmp);
}

/* Assert p_tex holds exactly p_ref's pixels: same size, and every row equal
 * once downloaded in p_ref's own layout (8-bit RGB, or straight RGBA when it
 * has alpha) -- so a texture of the right size but the wrong content fails. */
static void
_assert_same_pixels(GdkTexture *p_tex, GdkPixbuf *p_ref) {
   gint i_w = gdk_pixbuf_get_width(p_ref);
   gint i_h = gdk_pixbuf_get_height(p_ref);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, i_w);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, i_h);
   g_assert_cmpint(gdk_pixbuf_get_bits_per_sample(p_ref), ==, 8);
   gboolean              b_alpha  = gdk_pixbuf_get_has_alpha(p_ref);
   gsize                 u_row    = (gsize)i_w * (b_alpha ? 4 : 3);
   guint8               *p_pixels = g_malloc(u_row * (gsize)i_h);
   GdkTextureDownloader *p_dl     = gdk_texture_downloader_new(p_tex);
   gdk_texture_downloader_set_format(p_dl, b_alpha ? GDK_MEMORY_R8G8B8A8
                                                   : GDK_MEMORY_R8G8B8);
   gdk_texture_downloader_download_into(p_dl, p_pixels, u_row);
   gdk_texture_downloader_free(p_dl);
   const guint8 *p_ref_px = gdk_pixbuf_read_pixels(p_ref);
   gint          i_stride = gdk_pixbuf_get_rowstride(p_ref);
   for (gint y = 0; y < i_h; y++) {
      g_assert_cmpmem(p_pixels + (gsize)y * u_row, u_row,
                      p_ref_px + (gsize)y * (gsize)i_stride, u_row);
   }
   g_free(p_pixels);
}

/* A plain.jpg whose entropy-coded scan is cut short (see
 * _write_truncated_scan_copy). jpeg_backend.load decodes through GdkPixbuf
 * (orientation-aware), so its verdict on such a file IS GdkPixbuf's, and
 * that verdict depends on the gdk-pixbuf in use (gg2):
 *
 *   - gdk-pixbuf 2.44 (glycin loaders; Fedora 44) rejects the truncated
 *     scan: the backend must fail closed, with an error set.
 *   - gdk-pixbuf 2.42 (built-in libjpeg loader; CI's fedora:40) decodes it,
 *     libjpeg filling the missing scan with grey after a "premature end of
 *     data" warning: the backend must hand back that very image -- the SOF
 *     size AND GdkPixbuf's pixels.
 *
 * So the test asks GdkPixbuf about the very same bytes first and asserts
 * the backend agrees -- exact on both, and never "anything goes": a crash,
 * a NULL without an error, an error where GdkPixbuf decoded, or a texture
 * of another size or other content all fail. (plain.jpg has no EXIF
 * orientation, so the reference needs no rotation.) The libjpeg
 * _decode_at_scale() longjmp-path p_rgb free (1z0) lives in the progressive
 * low-res phase and is verified by inspection. */
static void
test_jpeg_truncated_scan(void) {
   gchar      *c_tmp  = _write_truncated_scan_copy();
   GdkPixbuf  *p_ref  = gdk_pixbuf_new_from_file(c_tmp, NULL);
   GFile      *p_file = g_file_new_for_path(c_tmp);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = jpeg_backend.load(p_file, NULL, &p_err);
   if (p_ref == NULL) {
      g_test_message("this gdk-pixbuf rejects a truncated scan: fail closed");
      g_assert_null(p_tex);
      g_assert_nonnull(p_err);
      g_clear_error(&p_err);
   } else {
      g_test_message("this gdk-pixbuf decodes a truncated scan: same image");
      g_assert_no_error(p_err);
      g_assert_nonnull(p_tex);
      g_assert_cmpint(gdk_pixbuf_get_width(p_ref), ==, PLAIN_JPG_W);
      g_assert_cmpint(gdk_pixbuf_get_height(p_ref), ==, PLAIN_JPG_H);
      _assert_same_pixels(p_tex, p_ref);
      g_object_unref(p_tex);
      g_object_unref(p_ref);
   }
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* --- crafted marker layouts (task rn4) ------------------------------------
 *
 * The size guard reads a JPEG's frame header before any decoder does; these
 * are the files whose header it used to read differently from the decoders
 * (tests/helpers/jpeg_layouts.h, tests/test_detect.c for the walk itself).
 * Here they go through the two public loads the window makes. */

/* How long a refusal may take. The guard is a header walk over a few
 * hundred bytes; what it replaces took 3 s of CPU for the 8188x8188 partial
 * of failure path B and 60 s for path A. Scaled like every wait budget in
 * the suites (sanitizer lanes, GGAZE_TEST_TIMEOUT_SCALE). */
#define GGAZE_REFUSAL_BUDGET_US (1 * G_USEC_PER_SEC)

/* A decode that got past the guard cannot be cancelled and may not come
 * back for a minute (or at all), so no load of a crafted file is made on
 * the test's own thread: it runs on a worker, the test waits for its
 * verdict for the budget and then FAILS -- g_error(), which also takes the
 * stuck worker down -- instead of hanging the suite until meson kills
 * it. */
typedef struct {
   GFile      *p_file;
   GdkTexture *p_tex;
   GError     *p_err;
   gint        i_done; /* atomic */
} BoundedLoad;

static gboolean
_flag_is_set(gpointer p_data) {
   return (g_atomic_int_get((gint *)p_data) != 0);
}

static gpointer
_bounded_load_thread(gpointer p_data) {
   BoundedLoad *p_load = (BoundedLoad *)p_data;
   p_load->p_tex       = loader_load(p_load->p_file, NULL, &p_load->p_err);
   g_atomic_int_set(&p_load->i_done, 1);
   return (NULL);
}

static void
_bounded_finish_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   BoundedLoad *p_load = (BoundedLoad *)p_data;
   (void)p_src;
   p_load->p_tex = loader_load_finish(p_res, &p_load->p_err);
   g_atomic_int_set(&p_load->i_done, 1);
}

/* The verdict in p_load must be a refusal: nothing loaded, a G_IO_ERROR. */
static void
_assert_refusal(BoundedLoad *p_load) {
   g_assert_null(p_load->p_tex);
   g_assert_nonnull(p_load->p_err);
   g_assert_cmpuint(p_load->p_err->domain, ==, (guint)G_IO_ERROR);
   g_clear_error(&p_load->p_err);
}

/* loader_load() of p_jpg (the prefetch and the enhancer's load) and the
 * visible load with a progress callback must both fail with a G_IO_ERROR
 * within the budget, and the visible one must not hand out a partial: a
 * partial means libjpeg already decoded the picture at 1/8 scale (consumes
 * p_jpg). */
static void
_assert_refused_before_decode(GByteArray *p_jpg) {
   gchar *c_tmp = _write_tmp(p_jpg->data, p_jpg->len);
   g_byte_array_unref(p_jpg);
   GFile *p_file = g_file_new_for_path(c_tmp);

   BoundedLoad s_sync   = {.p_file = p_file};
   GThread    *p_thread = g_thread_new("load", _bounded_load_thread, &s_sync);
   if (!ggtest_wait_until(_flag_is_set, &s_sync.i_done,
                          GGAZE_REFUSAL_BUDGET_US)) {
      g_error("loader_load(): no verdict within the budget -- a decoder has "
              "the crafted file");
   }
   g_thread_join(p_thread);
   _assert_refusal(&s_sync);

   BoundedLoad s_async = {.p_file = p_file};
   g_progress_fired    = 0;
   loader_load_async(p_file, NULL, progress_cb, NULL, _bounded_finish_cb,
                     &s_async);
   if (!ggtest_wait_until(_flag_is_set, &s_async.i_done,
                          GGAZE_REFUSAL_BUDGET_US)) {
      g_error("loader_load_async(): no verdict within the budget -- a decoder "
              "has the crafted file");
   }
   _assert_refusal(&s_async);
   g_assert_cmpint(g_atomic_int_get(&g_progress_fired), ==, 0);

   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* Failure path A: FF 00 ahead of the real 65500x65500 frame header, a 6x3
 * decoy behind it. The guard used to read the decoy and let the load run:
 * 60 s in an uncancellable worker. */
static void
test_ff00_hop_refused(void) {
   _assert_refused_before_decode(ggtest_jpeg_layout_ff00_hop());
}

/* Failure path B: a COM of length 0 ahead of the huge frame header. The
 * guard used to call that "no frame header, go ahead"; libjpeg reads past
 * it, and the progress callback got an 8188x8188 partial of garbage (3 s of
 * CPU, 488 MB). An APPn of length 1 is the same file to libjpeg. */
static void
test_short_segment_length_refused(void) {
   _assert_refused_before_decode(ggtest_jpeg_layout_short_len(0xFE, 0));
   _assert_refused_before_decode(ggtest_jpeg_layout_short_len(0xE3, 1));
}

/* A restart marker, TEM or a second SOI ahead of the frame header: libjpeg
 * and glycin read different frame headers behind it (jpeg_layouts.h), so
 * with the huge one where glycin looks, the guard's 6x3 let the full decode
 * stall. */
static void
test_ambiguous_marker_refused(void) {
   _assert_refused_before_decode(ggtest_jpeg_layout_marker_hop(0xD0));
   _assert_refused_before_decode(ggtest_jpeg_layout_marker_hop(0x01));
   _assert_refused_before_decode(ggtest_jpeg_layout_marker_hop(0xD8));
}

/* Review of rn4, layout 1: a frame header of a kind glycin's zune-jpeg
 * skips as a segment (lossless C3, arithmetic C9) ahead of the huge
 * baseline one. The guard took the 16x16 decoy for the frame header and
 * the full decode stalled 25 s. */
static void
test_sof_decoy_refused(void) {
   _assert_refused_before_decode(ggtest_jpeg_layout_sof_decoy(0xC3, 16, 16));
   _assert_refused_before_decode(ggtest_jpeg_layout_sof_decoy(0xC3, 16, 0));
   _assert_refused_before_decode(ggtest_jpeg_layout_sof_decoy(0xC9, 16, 16));
}

/* Review of rn4, layout 2: an APP0 of length 6, which zune-jpeg reads one
 * byte past -- losing the 16x16 frame header behind it and finding the
 * huge one. */
static void
test_short_app0_refused(void) {
   _assert_refused_before_decode(ggtest_jpeg_layout_app0_len6());
}

/* Negative: the camera layout of failure path C -- two 40 KiB APPn ahead
 * of an honest 6x3 frame header -- is an ordinary photo and loads. */
static void
test_padded_small_loads(void) {
   GByteArray *p_jpg = ggtest_jpeg_layout_padded_small();
   gchar      *c_tmp = _write_tmp(p_jpg->data, p_jpg->len);
   g_byte_array_unref(p_jpg);
   GFile      *p_file = g_file_new_for_path(c_tmp);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, PLAIN_JPG_W);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, PLAIN_JPG_H);
   g_object_unref(p_tex);
   g_object_unref(p_file);
   unlink(c_tmp);
   g_free(c_tmp);
}

/* A load whose cancellable is already cancelled must fail with
 * G_IO_ERROR_CANCELLED before the (expensive) decode runs: the window's
 * one-active-load cancel relies on every backend honouring it. */
static void
test_jpeg_cancelled(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar        *c_path   = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile        *p_file   = g_file_new_for_path(c_path);
   GCancellable *p_cancel = g_cancellable_new();
   g_cancellable_cancel(p_cancel);
   GError     *p_err = NULL;
   GdkTexture *p_tex = loader_load(p_file, p_cancel, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
   g_error_free(p_err);
   g_object_unref(p_cancel);
   g_object_unref(p_file);
   g_free(c_path);
}

/* The installed loader decides whether to colour-manage a JPEG. Its
 * thumbnail and full decode must agree on both generations of GdkPixbuf. */
static void
test_scaled_icc(void) {
   const char *a_names[] = {"swapped.jpg", "swapped-rot6.jpg",
                            "swapped-prog.jpg", "grey-icc.jpg"};
   for (guint u = 0; u < G_N_ELEMENTS(a_names); u++) {
      GFile  *p_file = g_file_new_build_filename(g_getenv("GGAZE_FIXTURES_DIR"),
                                                 a_names[u], NULL);
      GError *p_err  = NULL;
      GdkTexture *p_full = loader_load(p_file, NULL, &p_err);
      g_assert_no_error(p_err);
      GdkPixbuf *p_pix = loader_load_pixbuf_scaled(p_file, 256, NULL, &p_err);
      g_assert_no_error(p_err);
      _assert_same_pixels(p_full, p_pix);
      g_object_unref(p_pix);
      g_object_unref(p_full);
      g_object_unref(p_file);
   }
}

/* A decoder may fill a missing scan with grey and report success.
 * A recovered frame must not become a thumbnail for the grid cache. */
static void
test_scaled_incomplete(void) {
   gchar *c_path =
      g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), "rot6-corner.jpg", NULL);
   gchar *c_bytes = NULL;
   gsize  u_len   = 0;
   g_assert_true(g_file_get_contents(c_path, &c_bytes, &u_len, NULL));
   g_assert_cmpuint(u_len, >, 40);
   g_assert_null(jpeg_thumbnail((guint8 *)c_bytes, u_len - 40, 256, NULL));
   g_free(c_bytes);
   g_free(c_path);
}

/* The direct scaled decode stays RGB all the way to the thumbnail. The
 * old full-size texture download introduced an opaque alpha channel. */
static void
test_scaled_rgb(void) {
   char *c_path =
      g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), "rot6-corner.jpg", NULL);
   GFile    *p_file    = g_file_new_for_path(c_path);
   const int a_sizes[] = {7, 8, 15, 16, 25, 32, 63, 128};
   for (guint u = 0; u < G_N_ELEMENTS(a_sizes); u++) {
      int        i_side = MIN(64, a_sizes[u]);
      GError    *p_err  = NULL;
      GdkPixbuf *p_pix =
         loader_load_pixbuf_scaled(p_file, a_sizes[u], NULL, &p_err);
      g_assert_no_error(p_err);
      g_assert_nonnull(p_pix);
      g_assert_false(gdk_pixbuf_get_has_alpha(p_pix));
      g_assert_cmpint(gdk_pixbuf_get_width(p_pix), ==, i_side / 2);
      g_assert_cmpint(gdk_pixbuf_get_height(p_pix), ==, i_side);
      int           i_stride = gdk_pixbuf_get_rowstride(p_pix);
      const guchar *p_px     = gdk_pixbuf_read_pixels(p_pix);
      g_assert_cmpint(p_px[(i_side / 2 - 1) * 3], >, 180);
      g_assert_cmpint(p_px[(i_side - 1) * i_stride], <, 70);
      g_object_unref(p_pix);
   }
   GError       *p_err    = NULL;
   GCancellable *p_cancel = g_cancellable_new();
   g_cancellable_cancel(p_cancel);
   g_assert_null(loader_load_pixbuf_scaled(p_file, 8, p_cancel, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
   g_clear_error(&p_err);
   g_object_unref(p_cancel);
   g_object_unref(p_file);
   g_free(c_path);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   if (g_getenv("GGAZE_FIXTURES_DIR") == NULL) {
      g_test_skip("GGAZE_FIXTURES_DIR unset");
      return (g_test_run());
   }
   g_test_add_func("/loader/jpeg/progressive", test_progressive_jpeg);
   g_test_add_func("/loader/jpeg/scaled_incomplete", test_scaled_incomplete);
   g_test_add_func("/loader/jpeg/scaled_icc", test_scaled_icc);
   g_test_add_func("/loader/jpeg/scaled_rgb", test_scaled_rgb);
   for (guint u = 1; u <= 8; u++) { /* every EXIF orientation */
      gchar *c_test = g_strdup_printf("/loader/jpeg/progressive_rotated/%u", u);
      g_test_add_data_func(c_test, GUINT_TO_POINTER(u),
                           test_progressive_rotated);
      g_free(c_test);
   }
   g_test_add_func("/loader/jpeg/progressive_rotated_tiny",
                   test_progressive_rotated_tiny);
   g_test_add_func("/loader/jpeg/oversized", test_jpeg_oversized);
   g_test_add_func("/loader/jpeg/cancelled", test_jpeg_cancelled);
   g_test_add_func("/loader/jpeg/progressive_oversized",
                   test_progressive_oversized);
   g_test_add_func("/loader/jpeg/truncated_scan", test_jpeg_truncated_scan);
   g_test_add_func("/loader/jpeg/ff00_hop_refused", test_ff00_hop_refused);
   g_test_add_func("/loader/jpeg/short_segment_length_refused",
                   test_short_segment_length_refused);
   g_test_add_func("/loader/jpeg/ambiguous_marker_refused",
                   test_ambiguous_marker_refused);
   g_test_add_func("/loader/jpeg/sof_decoy_refused", test_sof_decoy_refused);
   g_test_add_func("/loader/jpeg/short_app0_refused", test_short_app0_refused);
   g_test_add_func("/loader/jpeg/padded_small_loads", test_padded_small_loads);
   return (g_test_run());
}
