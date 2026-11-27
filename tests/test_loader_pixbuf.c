/*:*
 * ggaze — GdkPixbuf loader backend unit test
 *
 * Loads committed fixtures via loader_load() and asserts the resulting
 * GdkTexture dimensions, including the rotated-EXIF case (decision #26): an
 * 8x4 JPEG with Orientation=6 must load as 4x8 after
 * gdk_pixbuf_apply_embedded_orientation. No display needed (texture creation
 * from a pixbuf is headless). Fixture dir comes from $GGAZE_FIXTURES_DIR
 * (set by meson). See ./sample-images for the optional realistic corpus.
 *
 * test_oversized_jpeg (mu0 review) exercises loader_load() -- the real
 * public dispatch entry point used by clipboard.c and any prefetch without
 * a progress callback -- with a JPEG whose SOF0 declares 65500x65500. Pre-
 * fix, this drove pixbuf.c's GdkPixbufLoader into a ~28s stall (glycin
 * pre-allocating a huge sparse memfd off the declared size before its own
 * internal cap rejected it); it never crashed, but it never returned
 * quickly either. The test asserts both a clean G_IO_ERROR *and* a tight
 * wall-clock budget, so a regression of the pre-decode guard shows up as a
 * failing assertion rather than a merely-slow-but-passing test.
 *
 * test_truncated_signatures and friends (task tb2) do the same for the
 * other stall: a file that carries a recognised container signature but is
 * shorter than the smallest complete file of that format. On a glycin
 * desktop gdk-pixbuf hands such a file to a sandboxed loader subprocess and
 * the JXL one waits forever (the old 4-byte /unsupported_jxl vector hung
 * this suite for minutes), so every entry point -- loader_load(),
 * loader_load_pixbuf_scaled(), loader_peek_dimensions() -- must refuse it
 * with G_IO_ERROR_INVALID_DATA before gdk-pixbuf sees it, within a budget.
 * The gate runs before the build-dependent JXL refusal, so a truncated JXL
 * gets INVALID_DATA in every build; only a JXL that clears the gate then
 * differs by build (G_IO_ERROR_NOT_SUPPORTED without libjxl, libjxl's own
 * verdict with it) -- test_garbage_jxl_fails_fast and
 * test_tiny_images_load pin both outcomes.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "loader/loader.h"
#include "loader/pixbuf-util.h"

#include <errno.h>
#include <fcntl.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ggaze-config.h"
#include "loader/animation.h"
#include "jpeg_layouts.h"
#include "loader/detect.h"
#include "mem_file.h"
#include "open_counter.h"
#include "pixbuf_modules.h"
#include "streamread.h"
#include "tiny_images.h"
#include "wait_until.h"

static GdkTexture *
load_fixture(const gchar *c_name) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar      *c_path = g_build_filename(c_dir, c_name, NULL);
   GFile      *p_file = g_file_new_for_path(c_path);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_object_unref(p_file);
   g_free(c_path);
   return (p_tex);
}

static void
test_plain_jpeg(void) {
   /* 6x3, Orientation = 1 -> 6x3 (no rotation applied). */
   GdkTexture *p_tex = load_fixture("plain.jpg");
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 6);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 3);
   g_object_unref(p_tex);
}

static void
test_rotated_exif_jpeg(void) {
   /* 8x4, Orientation = 6 (rotate 90 CW) -> upright 4x8 (decision #26). */
   GdkTexture *p_tex = load_fixture("rot6.jpg");
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 4);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 8);
   g_object_unref(p_tex);
}

static void
test_png(void) {
   /* 5x2 PNG, no orientation. */
   GdkTexture *p_tex = load_fixture("small.png");
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 5);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 2);
   g_object_unref(p_tex);
}

static void
test_missing_file_errors(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar      *c_path = g_build_filename(c_dir, "does-not-exist.jpg", NULL);
   GFile      *p_file = g_file_new_for_path(c_path);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   g_error_free(p_err);
   g_object_unref(p_file);
   g_free(c_path);
}

/* Write raw bytes to a unique temp file named after c_template (it holds
 * "XXXXXX"; a suffix behind that gives the file an extension, which is
 * part of how glycin picks a loader); caller unlinks and g_frees the
 * returned path. */
static gchar *
write_tmp_as(const char *c_template, const guint8 *p_buf, gsize u_len) {
   gchar  *c_path = NULL;
   GError *p_sub  = NULL;
   gint    i_fd   = g_file_open_tmp(c_template, &c_path, &p_sub);
   g_assert_no_error(p_sub);
   g_assert_cmpint(i_fd, >=, 0);
   gsize u_off = 0;
   while (u_off < u_len) {
      gssize n = write(i_fd, p_buf + u_off, u_len - u_off);
      g_assert_cmpint(n, >, 0);
      u_off += (gsize)n;
   }
   close(i_fd);
   return (c_path);
}

/* The same, to a file without an extension. */
static gchar *
write_tmp(const guint8 *p_buf, gsize u_len) {
   return (write_tmp_as("ggaze-XXXXXX", p_buf, u_len));
}

/* Write raw bytes to a temp file and load them (magic-byte / corrupt cases). */
static GdkTexture *
load_bytes(const guint8 *p_buf, gsize u_len, GError **p_err) {
   gchar      *c_path = write_tmp(p_buf, u_len);
   GFile      *p_file = g_file_new_for_path(c_path);
   GdkTexture *p_tex  = loader_load(p_file, NULL, p_err);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);
   return (p_tex);
}

/* --- bounded calls on crafted files ---------------------------------------
 *
 * A crafted file that gets past a size guard reaches a decoder that cannot
 * be cancelled and may not come back for a minute, or at all. So the tests
 * of those guards never call the loader on their own thread: the call runs
 * on a worker, the test waits for its verdict for GGAZE_REFUSAL_BUDGET_US
 * (scaled like every wait budget: sanitizer lanes, GGAZE_TEST_TIMEOUT_SCALE)
 * and then FAILS -- g_error(), which takes the stuck worker down with the
 * process -- instead of hanging the suite until meson kills it. A refusal
 * is a walk over a few header bytes; what it replaces took 25 s and more. */
#define GGAZE_REFUSAL_BUDGET_US (1 * G_USEC_PER_SEC)

typedef enum {
   ENTRY_LOAD,   /* loader_load(): the large view, prefetch, enhancer */
   ENTRY_SCALED, /* loader_load_pixbuf_scaled(): the thumbnail pool */
   ENTRY_PEEK,   /* loader_peek_dimensions(): the info card */
   ENTRY_COUNT
} EntryPoint;

static const char *const ENTRY_NAMES[ENTRY_COUNT] = {
   "loader_load", "loader_load_pixbuf_scaled", "loader_peek_dimensions"};

typedef struct {
   EntryPoint e_entry;
   GFile     *p_file;
   gboolean   b_got;  /* a texture, a pixbuf or a size came back */
   GError    *p_err;  /* the load's or the scaled decode's; the peek has none */
   gint       i_done; /* atomic */
} BoundedCall;

static gpointer
_bounded_call_thread(gpointer p_data) {
   BoundedCall *p_call = (BoundedCall *)p_data;
   GObject     *p_obj  = NULL;
   int          i_w = -1, i_h = -1;
   switch (p_call->e_entry) {
   case ENTRY_LOAD:
      p_obj = (GObject *)loader_load(p_call->p_file, NULL, &p_call->p_err);
      break;
   case ENTRY_SCALED:
      p_obj = (GObject *)loader_load_pixbuf_scaled(p_call->p_file, 128, NULL,
                                                   &p_call->p_err);
      break;
   default:
      p_call->b_got = loader_peek_dimensions(p_call->p_file, &i_w, &i_h);
      break;
   }
   if (p_obj != NULL) {
      p_call->b_got = TRUE;
      g_object_unref(p_obj);
   }
   g_atomic_int_set(&p_call->i_done, 1);
   return (NULL);
}

static gboolean
_flag_is_set(gpointer p_data) {
   return (g_atomic_int_get((gint *)p_data) != 0);
}

/* Run e_entry on the file at c_path, bounded. TRUE when something came
 * back (a picture or a size); FALSE for a refusal, with the entry point's
 * error in *pp_err (caller frees; NULL for the peek, which has none). No
 * verdict within the budget is a test failure naming c_what. */
static gboolean
_bounded_call(const char *c_what, EntryPoint e_entry, const gchar *c_path,
              GError **pp_err) {
   BoundedCall s_call = {.e_entry = e_entry};
   s_call.p_file      = g_file_new_for_path(c_path);

   GThread *p_thread = g_thread_new("bounded", _bounded_call_thread, &s_call);
   if (!ggtest_wait_until(_flag_is_set, &s_call.i_done,
                          GGAZE_REFUSAL_BUDGET_US)) {
      g_error("%s: %s() gave no verdict within the budget -- a decoder has "
              "the crafted file",
              c_what, ENTRY_NAMES[e_entry]);
   }
   g_thread_join(p_thread);
   g_object_unref(s_call.p_file);
   *pp_err = s_call.p_err;
   return (s_call.b_got);
}

/* A signature-only header must fail with a G_IO_ERROR whatever is built in:
 * these vectors are all shorter than their format's minimum complete file,
 * so the dispatcher's truncation gate rejects them (INVALID_DATA) before
 * any backend -- built-in or gdk-pixbuf/glycin -- is consulted. */
static void
assert_unsupported(const guint8 *p_buf, gsize u_len) {
   GError     *p_err = NULL;
   GdkTexture *p_tex = load_bytes(p_buf, u_len, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_error_free(p_err);
}

static void
test_unsupported_jxl(void) {
   /* JXL codestream magic. Pre-fix this exact vector reached
    * GdkPixbufLoader and, on a glycin desktop, never returned (task tb2). */
   const guint8 h[] = {0xFF, 0x0A, 0x10, 0x00};
   assert_unsupported(h, G_N_ELEMENTS(h));
}

static void
test_unsupported_avif(void) {
   const guint8 h[] = {0, 0, 0, 0, 'f', 't', 'y', 'p', 'a', 'v', 'i', 'f'};
   assert_unsupported(h, G_N_ELEMENTS(h));
}

static void
test_unsupported_heif(void) {
   const guint8 h[] = {0, 0, 0, 0, 'f', 't', 'y', 'p', 'h', 'e', 'i', 'c'};
   assert_unsupported(h, G_N_ELEMENTS(h));
}

static void
test_corrupt_jpeg(void) {
   /* Corrupt JPEG: SOI + APP0 marker, then zeros instead of image data.
    * Padded to 64 bytes so it clears the truncation gate (25 bytes for a
    * JPEG). It has no frame header, and since rn4 that is the loader's own
    * refusal in every build -- a JPEG whose size cannot be read is not
    * handed to a decoder to find out -- not GdkPixbuf's error any more:
    * INVALID_DATA, like the gate's, but naming the frame header. */
   guint8      h[64] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F',
                        'I',  'F',  0,    1,    1,    0,    0,   0};
   GError     *p_err = NULL;
   GdkTexture *p_tex = load_bytes(h, G_N_ELEMENTS(h), &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_assert_nonnull(strstr(p_err->message, "frame header"));
   g_error_free(p_err);
}

/* One truncated vector per RULE in detect.c's table -- both TIFF byte
 * orders, both JXL spellings, all five ISO BMFF brands -- the same vectors
 * tests/test_detect.c checks against detect_min_file_len(). Each must be
 * refused as INVALID_DATA within a budget: pre-fix the JXL ones hung for
 * minutes on a glycin desktop, and the 5 s bound mirrors
 * test_oversized_jpeg's so a regression fails rather than merely slows. */
typedef struct {
   const char *c_name;
   guint8      buf[12];
   gsize       u_len;
} TruncatedVec;

static const TruncatedVec TRUNCATED[] = {
   {"jxl codestream 2B", {0xFF, 0x0A}, 2},
   {"jxl container",
    {0, 0, 0, 0x0C, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A},
    12},
   {"avif", {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'a', 'v', 'i', 'f'}, 12},
   {"avis", {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'a', 'v', 'i', 's'}, 12},
   {"heic", {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'h', 'e', 'i', 'c'}, 12},
   {"heix", {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'h', 'e', 'i', 'x'}, 12},
   {"mif1", {0, 0, 0, 0x1C, 'f', 't', 'y', 'p', 'm', 'i', 'f', '1'}, 12},
   {"webp", {'R', 'I', 'F', 'F', 0x10, 0, 0, 0, 'W', 'E', 'B', 'P'}, 12},
   {"png", {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}, 8},
   {"gif", {'G', 'I', 'F', '8', '9', 'a'}, 6},
   {"tiff le", {'I', 'I', 0x2A, 0x00}, 4},
   {"tiff be", {'M', 'M', 0x00, 0x2A}, 4},
   {"ico", {0x00, 0x00, 0x01, 0x00}, 4},
   {"jpeg", {0xFF, 0xD8, 0xFF}, 3},
};

static void
test_truncated_signatures(void) {
   for (gsize u = 0; u < G_N_ELEMENTS(TRUNCATED); u++) {
      g_test_message("%s", TRUNCATED[u].c_name);
      gint64 i_start = g_get_monotonic_time();
      assert_unsupported(TRUNCATED[u].buf, TRUNCATED[u].u_len);
      gdouble d_secs = (g_get_monotonic_time() - i_start) / 1e6;
      g_assert_cmpfloat(d_secs, <, 5.0);
   }
}

/* A single byte carries no signature, so the gate imposes nothing -- the
 * error must NOT be the gate's INVALID_DATA (nor the NOT_SUPPORTED of the
 * build-dependent refusal) but gdk-pixbuf's own "unrecognised" verdict, and
 * a prompt one. */
static void
test_one_byte_file(void) {
   const guint8 h[]     = {0xFF};
   gint64       i_start = g_get_monotonic_time();
   GError      *p_err   = NULL;
   GdkTexture  *p_tex   = load_bytes(h, 1, &p_err);
   gdouble      d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   g_assert_false(g_error_matches(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA));
   g_assert_false(g_error_matches(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
   g_error_free(p_err);
   g_assert_cmpfloat(d_secs, <, 5.0);
}

/* Push one buffer through all three entry points and assert each fails
 * (NULL / FALSE) within the 5 s budget. Returns loader_load()'s error for
 * the caller to inspect (caller frees). The peek has no error out-pointer,
 * so the budget is the only thing that can catch a stall there. */
static GError *
_all_entry_points_fail_fast(const guint8 *p_buf, gsize u_len) {
   gchar      *c_path  = write_tmp(p_buf, u_len);
   GFile      *p_file  = g_file_new_for_path(c_path);
   gint64      i_start = g_get_monotonic_time();
   GError     *p_err   = NULL;
   GdkTexture *p_tex   = loader_load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   GError    *p_thumb_err = NULL;
   GdkPixbuf *p_pix =
      loader_load_pixbuf_scaled(p_file, 128, NULL, &p_thumb_err);
   g_assert_null(p_pix);
   g_assert_nonnull(p_thumb_err);
   g_assert_cmpuint(p_thumb_err->domain, ==, p_err->domain);
   g_assert_cmpint(p_thumb_err->code, ==, p_err->code);
   g_error_free(p_thumb_err);
   int i_w = -1, i_h = -1;
   g_assert_false(loader_peek_dimensions(p_file, &i_w, &i_h));
   gdouble d_secs = (g_get_monotonic_time() - i_start) / 1e6;
   g_assert_cmpfloat(d_secs, <, 5.0);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);
   return (p_err);
}

/* The user-facing hazard the length gate alone does not close: a JXL that
 * is LONG enough but garbage. glycin-jxl was measured to wait forever on
 * an 8-byte codestream, a 60-byte one and a box-wrapped container alike,
 * through gdk_pixbuf_loader_close() and gdk_pixbuf_get_file_info() both.
 * Without libjxl the dispatcher must refuse every JXL up front
 * (G_IO_ERROR_NOT_SUPPORTED, "JXL support is not built in"); with libjxl
 * the specific backend must get the file BEFORE any gdk-pixbuf call -- the
 * old loader_peek_dimensions() asked gdk_pixbuf_get_file_info() first and
 * hung the info worker even in the full build. Either way: all three entry
 * points, all three shapes, within the budget. */
static void
test_garbage_jxl_fails_fast(void) {
   guint8 cs8[8]   = {0xFF, 0x0A};
   guint8 cs60[60] = {0xFF, 0x0A};
   guint8 box[72]  = {0,    0,    0,    0x0C, 'J',  'X', 'L',  ' ', 0x0D,
                      0x0A, 0x87, 0x0A, 0,    0,    0,   0x14, 'f', 't',
                      'y',  'p',  'j',  'x',  'l',  ' ', 0,    0,   0,
                      0,    'j',  'x',  'l',  ' ',  0,   0,    0,   0x28,
                      'j',  'x',  'l',  'c',  0xFF, 0x0A};
   const struct {
      const char   *c_name;
      const guint8 *p_buf;
      gsize         u_len;
   } vecs[] = {
      {"8-byte codestream", cs8, sizeof(cs8)},
      {"60-byte codestream", cs60, sizeof(cs60)},
      {"72-byte container", box, sizeof(box)},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(vecs); u++) {
      g_test_message("%s", vecs[u].c_name);
      /* Every vector clears the length gate: that is the point. */
      g_assert_true(
         detect_reject_truncated(vecs[u].p_buf, vecs[u].u_len, NULL));
      GError *p_err = _all_entry_points_fail_fast(vecs[u].p_buf, vecs[u].u_len);
      g_assert_false(
         g_error_matches(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA));
#if GGAZE_HAVE_JXL
      /* libjxl's own verdict, whatever it is: not the dispatcher's. */
      g_assert_false(
         g_error_matches(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED));
#else
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
      g_assert_nonnull(strstr(p_err->message, "JXL"));
#endif
      g_error_free(p_err);
   }
}

/* The modules gdk-pixbuf2 itself ships on CI's fedora:40 (and on any
 * desktop worth the name): a test that needs one of these and finds it
 * missing has found a broken test machine, not an optional feature, and
 * must FAIL rather than quietly skip -- a skipped FIFO test hid nothing
 * for weeks only because the module was there. The escape hatch for a
 * deliberately stripped box is GGAZE_TEST_ALLOW_MISSING_PIXBUF_LOADERS=1.
 * webp/tiff/ico/jxl come from separate packages and stay optional. */
static gboolean
_pixbuf_module_is_core(const char *c_module) {
   return (g_strcmp0(c_module, "png") == 0 || g_strcmp0(c_module, "gif") == 0 ||
           g_strcmp0(c_module, "jpeg") == 0);
}

/* TRUE iff a decode through gdk-pixbuf module c_module may be asserted on
 * this machine. A missing optional module is reported and skipped; a
 * missing core module fails the current test (see _pixbuf_module_is_core())
 * unless the opt-out variable is set, in which case it is skipped too. */
static gboolean
_pixbuf_module_usable(const char *c_module) {
   if (ggtest_pixbuf_module_available(c_module)) {
      return (TRUE);
   }
   if (_pixbuf_module_is_core(c_module) &&
       g_strcmp0(g_getenv("GGAZE_TEST_ALLOW_MISSING_PIXBUF_LOADERS"), "1") !=
          0) {
      g_test_fail_printf(
         "gdk-pixbuf module '%s' is missing; it ships with "
         "gdk-pixbuf2 on fedora:40, so this is a broken test "
         "machine (set GGAZE_TEST_ALLOW_MISSING_PIXBUF_LOADERS=1 "
         "to skip instead)",
         c_module);
      return (FALSE);
   }
   g_test_message("  no gdk-pixbuf module '%s' here; decode skipped", c_module);
   return (FALSE);
}

/* One TinyImage through loader_load(): 1x1 where this build decodes it. */
static void
_assert_tiny_image_loads(const TinyImage *p_t) {
   gint64      i_start = g_get_monotonic_time();
   GError     *p_err   = NULL;
   GdkTexture *p_tex   = load_bytes(p_t->p_bytes, p_t->u_len, &p_err);
   gdouble     d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
   g_assert_cmpfloat(d_secs, <, 5.0);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 1);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 1);
   g_object_unref(p_tex);
}

/* TRUE iff this build decodes p_t without a gdk-pixbuf module: the jpeg
 * backend claims every JPEG, so the "jpeg" module is irrelevant with it. */
static gboolean
_tiny_image_has_own_backend(const TinyImage *p_t) {
#if GGAZE_HAVE_JPEG
   return (p_t->e_format == GGAZE_FMT_JPEG);
#else
   (void)p_t;
   return (FALSE);
#endif
}

/* The smallest real file of every format (tests/helpers/tiny_images.h)
 * must get PAST the gate -- test_detect.c proves the gate accepts them;
 * this proves the whole dispatcher does -- and decode as 1x1 wherever this
 * build has a decoder: a JXL needs the jxl feature (without it the
 * dispatcher refuses it as NOT_SUPPORTED, by design), the rest need their
 * gdk-pixbuf module. PNG/GIF/JPEG are required (a missing one fails the
 * test, see _pixbuf_module_usable()); WebP/TIFF/ICO are skipped with a
 * message when their optional module is absent. */
static void
test_tiny_images_load(void) {
   for (gsize u = 0; u < G_N_ELEMENTS(TINY_IMAGES); u++) {
      const TinyImage *p_t = &TINY_IMAGES[u];
      g_test_message("%s (%" G_GSIZE_FORMAT " bytes)", p_t->c_name, p_t->u_len);
      if (p_t->b_needs_jxl) {
#if GGAZE_HAVE_JXL
         _assert_tiny_image_loads(p_t);
#else
         GError     *p_err = NULL;
         GdkTexture *p_tex = load_bytes(p_t->p_bytes, p_t->u_len, &p_err);
         g_assert_null(p_tex);
         g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
         g_error_free(p_err);
#endif
      } else if (_tiny_image_has_own_backend(p_t) ||
                 _pixbuf_module_usable(p_t->c_pixbuf_module)) {
         _assert_tiny_image_loads(p_t);
      }
   }
}

/* --- FIFO harness ------------------------------------------------------- */

/* A helper thread that serves a FIFO to the loader under test, one writer
 * session per reader that opens it. It proves that the header reads cope
 * with a file that arrives in two pieces (test_fifo_two_chunk_read for the
 * sniff, test_fifo_two_chunk_jpeg_peek for detect's SOF peek). It also
 * counts the sessions, and two kernel facts shape how:
 *
 * 1. The count is only sound for a file SHORTER than every read the loader
 *    makes of it: then every session ends in the writer's close (the
 *    reader's EOF), so the reader cannot close before the writer and the
 *    next open is a new session. A file that exactly fills a read_all() is
 *    satisfied without EOF, the reader closes first, and its next open is
 *    served by the still-open session -- one open counted for two
 *    (observed: a 64-byte JPEG against the 64-byte sniff, ~1.5 % of runs).
 *    Open counts on regular files are therefore taken with inotify instead
 *    (OpenCounter below), never with this harness.
 *
 * 2. The writer's O_WRONLY|O_NONBLOCK open succeeds while the FIFO has ANY
 *    reader counted, including one that is still closing: the kernel
 *    queues the reader's IN_CLOSE_NOWRITE (fsnotify_close) BEFORE
 *    pipe_release() drops the reader count, so an open issued right after
 *    that event can land on a reader that is gone a few microseconds later
 *    (observed ~1 in 300 runs under load: after the loader's last session
 *    the writer served a third session nobody read, waited the whole
 *    budget for chunk one to drain and failed with "the reader never
 *    consumed the first chunk"). A session is therefore counted -- and
 *    served -- only once the READER's own IN_OPEN has been seen after the
 *    writer's open. Two names for the one inode tell the two opens apart:
 *    the loader opens GGAZE_FIFO_READER_NAME, the writer opens the hard
 *    link GGAZE_FIFO_WRITER_NAME, and an inotify watch on the DIRECTORY
 *    reports each open under the name it went through. (A watch on the
 *    FIFO itself carries no name and merges the two adjacent IN_OPENs into
 *    one event: the coalescing open_counter.h describes.) An open that no
 *    reader IN_OPEN follows before the main thread is done was that
 *    leftover count: closed, not counted, never written to.
 *
 * Every wait is bounded by one deadline (GGAZE_FIFO_BUDGET_US) so a broken
 * loader fails a named assertion instead of meson's 30 s binary timeout,
 * and every wait also ends as soon as the main thread's call has returned
 * (i_done), so whatever a wait is still expecting then costs milliseconds,
 * not the budget. The writer never blocks in open() (it polls O_NONBLOCK),
 * never blocks in read() on the inotify fd (poll() in short slices) and,
 * on its way out after a failure, opens and closes the FIFO once so a
 * reader stuck in open() or read() sees EOF and the main thread's call
 * returns. The first failure is recorded in c_failure for the main thread
 * to assert on; the writer never aborts the process itself. */
#define GGAZE_FIFO_BUDGET_US (5 * G_USEC_PER_SEC)
#define GGAZE_FIFO_POLL_MS 10
#define GGAZE_FIFO_READER_NAME "image.fifo"
#define GGAZE_FIFO_WRITER_NAME "writer.fifo"

typedef struct {
   gchar        *c_fifo; /* the reader's name (what the tests hand out) */
   gchar        *c_writer_link; /* the writer's name: a hard link to c_fifo */
   const guint8 *p_img;
   gsize         u_len;
   gsize         u_first_chunk; /* 0: one write; else split after this */
   int i_inotify; /* watches the directory: IN_OPEN, IN_CLOSE_NOWRITE */
   union {
      struct inotify_event s_align; /* keeps raw aligned for the casts */
      guint8               raw[4096];
   } events; /* read but not yet consumed, u_ev_pos..u_ev_len */
   gsize       u_ev_len;
   gsize       u_ev_pos;
   gint64      i_deadline;    /* monotonic, every wait checks it */
   gint        i_done;        /* atomic: main thread's call returned */
   guint       u_opens;       /* reader sessions served */
   const char *c_failure;     /* first failure, NULL when none */
   char        c_errmsg[160]; /* formatted text c_failure may point at */
   GThread    *p_thread;
   gchar      *c_tmpdir;
} FifoWriter;

static gboolean
_fifo_expired(const FifoWriter *p_w) {
   return (g_get_monotonic_time() >= p_w->i_deadline);
}

/* Record the first failure and release a reader the loader may have
 * blocked in open()/read(): an O_WRONLY|O_NONBLOCK open succeeds exactly
 * when a reader is there, and closing it at once is that reader's EOF. */
static void
_fifo_fail(FifoWriter *p_w, const char *c_what) {
   if (p_w->c_failure == NULL) {
      p_w->c_failure = c_what;
   }
   int i_fd = open(p_w->c_writer_link, O_WRONLY | O_NONBLOCK);
   if (i_fd >= 0) {
      close(i_fd);
   }
}

/* Open the write end as soon as a reader is counted, or return -1 once the
 * main thread is done or the budget is spent. ENXIO is the one errno that
 * means "no reader yet" (what O_NONBLOCK promises on a FIFO) and the only
 * one worth another try; anything else -- ENOENT with the temp dir gone,
 * EACCES, EMFILE -- is the harness's own breakage and is named at once,
 * errno text included, rather than polled for a whole budget and then
 * reported as a reader that never came. The count may be a closing
 * reader's (fact 2 above): the caller confirms a live one before it
 * writes. */
static int
_fifo_open_writer(FifoWriter *p_w) {
   while (!g_atomic_int_get(&p_w->i_done)) {
      int i_fd = open(p_w->c_writer_link, O_WRONLY | O_NONBLOCK);
      if (i_fd >= 0) {
         return (i_fd);
      }
      if (errno != ENXIO) {
         g_snprintf(p_w->c_errmsg, sizeof(p_w->c_errmsg),
                    "opening the FIFO's write end failed: %s",
                    g_strerror(errno));
         _fifo_fail(p_w, p_w->c_errmsg);
         return (-1);
      }
      if (_fifo_expired(p_w)) {
         _fifo_fail(p_w, "no reader opened the FIFO within the budget");
         return (-1);
      }
      g_usleep(1000);
   }
   return (-1);
}

/* The next inotify event on the directory, refilling the buffer with a
 * deadline-bound poll() once it is exhausted. NULL once the main thread is
 * done (no failure: the writer just stops) or the budget is spent (c_what
 * is recorded). Polled in GGAZE_FIFO_POLL_MS slices so i_done is noticed
 * without a wake-up channel of its own. */
static const struct inotify_event *
_fifo_next_event(FifoWriter *p_w, const char *c_what) {
   while (p_w->u_ev_pos >= p_w->u_ev_len) {
      if (g_atomic_int_get(&p_w->i_done)) {
         return (NULL);
      }
      gint64 i_left_ms = (p_w->i_deadline - g_get_monotonic_time()) / 1000;
      if (i_left_ms <= 0) {
         _fifo_fail(p_w, c_what);
         return (NULL);
      }
      struct pollfd pfd = {.fd = p_w->i_inotify, .events = POLLIN};
      if (poll(&pfd, 1, (int)MIN(i_left_ms, GGAZE_FIFO_POLL_MS)) <= 0) {
         continue;
      }
      ssize_t i_n =
         read(p_w->i_inotify, p_w->events.raw, sizeof(p_w->events.raw));
      if (i_n <= 0) {
         _fifo_fail(p_w, "reading the inotify queue failed");
         return (NULL);
      }
      p_w->u_ev_len = (gsize)i_n;
      p_w->u_ev_pos = 0;
   }
   const struct inotify_event *p_ev =
      (const struct inotify_event *)(p_w->events.raw + p_w->u_ev_pos);
   p_w->u_ev_pos += sizeof(*p_ev) + p_ev->len;
   return (p_ev);
}

/* Wait for the READER's event of u_mask (IN_OPEN: a session has really
 * begun; IN_CLOSE_NOWRITE: it is over, and the next open is a new one --
 * without that wait the writer's next open succeeded at once, the next
 * session's bytes landed in this session's pipe and the loader's own next
 * open later blocked with no writer left, seen with strace). Events under
 * the writer's own name and on the directory itself are skipped; the
 * writer's closes are IN_CLOSE_WRITE and not watched at all. FALSE once
 * the main thread is done or the budget is spent. */
static gboolean
_fifo_wait_reader_event(FifoWriter *p_w, guint32 u_mask, const char *c_what) {
   for (;;) {
      const struct inotify_event *p_ev = _fifo_next_event(p_w, c_what);
      if (p_ev == NULL) {
         return (FALSE);
      }
      if ((p_ev->mask & u_mask) != 0 && p_ev->len > 0 &&
          strcmp(p_ev->name, GGAZE_FIFO_READER_NAME) == 0) {
         return (TRUE);
      }
   }
}

/* poll() on a FIFO's write end with no events requested wakes for POLLERR
 * only, which Linux raises the moment the last reader is gone; with a
 * timeout it doubles as the pause between looks at FIONREAD. */
static gboolean
_fifo_reader_gone(int i_fd, int i_timeout_ms) {
   struct pollfd pfd = {.fd = i_fd, .events = 0};
   return (poll(&pfd, 1, i_timeout_ms) > 0 && (pfd.revents & POLLERR) != 0);
}

/* Block until the reader has consumed everything written so far (the pipe
 * is empty: FIONREAD == 0), so the next write really is a SECOND chunk the
 * reader's first read() cannot have merged in. A merged read would only
 * make test_fifo_two_chunk_read less sensitive, never fail it; this keeps
 * it sensitive. Gives up as soon as the main thread is done -- a loader
 * that returned with chunk one unread is the failure named here, and it
 * is named in milliseconds rather than after the budget -- and the moment
 * the reader closes with the chunk unread. */
static void
_fifo_wait_drained(FifoWriter *p_w, int i_fd) {
   for (;;) {
      int i_pending = 0;
      if (ioctl(i_fd, FIONREAD, &i_pending) != 0) {
         _fifo_fail(p_w, "FIONREAD on the FIFO failed");
         return;
      }
      if (i_pending == 0) {
         return;
      }
      if (g_atomic_int_get(&p_w->i_done) || _fifo_expired(p_w)) {
         _fifo_fail(p_w, "the reader never consumed the first chunk");
         return;
      }
      if (_fifo_reader_gone(i_fd, 1)) {
         _fifo_fail(p_w, "the reader closed with the first chunk unread");
         return;
      }
   }
}

/* Deliver the image to the reader on i_fd: whole, or as u_first_chunk
 * bytes, a wait until the reader has taken them, and the rest. Closing
 * after the last write is what gives the reader its EOF. */
static void
_fifo_serve_session(FifoWriter *p_w, int i_fd) {
   gsize u_first = (p_w->u_first_chunk > 0) ? p_w->u_first_chunk : p_w->u_len;
   if ((gsize)write(i_fd, p_w->p_img, u_first) != u_first) {
      _fifo_fail(p_w, "short write of the first chunk");
   } else if (u_first < p_w->u_len) {
      _fifo_wait_drained(p_w, i_fd);
      gsize u_rest = p_w->u_len - u_first;
      if ((gsize)write(i_fd, p_w->p_img + u_first, u_rest) != u_rest) {
         _fifo_fail(p_w, "short write of the second chunk");
      }
   }
   close(i_fd);
}

static gpointer
_fifo_writer_thread(gpointer p_data) {
   FifoWriter *p_w = (FifoWriter *)p_data;
   for (;;) {
      int i_fd = _fifo_open_writer(p_w);
      if (i_fd < 0) {
         return (NULL);
      }
      /* The open proves a reader is COUNTED, not that one is coming (fact
       * 2 in the harness comment): only the reader's own IN_OPEN starts a
       * session. Without it the fd was a closing reader's leftover count,
       * and the main thread being done is how that shows. */
      if (!_fifo_wait_reader_event(
             p_w, IN_OPEN, "no reader completed its open within the budget")) {
         close(i_fd);
         return (NULL);
      }
      p_w->u_opens++;
      _fifo_serve_session(p_w, i_fd);
      _fifo_wait_reader_event(
         p_w, IN_CLOSE_NOWRITE,
         "the reader never closed the FIFO within the budget");
      if (p_w->c_failure != NULL) {
         return (NULL);
      }
   }
}

/* Create the FIFO and the writer's hard link to it in a private temp dir,
 * arm the inotify watch on that dir and start the writer. p_w must already
 * carry p_img/u_len/u_first_chunk. */
static void
_fifo_start(FifoWriter *p_w) {
   p_w->c_tmpdir = g_dir_make_tmp("ggaze-fifo-XXXXXX", NULL);
   g_assert_nonnull(p_w->c_tmpdir);
   p_w->c_fifo = g_build_filename(p_w->c_tmpdir, GGAZE_FIFO_READER_NAME, NULL);
   p_w->c_writer_link =
      g_build_filename(p_w->c_tmpdir, GGAZE_FIFO_WRITER_NAME, NULL);
   g_assert_cmpint(mkfifo(p_w->c_fifo, 0600), ==, 0);
   g_assert_cmpint(link(p_w->c_fifo, p_w->c_writer_link), ==, 0);
   p_w->i_inotify = inotify_init1(IN_CLOEXEC);
   ggtest_assert_inotify_ok(p_w->i_inotify, "inotify_init1");
   ggtest_assert_inotify_ok(inotify_add_watch(p_w->i_inotify, p_w->c_tmpdir,
                                              IN_OPEN | IN_CLOSE_NOWRITE),
                            "inotify_add_watch");
   /* Should a reader ever close early, the writer must see EPIPE, not
    * take the whole test binary down with SIGPIPE. */
   signal(SIGPIPE, SIG_IGN);
   p_w->i_deadline  = g_get_monotonic_time() + GGAZE_FIFO_BUDGET_US;
   p_w->i_done      = 0;
   p_w->u_opens     = 0;
   p_w->u_ev_len    = 0;
   p_w->u_ev_pos    = 0;
   p_w->c_failure   = NULL;
   p_w->c_errmsg[0] = '\0';
   p_w->p_thread    = g_thread_new("fifo-writer", _fifo_writer_thread, p_w);
}

/* Stop the writer (the call under test has returned), surface its first
 * failure as a named assertion, and return how many reader sessions it
 * served. */
static guint
_fifo_finish(FifoWriter *p_w) {
   g_atomic_int_set(&p_w->i_done, 1);
   g_thread_join(p_w->p_thread);
   g_assert_cmpstr(p_w->c_failure, ==, NULL);
   close(p_w->i_inotify);
   unlink(p_w->c_writer_link);
   unlink(p_w->c_fifo);
   g_rmdir(p_w->c_tmpdir);
   g_free(p_w->c_fifo);
   g_free(p_w->c_writer_link);
   g_free(p_w->c_tmpdir);
   return (p_w->u_opens);
}

/* The header read must be min(file, 64) bytes, not "whatever the first
 * read() returned": on a FIFO, a pipe or a GVFS stream a single read may
 * return fewer bytes than the file holds, and the old single
 * g_input_stream_read() then made detect_reject_truncated() refuse a valid
 * file delivered in two writes as a "truncated GIF file: 10 bytes". A real
 * FIFO written from a helper thread reproduces exactly that, with the
 * second write held back until the reader has taken the first. The vector
 * is the 43-byte GIF from tiny_images.h, chosen because it fits inside the
 * 64-byte sniff: the sniff then drains the FIFO to EOF, so the backend's
 * own open (session two) can never inherit bytes the sniff left behind --
 * with a file longer than the sniff, the second open could race the
 * writer's close and read the tail of session one instead. Exactly two
 * opens: the sniff and the pixbuf backend's read. */
static void
test_fifo_two_chunk_read(void) {
   if (!_pixbuf_module_usable("gif")) {
      return;
   }
   FifoWriter s_writer = {
      .p_img = TINY_GIF, .u_len = sizeof(TINY_GIF), .u_first_chunk = 10};
   g_assert_cmpuint(s_writer.u_len, <=, GGAZE_DETECT_SNIFF_LEN);
   g_assert_cmpuint(s_writer.u_len, >, s_writer.u_first_chunk);
   _fifo_start(&s_writer);

   GFile      *p_file = g_file_new_for_path(s_writer.c_fifo);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   /* The loader's verdict first: on a regression it names the cause
    * ("truncated GIF file: 10 bytes"), where the writer only sees the
    * EPIPE of a reader that gave up after the first chunk. */
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 1);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 1);
   g_assert_cmpuint(_fifo_finish(&s_writer), ==, 2);
   g_object_unref(p_tex);
   g_object_unref(p_file);
}

/* A GGAZE_SOF_JPEG_LEN-byte JPEG -- SOI, one baseline SOF0 declaring
 * u_h x u_w with three components, an SOS -- for the peek tests below: it
 * clears the 25-byte minimum, detect's SOF scan finds the frame header at
 * offset 2, and gdk-pixbuf's header parse (should it be consulted) reports
 * the same size. Deliberately SHORTER than the 64-byte sniff, so that
 * served from the FIFO every read of it runs to EOF and the session count
 * is sound (see the harness comment). */
#define GGAZE_SOF_JPEG_LEN 35

static void
_build_sof_jpeg(guint8 *p_out, guint16 u_w, guint16 u_h) {
   const guint8 head[GGAZE_SOF_JPEG_LEN] = {
      0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0,    0,    0,    0,    0x03,
      0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xDA, 0x00,
      0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00};
   memcpy(p_out, head, sizeof(head));
   p_out[7]  = (guint8)(u_h >> 8);
   p_out[8]  = (guint8)(u_h & 0xFF);
   p_out[9]  = (guint8)(u_w >> 8);
   p_out[10] = (guint8)(u_w & 0xFF);
}

/* detect_jpeg_peek_dims_from_path() must read the bytes the file has, not
 * "whatever the first read() returned", for the same reason as the sniff:
 * with a single g_input_stream_read() a 10-byte first chunk was scanned as
 * the whole file, its SOF payload was cut off, the peek reported NOT_JPEG
 * and loader_peek_dimensions() fell through to gdk-pixbuf's header parse
 * -- a third open, the very sandbox spawn the SOF peek exists to avoid,
 * and the wrong verdict for a FIFO, a pipe or a GVFS stream that happens
 * to deliver in pieces. The walk's reads are read_alls over a buffered
 * stream (streamread_exact), so the frame header cut by the first chunk
 * is completed from the second and the oversized size refused there:
 * FALSE, and exactly two sessions (sniff + walk). A walk that took the
 * short first read for the end of the file would report no frame header
 * -- also FALSE in two sessions since rn4, which is why the size-reporting
 * twin of this case is test_fifo_two_chunk_jpeg_peek_sized below. */
static void
test_fifo_two_chunk_jpeg_peek(void) {
   guint8 jpg[GGAZE_SOF_JPEG_LEN];
   _build_sof_jpeg(jpg, 65500, 65500);
   FifoWriter s_writer = {
      .p_img = jpg, .u_len = sizeof(jpg), .u_first_chunk = 10};
   g_assert_cmpuint(s_writer.u_len, <, GGAZE_DETECT_SNIFF_LEN);
   _fifo_start(&s_writer);

   GFile   *p_file = g_file_new_for_path(s_writer.c_fifo);
   int      i_w = -1, i_h = -1;
   gboolean b_ok    = loader_peek_dimensions(p_file, &i_w, &i_h);
   guint    u_opens = _fifo_finish(&s_writer);
   g_assert_false(b_ok);
   g_assert_cmpuint(u_opens, ==, 2);
   g_object_unref(p_file);
}

/* The same two-chunk delivery of an honest 6x3 frame header: the first
 * chunk ends one byte into the width, so only a walk that reads on into
 * the second chunk can report 6x3 -- TRUE, in two sessions. */
static void
test_fifo_two_chunk_jpeg_peek_sized(void) {
   guint8 jpg[GGAZE_SOF_JPEG_LEN];
   _build_sof_jpeg(jpg, 6, 3);
   FifoWriter s_writer = {
      .p_img = jpg, .u_len = sizeof(jpg), .u_first_chunk = 10};
   _fifo_start(&s_writer);

   GFile   *p_file = g_file_new_for_path(s_writer.c_fifo);
   int      i_w = -1, i_h = -1;
   gboolean b_ok    = loader_peek_dimensions(p_file, &i_w, &i_h);
   guint    u_opens = _fifo_finish(&s_writer);
   g_assert_true(b_ok);
   g_assert_cmpint(i_w, ==, 6);
   g_assert_cmpint(i_h, ==, 3);
   g_assert_cmpuint(u_opens, ==, 2);
   g_object_unref(p_file);
}

/* --- open counting on a regular file ------------------------------------ */

/* A temp file holding the bytes under test plus the shared inotify open
 * counter on it (tests/helpers/open_counter.h explains why the count is
 * exact and why IN_CLOSE is watched too). The count is the only proof
 * from OUTSIDE the loader that gdk-pixbuf was NOT consulted -- the sniff
 * is one open, detect's SOF peek another, and gdk_pixbuf_get_file_info()
 * would be a third. */
typedef struct {
   gchar            *c_path;
   GgtestOpenCounter s_counter;
} OpenCounter;

static void
_open_counter_start(OpenCounter *p_c, const guint8 *p_buf, gsize u_len) {
   p_c->c_path = write_tmp(p_buf, u_len);
   ggtest_open_counter_start(&p_c->s_counter, p_c->c_path);
}

/* The exact number of opens; tears the watch and the temp file down. */
static guint
_open_counter_finish(OpenCounter *p_c) {
   guint u_opens = ggtest_open_counter_finish(&p_c->s_counter);
   unlink(p_c->c_path);
   g_free(p_c->c_path);
   return (u_opens);
}

/* loader_peek_dimensions() on a regular file holding p_jpg: returns the
 * peek's verdict, stores the exact number of opens in *p_opens and asserts
 * the budget. */
static gboolean
_peek_counting_opens(const guint8 *p_jpg, gsize u_len, guint *p_opens) {
   OpenCounter s_counter;
   _open_counter_start(&s_counter, p_jpg, u_len);
   GFile   *p_file = g_file_new_for_path(s_counter.c_path);
   int      i_w = -1, i_h = -1;
   gint64   i_start = g_get_monotonic_time();
   gboolean b_ok    = loader_peek_dimensions(p_file, &i_w, &i_h);
   gdouble  d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
   *p_opens         = _open_counter_finish(&s_counter);
   g_object_unref(p_file);
   g_assert_cmpfloat(d_secs, <, 5.0);
   return (b_ok);
}

/* A JPEG whose SOF declares 65500x65500 has no honest size, and the peek
 * must say so WITHOUT asking gdk-pixbuf: the old code returned a plain
 * FALSE for "oversized" and "SOF not in the prefix" alike and fell through
 * to gdk_pixbuf_get_file_info() -- a glycin sandbox spawn on Fedora >= 41
 * whose 65500x65500 answer was then rejected a second time. Exactly two
 * opens (sniff + SOF peek) prove the third call never happened; that the
 * counter does see an open gdk-pixbuf makes is the control in the test
 * right below. (An earlier version counted FIFO sessions and could pass
 * with 2 even when gdk-pixbuf WAS asked: see the harness comment above.) */
static void
test_oversized_jpeg_peek_skips_pixbuf(void) {
   guint8 jpg[GGAZE_SOF_JPEG_LEN];
   _build_sof_jpeg(jpg, 65500, 65500);
   guint u_opens = 0;
   g_assert_false(_peek_counting_opens(jpg, sizeof(jpg), &u_opens));
   g_assert_cmpuint(u_opens, ==, 2);
}

/* A SOF declaring height 0 (a DNL marker would supply it later) is legal
 * JPEG that detect_jpeg_dims_within_bounds() deliberately lets through, so
 * the peek once returned TRUE with *p_h == 0, and then -- until the review
 * of rn4 -- deferred to gdk-pixbuf's "header parse" for the verdict (a
 * third open). That parse is no header parse on a glycin desktop: it was
 * measured to stall 40 s on a JPEG whose real frame header is huge, and
 * "height 0" is exactly what a decoy ahead of one can declare. So a JPEG
 * the walk does not size is refused, here like everywhere: FALSE in two
 * opens (sniff + walk). The control: a PNG's peek IS gdk-pixbuf's, and
 * the counter sees that open (sniff + gdk-pixbuf = two, where a JPEG's
 * two are sniff + walk). */
static void
test_zero_height_jpeg_peek_is_false(void) {
   guint8 jpg[GGAZE_SOF_JPEG_LEN];
   _build_sof_jpeg(jpg, 6, 0);
   guint u_opens = 0;
   g_assert_false(_peek_counting_opens(jpg, sizeof(jpg), &u_opens));
   g_assert_cmpuint(u_opens, ==, 2);

   g_assert_true(_peek_counting_opens(TINY_PNG, sizeof(TINY_PNG), &u_opens));
   g_assert_cmpuint(u_opens, ==, 2);
}

/* A JPEG with no frame header at all (SOI, an APP0, then zero fill to the
 * end of the file): the walk ends without a size, and the peek refuses it
 * WITHOUT asking gdk-pixbuf -- exactly two opens (sniff + walk). Before
 * rn4 this deferred to gdk-pixbuf's header parse (a third open), on the
 * theory that a file without a frame header cannot hide a large one; the
 * crafted layouts showed "no frame header found" is precisely what a
 * hidden one looks like, so the loader refuses such a file everywhere and
 * the info card does not size what the loader will not load. */
static void
test_sofless_jpeg_peek_refused_without_pixbuf(void) {
   guint8 jpg[64] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F',
                     'I',  'F',  0,    1,    1,    0,    0,   0};
   guint  u_opens = 0;
   g_assert_false(_peek_counting_opens(jpg, sizeof(jpg), &u_opens));
   g_assert_cmpuint(u_opens, ==, 2);
}

/* loader_peek_dimensions() on a temp file holding p_jpg (consumed): the
 * verdict, with the size in *p_w and *p_h and the open count in *p_opens.
 * Like _peek_counting_opens(), which discards the size. */
static gboolean
_peek_dims_counting_opens(GByteArray *p_jpg, int *p_w, int *p_h,
                          guint *p_opens) {
   OpenCounter s_counter;
   _open_counter_start(&s_counter, p_jpg->data, p_jpg->len);
   g_byte_array_unref(p_jpg);
   GFile   *p_file = g_file_new_for_path(s_counter.c_path);
   gboolean b_ok   = loader_peek_dimensions(p_file, p_w, p_h);
   *p_opens        = _open_counter_finish(&s_counter);
   g_object_unref(p_file);
   return (b_ok);
}

/* A frame header behind 80 KiB of APPn segments -- the layout of a camera
 * JPEG with a full-size EXIF preview, failure path C of rn4 -- is sized:
 * 6x3, by the walk alone (two opens: sniff + walk, no gdk-pixbuf). The old
 * peek read a 64 KiB prefix, called this "inconclusive" and refused it, and
 * this test pinned that refusal; 101 of the 601 JPEGs in the local corpus
 * showed "Size unknown (not decodable)" on the info card because of it. */
static void
test_padded_jpeg_peek_is_sized(void) {
   int   i_w = -1, i_h = -1;
   guint u_opens = 0;
   g_assert_true(_peek_dims_counting_opens(ggtest_jpeg_layout_padded_small(),
                                           &i_w, &i_h, &u_opens));
   g_assert_cmpint(i_w, ==, 6);
   g_assert_cmpint(i_h, ==, 3);
   g_assert_cmpuint(u_opens, ==, 2);
}

/* The guard behind the same padding: a huge frame header there is refused
 * for what it declares, still without asking gdk-pixbuf. So are the
 * crafted layouts that used to get a decoy past the peek (A: FF 00; a
 * restart marker ahead of the frame header) or to make it shrug (B: a COM
 * of length 0). */
static void
test_crafted_jpeg_peek_refused(void) {
   GByteArray *p_cases[] = {
      ggtest_jpeg_layout_padded_huge(),
      ggtest_jpeg_layout_ff00_hop(),
      ggtest_jpeg_layout_marker_hop(0xD0),
      ggtest_jpeg_layout_short_len(0xFE, 0),
   };
   for (gsize u = 0; u < G_N_ELEMENTS(p_cases); u++) {
      int   i_w = -1, i_h = -1;
      guint u_opens = 0;
      g_test_message("case %" G_GSIZE_FORMAT, u);
      g_assert_false(
         _peek_dims_counting_opens(p_cases[u], &i_w, &i_h, &u_opens));
      g_assert_cmpuint(u_opens, ==, 2);
   }
}

/* The same files through the thumbnail decode: the honest padded photo
 * comes back as a picture, each crafted one is refused with a G_IO_ERROR before
 * gdk-pixbuf's at-scale decode is reached (budget). In a build with the
 * jpeg backend that is jpeg.c's guard on the loaded bytes, without it
 * loader.c's on the path: one verdict either way. */
static void
test_crafted_jpeg_scaled(void) {
   GByteArray *p_cases[] = {
      ggtest_jpeg_layout_padded_small(),
      ggtest_jpeg_layout_padded_huge(),
      ggtest_jpeg_layout_ff00_hop(),
      ggtest_jpeg_layout_marker_hop(0xD0),
      ggtest_jpeg_layout_short_len(0xFE, 0),
   };
   for (gsize u = 0; u < G_N_ELEMENTS(p_cases); u++) {
      gchar *c_path = write_tmp(p_cases[u]->data, p_cases[u]->len);
      g_byte_array_unref(p_cases[u]);
      GFile     *p_file  = g_file_new_for_path(c_path);
      GError    *p_err   = NULL;
      gint64     i_start = g_get_monotonic_time();
      GdkPixbuf *p_pix   = loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err);
      gdouble    d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
      g_test_message("case %" G_GSIZE_FORMAT, u);
      if (u == 0) {
         g_assert_no_error(p_err);
         g_assert_nonnull(p_pix);
         g_assert_cmpint(gdk_pixbuf_get_width(p_pix), ==, 6);
         g_assert_cmpint(gdk_pixbuf_get_height(p_pix), ==, 3);
         g_object_unref(p_pix);
      } else {
         g_assert_null(p_pix);
         g_assert_nonnull(p_err);
         g_assert_cmpuint(p_err->domain, ==, (guint)G_IO_ERROR);
         g_clear_error(&p_err);
      }
      g_assert_cmpfloat(d_secs, <, 5.0);
      g_object_unref(p_file);
      unlink(c_path);
      g_free(c_path);
   }
}

/* The layouts of rn4's review (tests/helpers/jpeg_layouts.h): a frame
 * header of a kind zune-jpeg skips (lossless C3) as a 16x16 decoy ahead of
 * the huge baseline one -- declaring a height, or 0 for "it comes later" --
 * and an APP0 of length 6, which zune-jpeg reads one byte past. Each was
 * admitted as 16x16 and stalled the decode for 25 s and more; the
 * height-0 decoy sent the info card's peek to gdk_pixbuf_get_file_info(),
 * which stalled as well. All three entry points refuse each within the
 * budget: the two decodes as "no frame header" (INVALID_DATA), the peek
 * in exactly two opens -- the sniff and the walk, never gdk-pixbuf. In a
 * build with the jpeg backend the decodes are jpeg.c's guard, without it
 * pixbuf.c's and loader.c's: one verdict either way. */
static void
test_decoy_jpeg_refused_everywhere(void) {
   GByteArray *p_cases[] = {
      ggtest_jpeg_layout_sof_decoy(0xC3, 16, 16),
      ggtest_jpeg_layout_sof_decoy(0xC3, 16, 0),
      ggtest_jpeg_layout_app0_len6(),
   };
   const char *c_names[] = {"SOF3 decoy", "SOF3 decoy, height 0", "APP0 len 6"};
   for (gsize u = 0; u < G_N_ELEMENTS(p_cases); u++) {
      OpenCounter s_counter;
      GError     *p_err = NULL;
      _open_counter_start(&s_counter, p_cases[u]->data, p_cases[u]->len);
      g_assert_false(
         _bounded_call(c_names[u], ENTRY_PEEK, s_counter.c_path, &p_err));
      g_assert_cmpuint(_open_counter_finish(&s_counter), ==, 2);

      gchar *c_path = write_tmp(p_cases[u]->data, p_cases[u]->len);
      g_byte_array_unref(p_cases[u]);
      for (EntryPoint e = ENTRY_LOAD; e <= ENTRY_SCALED; e++) {
         g_assert_false(_bounded_call(c_names[u], e, c_path, &p_err));
         g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
         g_clear_error(&p_err);
      }
      unlink(c_path);
      g_free(c_path);
   }
}

/* A JPEG the SNIFFER does not name one: an SOI, a stray 00, then a stream
 * declaring 65500x65500 (jpeg_layouts.h), in a file called .jpg. libjpeg
 * skips the stray byte and glycin goes by the name, so every decoder
 * behind gdk-pixbuf reads the huge frame header. The two decodes walked
 * such a file already (their guards start at the SOI); the info card's
 * peek went by the sniff, handed it to gdk_pixbuf_get_file_info() and
 * stalled there for 60 s. All three refuse it now, the peek in two opens
 * (sniff + walk). */
static void
test_stray_byte_jpeg_refused_everywhere(void) {
   GByteArray *p_jpg = ggtest_jpeg_layout_stray_byte_huge();
   g_assert_cmpint(detect_format(p_jpg->data, p_jpg->len), ==,
                   GGAZE_FMT_UNKNOWN);
   gchar *c_path = write_tmp_as("ggaze-XXXXXX.jpg", p_jpg->data, p_jpg->len);
   g_byte_array_unref(p_jpg);

   GgtestOpenCounter s_counter;
   GError           *p_err = NULL;
   ggtest_open_counter_start(&s_counter, c_path);
   g_assert_false(_bounded_call("SOI + stray", ENTRY_PEEK, c_path, &p_err));
   g_assert_cmpuint(ggtest_open_counter_finish(&s_counter), ==, 2);
   for (EntryPoint e = ENTRY_LOAD; e <= ENTRY_SCALED; e++) {
      g_assert_false(_bounded_call("SOI + stray", e, c_path, &p_err));
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
      g_clear_error(&p_err);
   }
   unlink(c_path);
   g_free(c_path);
}

/* --- the pixbuf backend on a GFile served from memory ------------------ */

/* The backend's post-read cancel check (pixbuf.c: "last chance to honour a
 * superseded load") has a TRUE branch only a cancel that lands AFTER the
 * read's own pre-read check can reach -- i.e. while the final read() is in
 * flight. A cancel from another thread hits that window by luck; the
 * memory-served GFile (tests/helpers/mem_file.c) hits it every time by
 * cancelling from inside the stream's read_fn as it reports EOF. Control
 * first: unarmed, the file decodes as 1x1, which proves the stream path
 * is real and that a load is two opens (sniff, then backend). Then armed
 * on the fourth open overall -- the armed load's SECOND, so the
 * dispatcher's sniff (its first) passes untouched and it is the backend's
 * g_file_load_contents() that returns success on a GCancellable cancelled
 * meanwhile: the only place left to notice is the check under test, and
 * the verdict must be G_IO_ERROR_CANCELLED with nothing decoded. */
static void
test_cancel_between_read_and_decode(void) {
   if (!_pixbuf_module_usable("gif")) {
      return;
   }
   GFile      *p_file = ggtest_mem_file_new(TINY_GIF, sizeof(TINY_GIF));
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 1);
   g_assert_cmpuint(ggtest_mem_file_opens(p_file), ==, 2);
   g_object_unref(p_tex);

   GCancellable *p_cancel = g_cancellable_new();
   ggtest_mem_file_cancel_at_eof(p_file, p_cancel, 4);
   p_tex = loader_load(p_file, p_cancel, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
   g_assert_true(g_cancellable_is_cancelled(p_cancel));
   g_assert_cmpuint(ggtest_mem_file_opens(p_file), ==, 4);
   g_error_free(p_err);
   g_object_unref(p_cancel);
   g_object_unref(p_file);
}

/* The dispatcher's sniff and the backend's read are two opens, so the
 * backend re-runs the gate on the bytes it actually loaded (pixbuf.c
 * _pixbuf_bytes_decodable()): called DIRECTLY -- as a swap of the file
 * between the two opens would in effect call it -- with a truncated JXL
 * and with nothing, it must refuse with the gate's INVALID_DATA and never
 * reach the GdkPixbufLoader (budget). */
static void
test_backend_regates_loaded_bytes(void) {
   const guint8 jxl[] = {0xFF, 0x0A, 0x10, 0x00};
   const struct {
      const char   *c_name;
      const guint8 *p_buf;
      gsize         u_len;
   } vecs[] = {
      {"truncated JXL", jxl, sizeof(jxl)},
      {"empty", jxl, 0},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(vecs); u++) {
      g_test_message("%s", vecs[u].c_name);
      GFile      *p_file  = ggtest_mem_file_new(vecs[u].p_buf, vecs[u].u_len);
      gint64      i_start = g_get_monotonic_time();
      GError     *p_err   = NULL;
      GdkTexture *p_tex   = pixbuf_backend.load(p_file, NULL, &p_err);
      gdouble     d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
      g_assert_null(p_tex);
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
      g_assert_cmpfloat(d_secs, <, 5.0);
      g_error_free(p_err);
      g_object_unref(p_file);
   }
}

/* The re-gate is exact only if it refuses a JXL in EVERY build. Without
 * libjxl the not-built-in rule does; with libjxl loader_sniff_bytes()
 * admits a JXL (the jxl backend decodes complete ones), so the fallback
 * must also refuse what a specific backend claims -- or a garbage JXL
 * swapped in between the dispatcher's sniff and the backend's read reaches
 * the GdkPixbufLoader and, on a glycin desktop, hangs it (measured:
 * forever). pixbuf_backend.load is called DIRECTLY with JXLs long enough
 * to clear the length gate -- garbage, and the smallest real codestream
 * and container, so the refusal is shown to be the gate's and not a
 * decoder's verdict -- and must fail with the dispatch rule's error
 * (libjxl) or the not-built-in one (no libjxl), within the budget. Before
 * the dispatch rule the garbage vector hung this test in the full build. */
static void
test_fallback_refuses_jxl_in_every_build(void) {
   guint8 garbage[60] = {0xFF, 0x0A};
   const struct {
      const char   *c_name;
      const guint8 *p_buf;
      gsize         u_len;
   } vecs[] = {
      {"garbage 60-byte codestream", garbage, sizeof(garbage)},
      {"smallest real codestream", TINY_JXL_CODESTREAM,
       sizeof(TINY_JXL_CODESTREAM)},
      {"smallest real container", TINY_JXL_CONTAINER,
       sizeof(TINY_JXL_CONTAINER)},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(vecs); u++) {
      g_test_message("%s", vecs[u].c_name);
      GFile      *p_file  = ggtest_mem_file_new(vecs[u].p_buf, vecs[u].u_len);
      gint64      i_start = g_get_monotonic_time();
      GError     *p_err   = NULL;
      GdkTexture *p_tex   = pixbuf_backend.load(p_file, NULL, &p_err);
      gdouble     d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
      g_assert_null(p_tex);
      g_assert_cmpfloat(d_secs, <, 5.0);
#if GGAZE_HAVE_JXL
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_BUSY);
      g_assert_nonnull(strstr(p_err->message, "changed while loading"));
      g_assert_nonnull(strstr(p_err->message, "JXL"));
#else
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
      g_assert_nonnull(strstr(p_err->message, "not built in"));
#endif
      g_error_free(p_err);
      g_object_unref(p_file);
   }
}

/* loader_sniff_bytes_for_fallback() on its own: the plain gate first (a
 * truncated JXL is INVALID_DATA, as before), then the dispatch rule --
 * bytes a specific backend of THIS build claims are refused with BUSY
 * and the status-line message naming the format, bytes only gdk-pixbuf
 * decodes pass. JPEG is the
 * build-dependent probe: refused with the jpeg backend, accepted without
 * it (there the fallback IS the JPEG decoder). PNG passes in every build. */
static void
test_fallback_gate_follows_dispatch(void) {
   const guint8 jxl4[] = {0xFF, 0x0A, 0x10, 0x00};
   GError      *p_err  = NULL;
   g_assert_false(loader_sniff_bytes_for_fallback(jxl4, sizeof(jxl4), &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_clear_error(&p_err);

   g_assert_true(
      loader_sniff_bytes_for_fallback(TINY_PNG, sizeof(TINY_PNG), &p_err));
   g_assert_no_error(p_err);

   gboolean b_jpeg =
      loader_sniff_bytes_for_fallback(TINY_JPEG, sizeof(TINY_JPEG), &p_err);
#if GGAZE_HAVE_JPEG
   g_assert_false(b_jpeg);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_BUSY);
   g_assert_cmpstr(p_err->message, ==,
                   "JPEG file changed while loading; try again");
   g_clear_error(&p_err);
#else
   g_assert_true(b_jpeg);
   g_assert_no_error(p_err);
#endif
}

/* loader_sniff_bytes() promises p_err on every FALSE (loader.h), the
 * caller-bug case included: a NULL buffer with a length is refused with
 * G_IO_ERROR_INVALID_ARGUMENT, not a silent FALSE -- and not a critical
 * either, which under g_test's fatal-criticals would have aborted here. A
 * NULL buffer with NO length is simply the empty file (INVALID_DATA). */
static void
test_sniff_bytes_null_buffer_is_invalid_argument(void) {
   GError *p_err = NULL;
   g_assert_false(loader_sniff_bytes(NULL, 4, NULL, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
   g_clear_error(&p_err);
   g_assert_false(loader_sniff_bytes(NULL, 0, NULL, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_clear_error(&p_err);
   /* p_err may be NULL: still FALSE, still no critical. */
   g_assert_false(loader_sniff_bytes(NULL, 4, NULL, NULL));
}

/* The loader's own "the read itself failed" exits, which no disk in a
 * test reaches: the memory-served GFile fails every read on the Nth open.
 * Open one is the dispatcher's sniff (loader.c _read_header(): the error
 * is propagated as -1 and nothing is dispatched -- one open in total);
 * open three, on the re-armed file, is the next load's second open, the
 * pixbuf backend's g_file_load_contents() (its own error exit; the sniff
 * before it passed). Both surface the helper's error message unchanged,
 * so nothing in between wrapped or swallowed it. */
static void
test_read_failure_is_reported(void) {
   GFile *p_file = ggtest_mem_file_new(TINY_GIF, sizeof(TINY_GIF));
   ggtest_mem_file_fail_read(p_file, 1);
   GError     *p_err = NULL;
   GdkTexture *p_tex = loader_load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED);
   g_assert_cmpstr(p_err->message, ==, GGTEST_MEM_FILE_READ_ERROR);
   g_assert_cmpuint(ggtest_mem_file_opens(p_file), ==, 1);
   g_clear_error(&p_err);

   ggtest_mem_file_fail_read(p_file, 3);
   p_tex = loader_load(p_file, NULL, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED);
   g_assert_cmpstr(p_err->message, ==, GGTEST_MEM_FILE_READ_ERROR);
   g_assert_cmpuint(ggtest_mem_file_opens(p_file), ==, 3);
   g_clear_error(&p_err);
   g_object_unref(p_file);
}

/* loader_load_pixbuf_scaled() decodes by PATH (gdk_pixbuf_new_from_file_
 * at_scale), so a GFile without one is refused -- after the sniff, which
 * the memory-served file passes, so it is this exit and not the gate's
 * that answers (one open: the sniff), with a G_IO_ERROR_FAILED that names
 * the reason. */
static void
test_scaled_refuses_non_local_file(void) {
   GFile     *p_file = ggtest_mem_file_new(TINY_PNG, sizeof(TINY_PNG));
   GError    *p_err  = NULL;
   GdkPixbuf *p_pix  = loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err);
   g_assert_null(p_pix);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED);
   g_assert_nonnull(strstr(p_err->message, "non-local"));
   g_assert_cmpuint(ggtest_mem_file_opens(p_file), ==, 1);
   g_error_free(p_err);
   g_object_unref(p_file);
}

/* pixbuf_util_decode_bytes()'s write-failure exit. A GdkPixbufLoader
 * matches a module once it holds enough header (its 4 KiB sniff buffer);
 * fed MORE than that with no recognisable signature, the write itself
 * fails (GDK_PIXBUF_ERROR_UNKNOWN_TYPE), where a shorter unrecognised
 * buffer fails only at close (test_one_byte_file goes that way). That exit
 * must still close the loader (gdk-pixbuf warns about an unclosed one at
 * finalize, fatal under g_test) and report the write's error. Bytes with
 * no signature are not constrained by the gate, so the verdict really is
 * gdk-pixbuf's. */
static void
test_decode_bytes_fails_at_write_on_unrecognised(void) {
   const gsize u_len = 5000;
   guint8     *p_buf = g_malloc(u_len);
   memset(p_buf, 'x', u_len);
   GError    *p_err = NULL;
   GdkPixbuf *p_pix = pixbuf_util_decode_bytes(p_buf, u_len, &p_err);
   g_assert_null(p_pix);
   g_assert_error(p_err, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_UNKNOWN_TYPE);
   g_error_free(p_err);
   g_free(p_buf);
}

/* loader_load_async()/loader_load_finish(): the GTask wrapper the window
 * uses, driven to completion on a main loop. A progress callback is passed
 * so the ProgressPair path is exercised; the pixbuf backend has no
 * progressive load, so it is never called. */
static void
_async_done_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   GAsyncResult **pp_out = (GAsyncResult **)p_data;
   *pp_out               = g_object_ref(p_res);
}

static void
_never_progress_cb(GdkTexture *p_partial, gpointer p_data) {
   (void)p_partial;
   (void)p_data;
   g_assert_not_reached();
}

static GdkTexture *
_load_async_sync(GFile *p_file, GError **p_err) {
   GAsyncResult *p_res = NULL;
   loader_load_async(p_file, NULL, _never_progress_cb, NULL, _async_done_cb,
                     &p_res);
   while (p_res == NULL) {
      g_main_context_iteration(NULL, TRUE);
   }
   GdkTexture *p_tex = loader_load_finish(p_res, p_err);
   g_object_unref(p_res);
   return (p_tex);
}

static void
test_load_async(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar      *c_path = g_build_filename(c_dir, "small.png", NULL);
   GFile      *p_file = g_file_new_for_path(c_path);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = _load_async_sync(p_file, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 5);
   g_object_unref(p_tex);
   g_object_unref(p_file);
   g_free(c_path);

   /* The failure path carries the sniff's error through the task. */
   gchar *c_empty = write_tmp((const guint8 *)"", 0);
   p_file         = g_file_new_for_path(c_empty);
   p_tex          = _load_async_sync(p_file, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_error_free(p_err);
   g_object_unref(p_file);
   unlink(c_empty);
   g_free(c_empty);
}

/* The thumbnail (loader_load_pixbuf_scaled) and info (loader_peek_
 * dimensions) entry points hand a PATH to gdk-pixbuf, so they need the
 * same gate as the full load or a truncated JXL stalls the thumbnail pool
 * and the info worker instead of the large view. */
static void
test_truncated_thumbnail_and_peek(void) {
   const guint8 h[]     = {0xFF, 0x0A, 0x10, 0x00};
   gchar       *c_path  = write_tmp(h, G_N_ELEMENTS(h));
   GFile       *p_file  = g_file_new_for_path(c_path);
   gint64       i_start = g_get_monotonic_time();
   GError      *p_err   = NULL;
   GdkPixbuf   *p_pix   = loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err);
   g_assert_null(p_pix);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_error_free(p_err);
   int i_w = -1, i_h = -1;
   g_assert_false(loader_peek_dimensions(p_file, &i_w, &i_h));
   gdouble d_secs = (g_get_monotonic_time() - i_start) / 1e6;
   g_assert_cmpfloat(d_secs, <, 5.0);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);
}

/* The gate must not turn away real files on the path-based entry points:
 * a fixture PNG still thumbnails and still reports its stored size. */
static void
test_thumbnail_and_peek_still_work(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar     *c_path = g_build_filename(c_dir, "small.png", NULL);
   GFile     *p_file = g_file_new_for_path(c_path);
   GError    *p_err  = NULL;
   GdkPixbuf *p_pix  = loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_pix);
   /* A picture that fits the box comes back at its own size (xn4; the
    * scaled decode used to enlarge it to fill the box). */
   g_assert_cmpint(gdk_pixbuf_get_width(p_pix), ==, 5);
   g_assert_cmpint(gdk_pixbuf_get_height(p_pix), ==, 2);
   g_object_unref(p_pix);
   int i_w = 0, i_h = 0;
   g_assert_true(loader_peek_dimensions(p_file, &i_w, &i_h));
   g_assert_cmpint(i_w, ==, 5);
   g_assert_cmpint(i_h, ==, 2);
   g_object_unref(p_file);
   g_free(c_path);
}

/* Locate the baseline SOF0 marker (0xFF 0xC0) in a JPEG byte buffer and
 * overwrite its declared height/width with 65500 (0xFFDC), the largest
 * value libjpeg's own JPEG_MAX_DIMENSION check still accepts at header-read
 * time. Mirrors tests/test_loader_jpeg.c's _patch_sof_dims_huge and
 * tests/test_detect.c's local copy (kept separate per test binary rather
 * than shared, matching this suite's existing helper-per-file convention). */
static void
_patch_sof_dims_huge(guint8 *p_buf, gsize u_len) {
   for (gsize u = 0; u + 8 < u_len; u++) {
      if (p_buf[u] == 0xff && p_buf[u + 1] == 0xc0) {
         p_buf[u + 5] = 0xff;
         p_buf[u + 6] = 0xdc;
         p_buf[u + 7] = 0xff;
         p_buf[u + 8] = 0xdc;
         return;
      }
   }
   g_assert_not_reached();
}

static void
test_oversized_jpeg(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar  *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   guint8 *p_buf  = NULL;
   gsize   u_len  = 0;
   g_assert_true(g_file_get_contents(c_path, (gchar **)&p_buf, &u_len, NULL));
   g_free(c_path);
   _patch_sof_dims_huge(p_buf, u_len);

   gint64      i_start = g_get_monotonic_time();
   GError     *p_err   = NULL;
   GdkTexture *p_tex   = load_bytes(p_buf, u_len, &p_err);
   gdouble     d_secs  = (g_get_monotonic_time() - i_start) / 1e6;
   g_free(p_buf);

   g_assert_null(p_tex);
   g_assert_nonnull(p_err);
   g_assert_cmpuint(p_err->domain, ==, (guint)G_IO_ERROR);
   g_error_free(p_err);
   /* Pre-fix this call observed a ~28s stall; 5s leaves generous headroom
    * above the microsecond-scale header peek while still catching a
    * regression back to the GdkPixbuf-driven stall long before any CI
    * per-test timeout would. */
   g_assert_cmpfloat(d_secs, <, 5.0);
}

/* --- the dimension cap on the GdkPixbuf fallback (task sn4) -------------
 *
 * detect.h's caps apply to every decoder, but the fallback only checked a
 * JPEG's declared size: a 12 KB PNG declaring 10001x10001 loaded as a
 * 100-megapixel texture (718 MB RSS), over the cap the info card refuses
 * the same file for. The fallback now reads the size a PNG, GIF or WebP
 * header declares before any decoder runs, and checks whatever a decoder
 * handed back before it becomes a texture.
 *
 * Its review found three things these tests now pin: the first tests
 * could not tell the header guard from the check behind the decode (same
 * error code; _refused_by() goes by the message); a GIF's frames are not
 * bounded by the logical screen in its header (a 35-byte file, 30 s); and
 * loader_peek_dimensions() had no guard at all, although its
 * gdk_pixbuf_get_file_info() is a decoder run on a glycin desktop. */

/* Append one PNG chunk (length, type, data, CRC) to p_out. */
static void
_png_append_chunk(GByteArray *p_out, const char *c_type, const guint8 *p_data,
                  guint32 u_len) {
   guint32 u_be = GUINT32_TO_BE(u_len);
   g_byte_array_append(p_out, (const guint8 *)&u_be, 4);
   g_byte_array_append(p_out, (const guint8 *)c_type, 4);
   guint32 u_crc =
      streamread_crc32(STREAMREAD_CRC32_INIT, (const guint8 *)c_type, 4);
   if (u_len > 0) {
      g_byte_array_append(p_out, p_data, u_len);
      u_crc = streamread_crc32(u_crc, p_data, u_len);
   }
   u_be = GUINT32_TO_BE(u_crc ^ STREAMREAD_CRC32_INIT);
   g_byte_array_append(p_out, (const guint8 *)&u_be, 4);
}

/* The zlib stream of u_rows scanlines of u_row_len zero bytes each (the
 * filter byte included): megabytes of zeros deflate to kilobytes. */
static GBytes *
_deflate_zero_rows(guint u_rows, guint u_row_len) {
   GOutputStream *p_mem = g_memory_output_stream_new_resizable();
   GConverter    *p_z =
      G_CONVERTER(g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB, -1));
   GOutputStream *p_out = g_converter_output_stream_new(p_mem, p_z);
   guint8        *p_row = g_malloc0(u_row_len);
   for (guint u = 0; u < u_rows; u++) {
      g_assert_true(
         g_output_stream_write_all(p_out, p_row, u_row_len, NULL, NULL, NULL));
   }
   g_assert_true(g_output_stream_close(p_out, NULL, NULL));
   GBytes *p_bytes =
      g_memory_output_stream_steal_as_bytes(G_MEMORY_OUTPUT_STREAM(p_mem));
   g_free(p_row);
   g_object_unref(p_out);
   g_object_unref(p_z);
   g_object_unref(p_mem);
   return (p_bytes);
}

/* A complete, valid u_w x u_h 1-bit greyscale PNG of zeros (caller
 * unrefs): what the review's probe was, 12 KB for 10001x10001. */
static GByteArray *
_build_png_1bit(guint32 u_w, guint32 u_h) {
   const guint8 sig[]  = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
   guint8       ihdr[] = {0, 0, 0, 0, 0, 0, 0, 0, 1 /* depth */, 0 /* grey */,
                          0, 0, 0};
   guint32      u_be   = GUINT32_TO_BE(u_w);
   memcpy(ihdr, &u_be, 4);
   u_be = GUINT32_TO_BE(u_h);
   memcpy(ihdr + 4, &u_be, 4);
   GBytes     *p_idat = _deflate_zero_rows(u_h, 1 + (u_w + 7) / 8);
   GByteArray *p_png  = g_byte_array_new();
   g_byte_array_append(p_png, sig, sizeof(sig));
   _png_append_chunk(p_png, "IHDR", ihdr, sizeof(ihdr));
   _png_append_chunk(p_png, "IDAT", g_bytes_get_data(p_idat, NULL),
                     (guint32)g_bytes_get_size(p_idat));
   _png_append_chunk(p_png, "IEND", NULL, 0);
   g_bytes_unref(p_idat);
   return (p_png);
}

/* One entry point's refusal of the file at c_path, bounded: nothing came
 * back, and -- for the two decodes -- the error is the cap's
 * (G_IO_ERROR_NOT_SUPPORTED) and its message begins with c_prefix. The
 * prefix is what tells WHICH check refused: every one of them ends in
 * detect_dims_within_bounds() and so in the same error code, but the
 * header guards name the format ("PNG: ", "GIF: ", "GIF frame: ",
 * "WebP: "), the check on a decoded pixbuf says "decoded image: " and the
 * fit-to-size decode's size callback "image: ". The first version of
 * these tests asserted the code alone and kept passing with both header
 * guards removed: the pixbuf check refused the 10001x10001 PNG with the
 * same code, after decoding all of it (sn4 review). Returns the number
 * of times the call opened the file. */
static guint
_refused_by(const char *c_what, EntryPoint e_entry, const gchar *c_path,
            const char *c_prefix) {
   GgtestOpenCounter s_counter;
   GError           *p_err = NULL;
   ggtest_open_counter_start(&s_counter, c_path);
   gboolean b_got   = _bounded_call(c_what, e_entry, c_path, &p_err);
   guint    u_opens = ggtest_open_counter_finish(&s_counter);
   g_test_message("%s: %s(): %s", c_what, ENTRY_NAMES[e_entry],
                  p_err != NULL ? p_err->message : "(no error out)");
   g_assert_false(b_got);
   if (e_entry != ENTRY_PEEK) {
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
      g_assert_true(g_str_has_prefix(p_err->message, c_prefix));
      g_clear_error(&p_err);
   }
   return (u_opens);
}

/* A valid 10001x10001 1-bit PNG, the first review's probe: 100 020 001
 * pixels, just over GGAZE_IMAGE_MAX_PIXELS with both sides far under the
 * per-side cap, in 12 KB. Without a header guard it decodes (some 700 MB,
 * briefly). */
static GByteArray *
_over_cap_png_pixels(void) {
   GByteArray *p_png = _build_png_1bit(10001, 10001);
   g_assert_cmpuint(p_png->len, <, 64 * 1024);
   return (p_png);
}

/* A PNG with one side over the per-side cap and next to no pixels. */
static GByteArray *
_over_cap_png_side(void) {
   return (_build_png_1bit(GGAZE_IMAGE_MAX_SIDE + 1, 1));
}

/* tests/helpers/tiny_images.h's real 1x1 GIF with its logical screen
 * patched to 20000x20000 (0x4E20, little-endian); its one frame stays
 * 1x1. glycin does not come back from it for 45 s. */
static GByteArray *
_over_cap_gif_screen(void) {
   GByteArray *p_gif = g_byte_array_new();
   g_byte_array_append(p_gif, TINY_GIF, sizeof(TINY_GIF));
   p_gif->data[6] = p_gif->data[8] = 0x20;
   p_gif->data[7] = p_gif->data[9] = 0x4E;
   return (p_gif);
}

/* The second review's probe, 35 bytes: a 1x1 logical screen, a 2-entry
 * colour table and ONE frame of 60000x60000 (0xEA60). The screen is
 * honest, so the header guard has nothing to refuse; glycin sizes its
 * work off the frame and takes 30 s. */
static GByteArray *
_over_cap_gif_frame(void) {
   const guint8 gif[] = {'G',  'I',  'F',  '8',  '9',  'a',  0x01, 0x00, 0x01,
                         0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF,
                         0xFF, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x60, 0xEA, 0x60,
                         0xEA, 0x00, 0x02, 0x02, 0x44, 0x01, 0x00, 0x3B};
   GByteArray  *p_gif = g_byte_array_new();
   g_byte_array_append(p_gif, gif, sizeof(gif));
   g_assert_cmpuint(p_gif->len, ==, 35);
   return (p_gif);
}

/* The real 1x1 lossy WebP, its VP8 frame patched to 16383x16383 (14 bits
 * each). */
static GByteArray *
_over_cap_webp_lossy(void) {
   GByteArray *p_webp = g_byte_array_new();
   g_byte_array_append(p_webp, TINY_WEBP_LOSSY, sizeof(TINY_WEBP_LOSSY));
   g_assert_cmpmem(p_webp->data + 12, 4, "VP8 ", 4);
   p_webp->data[26] = p_webp->data[28] = 0xFF;
   p_webp->data[27] = p_webp->data[29] = 0x3F;
   return (p_webp);
}

/* The real 1x1 lossless WebP, width - 1 and height - 1 (14 bits each)
 * patched to the maximum: 16384x16384. */
static GByteArray *
_over_cap_webp_lossless(void) {
   GByteArray *p_webp = g_byte_array_new();
   g_byte_array_append(p_webp, TINY_WEBP_LOSSLESS, sizeof(TINY_WEBP_LOSSLESS));
   g_assert_cmpmem(p_webp->data + 12, 4, "VP8L", 4);
   p_webp->data[21] = p_webp->data[22] = p_webp->data[23] = 0xFF;
   p_webp->data[24] |= 0x0F;
   return (p_webp);
}

/* A file whose HEADER declares more than the caps, and what refusing it
 * before any decoder looks like from outside. */
typedef struct {
   const char *c_name;             /* the test path's last element */
   GByteArray *(*fn_build)(void);  /* the file (caller unrefs) */
   const char *c_prefix;           /* how the guard's message begins */
   guint       u_whole_file_reads; /* 1 when the guard reads the file */
} OverCapCase;

static const OverCapCase OVER_CAP_CASES[] = {
   {"png_pixels", _over_cap_png_pixels, "PNG: ", 0},
   {"png_side", _over_cap_png_side, "PNG: ", 0},
   {"gif_screen", _over_cap_gif_screen, "GIF: ", 0},
   {"gif_frame", _over_cap_gif_frame, "GIF frame: ", 1},
   {"webp_lossy", _over_cap_webp_lossy, "WebP: ", 0},
   {"webp_lossless", _over_cap_webp_lossless, "WebP: ", 0},
};

/* Each case of OVER_CAP_CASES, a test of its own (so one that fails does
 * not hide the ones behind it: the two WebP cases were never reached
 * while the GIF one hung), through all three entry points:
 *   - loader_load(): refused by the header guard's own message, in two
 *     opens (the sniff, the backend's read);
 *   - loader_load_pixbuf_scaled(): the same message, and the decode never
 *     opened the file -- two opens, the sniff and the JPEG walk every
 *     file gets, plus the guard's own read where it needs the whole file
 *     (a GIF's frames);
 *   - loader_peek_dimensions(): FALSE, and gdk_pixbuf_get_file_info()
 *     never opened the file -- the sniff alone, plus that read.
 * Every call is bounded, so a guard that is missing fails here in a
 * second instead of stalling in a decoder. No gdk-pixbuf module is needed
 * for a refusal. */
static void
test_oversized_header_refused(gconstpointer p_data) {
   const OverCapCase *p_case = (const OverCapCase *)p_data;
   GByteArray        *p_img  = p_case->fn_build();
   gchar             *c_path = write_tmp(p_img->data, p_img->len);
   g_byte_array_unref(p_img);

   guint u_opens =
      _refused_by(p_case->c_name, ENTRY_LOAD, c_path, p_case->c_prefix);
   g_assert_cmpuint(u_opens, ==, 2);
   u_opens =
      _refused_by(p_case->c_name, ENTRY_SCALED, c_path, p_case->c_prefix);
   g_assert_cmpuint(u_opens, ==, 2 + p_case->u_whole_file_reads);
   u_opens = _refused_by(p_case->c_name, ENTRY_PEEK, c_path, NULL);
   g_assert_cmpuint(u_opens, ==, 1 + p_case->u_whole_file_reads);

   unlink(c_path);
   g_free(c_path);
}

/* Negative: the cap is not an off-by-one on honest pictures. A PNG exactly
 * GGAZE_IMAGE_MAX_SIDE wide (and one pixel high) is within both caps and
 * loads at its size. */
static void
test_png_at_side_cap_loads(void) {
   GByteArray *p_png = _build_png_1bit(GGAZE_IMAGE_MAX_SIDE, 1);
   GError     *p_err = NULL;
   GdkTexture *p_tex = load_bytes(p_png->data, p_png->len, &p_err);
   g_byte_array_unref(p_png);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, GGAZE_IMAGE_MAX_SIDE);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 1);
   g_object_unref(p_tex);
}

static void _assert_scaled_size(const char *c_path, int i_max_px, int i_w,
                                int i_h); /* below */

/* LSB-first bit packer for GIF's LZW codes: appends u_bits of u_code to
 * p_out, carrying the unfinished byte in *p_acc / *p_fill. */
static void
_gif_put_code(GByteArray *p_out, guint *p_acc, guint *p_fill, guint u_code,
              guint u_bits) {
   *p_acc |= u_code << *p_fill;
   *p_fill += u_bits;
   while (*p_fill >= 8) {
      guint8 u_byte = (guint8)(*p_acc & 0xFF);
      g_byte_array_append(p_out, &u_byte, 1);
      *p_acc >>= 8;
      *p_fill -= 8;
   }
}

/* A complete, valid GIF of u_w x 1 pixels of colour 0 (u_w even; caller
 * unrefs). The pixel data is "uncompressed" LZW: with a minimum code size
 * of 2 a clear code (4) and two literals stay at three bits a code for
 * ever, so every decoder reads the same thing. 32768 pixels are 18 KB. */
static GByteArray *
_build_gif_row(guint u_w) {
   GByteArray *p_gif = g_byte_array_new();
   GByteArray *p_lzw = g_byte_array_new();
   guint       u_acc = 0, u_fill = 0;

   /* Signature, a 0x1 screen (patched below) with a 2-entry colour table,
    * one image descriptor of 0x1 at (0, 0), LZW minimum code size 2. */
   const guint8 head[] = {
      'G', 'I',  'F',  '8',  '9',  'a', 0, 0, 1, 0, 0x80, 0, 0, 0, 0,
      0,   0xFF, 0xFF, 0xFF, 0x2C, 0,   0, 0, 0, 0, 0,    1, 0, 0, 0x02};

   g_assert_cmpuint(u_w % 2, ==, 0);
   g_byte_array_append(p_gif, head, sizeof(head));
   p_gif->data[6] = p_gif->data[24] = (guint8)(u_w & 0xFF);
   p_gif->data[7] = p_gif->data[25] = (guint8)(u_w >> 8);
   for (guint u = 0; u < u_w / 2; u++) {
      _gif_put_code(p_lzw, &u_acc, &u_fill, 4, 3); /* clear */
      _gif_put_code(p_lzw, &u_acc, &u_fill, 0, 3);
      _gif_put_code(p_lzw, &u_acc, &u_fill, 0, 3);
   }
   _gif_put_code(p_lzw, &u_acc, &u_fill, 5, 3); /* end of information */
   _gif_put_code(p_lzw, &u_acc, &u_fill, 0, 7); /* flush the last byte */
   for (guint u = 0; u < p_lzw->len; u += 255) {
      guint8 u_n = (guint8)MIN(255u, p_lzw->len - u);
      g_byte_array_append(p_gif, &u_n, 1);
      g_byte_array_append(p_gif, p_lzw->data + u, u_n);
   }
   g_byte_array_append(p_gif, (const guint8 *)"\x00\x3B", 2);
   g_byte_array_unref(p_lzw);
   return (p_gif);
}

/* Negative, for the GIF guards: a GIF exactly GGAZE_IMAGE_MAX_SIDE wide
 * (screen and frame alike) is within the caps and comes back at its size
 * from all three entry points; so does the 8x6 animated fixture from the
 * peek, whose four frames the guard walks. */
static void
test_gif_at_side_cap_loads(void) {
   if (!_pixbuf_module_usable("gif")) {
      return;
   }
   GByteArray *p_gif  = _build_gif_row(GGAZE_IMAGE_MAX_SIDE);
   gchar      *c_path = write_tmp(p_gif->data, p_gif->len);
   g_byte_array_unref(p_gif);
   GFile      *p_file = g_file_new_for_path(c_path);
   GError     *p_err  = NULL;
   GdkTexture *p_tex  = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, GGAZE_IMAGE_MAX_SIDE);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 1);
   g_object_unref(p_tex);
   _assert_scaled_size(c_path, 128, 128, 1);
   int i_w = 0, i_h = 0;
   g_assert_true(loader_peek_dimensions(p_file, &i_w, &i_h));
   g_assert_cmpint(i_w, ==, GGAZE_IMAGE_MAX_SIDE);
   g_assert_cmpint(i_h, ==, 1);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);

   c_path = g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), "anim.gif", NULL);
   p_file = g_file_new_for_path(c_path);
   g_assert_true(loader_peek_dimensions(p_file, &i_w, &i_h));
   g_assert_cmpint(i_w, ==, 8);
   g_assert_cmpint(i_h, ==, 6);
   g_object_unref(p_file);
   g_free(c_path);
}

/* Make the file at c_path exactly u_size bytes (a sparse tail of zeros). */
static void
_set_file_size(const gchar *c_path, gsize u_size) {
   int i_fd = g_open(c_path, O_WRONLY, 0);
   g_assert_cmpint(i_fd, >=, 0);
   g_assert_cmpint(ftruncate(i_fd, (off_t)u_size), ==, 0);
   g_assert_cmpint(close(i_fd), ==, 0);
}

/* sn4, review round 2: the frame bound needs the whole GIF, and on the two
 * by-path routes (thumbnail, info card) that was a g_file_load_contents()
 * with no limit -- a 1 GiB file that merely BEGINS like a GIF cost 1 GiB
 * of memory and 18 s per thumbnail, a 5 GiB one the process. The read is
 * bounded: a GIF over LOADER_GIF_WALK_MAX_BYTES is refused there by size,
 * unread (the file is sparse: one byte over the cap, nothing in it). */
static void
test_gif_too_large_to_walk_is_refused_unread(void) {
   static const guint8 HEAD[] = {'G', 'I', 'F', '8', '9', 'a', 1,
                                 0,   1,   0,   0,   0,   0};
   gchar              *c_path = write_tmp(HEAD, sizeof(HEAD));
   _set_file_size(c_path, LOADER_GIF_WALK_MAX_BYTES + 1);
   gint64 i_t0 = g_get_monotonic_time();
   (void)_refused_by("GIF over the walk cap", ENTRY_SCALED, c_path,
                     "GIF frame: file too large");
   (void)_refused_by("GIF over the walk cap", ENTRY_PEEK, c_path, NULL);
   /* Unread: generous for a loaded machine, far below reading 64 MiB and
    * walking them a byte at a time. */
   g_assert_cmpint(g_get_monotonic_time() - i_t0, <, G_USEC_PER_SEC);

   /* At the cap it IS read -- and refused for what is in it: 64 MiB that
    * begin no GIF block are over the junk budget (animation.h), so the
    * walk stops after a few KiB and no decoder is given the file. That
    * matters as much as the size cap: fedora:40's gdk-pixbuf needed 37 s
    * to crawl through exactly this file before it gave up. */
   _set_file_size(c_path, LOADER_GIF_WALK_MAX_BYTES);
   i_t0              = g_get_monotonic_time();
   GFile     *p_file = g_file_new_for_path(c_path);
   GError    *p_err  = NULL;
   GdkPixbuf *p_pix  = loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err);
   g_assert_null(p_pix);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_assert_true(g_str_has_prefix(p_err->message, "GIF frame: over "));
   g_clear_error(&p_err);
   g_assert_cmpint(g_get_monotonic_time() - i_t0, <, 5 * G_USEC_PER_SEC);
   g_clear_object(&p_pix);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);
}

/* A format the fallback reads no header of (BMP: gdk-pixbuf decodes it,
 * detect.c does not know it): the decoded pixbuf's own size is checked
 * before it is copied into a texture. 32769x1 is over the per-side cap and
 * costs the decoder 4 KB. Before sn4 it came back as a 32769-pixel-wide
 * texture. Skipped where gdk-pixbuf has no BMP module. */
static void
test_oversized_decoded_pixbuf_refused(void) {
   if (!_pixbuf_module_usable("bmp")) {
      g_test_skip("no gdk-pixbuf bmp module");
      return;
   }
   const guint u_w      = GGAZE_IMAGE_MAX_SIDE + 1;
   const guint u_row    = (((u_w + 7) / 8) + 3) & ~3u;
   guint8      head[62] = {'B', 'M'};
   guint32     u_le     = GUINT32_TO_LE((guint32)(sizeof(head) + u_row));
   memcpy(head + 2, &u_le, 4);
   head[10] = sizeof(head); /* pixel data offset */
   head[14] = 40;           /* BITMAPINFOHEADER */
   u_le     = GUINT32_TO_LE(u_w);
   memcpy(head + 18, &u_le, 4);
   head[22] = 1; /* height */
   head[26] = 1; /* planes */
   head[28] = 1; /* bits per pixel */
   head[46] = 2; /* palette entries: black, then white */
   head[58] = head[59] = head[60] = 0xFF;
   GByteArray *p_bmp              = g_byte_array_new();
   g_byte_array_append(p_bmp, head, sizeof(head));
   g_byte_array_set_size(p_bmp, p_bmp->len + u_row);
   memset(p_bmp->data + sizeof(head), 0, u_row);

   /* Both decodes, each refused by ITS check and no header guard's (the
    * message prefix says which): the full load checks the pixbuf it got,
    * and the thumbnail's fit-to-size decode refuses the size its
    * "size-prepared" handler is told (xn4; before that it handed back a
    * 128x1 thumbnail of a picture the loader refuses). */
   gchar *c_path = write_tmp(p_bmp->data, p_bmp->len);
   g_byte_array_unref(p_bmp);
   (void)_refused_by("bmp 32769x1", ENTRY_LOAD, c_path, "decoded image: ");
   (void)_refused_by("bmp 32769x1", ENTRY_SCALED, c_path, "image: ");
   unlink(c_path);
   g_free(c_path);
}

/* --- loader_load_pixbuf_scaled() fits, it does not fill (task xn4) ------ */

/* The size loader_load_pixbuf_scaled() gives the file at c_path for
 * i_max_px, asserted to be i_w x i_h. */
static void
_assert_scaled_size(const char *c_path, int i_max_px, int i_w, int i_h) {
   GFile     *p_file = g_file_new_for_path(c_path);
   GError    *p_err  = NULL;
   GdkPixbuf *p_pix = loader_load_pixbuf_scaled(p_file, i_max_px, NULL, &p_err);
   g_test_message("%s at %d", c_path, i_max_px);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_pix);
   g_assert_cmpint(gdk_pixbuf_get_width(p_pix), ==, i_w);
   g_assert_cmpint(gdk_pixbuf_get_height(p_pix), ==, i_h);
   g_object_unref(p_pix);
   g_object_unref(p_file);
}

/* A picture smaller than the requested size comes back at its OWN size.
 * gdk_pixbuf_new_from_file_at_scale() enlarges to fill the box, so
 * small.png (5x2) became a 128x51 thumbnail in the cache every other
 * application reads -- while a format with a backend of its own was
 * clamped (plain.jpg stayed 6x3 with the jpeg backend, and grew to 128x64
 * without it). One rule now, whatever decodes: scale down to fit, never
 * up. rot6.jpg is 8x4 stored and 4x8 upright. */
static void
test_scaled_never_upscales(void) {
   const struct {
      const char *c_name;
      int         i_w, i_h;
   } cases[]          = {{"small.png", 5, 2},
                         {"rgba.png", 5, 2},
                         {"plain.jpg", 6, 3},
                         {"rot6.jpg", 4, 8}};
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   for (gsize u = 0; u < G_N_ELEMENTS(cases); u++) {
      gchar *c_path = g_build_filename(c_dir, cases[u].c_name, NULL);
      _assert_scaled_size(c_path, 128, cases[u].i_w, cases[u].i_h);
      _assert_scaled_size(c_path, 512, cases[u].i_w, cases[u].i_h);
      g_free(c_path);
   }
}

/* Negative: a picture larger than the requested size is still scaled down
 * to fit it, aspect kept, the long side exactly i_max_px and the short one
 * rounded to nearest (at least 1) -- the sizes the at-scale call gave. A
 * picture exactly the requested size is left alone. */
static void
test_scaled_fits_larger(void) {
   const struct {
      guint32 u_w, u_h;
      int     i_max, i_w, i_h;
   } cases[] = {{300, 200, 128, 128, 85},  {200, 300, 128, 85, 128},
                {300, 200, 256, 256, 171}, {1000, 3, 128, 128, 1},
                {128, 64, 128, 128, 64},   {129, 64, 128, 128, 64}};
   for (gsize u = 0; u < G_N_ELEMENTS(cases); u++) {
      GByteArray *p_png  = _build_png_1bit(cases[u].u_w, cases[u].u_h);
      gchar      *c_path = write_tmp(p_png->data, p_png->len);
      g_byte_array_unref(p_png);
      _assert_scaled_size(c_path, cases[u].i_max, cases[u].i_w, cases[u].i_h);
      unlink(c_path);
      g_free(c_path);
   }
}

/* pixbuf_util_within_bounds(), the check behind the BMP case, at its
 * edges -- on pixbufs that only CLAIM their size (gdk_pixbuf_new_from_data
 * wraps a buffer nothing here reads), so 100 megapixels cost four bytes. */
static void
test_pixbuf_within_bounds(void) {
   static guint8 px[4];
   const struct {
      int      i_w, i_h;
      gboolean b_ok;
   } cases[] = {{1, 1, TRUE},
                {10000, 10000, TRUE},
                {GGAZE_IMAGE_MAX_SIDE, 1, TRUE},
                {10001, 10001, FALSE},
                {GGAZE_IMAGE_MAX_SIDE + 1, 1, FALSE},
                {1, GGAZE_IMAGE_MAX_SIDE + 1, FALSE}};
   for (gsize u = 0; u < G_N_ELEMENTS(cases); u++) {
      GdkPixbuf *p_pix =
         gdk_pixbuf_new_from_data(px, GDK_COLORSPACE_RGB, TRUE, 8, cases[u].i_w,
                                  cases[u].i_h, cases[u].i_w * 4, NULL, NULL);
      GError *p_err = NULL;
      g_test_message("%dx%d", cases[u].i_w, cases[u].i_h);
      g_assert_cmpint(pixbuf_util_within_bounds(p_pix, &p_err), ==,
                      cases[u].b_ok);
      if (cases[u].b_ok) {
         g_assert_no_error(p_err);
      } else {
         g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
         g_clear_error(&p_err);
         g_assert_false(pixbuf_util_within_bounds(p_pix, NULL));
      }
      g_object_unref(p_pix);
   }
}

static void
test_rgba_png(void) {
   /* 5x2 RGBA PNG -> exercises the has-alpha branch of texture_from_pixbuf. */
   GdkTexture *p_tex = load_fixture("rgba.png");
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 5);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 2);
   g_object_unref(p_tex);
}

/* Regression: an empty file used to make loader_load() return NULL with NO
 * GError (the sync path tested the error out-pointer instead of an error),
 * which left downstream GTasks incomplete. It must be a real error now. */
static void
test_empty_file_sets_error(void) {
   GError     *p_err = NULL;
   GdkTexture *p_tex = load_bytes((const guint8 *)"", 0, &p_err);
   g_assert_null(p_tex);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
   g_error_free(p_err);
}

/* A load whose cancellable is already cancelled must fail with
 * G_IO_ERROR_CANCELLED before decoding anything. */
static void
test_cancelled_before_decode(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar        *c_path   = g_build_filename(c_dir, "small.png", NULL);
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

/* pixbuf_util_to_texture adds alpha to an RGB pixbuf and keeps an RGBA one;
 * pixbuf_util_upright returns a new ref for a pixbuf without orientation. */
static void
test_pixbuf_util(void) {
   GdkPixbuf *p_rgb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 3, 2);
   gdk_pixbuf_fill(p_rgb, 0x10203000);
   GdkTexture *p_tex = pixbuf_util_to_texture(p_rgb);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 3);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 2);
   /* gdk_texture_download yields premultiplied B8G8R8A8. */
   guchar px[3 * 2 * 4];
   gdk_texture_download(p_tex, px, 3 * 4);
   g_assert_cmpuint(px[2], ==, 0x10); /* R */
   g_assert_cmpuint(px[0], ==, 0x30); /* B */
   g_assert_cmpuint(px[3], ==, 0xff); /* alpha forced opaque */
   g_object_unref(p_tex);

   GdkPixbuf *p_up = pixbuf_util_upright(p_rgb);
   g_assert_nonnull(p_up);
   g_assert_cmpint(gdk_pixbuf_get_width(p_up), ==, 3);
   g_object_unref(p_up);
   g_object_unref(p_rgb);

   GdkPixbuf *p_rgba = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, 2, 2);
   gdk_pixbuf_fill(p_rgba, 0x11223380);
   p_tex = pixbuf_util_to_upright_texture(p_rgba);
   g_assert_nonnull(p_tex);
   gdk_texture_download(p_tex, px, 2 * 4);
   g_assert_cmpuint(px[3], ==, 0x80);
   g_object_unref(p_tex);
   g_object_unref(p_rgba);
}

/* loader_peek_dimensions() says "unknown" for a non-local GFile (no path to
 * hand gdk-pixbuf; decided before any I/O) and for a local file that clears
 * the truncation gate but that gdk-pixbuf cannot parse (64 bytes of text
 * carry no signature, so the gate imposes nothing and gdk-pixbuf's header
 * parse is what fails); loader_load_pixbuf_scaled() on the same text file
 * fails with gdk-pixbuf's own error, not the gate's. */
static void
test_peek_dimensions_unknown_cases(void) {
   int    i_w = -1, i_h = -1;
   GFile *p_remote = g_file_new_for_uri("http://localhost.invalid/x.png");
   g_assert_false(loader_peek_dimensions(p_remote, &i_w, &i_h));
   g_object_unref(p_remote);

   guint8 text[64];
   memset(text, 'x', sizeof(text));
   gchar *c_path = write_tmp(text, sizeof(text));
   GFile *p_file = g_file_new_for_path(c_path);
   g_assert_false(loader_peek_dimensions(p_file, &i_w, &i_h));
   GError    *p_err = NULL;
   GdkPixbuf *p_pix = loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err);
   g_assert_null(p_pix);
   g_assert_nonnull(p_err);
   g_assert_false(g_error_matches(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA));
   g_error_free(p_err);
   g_object_unref(p_file);
   unlink(c_path);
   g_free(c_path);
}

/* --- animated GIF / WebP (yb2) ------------------------------------------- */

/* The top-left pixel of p_tex as straight RGB. gdk_texture_download()
 * writes the WHOLE texture as premultiplied BGRA; the fixtures are
 * opaque, so B G R _ is it. */
static void
texture_rgb0(GdkTexture *p_tex, guint8 *p_r, guint8 *p_g, guint8 *p_b) {
   gsize   u_stride = 4u * (gsize)gdk_texture_get_width(p_tex);
   guint8 *p_px = g_malloc0(u_stride * (gsize)gdk_texture_get_height(p_tex));
   gdk_texture_download(p_tex, p_px, u_stride);
   *p_b = p_px[0];
   *p_g = p_px[1];
   *p_r = p_px[2];
   g_free(p_px);
}

/* The first frame of the animated fixtures is solid (0, 255, 0)
 * (tests/fixtures/gen.py ANIM_FRAME_RGB[0]); every other frame's green is
 * far below that. */
static void
assert_is_first_frame(GdkTexture *p_tex) {
   guint8 u_r, u_g, u_b;
   texture_rgb0(p_tex, &u_r, &u_g, &u_b);
   g_assert_cmpuint(u_g, >, 240);
   g_assert_cmpuint(u_r, <, 16);
}

/* Copy of p_tex's pixels (premultiplied BGRA, tightly packed). */
static guint8 *
texture_bytes(GdkTexture *p_tex, gsize *p_len) {
   gsize u_stride = 4u * (gsize)gdk_texture_get_width(p_tex);
   *p_len         = u_stride * (gsize)gdk_texture_get_height(p_tex);
   guint8 *p_px   = g_malloc0(*p_len);
   gdk_texture_download(p_tex, p_px, u_stride);
   return (p_px);
}

/* What the LOADER returns for an animated fixture: the first frame,
 * canvas-sized, with the other three frames attached as textures of their
 * own that really differ from it -- and the first frame is still the
 * first frame, byte for byte, after every other frame has been read.
 * That last check is review finding 1 of yb2: on gdk-pixbuf 2.42 the GIF
 * loader composites every frame into one shared buffer, and a first-frame
 * texture wrapping that buffer read back as the LAST frame composited. */
static void
assert_fixture_animates(const char *c_name) {
   GdkTexture *p_tex = load_fixture(c_name);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 8);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 6);
   assert_is_first_frame(p_tex);
   gsize   u_len    = 0;
   guint8 *p_before = texture_bytes(p_tex, &u_len);

   const GgazeAnimation *p_anim = animation_lookup(p_tex);
   g_assert_nonnull(p_anim);
   g_assert_cmpuint(animation_get_n_frames(p_anim), ==, 4);
   for (guint u = 1; u < 4; u++) {
      GdkTexture *p_f = animation_get_frame(p_anim, u);
      g_assert_cmpint(gdk_texture_get_width(p_f), ==, 8);
      guint8 u_r, u_g, u_b;
      texture_rgb0(p_f, &u_r, &u_g, &u_b);
      g_assert_cmpuint(u_g, <, 230); /* not frame 0 */
      g_assert_cmpint(animation_get_delay_ms(p_anim, u), >=,
                      GGAZE_ANIM_MIN_DELAY_MS);
   }
   gsize   u_len_after = 0;
   guint8 *p_after     = texture_bytes(p_tex, &u_len_after);
   g_assert_cmpmem(p_before, u_len, p_after, u_len_after);
   assert_is_first_frame(p_tex);
   g_free(p_before);
   g_free(p_after);
   g_object_unref(p_tex);
}

static void
test_animated_gif_attaches_animation(void) {
   if (_pixbuf_module_usable("gif")) {
      assert_fixture_animates("anim.gif");
   }
}

/* A GIF whose frame delays are 0 ms is still an animation: the decoders
 * turn 0 ms into 100 ms (gdk-pixbuf 2.42's io-gif.c and glycin alike,
 * measured; animation.h), so that is what every frame plays at. A 10 ms
 * delay does reach ggaze's own 20 ms clamp (glycin reports it as 10) and
 * plays at 20 ms. */
static void
test_short_delay_gifs_attach_animation(void) {
   static const struct {
      const char *c_name;
      gint        i_delay_ms;
   } st_cases[2] = {
      {"zerodelay.gif", 100},
      {"fastdelay.gif", GGAZE_ANIM_MIN_DELAY_MS},
   };
   if (!_pixbuf_module_usable("gif")) {
      return;
   }
   for (gsize u = 0; u < G_N_ELEMENTS(st_cases); u++) {
      assert_fixture_animates(st_cases[u].c_name);
      GdkTexture           *p_tex  = load_fixture(st_cases[u].c_name);
      const GgazeAnimation *p_anim = animation_lookup(p_tex);
      for (guint u_f = 0; u_f < 4; u_f++) {
         g_assert_cmpint(animation_get_delay_ms(p_anim, u_f), ==,
                         st_cases[u].i_delay_ms);
      }
      g_object_unref(p_tex);
   }
}

/* The play count read from the container rides on the animation (the
 * iterators loop for ever whatever the file says): anim.gif loops (0),
 * once.gif has no NETSCAPE2.0 block and plays once, once.webp's ANIM
 * count is 1. The WebP half needs a frame-capable webp module. */
static void
test_animation_play_count(void) {
   static const struct {
      const char *c_name;
      const char *c_module;
      guint       u_plays;
   } st_cases[3] = {
      {"anim.gif", "gif", 0},
      {"once.gif", "gif", 1},
      {"once.webp", "webp", 1},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(st_cases); u++) {
      if (!_pixbuf_module_usable(st_cases[u].c_module)) {
         continue;
      }
      GdkTexture           *p_tex  = load_fixture(st_cases[u].c_name);
      const GgazeAnimation *p_anim = animation_lookup(p_tex);
      if (p_anim != NULL) { /* NULL: a webp module without frames */
         g_assert_cmpuint(animation_get_plays(p_anim), ==, st_cases[u].u_plays);
      } else {
         g_assert_cmpstr(st_cases[u].c_module, ==, "webp");
      }
      g_object_unref(p_tex);
   }
}

/* An animation over the playback budget -- manyframes.gif, one frame over
 * GGAZE_ANIM_MAX_FRAMES and cheap to decode -- takes the still path: the
 * first frame at the canvas size, nothing attached (animation.h). */
static void
test_over_budget_animation_is_still(void) {
   if (!_pixbuf_module_usable("gif")) {
      return;
   }
   GdkTexture *p_tex = load_fixture("manyframes.gif");
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 8);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 6);
   g_assert_null(animation_lookup(p_tex));
   assert_is_first_frame(p_tex);
   g_object_unref(p_tex);
}

/* WebP is an optional module (skipped when absent, like everywhere in this
 * suite); one that is present but decodes no frames -- an older
 * webp-pixbuf-loader -- yields the still with nothing attached, which is
 * the documented fallback, reported here as a skip rather than a failure
 * because it is a property of the machine's gdk-pixbuf, not of ggaze. */
static void
test_animated_webp_attaches_animation(void) {
   if (!_pixbuf_module_usable("webp")) {
      return;
   }
   GdkTexture *p_tex = load_fixture("anim.webp");
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 8);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 6);
   gboolean b_frames = (animation_lookup(p_tex) != NULL);
   g_object_unref(p_tex);
   if (!b_frames) {
      g_test_skip("the webp gdk-pixbuf module here decodes no frames; the "
                  "still is shown (documented fallback)");
      return;
   }
   assert_fixture_animates("anim.webp");
}

/* A single-frame GIF is a still: nothing attached, the same texture the
 * still path always made. */
static void
test_single_frame_gif_has_no_animation(void) {
   if (!_pixbuf_module_usable("gif")) {
      return;
   }
   GError     *p_err = NULL;
   GdkTexture *p_tex = load_bytes(TINY_GIF, sizeof(TINY_GIF), &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_null(animation_lookup(p_tex));
   g_object_unref(p_tex);
}

/* webp-pixbuf-loader 0.2.x (Debian trixie ships 0.2.7) cannot iterate an
 * animated WebP cut mid-frame, and says so from inside
 * gdk_pixbuf_loader_write()/close() -- before any ggaze code sees the
 * result -- with two messages, measured on trixie: this g_warning() of
 * its own (no log domain), and then a GdkPixbuf CRITICAL from handing the
 * NULL iterator it got on to gdk_pixbuf_animation_iter_get_pixbuf(). The
 * decode then fails and the loader answers with an error, which is what
 * the subtest asserts. Both messages are the module's, not ggaze's, and
 * g_test makes every warning and critical fatal, so the truncation subtest
 * lets exactly these two through while it decodes (review finding 3 of
 * yb2) and fails on any other warning or critical.
 *
 * How, and why this way (measured on GLib 2.88; review finding 6):
 *   - The messages must not be fatal in the first place. With GLib's own
 *     default handler in test mode a fatal message is reported as TAP
 *     "not ok ... Bail out!" by that handler, before a
 *     g_test_log_set_fatal_handler() would be asked whether to abort. So
 *     for the duration of the decode warnings and criticals are taken out
 *     of the always-fatal mask.
 *   - A message can arrive by two roads. One made with the classic API
 *     (g_warning, g_return_if_fail's critical) goes through g_logv to the
 *     default handler, which _webp_noise_log_cb replaces for the decode.
 *     One made with the structured API (g_log_structured, or g_warning in
 *     code built with G_LOG_USE_STRUCTURED, which a module may be) goes
 *     straight to the log writer and never meets a handler, so a writer
 *     (_webp_noise_writer) filters it too. GLib allows ONE writer per
 *     process (g_log_set_writer_func aborts on a second call), so it is
 *     installed once in main() and filters only while
 *     b_webp_noise_filter is set; the rest of the time it is
 *     g_log_writer_default, i.e. what GLib would have done without it.
 * Both roads drop the two known messages and let anything else through,
 * printed, FAILING the subtest (g_test_fail_printf) if it is a warning or
 * a critical, so no other message slips by unnoticed. An unexpected
 * classic message fails ONCE: _webp_noise_log_cb hands it to
 * g_log_default_handler, which forwards it to the log writer
 * (g_log_structured_array), and it is the writer that fails it. */
static const char *const WEBP_MODULE_NOISE[] = {
   "Could not instantiate WebP implementation of GdkPixbufAnimationIter",
   "gdk_pixbuf_animation_iter_get_pixbuf: assertion "
   "'GDK_IS_PIXBUF_ANIMATION_ITER (iter)' failed",
};

/* Set while a truncated WebP decodes. The decode itself is synchronous on
 * the main thread, but the writer is the whole process's and a decoder
 * may log from a thread of its own (glycin's workers do), so the flag is
 * read and written atomically. */
static gint b_webp_noise_filter = FALSE;

/* Known messages dropped so far, on either road (the filter's self-test
 * counts them). Atomic for the same reason as the flag above. */
static gint i_webp_noise_dropped = 0;

static gboolean
_is_webp_module_noise(const gchar *c_message) {
   for (gsize u = 0; u < G_N_ELEMENTS(WEBP_MODULE_NOISE); u++) {
      if (c_message != NULL && strstr(c_message, WEBP_MODULE_NOISE[u])) {
         return (TRUE);
      }
   }
   return (FALSE);
}

/* A warning or critical that is not the known noise fails the subtest. */
static void
_fail_if_unexpected(GLogLevelFlags e_level, const gchar *c_message) {
   if ((e_level & (G_LOG_LEVEL_WARNING | G_LOG_LEVEL_CRITICAL)) != 0) {
      g_test_fail_printf("unexpected message while decoding: %s", c_message);
   }
}

/* The classic-API road (see above). Anything that is not the noise goes
 * on to g_log_default_handler, which prints it through the log writer --
 * and the writer, filtering while this handler is installed, is what
 * fails the subtest for it, so this handler does not fail it a second
 * time. */
static void
_webp_noise_log_cb(const gchar *c_domain, GLogLevelFlags e_level,
                   const gchar *c_message, gpointer p_data) {
   (void)p_data;
   if (_is_webp_module_noise(c_message)) {
      g_atomic_int_inc(&i_webp_noise_dropped);
      return;
   }
   g_log_default_handler(c_domain, e_level, c_message, NULL);
}

/* The MESSAGE field of a structured message as a string (transfer full),
 * or NULL. A field's length is -1 for a NUL-terminated value. */
static gchar *
_log_field_message(const GLogField *p_fields, gsize u_fields) {
   for (gsize u = 0; u < u_fields; u++) {
      if (g_strcmp0(p_fields[u].key, "MESSAGE") == 0) {
         return ((p_fields[u].length < 0)
                    ? g_strdup(p_fields[u].value)
                    : g_strndup(p_fields[u].value, p_fields[u].length));
      }
   }
   return (NULL);
}

/* The structured road (see above): the process's one log writer. */
static GLogWriterOutput
_webp_noise_writer(GLogLevelFlags e_level, const GLogField *p_fields,
                   gsize u_fields, gpointer p_data) {
   if (g_atomic_int_get(&b_webp_noise_filter)) {
      gchar   *c_msg   = _log_field_message(p_fields, u_fields);
      gboolean b_noise = _is_webp_module_noise(c_msg);
      if (!b_noise) {
         _fail_if_unexpected(e_level, c_msg);
      }
      g_free(c_msg);
      if (b_noise) {
         g_atomic_int_inc(&i_webp_noise_dropped);
         return (G_LOG_WRITER_HANDLED);
      }
   }
   return (g_log_writer_default(e_level, p_fields, u_fields, p_data));
}

/* Decode with the known module noise let through (see above); every other
 * warning or critical still fails the subtest. */
static void
_with_webp_noise_filtered(void (*fn_decode)(const guint8 *, gsize),
                          const guint8 *p_buf, gsize u_len) {
   GLogLevelFlags e_fatal = g_log_set_always_fatal(G_LOG_FATAL_MASK);
   GLogFunc       fn_prev = g_log_set_default_handler(_webp_noise_log_cb, NULL);
   g_atomic_int_set(&b_webp_noise_filter, TRUE);
   fn_decode(p_buf, u_len);
   g_atomic_int_set(&b_webp_noise_filter, FALSE);
   g_log_set_default_handler(fn_prev, NULL);
   g_log_set_always_fatal(e_fatal);
}

/* Stands in for a decode that logs the module's noise down both roads:
 * the classic API (a g_warning with no domain, as webp-pixbuf-loader
 * does) and the structured one (as a module built with
 * G_LOG_USE_STRUCTURED would), at warning and critical level. */
static void
_emit_webp_noise(const guint8 *p_buf, gsize u_len) {
   (void)p_buf;
   (void)u_len;
   g_log(NULL, G_LOG_LEVEL_WARNING, "%s", WEBP_MODULE_NOISE[0]);
   g_log(NULL, G_LOG_LEVEL_CRITICAL, "%s", WEBP_MODULE_NOISE[1]);
   g_log_structured("GdkPixbuf", G_LOG_LEVEL_WARNING, "MESSAGE", "%s",
                    WEBP_MODULE_NOISE[0]);
   g_log_structured("GdkPixbuf", G_LOG_LEVEL_CRITICAL, "MESSAGE", "%s",
                    WEBP_MODULE_NOISE[1]);
}

/* The filter itself (review finding 6): the known noise is dropped on
 * both roads -- all four messages counted as dropped, none aborting the
 * run or failing this subtest -- and the filter is off again afterwards. */
static void
test_webp_noise_filter_catches_both_roads(void) {
   gint i_before = g_atomic_int_get(&i_webp_noise_dropped);
   _with_webp_noise_filtered(_emit_webp_noise, NULL, 0);
   g_assert_cmpint(g_atomic_int_get(&i_webp_noise_dropped) - i_before, ==, 4);
   g_assert_false(g_atomic_int_get(&b_webp_noise_filter));
   g_assert_false(g_test_failed());
}

/* One fixture cut in half through the loader: an answer within the budget
 * -- the first frame or an error, never a hang. */
static void
assert_half_file_answers(const guint8 *p_buf, gsize u_len) {
   gint64      i_start = g_get_monotonic_time();
   GError     *p_err   = NULL;
   GdkTexture *p_tex   = load_bytes(p_buf, u_len / 2, &p_err);
   g_assert_cmpfloat((g_get_monotonic_time() - i_start) / 1e6, <, 5.0);
   if (p_tex != NULL) {
      g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 8);
      g_object_unref(p_tex);
   } else {
      g_assert_nonnull(p_err);
   }
   g_clear_error(&p_err);
}

/* The decode gate still refuses a truncated animation exactly as it
 * refuses any truncated file: a GIF/WebP shorter than its signature's
 * minimum is INVALID_DATA before any decoder runs; one cut mid-frame
 * (past the minimum) is left to the decoder, which must answer within
 * the budget -- with the first frame or an error, never a hang. The WebP
 * half needs a webp module (optional, like everywhere in this suite). */
static void
test_truncated_animation_is_gated(void) {
   const char *c_names[2]   = {"anim.gif", "anim.webp"};
   const char *c_modules[2] = {"gif", "webp"};
   for (gsize u = 0; u < G_N_ELEMENTS(c_names); u++) {
      const gchar *c_dir  = g_getenv("GGAZE_FIXTURES_DIR");
      gchar       *c_path = g_build_filename(c_dir, c_names[u], NULL);
      gchar       *c_buf  = NULL;
      gsize        u_len  = 0;
      g_assert_true(g_file_get_contents(c_path, &c_buf, &u_len, NULL));
      g_free(c_path);
      assert_unsupported((const guint8 *)c_buf, 12); /* under the minimum */
      if (_pixbuf_module_usable(c_modules[u])) {
         _with_webp_noise_filtered(assert_half_file_answers,
                                   (const guint8 *)c_buf, u_len);
      }
      g_free(c_buf);
   }
}

/* The grid's thumbnail of an animation is its first frame (the scaled
 * decode never sees the animation), at the canvas's own size: 8x6 fits
 * the requested box and comes back as 8x6. (It came back as 64x48 while
 * the scaled decode filled the box; xn4 made it fit instead.) */
static void
test_scaled_animation_is_first_frame(void) {
   if (!_pixbuf_module_usable("gif")) {
      return;
   }
   const gchar *c_dir  = g_getenv("GGAZE_FIXTURES_DIR");
   gchar       *c_path = g_build_filename(c_dir, "anim.gif", NULL);
   GFile       *p_file = g_file_new_for_path(c_path);
   GError      *p_err  = NULL;
   GdkPixbuf   *p_pix  = loader_load_pixbuf_scaled(p_file, 64, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_pix);
   g_assert_cmpint(gdk_pixbuf_get_width(p_pix), ==, 8);
   g_assert_cmpint(gdk_pixbuf_get_height(p_pix), ==, 6);
   const guchar *p_px = gdk_pixbuf_get_pixels(p_pix);
   g_assert_cmpuint(p_px[1], >, 240); /* G of (0, 255, 0) */
   g_assert_cmpuint(p_px[0], <, 16);  /* R */
   g_object_unref(p_pix);
   g_object_unref(p_file);
   g_free(c_path);
}

static void
_add_animation_tests(void) {
   g_test_add_func("/loader/pixbuf/animated_gif_attaches_animation",
                   test_animated_gif_attaches_animation);
   g_test_add_func("/loader/pixbuf/short_delay_gifs_attach_animation",
                   test_short_delay_gifs_attach_animation);
   g_test_add_func("/loader/pixbuf/animated_webp_attaches_animation",
                   test_animated_webp_attaches_animation);
   g_test_add_func("/loader/pixbuf/single_frame_gif_has_no_animation",
                   test_single_frame_gif_has_no_animation);
   g_test_add_func("/loader/pixbuf/truncated_animation_is_gated",
                   test_truncated_animation_is_gated);
   g_test_add_func("/loader/pixbuf/scaled_animation_is_first_frame",
                   test_scaled_animation_is_first_frame);
   g_test_add_func("/loader/pixbuf/animation_play_count",
                   test_animation_play_count);
   g_test_add_func("/loader/pixbuf/over_budget_animation_is_still",
                   test_over_budget_animation_is_still);
   g_test_add_func("/loader/pixbuf/webp_noise_filter_catches_both_roads",
                   test_webp_noise_filter_catches_both_roads);
}

/* The dimension cap on the fallback (sn4): one test per over-cap header,
 * the at-the-cap negatives, and the check on a decoded pixbuf. */
static void
_add_cap_tests(void) {
   for (gsize u = 0; u < G_N_ELEMENTS(OVER_CAP_CASES); u++) {
      gchar *c_test =
         g_strdup_printf("/loader/pixbuf/oversized_header_refused/%s",
                         OVER_CAP_CASES[u].c_name);
      g_test_add_data_func(c_test, &OVER_CAP_CASES[u],
                           test_oversized_header_refused);
      g_free(c_test);
   }
   g_test_add_func("/loader/pixbuf/png_at_side_cap_loads",
                   test_png_at_side_cap_loads);
   g_test_add_func("/loader/pixbuf/gif_at_side_cap_loads",
                   test_gif_at_side_cap_loads);
   g_test_add_func("/loader/pixbuf/gif_too_large_to_walk_is_refused_unread",
                   test_gif_too_large_to_walk_is_refused_unread);
   g_test_add_func("/loader/pixbuf/oversized_decoded_pixbuf_refused",
                   test_oversized_decoded_pixbuf_refused);
   g_test_add_func("/loader/pixbuf/pixbuf_within_bounds",
                   test_pixbuf_within_bounds);
}

/* Registration is split by theme so no function approaches the 50-line
 * mark (c-best-practices). */
static void
_add_fixture_tests(void) {
   g_test_add_func("/loader/pixbuf/plain_jpeg", test_plain_jpeg);
   g_test_add_func("/loader/pixbuf/rotated_exif", test_rotated_exif_jpeg);
   g_test_add_func("/loader/pixbuf/png", test_png);
   g_test_add_func("/loader/pixbuf/rgba_png", test_rgba_png);
   g_test_add_func("/loader/pixbuf/missing_file", test_missing_file_errors);
   g_test_add_func("/loader/pixbuf/corrupt_jpeg", test_corrupt_jpeg);
   g_test_add_func("/loader/pixbuf/oversized_jpeg", test_oversized_jpeg);
   g_test_add_func("/loader/pixbuf/scaled_never_upscales",
                   test_scaled_never_upscales);
   g_test_add_func("/loader/pixbuf/scaled_fits_larger",
                   test_scaled_fits_larger);
   g_test_add_func("/loader/pixbuf/load_async", test_load_async);
   g_test_add_func("/loader/pixbuf/cancelled_before_decode",
                   test_cancelled_before_decode);
   g_test_add_func("/loader/pixbuf/pixbuf_util", test_pixbuf_util);
   g_test_add_func("/loader/pixbuf/decode_bytes_fails_at_write_on_unrecognised",
                   test_decode_bytes_fails_at_write_on_unrecognised);
}

static void
_add_gate_tests(void) {
   g_test_add_func("/loader/pixbuf/unsupported_jxl", test_unsupported_jxl);
   g_test_add_func("/loader/pixbuf/unsupported_avif", test_unsupported_avif);
   g_test_add_func("/loader/pixbuf/unsupported_heif", test_unsupported_heif);
   g_test_add_func("/loader/pixbuf/truncated_signatures",
                   test_truncated_signatures);
   g_test_add_func("/loader/pixbuf/one_byte_file", test_one_byte_file);
   g_test_add_func("/loader/pixbuf/empty_file_sets_error",
                   test_empty_file_sets_error);
   g_test_add_func("/loader/pixbuf/garbage_jxl_fails_fast",
                   test_garbage_jxl_fails_fast);
   g_test_add_func("/loader/pixbuf/tiny_images_load", test_tiny_images_load);
   g_test_add_func("/loader/pixbuf/truncated_thumbnail_and_peek",
                   test_truncated_thumbnail_and_peek);
   g_test_add_func("/loader/pixbuf/thumbnail_and_peek_still_work",
                   test_thumbnail_and_peek_still_work);
   g_test_add_func("/loader/pixbuf/sniff_bytes_null_buffer_is_invalid_argument",
                   test_sniff_bytes_null_buffer_is_invalid_argument);
   g_test_add_func("/loader/pixbuf/fallback_gate_follows_dispatch",
                   test_fallback_gate_follows_dispatch);
}

static void
_add_peek_tests(void) {
   g_test_add_func("/loader/pixbuf/fifo_two_chunk_read",
                   test_fifo_two_chunk_read);
   g_test_add_func("/loader/pixbuf/fifo_two_chunk_jpeg_peek",
                   test_fifo_two_chunk_jpeg_peek);
   g_test_add_func("/loader/pixbuf/fifo_two_chunk_jpeg_peek_sized",
                   test_fifo_two_chunk_jpeg_peek_sized);
   g_test_add_func("/loader/pixbuf/oversized_jpeg_peek_skips_pixbuf",
                   test_oversized_jpeg_peek_skips_pixbuf);
   g_test_add_func("/loader/pixbuf/zero_height_jpeg_peek_is_false",
                   test_zero_height_jpeg_peek_is_false);
   g_test_add_func("/loader/pixbuf/sofless_jpeg_peek_refused_without_pixbuf",
                   test_sofless_jpeg_peek_refused_without_pixbuf);
   g_test_add_func("/loader/pixbuf/padded_jpeg_peek_is_sized",
                   test_padded_jpeg_peek_is_sized);
   g_test_add_func("/loader/pixbuf/crafted_jpeg_peek_refused",
                   test_crafted_jpeg_peek_refused);
   g_test_add_func("/loader/pixbuf/decoy_jpeg_refused_everywhere",
                   test_decoy_jpeg_refused_everywhere);
   g_test_add_func("/loader/pixbuf/stray_byte_jpeg_refused_everywhere",
                   test_stray_byte_jpeg_refused_everywhere);
   g_test_add_func("/loader/pixbuf/crafted_jpeg_scaled",
                   test_crafted_jpeg_scaled);
   g_test_add_func("/loader/pixbuf/peek_dimensions_unknown_cases",
                   test_peek_dimensions_unknown_cases);
}

/* The pixbuf backend on a GFile served from memory (mem_file.h). */
static void
_add_stream_tests(void) {
   g_test_add_func("/loader/pixbuf/cancel_between_read_and_decode",
                   test_cancel_between_read_and_decode);
   g_test_add_func("/loader/pixbuf/backend_regates_loaded_bytes",
                   test_backend_regates_loaded_bytes);
   g_test_add_func("/loader/pixbuf/fallback_refuses_jxl_in_every_build",
                   test_fallback_refuses_jxl_in_every_build);
   g_test_add_func("/loader/pixbuf/read_failure_is_reported",
                   test_read_failure_is_reported);
   g_test_add_func("/loader/pixbuf/scaled_refuses_non_local_file",
                   test_scaled_refuses_non_local_file);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   /* Before anything logs: GLib takes one writer per process (see
    * _webp_noise_writer). */
   g_log_set_writer_func(_webp_noise_writer, NULL, NULL);
   _add_fixture_tests();
   _add_cap_tests();
   _add_gate_tests();
   _add_peek_tests();
   _add_stream_tests();
   _add_animation_tests();
   return (g_test_run());
}
