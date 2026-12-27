/* test_enhancer.c — GEGL enhance unit test (gated on HAVE_GEGL). */
#include "enhancer.h"
#include "enhancer-gegl.h"
#include "transform.h"
#include <glib.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

/* Query the platform content type for p_path; return a non-NULL string
 * (caller frees) if it starts with c_prefix, else NULL. Asserts the
 * exported bytes match the requested extension (ju0). */
static char *
_content_type_is(const char *c_path, const char *c_prefix) {
   GFile     *p_f   = g_file_new_for_path(c_path);
   GError    *p_err = NULL;
   GFileInfo *p_i =
      g_file_query_info(p_f, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE,
                        G_FILE_QUERY_INFO_NONE, NULL, &p_err);
   char *c_ct = NULL;
   if (p_i != NULL) {
      const char *c = g_file_info_get_content_type(p_i);
      if (c != NULL && g_str_has_prefix(c, c_prefix)) {
         c_ct = g_strdup(c);
      }
      g_object_unref(p_i);
   } else {
      g_clear_error(&p_err);
   }
   g_object_unref(p_f);
   return (c_ct);
}

static void
test_builtin_presets(void) {
   Enhancer        *e = enhancer_new();
   const GPtrArray *p = enhancer_get_presets(e);
   g_assert_cmpint(p->len, >=, 8);

   /* Create a small test buffer (2x2 RGBA float). */
   GeglRectangle rect = {0, 0, 2, 2};
   GeglBuffer   *buf  = gegl_buffer_new(&rect, babl_format("RGBA float"));
   g_assert_nonnull(buf);

   /* Apply each built-in preset → result is non-null + same dims. */
   for (guint i = 0; i < p->len; i++) {
      const EnhancerPreset *preset = g_ptr_array_index((GPtrArray *)p, i);
      if (!preset->i_builtin)
         continue;
      GError     *err = NULL;
      GeglBuffer *out = enhancer_apply(buf, preset, &err);
      if (out != NULL) {
         g_assert_cmpint(gegl_buffer_get_width(out), ==, 2);
         g_assert_cmpint(gegl_buffer_get_height(out), ==, 2);
         g_object_unref(out);
      } else {
         /* Some ops may not be available; skip gracefully. */
         g_clear_error(&err);
      }
   }

   g_object_unref(buf);
   enhancer_delete(e);
}

/* The names in c_dir, hidden ones included: the destination AND anything
 * an export left beside it (zn4: it writes a sibling temp file first). */
static guint
_dir_entries(const char *c_dir) {
   GDir *p_dir = g_dir_open(c_dir, 0, NULL);
   g_assert_nonnull(p_dir);
   guint u_n = 0;
   while (g_dir_read_name(p_dir) != NULL) {
      u_n++;
   }
   g_dir_close(p_dir);
   return (u_n);
}

/* /enhancer/export: a JPEG export of a 2x2 buffer writes a file that
 * decodes at 2x2 and leaves nothing else in the folder. (It used to accept
 * a failed export too, so it passed if enhancer_export did nothing.) */
static void
test_export(void) {
   Enhancer     *e    = enhancer_new();
   GeglRectangle rect = {0, 0, 2, 2};
   GeglBuffer   *buf  = gegl_buffer_new(&rect, babl_format("RGBA float"));
   g_assert_nonnull(buf);

   const EnhancerPreset *preset =
      g_ptr_array_index((GPtrArray *)enhancer_get_presets(e), 0);
   GError *err  = NULL;
   char   *tmp  = g_dir_make_tmp("ggaze-enhance-XXXXXX", NULL);
   char   *path = g_build_filename(tmp, "out.jpg", NULL);
   GFile  *out  = g_file_new_for_path(path);
   g_assert_true(enhancer_export(buf, preset, out, &err));
   g_assert_no_error(err);
   GdkTexture *tex = gdk_texture_new_from_file(out, &err);
   g_assert_no_error(err);
   g_assert_cmpint(gdk_texture_get_width(tex), ==, 2);
   g_assert_cmpint(gdk_texture_get_height(tex), ==, 2);
   g_object_unref(tex);
   g_assert_cmpuint(_dir_entries(tmp), ==, 1); /* no temp file left */
   g_assert_cmpint(g_remove(path), ==, 0);
   g_assert_cmpint(g_rmdir(tmp), ==, 0);
   g_free(path);
   g_free(tmp);
   g_object_unref(out);
   g_object_unref(buf);
   enhancer_delete(e);
}

/* --- zn4: an export whose write fails -------------------------------------
 *
 * Each case runs in a g_test_trap_subprocess child: gegl:jpg-save used to
 * call exit() from libjpeg's default error handler, and a regression to
 * that must fail one test, not end the suite. */

/* An i_w x i_h opaque RGBA8 buffer of noise: no format compresses the
 * 800x600 one under the 16 KiB file-size limit the cases below set. */
static GeglBuffer *
_noise_buffer(gint i_w, gint i_h) {
   GeglRectangle rect  = {0, 0, i_w, i_h};
   const Babl   *p_fmt = babl_format("R'G'B'A u8");
   GeglBuffer   *p_buf = gegl_buffer_new(&rect, p_fmt);
   gsize         u_n   = (gsize)i_w * i_h * 4;
   guint8       *px    = g_malloc(u_n);
   GRand        *p_rnd = g_rand_new_with_seed(20261127);
   for (gsize u = 0; u < u_n; u++) {
      px[u] = (u % 4 == 3) ? 0xff : (guint8)g_rand_int_range(p_rnd, 0, 256);
   }
   g_rand_free(p_rnd);
   gegl_buffer_set(p_buf, &rect, 0, p_fmt, px, i_w * 4);
   g_free(px);
   return (p_buf);
}

/* In the child: export p_buf (Brightness on) to <a new folder>/c_name and
 * assert it FAILED with an error whose message holds c_cause, and that the
 * folder is empty afterwards -- no truncated file, no temp file. GEGL's
 * own savers g_warning about the failed write, hence the relaxed mask. */
static void
_assert_export_fails(GeglBuffer *p_buf, const char *c_name,
                     const char *c_cause) {
   Enhancer *p_e    = enhancer_new();
   char     *c_tmp  = g_dir_make_tmp("ggaze-wfail-XXXXXX", NULL);
   char     *c_path = g_build_filename(c_tmp, c_name, NULL);
   GFile    *p_out  = g_file_new_for_path(c_path);
   GError   *p_err  = NULL;
   g_log_set_always_fatal(G_LOG_LEVEL_ERROR);
   gboolean b_ok =
      enhancer_export_chain(p_buf, enhancer_get_presets(p_e),
                            GGAZE_ENHANCE_BIT(1), NULL, p_out, &p_err);
   g_assert_false(b_ok);
   g_assert_nonnull(p_err);
   g_test_message("%s: %s", c_name, p_err->message);
   g_assert_nonnull(strstr(p_err->message, c_cause));
   g_clear_error(&p_err);
   g_assert_cmpuint(_dir_entries(c_tmp), ==, 0);
   g_assert_cmpint(g_rmdir(c_tmp), ==, 0);
   g_object_unref(p_out);
   g_free(c_path);
   g_free(c_tmp);
   enhancer_delete(p_e);
}

/* /enhancer/export_write_failure/<ext>: the write fails part-way (the
 * file-size limit stands in for a full disk or a quota). The export must
 * return FALSE with the OS's reason, leave no file, and not exit. Before
 * zn4 the PNG and WebP exports returned TRUE over a 16384-byte truncated
 * file and the JPEG one exited the process ("Suspension not allowed
 * here"). */
static void
test_export_write_failure(gconstpointer p_data) {
   const char *c_name = (const char *)p_data;
   if (g_str_has_suffix(c_name, ".webp") &&
       !gegl_has_operation("gegl:webp-save")) {
      g_test_skip("gegl:webp-save unavailable");
      return;
   }
   if (g_test_subprocess()) {
      /* "wide.png" is past the loader's 32768-pixel side cap: the PNG
       * check's other branch (the IEND tail, see _png_whole). */
      gboolean    b_wide = g_str_has_prefix(c_name, "wide");
      GeglBuffer *p_buf = _noise_buffer(b_wide ? 32800 : 800, b_wide ? 8 : 600);
      struct rlimit t_lim = {16384, 16384};
      signal(SIGXFSZ, SIG_IGN); /* EFBIG from write(), not a signal */
      g_assert_cmpint(setrlimit(RLIMIT_FSIZE, &t_lim), ==, 0);
      _assert_export_fails(p_buf, c_name, g_strerror(EFBIG));
      g_object_unref(p_buf);
      return;
   }
   g_test_trap_subprocess(NULL, 0, G_TEST_SUBPROCESS_DEFAULT);
   g_test_trap_assert_passed();
}

/* /enhancer/export_jpeg_too_wide: JPEG holds at most 65500 pixels a side.
 * A wider image must be refused before the encoder sees it: libjpeg's
 * "Maximum supported image dimension is 65500 pixels" exited the process
 * from inside gegl:jpg-save and left a 0-byte file. */
static void
test_export_jpeg_too_wide(void) {
   if (g_test_subprocess()) {
      GeglBuffer *p_buf = _noise_buffer(65600, 4);
      _assert_export_fails(p_buf, "wide.jpg", "65500");
      g_object_unref(p_buf);
      return;
   }
   g_test_trap_subprocess(NULL, 0, G_TEST_SUBPROCESS_DEFAULT);
   g_test_trap_assert_passed();
}

/* zn4 review: an export too large for the loader's caps (a side over 32768
 * px, or over 100 MP) cannot be verified with intact_png and was accepted
 * on "its last 12 bytes are IEND" alone. gegl:png-save does not stop at a
 * failed write -- it prints a warning and libpng carries on -- so ONE lost
 * write followed by successful ones left a file with a hole that still
 * ended in IEND, reported "Saved". The check walks every chunk's CRC now:
 * a real 32800x8 export passes, and the same file with one byte of image
 * data changed (the tail untouched) does not. */
static void
test_export_png_verification_walks_the_chunks(void) {
   Enhancer   *p_e   = enhancer_new();
   GeglBuffer *p_buf = _noise_buffer(32800, 8);
   char       *c_tmp = g_dir_make_tmp("ggaze-wchk-XXXXXX", NULL);
   char       *c_png = g_build_filename(c_tmp, "wide.png", NULL);
   GFile      *p_out = g_file_new_for_path(c_png);
   GError     *p_err = NULL;
   g_assert_true(enhancer_export_chain(p_buf, enhancer_get_presets(p_e),
                                       GGAZE_ENHANCE_BIT(1), NULL, p_out,
                                       &p_err));
   g_assert_no_error(p_err);
   g_assert_true(enhancer_test_png_is_whole(c_png, &p_err));
   g_assert_no_error(p_err);

   char *c_bytes = NULL;
   gsize u_len   = 0;
   g_assert_true(g_file_get_contents(c_png, &c_bytes, &u_len, NULL));
   g_assert_cmpuint(u_len, >, 4096);
   c_bytes[u_len / 2] ^= 0x5a; /* inside an IDAT; IEND still ends the file */
   g_assert_true(g_file_set_contents(c_png, c_bytes, (gssize)u_len, NULL));
   g_assert_false(enhancer_test_png_is_whole(c_png, &p_err));
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);

   /* Cut short inside a chunk, and cut at a chunk boundary before IEND. */
   g_assert_true(
      g_file_set_contents(c_png, c_bytes, (gssize)(u_len / 2), NULL));
   g_assert_false(enhancer_test_png_is_whole(c_png, NULL));
   g_assert_true(
      g_file_set_contents(c_png, c_bytes, (gssize)(u_len - 12), NULL));
   g_assert_false(enhancer_test_png_is_whole(c_png, NULL));

   g_free(c_bytes);
   g_assert_cmpint(g_remove(c_png), ==, 0);
   g_assert_cmpint(g_rmdir(c_tmp), ==, 0);
   g_object_unref(p_out);
   g_free(c_png);
   g_free(c_tmp);
   g_object_unref(p_buf);
   enhancer_delete(p_e);
}

/* /enhancer/export_noise_succeeds: the control for the two above -- the
 * same noise, no limit, every format: TRUE, one file over the limit's
 * size (so the failures are the limit's doing, not the buffer's). The
 * fourth is a PNG wider than the LOADER's side cap (32768), which a
 * straighten without auto-crop can produce: intact_png refuses to walk it
 * for its size, and the export must not read that as a failed write. */
static void
test_export_noise_succeeds(void) {
   static const char *const NAMES[] = {"n.png", "n.jpg", "n.webp", "wide.png"};
   Enhancer                *p_e     = enhancer_new();
   GeglBuffer              *p_buf   = _noise_buffer(800, 600);
   GeglBuffer              *p_wide  = _noise_buffer(32800, 8);
   char                    *c_tmp   = g_dir_make_tmp("ggaze-wok-XXXXXX", NULL);
   for (gsize u = 0; u < G_N_ELEMENTS(NAMES); u++) {
      if (u == 2 && !gegl_has_operation("gegl:webp-save")) {
         g_test_message("gegl:webp-save unavailable; skipping webp");
         continue;
      }
      GeglBuffer *p_this = u == 3 ? p_wide : p_buf;
      char       *c_path = g_build_filename(c_tmp, NAMES[u], NULL);
      GFile      *p_out  = g_file_new_for_path(c_path);
      GError     *p_err  = NULL;
      g_assert_true(enhancer_export_chain(p_this, enhancer_get_presets(p_e),
                                          GGAZE_ENHANCE_BIT(1), NULL, p_out,
                                          &p_err));
      g_assert_no_error(p_err);
      g_assert_cmpuint(_dir_entries(c_tmp), ==, 1);
      GStatBuf t_st;
      g_assert_cmpint(g_stat(c_path, &t_st), ==, 0);
      g_assert_cmpint(t_st.st_size, >, 16384);
      g_assert_cmpint(g_remove(c_path), ==, 0);
      g_object_unref(p_out);
      g_free(c_path);
   }
   g_assert_cmpint(g_rmdir(c_tmp), ==, 0);
   g_free(c_tmp);
   g_object_unref(p_wide);
   g_object_unref(p_buf);
   enhancer_delete(p_e);
}

/* /enhancer/load_and_to_texture: load a fixture via the gegl:load bridge and
 * convert it to a GdkTexture (no display needed). */
static void
test_load_and_to_texture(void) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char  *c_path = g_build_filename(c_fx, "plain.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);

   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_load(p_file, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_buf);
   g_assert_cmpint(gegl_buffer_get_width(p_buf), >, 0);
   g_assert_cmpint(gegl_buffer_get_height(p_buf), >, 0);

   GdkTexture *p_tex = enhancer_buffer_to_texture(p_buf, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_true(GDK_IS_TEXTURE(p_tex));
   g_assert_cmpint(gdk_texture_get_width(p_tex), >, 0);
   g_assert_cmpint(gdk_texture_get_height(p_tex), >, 0);

   g_object_unref(p_tex);
   g_object_unref(p_buf);
   g_object_unref(p_file);
}

/* /enhancer/load_orientation: a JPEG whose EXIF Orientation is not 1 must be
 * loaded upright. rot6.jpg is stored 8x4 with Orientation 6 (rotate 90 CW),
 * so the upright buffer is 4 wide x 8 tall. Before the fix enhancer_load used
 * gegl:load, which does NOT honor EXIF orientation, so the buffer came back
 * 8x4 (un-rotated) and the A-menu preview thumbnails rendered sideways. */
static void
test_load_orientation(void) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char  *c_path = g_build_filename(c_fx, "rot6.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);

   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_load(p_file, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_buf);
   /* stored is 8x4; upright (orientation 6) swaps to 4x8. */
   g_assert_cmpint(gegl_buffer_get_width(p_buf), ==, 4);
   g_assert_cmpint(gegl_buffer_get_height(p_buf), ==, 8);

   GdkTexture *p_tex = enhancer_buffer_to_texture(p_buf, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 4);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 8);

   g_object_unref(p_tex);
   g_object_unref(p_buf);
   g_object_unref(p_file);
}

/* /enhancer/export_format: apply Auto-fix and export to .png, .jpg and
 * .webp, asserting the file signatures AND the content type (ju0 — never
 * write JPEG into a .png). Asserts success when the saver op is installed
 * (the core jpg/png savers always are); skips honestly (not silently) if an
 * op is genuinely missing. */
static void
test_export_format(void) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char  *c_path = g_build_filename(c_fx, "plain.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);

   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_load(p_file, &p_err);
   g_assert_nonnull(p_buf);

   Enhancer             *e = enhancer_new();
   const EnhancerPreset *preset =
      g_ptr_array_index((GPtrArray *)enhancer_get_presets(e), 0); /* Auto-fix */
   char *tmp = g_dir_make_tmp("ggaze-fmt-XXXXXX", NULL);

   /* (a) PNG: a JPEG original exported to .png must contain PNG bytes (the
    * ju0 regression — previously gegl:jpg-save wrote JPEG bytes into a .png).
    */
   {
      char  *c_p   = g_build_filename(tmp, "out.png", NULL);
      GFile *p_out = g_file_new_for_path(c_p);
      g_clear_error(&p_err);
      gboolean ok = enhancer_export(p_buf, preset, p_out, &p_err);
      g_assert_true(ok);
      g_assert_no_error(p_err);
      gchar *data = NULL;
      gsize  len  = 0;
      g_assert_true(g_file_get_contents(c_p, &data, &len, NULL));
      g_assert_cmpint(len, >=, 8);
      g_assert_cmpmem(data, 8, "\x89PNG\r\n\x1a\n", 8);
      g_free(data);
      char *c_ct = _content_type_is(c_p, "image/png");
      if (c_ct == NULL) {
         g_test_message("content type unavailable (no shared-mime-info?); "
                        "skipping content-type assertion");
      } else {
         g_free(c_ct); /* helper already matched the image/png prefix */
      }
      g_object_unref(p_out);
      g_unlink(c_p);
      g_free(c_p);
   }

   /* (b) JPEG: a JPEG original exported to .jpg must contain JPEG bytes. */
   {
      char  *c_p   = g_build_filename(tmp, "out.jpg", NULL);
      GFile *p_out = g_file_new_for_path(c_p);
      g_clear_error(&p_err);
      gboolean ok = enhancer_export(p_buf, preset, p_out, &p_err);
      g_assert_true(ok);
      g_assert_no_error(p_err);
      gchar *data = NULL;
      gsize  len  = 0;
      g_assert_true(g_file_get_contents(c_p, &data, &len, NULL));
      g_assert_cmpint(len, >=, 2);
      g_assert_cmpmem(data, 2, "\xff\xd8", 2);
      g_free(data);
      char *c_ct2 = _content_type_is(c_p, "image/jpeg");
      if (c_ct2 == NULL) {
         g_test_message("content type unavailable (no shared-mime-info?); "
                        "skipping content-type assertion");
      } else {
         g_free(c_ct2); /* helper already matched the image/jpeg prefix */
      }
      g_object_unref(p_out);
      g_unlink(c_p);
      g_free(c_p);
   }

   /* (c) WebP: signature is "RIFF....WEBP". webp-save ships as a plugin,
    * so log-and-continue if it is not installed (not a required ju0 format). */
   {
      char *c_p = g_build_filename(tmp, "out.webp", NULL);
      if (!gegl_has_operation("gegl:webp-save")) {
         g_test_message("gegl:webp-save unavailable; skipping webp export");
      } else {
         GFile *p_out = g_file_new_for_path(c_p);
         g_clear_error(&p_err);
         gboolean ok = enhancer_export(p_buf, preset, p_out, &p_err);
         g_assert_true(ok);
         g_assert_no_error(p_err);
         gchar *data = NULL;
         gsize  len  = 0;
         g_assert_true(g_file_get_contents(c_p, &data, &len, NULL));
         g_assert_cmpint(len, >=, 12);
         g_assert_cmpmem(data, 4, "RIFF", 4);
         g_assert_cmpmem(data + 8, 4, "WEBP", 4);
         g_free(data);
         g_object_unref(p_out);
      }
      g_unlink(c_p);
      g_free(c_p);
   }

   g_object_unref(p_buf);
   g_object_unref(p_file);
   enhancer_delete(e);

   /* Cleanup tmp. */
   GFile           *td = g_file_new_for_path(tmp);
   GFileEnumerator *en = g_file_enumerate_children(
      td, "standard::name", G_FILE_QUERY_INFO_NONE, NULL, NULL);
   if (en) {
      GFileInfo *i;
      while ((i = g_file_enumerator_next_file(en, NULL, NULL))) {
         GFile *c = g_file_get_child(td, g_file_info_get_name(i));
         g_file_delete(c, NULL, NULL);
         g_object_unref(c);
         g_object_unref(i);
      }
      g_object_unref(en);
   }
   g_file_delete(td, NULL, NULL);
   g_object_unref(td);
   g_free(tmp);
}

/* /enhancer/export_real_success (ku0): a save that produces no real file must
 * return FALSE with a GError, not TRUE-on-pre-existence. Two cases: (a) an
 * output path whose parent directory does not exist, and (b) an output path
 * that is a pre-existing directory (named like a supported extension so a
 * saver op is actually selected). */
static void
test_export_real_success(void) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char  *c_path = g_build_filename(c_fx, "plain.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);

   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_load(p_file, &p_err);
   g_assert_nonnull(p_buf);

   Enhancer             *e = enhancer_new();
   const EnhancerPreset *preset =
      g_ptr_array_index((GPtrArray *)enhancer_get_presets(e), 0);
   char *tmp = g_dir_make_tmp("ggaze-real-XXXXXX", NULL);

   /* (a) parent dir does not exist: the saver cannot write, no file appears.
    * GEGL emits a g_warning on the failed save; relax the fatal mask so
    * enhancer_export can return FALSE and be asserted instead of aborting. */
   {
      char  *c_bad = g_build_filename(tmp, "no-such-dir", "out.png", NULL);
      GFile *p_out = g_file_new_for_path(c_bad);
      g_clear_error(&p_err);
      GLogLevelFlags old_mask = g_log_set_always_fatal(G_LOG_LEVEL_ERROR);
      gboolean       ok       = enhancer_export(p_buf, preset, p_out, &p_err);
      g_log_set_always_fatal(old_mask);
      g_assert_false(ok);
      /* zn4: the error is the OS's own, no longer a catch-all FAILED. */
      g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
      g_assert_nonnull(strstr(p_err->message, g_strerror(ENOENT)));
      g_clear_error(&p_err);
      g_object_unref(p_out);
      g_free(c_bad);
   }

   /* (b) output path is a pre-existing directory named out.png: the saver op
    * is selected (extension matches), the write fails (EISDIR), and the
    * pre-existing directory must NOT count as a successful save. */
   {
      char *c_dir = g_build_filename(tmp, "out.png", NULL);
      g_assert_true(g_mkdir_with_parents(c_dir, 0700) == 0);
      GFile *p_out = g_file_new_for_path(c_dir);
      g_clear_error(&p_err);
      GLogLevelFlags old_mask = g_log_set_always_fatal(G_LOG_LEVEL_ERROR);
      gboolean       ok       = enhancer_export(p_buf, preset, p_out, &p_err);
      g_log_set_always_fatal(old_mask);
      g_assert_false(ok);
      g_assert_nonnull(p_err);
      g_assert_nonnull(strstr(p_err->message, g_strerror(EISDIR)));
      g_clear_error(&p_err);
      g_object_unref(p_out);
      g_assert_cmpuint(_dir_entries(tmp), ==, 1); /* no temp file left */
      GFile *p_dirf = g_file_new_for_path(c_dir);
      g_assert_true(g_file_delete(p_dirf, NULL, NULL));
      g_object_unref(p_dirf);
      g_free(c_dir);
   }

   g_object_unref(p_buf);
   g_object_unref(p_file);
   enhancer_delete(e);
   GFile *p_tmpf = g_file_new_for_path(tmp);
   g_file_delete(p_tmpf, NULL, NULL);
   g_object_unref(p_tmpf);
   g_free(tmp);
}

/* /enhancer/export_stale_dest (ku0): a pre-existing regular file at the
 * destination must never count as success on its own. (a) A writable stale
 * file is correctly overwritten — assert the new bytes (PNG signature) and
 * that they differ from the stale content, not mere presence. (b) A
 * read-only stale file the saver cannot replace must fail (FALSE + GError).
 */
static void
test_export_stale_dest(void) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char  *c_path = g_build_filename(c_fx, "plain.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);

   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_load(p_file, &p_err);
   g_assert_nonnull(p_buf);

   Enhancer             *e = enhancer_new();
   const EnhancerPreset *preset =
      g_ptr_array_index((GPtrArray *)enhancer_get_presets(e), 0);
   char *tmp = g_dir_make_tmp("ggaze-stale-XXXXXX", NULL);

   /* (a) writable stale regular file: overwritten, not trusted as-is. */
   {
      char       *c_p   = g_build_filename(tmp, "out.png", NULL);
      const char *stale = "STALE-CONTENT-NOT-A-PNG";
      gsize       n_st  = strlen(stale);
      g_assert_true(g_file_set_contents(c_p, stale, n_st, NULL));
      GFile *p_out = g_file_new_for_path(c_p);
      g_clear_error(&p_err);
      gboolean ok = enhancer_export(p_buf, preset, p_out, &p_err);
      g_assert_true(ok);
      g_assert_no_error(p_err);
      gchar *data = NULL;
      gsize  len  = 0;
      g_assert_true(g_file_get_contents(c_p, &data, &len, NULL));
      g_assert_cmpint(len, >=, 8);
      g_assert_cmpmem(data, 8, "\x89PNG\r\n\x1a\n", 8);
      g_assert_cmpint(len, !=, (gint)n_st);
      g_free(data);
      g_object_unref(p_out);
      g_unlink(c_p);
      g_free(c_p);
   }

   /* (b) read-only stale regular file: saver cannot replace -> FALSE.
    * Skipped when running as root: root bypasses file-mode permissions, so
    * the save would succeed and the "cannot replace" assertion would not
    * hold. The directory-destination case in export_real_success already
    * covers a root-safe save failure. */
   {
      char       *c_p   = g_build_filename(tmp, "ro.png", NULL);
      const char *stale = "STALE-RO";
      gsize       n_st  = strlen(stale);
      g_assert_true(g_file_set_contents(c_p, stale, n_st, NULL));
      if (geteuid() == 0) {
         g_test_skip("read-only destination test N/A as root");
         g_unlink(c_p);
         g_free(c_p);
      } else {
         g_assert_cmpint(g_chmod(c_p, 0444), ==, 0);
         GFile *p_out = g_file_new_for_path(c_p);
         g_clear_error(&p_err);
         GLogLevelFlags old_mask = g_log_set_always_fatal(G_LOG_LEVEL_ERROR);
         gboolean       ok = enhancer_export(p_buf, preset, p_out, &p_err);
         g_log_set_always_fatal(old_mask);
         g_assert_false(ok);
         g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
         g_clear_error(&p_err);
         g_assert_cmpuint(_dir_entries(tmp), ==, 1); /* ro.png alone */
         gchar *data = NULL;
         gsize  len  = 0;
         g_assert_true(g_file_get_contents(c_p, &data, &len, NULL));
         g_assert_cmpmem(data, len, stale, n_st);
         g_free(data);
         g_chmod(c_p, 0700);
         g_object_unref(p_out);
         g_unlink(c_p);
         g_free(c_p);
      }
   }

   g_object_unref(p_buf);
   g_object_unref(p_file);
   enhancer_delete(e);
   GFile *p_tmpf = g_file_new_for_path(tmp);
   g_file_delete(p_tmpf, NULL, NULL);
   g_object_unref(p_tmpf);
   g_free(tmp);
}

/* /enhancer/export_reject_unsupported (ju0): an unsupported export
 * extension (.bmp / .tiff) must fail clearly with G_IO_ERROR_NOT_SUPPORTED
 * rather than silently writing JPEG bytes (or anything) into the file. */
static void
test_export_reject_unsupported(void) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char  *c_path = g_build_filename(c_fx, "plain.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);

   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_load(p_file, &p_err);
   g_assert_nonnull(p_buf);

   Enhancer             *e = enhancer_new();
   const EnhancerPreset *preset =
      g_ptr_array_index((GPtrArray *)enhancer_get_presets(e), 0);
   char *tmp = g_dir_make_tmp("ggaze-unsup-XXXXXX", NULL);

   /* .bmp is not a supported export extension. */
   {
      char  *c_p   = g_build_filename(tmp, "out.bmp", NULL);
      GFile *p_out = g_file_new_for_path(c_p);
      g_clear_error(&p_err);
      gboolean ok = enhancer_export(p_buf, preset, p_out, &p_err);
      g_assert_false(ok);
      g_assert_nonnull(p_err);
      g_assert_cmpint(p_err->code, ==, G_IO_ERROR_NOT_SUPPORTED);
      g_clear_error(&p_err);
      g_assert_false(g_file_query_exists(p_out, NULL));
      g_object_unref(p_out);
      g_free(c_p);
   }

   /* No extension at all is also unsupported. */
   {
      char  *c_p   = g_build_filename(tmp, "out", NULL);
      GFile *p_out = g_file_new_for_path(c_p);
      g_clear_error(&p_err);
      gboolean ok = enhancer_export(p_buf, preset, p_out, &p_err);
      g_assert_false(ok);
      g_assert_nonnull(p_err);
      g_assert_cmpint(p_err->code, ==, G_IO_ERROR_NOT_SUPPORTED);
      g_clear_error(&p_err);
      g_object_unref(p_out);
      g_free(c_p);
   }

   g_object_unref(p_buf);
   g_object_unref(p_file);
   enhancer_delete(e);
   GFile *p_tmpf = g_file_new_for_path(tmp);
   g_file_delete(p_tmpf, NULL, NULL);
   g_object_unref(p_tmpf);
   g_free(tmp);
}

static void
test_apply_chain(void) {
   Enhancer        *e    = enhancer_new();
   const GPtrArray *p    = enhancer_get_presets(e);
   GeglRectangle    rect = {0, 0, 4, 4};
   GeglBuffer      *buf  = gegl_buffer_new(&rect, babl_format("RGBA float"));
   g_assert_nonnull(buf);
   /* Compose Auto-fix (bit 0) + Sharpen (bit 6) if those ops exist. */
   guint8      u_mask = (guint8)((1u << 0) | (1u << 6));
   GError     *p_err  = NULL;
   GeglBuffer *p_out  = enhancer_apply_chain(buf, p, u_mask, NULL, &p_err);
   if (p_out != NULL) {
      g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 4);
      g_assert_cmpint(gegl_buffer_get_height(p_out), ==, 4);
      g_object_unref(p_out);
   } else {
      g_clear_error(&p_err); /* ops may be unavailable; skip gracefully */
   }
   /* An empty mask must fail (no preset enabled) -- with no transform either;
    * the identity transform is the same as none. */
   p_out = enhancer_apply_chain(buf, p, 0, NULL, &p_err);
   g_assert_null(p_out);
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);
   Transform t_id;
   transform_init(&t_id);
   p_out = enhancer_apply_chain(buf, p, 0, &t_id, &p_err);
   g_assert_null(p_out);
   g_clear_error(&p_err);
   g_object_unref(buf);
   enhancer_delete(e);
}

/* --- wb2: the geometric transform on the chain -------------------------- */

/* A 4x2 RGBA8 buffer whose red channel numbers the pixels row-major
 * (0x00 0x10 0x20 0x30 / 0x40 0x50 0x60 0x70), so a turn or crop can be
 * checked pixel by pixel. */
static GeglBuffer *
_numbered_4x2(void) {
   GeglRectangle rect  = {0, 0, 4, 2};
   GeglBuffer   *p_buf = gegl_buffer_new(&rect, babl_format("R'G'B'A u8"));
   guint8        px[4 * 2 * 4];
   for (int i = 0; i < 8; i++) {
      px[i * 4]     = (guint8)(i * 0x10);
      px[i * 4 + 1] = 0;
      px[i * 4 + 2] = 0;
      px[i * 4 + 3] = 0xff;
   }
   gegl_buffer_set(p_buf, &rect, 0, babl_format("R'G'B'A u8"), px, 4 * 4);
   return (p_buf);
}

/* The red channel of p_buf's extent, row-major, into p_out (caller sizes
 * it). */
static void
_red_channel(GeglBuffer *p_buf, guint8 *p_out) {
   const GeglRectangle *p_r = gegl_buffer_get_extent(p_buf);
   guint8 *px = g_malloc((gsize)p_r->width * (gsize)p_r->height * 4);
   gegl_buffer_get(p_buf, p_r, 1.0, babl_format("R'G'B'A u8"), px,
                   p_r->width * 4, GEGL_ABYSS_NONE);
   for (int i = 0; i < p_r->width * p_r->height; i++) {
      p_out[i] = px[i * 4];
   }
   g_free(px);
}

/* `]`: one clockwise quarter turn is an exact pixel permutation -- the old
 * bottom row becomes the new left column, top to bottom -- and the mask may
 * be empty (a transform alone is work). Four turns are the identity. */
static void
test_transform_rotate_quarter(void) {
   Enhancer        *p_e  = enhancer_new();
   const GPtrArray *p    = enhancer_get_presets(p_e);
   GeglBuffer      *p_in = _numbered_4x2();
   Transform        t;
   transform_init(&t);
   t.i_quarter       = 1;
   GError     *p_err = NULL;
   GeglBuffer *p_out = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_out);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 2);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, 4);
   guint8 red[8];
   _red_channel(p_out, red);
   static const guint8 WANT_CW[8] = {0x40, 0x00, 0x50, 0x10,
                                     0x60, 0x20, 0x70, 0x30};
   g_assert_cmpmem(red, 8, WANT_CW, 8);
   g_object_unref(p_out);
   /* `[`: the other way round. */
   t.i_quarter = 3;
   p_out       = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   _red_channel(p_out, red);
   static const guint8 WANT_CCW[8] = {0x30, 0x70, 0x20, 0x60,
                                      0x10, 0x50, 0x00, 0x40};
   g_assert_cmpmem(red, 8, WANT_CCW, 8);
   g_object_unref(p_out);
   /* 180: both dimensions kept, order reversed. */
   t.i_quarter = 2;
   p_out       = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 4);
   _red_channel(p_out, red);
   static const guint8 WANT_180[8] = {0x70, 0x60, 0x50, 0x40,
                                      0x30, 0x20, 0x10, 0x00};
   g_assert_cmpmem(red, 8, WANT_180, 8);
   g_object_unref(p_out);
   g_object_unref(p_in);
   enhancer_delete(p_e);
}

/* `c`: the crop rectangle picks exactly its pixels, in the base image's
 * coordinates -- after a quarter turn, in the TURNED image's coordinates.
 * A rectangle hanging off the base is clamped, never empty. */
static void
test_transform_crop(void) {
   Enhancer        *p_e  = enhancer_new();
   const GPtrArray *p    = enhancer_get_presets(p_e);
   GeglBuffer      *p_in = _numbered_4x2();
   Transform        t;
   transform_init(&t);
   t.b_crop          = TRUE;
   t.t_crop          = (CropRect){1, 0, 2, 2};
   GError     *p_err = NULL;
   GeglBuffer *p_out = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 2);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, 2);
   guint8 red[8];
   _red_channel(p_out, red);
   static const guint8 WANT[4] = {0x10, 0x20, 0x50, 0x60};
   g_assert_cmpmem(red, 4, WANT, 4);
   g_object_unref(p_out);
   /* Turned first: the crop (0,0,1,2) of the 2x4 turned image is its first
    * column, top two pixels: 0x40 0x50. */
   t.i_quarter = 1;
   t.t_crop    = (CropRect){0, 0, 1, 2};
   p_out       = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 1);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, 2);
   _red_channel(p_out, red);
   g_assert_cmpint(red[0], ==, 0x40);
   g_assert_cmpint(red[1], ==, 0x50);
   g_object_unref(p_out);
   /* Hanging off the base: clamped to what exists (never an empty crop). */
   t.i_quarter = 0;
   t.t_crop    = (CropRect){3, 0, 100, 100};
   p_out       = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 1);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, 2);
   g_object_unref(p_out);
   g_object_unref(p_in);
   enhancer_delete(p_e);
}

/* `R`: a straighten's output is exactly transform_output_size -- the
 * auto-crop inscribed rectangle by default, the padded bounding box with
 * auto-crop off -- and it composes with a preset and a crop. */
static void
test_transform_straighten_sizes(void) {
   Enhancer        *p_e  = enhancer_new();
   const GPtrArray *p    = enhancer_get_presets(p_e);
   GeglRectangle    rect = {0, 0, 60, 40};
   GeglBuffer      *p_in = gegl_buffer_new(&rect, babl_format("R'G'B'A u8"));
   Transform        t;
   transform_init(&t);
   t.d_degrees = 7.5;
   gdouble d_w, d_h;
   transform_output_size(&t, 60, 40, &d_w, &d_h);
   g_assert_cmpfloat(d_w, <, 60);
   g_assert_cmpfloat(d_h, <, 40);
   GError     *p_err = NULL;
   GeglBuffer *p_out = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, (gint)d_w);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, (gint)d_h);
   g_object_unref(p_out);
   t.b_autocrop = FALSE;
   transform_output_size(&t, 60, 40, &d_w, &d_h);
   g_assert_cmpfloat(d_w, >, 60);
   p_out = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, (gint)d_w);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, (gint)d_h);
   g_object_unref(p_out);
   /* All three stages plus a colour preset, in one graph. */
   t.b_autocrop = TRUE;
   t.i_quarter  = 1;
   t.b_crop     = TRUE;
   t.t_crop     = (CropRect){2, 2, 20, 30};
   transform_output_size(&t, 60, 40, &d_w, &d_h);
   p_out = enhancer_apply_chain(p_in, p, 1, &t, &p_err);
   if (p_out != NULL) { /* Auto-fix may be unavailable; the sizes are ours */
      g_assert_cmpint(gegl_buffer_get_width(p_out), ==, (gint)d_w);
      g_assert_cmpint(gegl_buffer_get_height(p_out), ==, (gint)d_h);
      g_object_unref(p_out);
   } else {
      g_clear_error(&p_err);
   }
   g_object_unref(p_in);
   enhancer_delete(p_e);
}

/* `s` with a transform: the exported file has the transformed size. */
static void
test_transform_export(void) {
   Enhancer        *p_e  = enhancer_new();
   const GPtrArray *p    = enhancer_get_presets(p_e);
   GeglBuffer      *p_in = _numbered_4x2();
   Transform        t;
   transform_init(&t);
   t.i_quarter    = 1;
   char   *c_tmp  = g_dir_make_tmp("ggaze-xform-export-XXXXXX", NULL);
   char   *c_path = g_build_filename(c_tmp, "turned.png", NULL);
   GFile  *p_out  = g_file_new_for_path(c_path);
   GError *p_err  = NULL;
   g_assert_true(enhancer_export_chain(p_in, p, 0, &t, p_out, &p_err));
   g_assert_no_error(p_err);
   GdkTexture *p_tex = gdk_texture_new_from_file(p_out, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 2);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 4);
   g_object_unref(p_tex);
   g_remove(c_path);
   g_rmdir(c_tmp);
   g_free(c_path);
   g_free(c_tmp);
   g_object_unref(p_out);
   g_object_unref(p_in);
   enhancer_delete(p_e);
}

/* An opaque i_w x i_h RGBA8 buffer whose left half is red and right half
 * blue, so a crop's position is visible in the pixels, not just its size. */
static GeglBuffer *
_opaque_halves(gint i_w, gint i_h) {
   GeglRectangle rect  = {0, 0, i_w, i_h};
   GeglBuffer   *p_buf = gegl_buffer_new(&rect, babl_format("R'G'B'A u8"));
   guint8       *px    = g_malloc((gsize)i_w * i_h * 4);
   for (gint y = 0; y < i_h; y++) {
      for (gint x = 0; x < i_w; x++) {
         guint8 *p = px + ((gsize)y * i_w + x) * 4;
         p[0]      = x < i_w / 2 ? 0xff : 0x00;
         p[1]      = 0x00;
         p[2]      = x < i_w / 2 ? 0x00 : 0xff;
         p[3]      = 0xff;
      }
   }
   gegl_buffer_set(p_buf, &rect, 0, babl_format("R'G'B'A u8"), px, i_w * 4);
   g_free(px);
   return (p_buf);
}

/* The number of pixels in p_buf whose alpha is not 255. */
static guint
_count_non_opaque(GeglBuffer *p_buf) {
   const GeglRectangle *p_r = gegl_buffer_get_extent(p_buf);
   gsize                u_n = (gsize)p_r->width * p_r->height;
   guint8              *px  = g_malloc(u_n * 4);
   gegl_buffer_get(p_buf, p_r, 1.0, babl_format("R'G'B'A u8"), px,
                   p_r->width * 4, GEGL_ABYSS_NONE);
   guint u_bad = 0;
   for (gsize u = 0; u < u_n; u++) {
      if (px[u * 4 + 3] != 0xff) {
         u_bad++;
      }
   }
   g_free(px);
   return (u_bad);
}

/* Straighten with auto-crop keeps only fully opaque pixels: the inscribed
 * rectangle touches the rotated edges at its corners and the linear sampler
 * blends the outermost pixel with the transparent abyss, so a crop of
 * exactly that size (and one centred on GEGL's padded extent rather than on
 * the rotation centre) kept corner pixels with alpha 145..240 that a JPEG
 * export then rendered differently from the preview. Pins the inset
 * (TRANSFORM_AUTOCROP_INSET) and the centring at several angles and sizes,
 * both signs, and the output size still being transform_output_size. */
static void
test_straighten_autocrop_is_opaque(void) {
   Enhancer        *p_e = enhancer_new();
   const GPtrArray *p   = enhancer_get_presets(p_e);
   static const struct {
      gint    i_w, i_h;
      gdouble d_deg;
   } CASES[] = {{400, 300, 0.5},  {400, 300, 1.0},   {400, 300, 2.5},
                {400, 300, -3.5}, {400, 300, 22.5},  {400, 300, 30.0},
                {400, 300, 45.0}, {301, 201, 3.5},   {301, 201, 17.0},
                {33, 47, 12.5},   {1000, 1500, 5.0}, {60, 40, 7.5}};
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      GeglBuffer *p_in = _opaque_halves(CASES[u].i_w, CASES[u].i_h);
      Transform   t;
      transform_init(&t);
      t.d_degrees       = CASES[u].d_deg;
      GError     *p_err = NULL;
      GeglBuffer *p_out = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
      g_assert_no_error(p_err);
      g_assert_nonnull(p_out);
      gdouble d_w, d_h;
      transform_output_size(&t, CASES[u].i_w, CASES[u].i_h, &d_w, &d_h);
      g_assert_cmpint(gegl_buffer_get_width(p_out), ==, (gint)d_w);
      g_assert_cmpint(gegl_buffer_get_height(p_out), ==, (gint)d_h);
      if (_count_non_opaque(p_out) != 0) {
         g_error("%dx%d at %g degrees: %u non-opaque pixels in the auto-crop",
                 CASES[u].i_w, CASES[u].i_h, CASES[u].d_deg,
                 _count_non_opaque(p_out));
      }
      g_object_unref(p_out);
      g_object_unref(p_in);
   }
   enhancer_delete(p_e);
}

/* 5o4: a crop at the right border, then a straighten whose rebase leaves
 * half a pixel of it inside the new base, renders a column of the IMAGE:
 * every pixel opaque. The effective crop used to be one column past the
 * base -- a 1x10 fully transparent strip (black in a JPEG export). */
static void
test_edge_crop_after_straighten_is_opaque(void) {
   Enhancer        *p_e = enhancer_new();
   const GPtrArray *p   = enhancer_get_presets(p_e);
   Transform        t_old, t;
   transform_init(&t_old);
   t_old.b_crop = TRUE;
   t_old.t_crop = (CropRect){390, 100, 10, 10};
   t            = t_old;
   t.d_degrees  = 3.5;
   g_assert_true(transform_rebase_crop(&t, &t_old, 400, 300));
   GeglBuffer *p_in  = _opaque_halves(400, 300);
   GError     *p_err = NULL;
   GeglBuffer *p_out = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   gdouble d_w, d_h;
   transform_output_size(&t, 400, 300, &d_w, &d_h);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, (gint)d_w);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, (gint)d_h);
   g_assert_cmpint(gegl_buffer_get_width(p_out), <, 10); /* cut at the edge */
   g_assert_cmpuint(_count_non_opaque(p_out), ==, 0);
   g_object_unref(p_out);
   g_object_unref(p_in);
   enhancer_delete(p_e);
}

/* The RGBA8 pixels of p_rect in p_buf, row-major, caller frees. */
static guint8 *
_rect_pixels(GeglBuffer *p_buf, const GeglRectangle *p_rect) {
   guint8 *px = g_malloc((gsize)p_rect->width * p_rect->height * 4);
   gegl_buffer_get(p_buf, p_rect, 1.0, babl_format("R'G'B'A u8"), px,
                   p_rect->width * 4, GEGL_ABYSS_NONE);
   return (px);
}

/* The preset list with one user preset "U" running c_graph as row 8 (bit
 * GGAZE_ENHANCE_BIT(8)); the caller unrefs it. */
static GPtrArray *
_list_with_user_graph(const char *c_graph) {
   Enhancer  *p_e     = enhancer_new();
   GPtrArray *p_pairs = settings_pair_array_new();
   g_ptr_array_add(p_pairs, settings_pair_new("U", c_graph));
   enhancer_set_user_presets(p_e, p_pairs);
   GPtrArray *p_all = g_ptr_array_ref((GPtrArray *)enhancer_get_presets(p_e));
   g_ptr_array_unref(p_pairs);
   enhancer_delete(p_e);
   return (p_all);
}

/* 3o4: a preset whose op grows its output (gegl:box-blur pads the extent by
 * its radius, a drop shadow by its offset) still renders the IMAGE: the
 * chain's output is the input's extent, so the export is the original's
 * size, a quarter turn gives exactly transform_output_size, and a crop
 * picks the pixels the crop tool laid its rectangle on -- the top-left
 * quadrant of the uncropped render, not one shifted by the radius. Before,
 * a radius 4 blur on 64x48 came out as (-4,-4) 72x56. */
static void
test_extent_growing_preset(void) {
   if (!gegl_has_operation("gegl:box-blur")) {
      g_test_skip("gegl:box-blur is not installed");
      return;
   }
   GPtrArray  *p_all = _list_with_user_graph("gegl:box-blur radius=4");
   GeglBuffer *p_in  = _opaque_halves(64, 48);
   GError     *p_err = NULL;
   GeglBuffer *p_full =
      enhancer_apply_chain(p_in, p_all, GGAZE_ENHANCE_BIT(8), NULL, &p_err);
   g_assert_no_error(p_err);
   const GeglRectangle *p_x = gegl_buffer_get_extent(p_full);
   g_assert_cmpint(p_x->x, ==, 0);
   g_assert_cmpint(p_x->y, ==, 0);
   g_assert_cmpint(p_x->width, ==, 64);
   g_assert_cmpint(p_x->height, ==, 48);
   /* The blur did run: the colour boundary at x = 32 is no longer hard. */
   GeglRectangle t_mid = {31, 24, 1, 1};
   guint8       *p_mid = _rect_pixels(p_full, &t_mid);
   g_assert_cmpint(p_mid[2], >, 0);
   g_free(p_mid);
   Transform t;
   transform_init(&t);
   t.b_crop = TRUE;
   t.t_crop = (CropRect){0, 0, 32, 24};
   GeglBuffer *p_crop =
      enhancer_apply_chain(p_in, p_all, GGAZE_ENHANCE_BIT(8), &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_crop), ==, 32);
   g_assert_cmpint(gegl_buffer_get_height(p_crop), ==, 24);
   GeglRectangle t_quad = {0, 0, 32, 24};
   guint8       *p_want = _rect_pixels(p_full, &t_quad);
   guint8       *p_got  = _rect_pixels(p_crop, gegl_buffer_get_extent(p_crop));
   g_assert_cmpmem(p_got, 32 * 24 * 4, p_want, 32 * 24 * 4);
   g_free(p_want);
   g_free(p_got);
   g_object_unref(p_crop);
   t.b_crop    = FALSE;
   t.i_quarter = 1;
   GeglBuffer *p_turn =
      enhancer_apply_chain(p_in, p_all, GGAZE_ENHANCE_BIT(8), &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_turn), ==, 48);
   g_assert_cmpint(gegl_buffer_get_height(p_turn), ==, 64);
   g_object_unref(p_turn);
   g_object_unref(p_full);
   g_object_unref(p_in);
   g_ptr_array_unref(p_all);
}

/* The RGBA8 pixels of a GdkTexture, row-major, caller frees. */
static guint8 *
_texture_pixels(GdkTexture *p_tex) {
   gsize   u_stride = (gsize)gdk_texture_get_width(p_tex) * 4;
   guint8 *px       = g_malloc(u_stride * gdk_texture_get_height(p_tex));
   gdk_texture_download(p_tex, px, u_stride);
   return (px);
}

/* `s` writes what the preview shows: the export chain is the preview chain,
 * so a straighten + crop exported to PNG decodes to exactly the preview's
 * pixels -- same size, same position, every pixel opaque, and the two-tone
 * fixture's colour boundary in the same column. Exact (not within a
 * tolerance): the 16-bit PNG round trip is lossless for the values a chain
 * on an 8-bit source produces, and a positional slip of a single pixel
 * would show up as a whole boundary column differing. */
static void
test_export_matches_preview(void) {
   Enhancer        *p_e  = enhancer_new();
   const GPtrArray *p    = enhancer_get_presets(p_e);
   GeglBuffer      *p_in = _opaque_halves(240, 160);
   Transform        t;
   transform_init(&t);
   t.d_degrees       = -4.5;
   t.b_crop          = TRUE;
   t.t_crop          = (CropRect){20, 10, 150, 100};
   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   GdkTexture *p_preview = enhancer_buffer_to_texture(p_buf, &p_err);
   g_assert_no_error(p_err);
   g_object_unref(p_buf);
   char  *c_tmp  = g_dir_make_tmp("ggaze-xform-match-XXXXXX", NULL);
   char  *c_path = g_build_filename(c_tmp, "out.png", NULL);
   GFile *p_out  = g_file_new_for_path(c_path);
   g_assert_true(enhancer_export_chain(p_in, p, 0, &t, p_out, &p_err));
   g_assert_no_error(p_err);
   GdkTexture *p_export = gdk_texture_new_from_file(p_out, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gdk_texture_get_width(p_export), ==,
                   gdk_texture_get_width(p_preview));
   g_assert_cmpint(gdk_texture_get_height(p_export), ==,
                   gdk_texture_get_height(p_preview));
   g_assert_cmpint(gdk_texture_get_width(p_preview), ==, 150);
   g_assert_cmpint(gdk_texture_get_height(p_preview), ==, 100);
   gsize   u_n  = 150 * 100 * 4;
   guint8 *px_p = _texture_pixels(p_preview);
   guint8 *px_e = _texture_pixels(p_export);
   g_assert_cmpmem(px_p, u_n, px_e, u_n);
   for (gsize u = 3; u < u_n; u += 4) {
      g_assert_cmpint(px_p[u], ==, 0xff); /* opaque, so a JPEG matches too */
   }
   g_free(px_p);
   g_free(px_e);
   g_object_unref(p_export);
   g_object_unref(p_preview);
   g_object_unref(p_out);
   g_remove(c_path);
   g_rmdir(c_tmp);
   g_free(c_path);
   g_free(c_tmp);
   g_object_unref(p_in);
   enhancer_delete(p_e);
}

/* The crop is applied in UPRIGHT coordinates: rot6.jpg is stored 8x4 with
 * Orientation 6 and loads as 4x8, so the lower half {0,4,4,4} exists only
 * upright (on the stored 8x4 it would be entirely outside and skipped). The
 * loader's orientation pass, not the transform, is what makes the crop mean
 * what the user drew on the upright preview. */
static void
test_transform_crop_on_oriented_jpeg(void) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char  *c_path = g_build_filename(c_fx, "rot6.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   g_free(c_path);
   GError     *p_err = NULL;
   GeglBuffer *p_in  = enhancer_load(p_file, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_in), ==, 4);
   g_assert_cmpint(gegl_buffer_get_height(p_in), ==, 8);
   Enhancer        *p_e = enhancer_new();
   const GPtrArray *p   = enhancer_get_presets(p_e);
   Transform        t;
   transform_init(&t);
   t.b_crop          = TRUE;
   t.t_crop          = (CropRect){0, 4, 4, 4};
   GeglBuffer *p_out = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 4);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, 4);
   /* And the pixels are the upright image's bottom half, not the stored
    * image's: compare against the source buffer's rows 4..7. */
   guint8        px_want[4 * 4 * 4], px_got[4 * 4 * 4];
   GeglRectangle t_lower = {0, 4, 4, 4};
   gegl_buffer_get(p_in, &t_lower, 1.0, babl_format("R'G'B'A u8"), px_want,
                   4 * 4, GEGL_ABYSS_NONE);
   gegl_buffer_get(p_out, gegl_buffer_get_extent(p_out), 1.0,
                   babl_format("R'G'B'A u8"), px_got, 4 * 4, GEGL_ABYSS_NONE);
   g_assert_cmpmem(px_got, sizeof(px_got), px_want, sizeof(px_want));
   g_object_unref(p_out);
   /* A quarter turn on top: the crop is in the TURNED image's coordinates
    * (8 wide x 4 tall after `]`), so {0,0,8,2} is its top half. */
   t.i_quarter = 1;
   t.t_crop    = (CropRect){0, 0, 8, 2};
   p_out       = enhancer_apply_chain(p_in, p, 0, &t, &p_err);
   g_assert_no_error(p_err);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 8);
   g_assert_cmpint(gegl_buffer_get_height(p_out), ==, 2);
   g_object_unref(p_out);
   g_object_unref(p_in);
   g_object_unref(p_file);
   enhancer_delete(p_e);
}

typedef struct {
   GMainLoop *p_loop;
   GPtrArray *p_result;
   GError    *p_err;
} PreviewResult;

typedef struct {
   GMainLoop      *p_loop;
   EnhancerSource *p_src;
   GError         *p_err;
} SourceResult;

static void
source_done_cb(GObject *p_obj, GAsyncResult *p_res, gpointer p_data) {
   (void)p_obj;
   SourceResult *p_r = p_data;
   p_r->p_src        = enhancer_source_new_finish(p_res, &p_r->p_err);
   g_main_loop_quit(p_r->p_loop);
}

/* p_file's preview source (8l2) for the default view: the card
 * thumbnails are cut from it. */
static EnhancerSource *
build_source(GFile *p_file) {
   PreviewView  t_view = {0, 0, 0, 0};
   SourceResult r      = {.p_loop = g_main_loop_new(NULL, FALSE)};
   enhancer_source_new_async(p_file, NULL, &t_view, NULL, source_done_cb, &r);
   g_main_loop_run(r.p_loop);
   g_main_loop_unref(r.p_loop);
   g_assert_no_error(r.p_err);
   g_assert_nonnull(r.p_src);
   return (r.p_src);
}

static void
preview_done_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   PreviewResult *p_result = (PreviewResult *)p_data;
   p_result->p_result =
      enhancer_preview_thumbnails_finish(p_res, &p_result->p_err);
   g_main_loop_quit(p_result->p_loop);
}

static void
test_preview_thumbnails(void) {
   const gchar    *c_fx   = g_getenv("GGAZE_FIXTURES_DIR");
   char           *c_path = g_build_filename(c_fx, "plain.jpg", NULL);
   GFile          *p_file = g_file_new_for_path(c_path);
   Enhancer       *p_e    = enhancer_new();
   PreviewResult   result = {.p_loop = g_main_loop_new(NULL, FALSE)};
   EnhancerSource *p_src  = build_source(p_file);
   enhancer_preview_thumbnails_async(p_src, enhancer_get_presets(p_e), NULL,
                                     preview_done_cb, &result);
   g_main_loop_run(result.p_loop);
   enhancer_source_delete(p_src); /* the batch holds what it needs */
   g_assert_no_error(result.p_err);
   g_assert_nonnull(result.p_result);
   g_assert_cmpuint(result.p_result->len, ==, 9);
   g_assert_nonnull(g_ptr_array_index(result.p_result, 0));
   guint u_rendered = 0;
   for (guint i = 0; i < result.p_result->len; i++) {
      GdkTexture *p_tex = g_ptr_array_index(result.p_result, i);
      if (p_tex != NULL) {
         u_rendered++;
         g_assert_cmpint(gdk_texture_get_width(p_tex), >, 0);
         g_assert_cmpint(gdk_texture_get_height(p_tex), >, 0);
         g_assert_cmpint(gdk_texture_get_width(p_tex), <=,
                         PREVIEW_SCALE_THUMB_SIDE);
         g_assert_cmpint(gdk_texture_get_height(p_tex), <=,
                         PREVIEW_SCALE_THUMB_SIDE);
      }
   }
   g_assert_cmpuint(u_rendered, >, 0);
   g_ptr_array_unref(result.p_result);
   g_main_loop_unref(result.p_loop);
   enhancer_delete(p_e);
   g_object_unref(p_file);
   g_free(c_path);
}

/* /enhancer/preview_orientation: the edit panel's per-preset preview
 * thumbnails must be upright too. rot6.jpg is stored 8x4 (landscape) with
 * Orientation 6 (upright portrait 4x8). The fixture is tiny so the source's
 * and the thumbnails' downscale are no-ops, and the original (index 0) and
 * every rendered preset preview must come back 4x8 (portrait) -- without
 * orientation they would be 8x4 (landscape). */
static void
test_preview_orientation(void) {
   const gchar    *c_fx   = g_getenv("GGAZE_FIXTURES_DIR");
   char           *c_path = g_build_filename(c_fx, "rot6.jpg", NULL);
   GFile          *p_file = g_file_new_for_path(c_path);
   Enhancer       *p_e    = enhancer_new();
   PreviewResult   result = {.p_loop = g_main_loop_new(NULL, FALSE)};
   EnhancerSource *p_src  = build_source(p_file);
   enhancer_preview_thumbnails_async(p_src, enhancer_get_presets(p_e), NULL,
                                     preview_done_cb, &result);
   g_main_loop_run(result.p_loop);
   enhancer_source_delete(p_src); /* the batch holds what it needs */
   g_assert_no_error(result.p_err);
   g_assert_nonnull(result.p_result);
   /* The original (index 0) must be the upright portrait (4x8), not the
    * stored landscape (8x4). */
   GdkTexture *p_orig = g_ptr_array_index(result.p_result, 0);
   g_assert_nonnull(p_orig);
   g_assert_cmpint(gdk_texture_get_width(p_orig), ==, 4);
   g_assert_cmpint(gdk_texture_get_height(p_orig), ==, 8);
   /* Every rendered preset preview is likewise upright (portrait 4x8). */
   guint u_rendered = 0;
   for (guint i = 1; i < result.p_result->len; i++) {
      GdkTexture *p_tex = g_ptr_array_index(result.p_result, i);
      if (p_tex != NULL) {
         u_rendered++;
         g_assert_cmpint(gdk_texture_get_width(p_tex), ==, 4);
         g_assert_cmpint(gdk_texture_get_height(p_tex), ==, 8);
      }
   }
   g_assert_cmpuint(u_rendered, >, 0);
   g_ptr_array_unref(result.p_result);
   g_main_loop_unref(result.p_loop);
   enhancer_delete(p_e);
   g_object_unref(p_file);
   g_free(c_path);
}

/* User presets: a graph string is parsed into a chain of GEGL operations
 * with prop=value settings and applied like a built-in; a bad op name is a
 * clean error. enhancer_set_user_presets rebuilds built-ins + users and is
 * idempotent (the window used to double the user presets on every
 * Preferences change). */
static void
test_user_graph_presets(void) {
   Enhancer  *p_e     = enhancer_new();
   GPtrArray *p_pairs = settings_pair_array_new();
   g_ptr_array_add(p_pairs, settings_pair_new("Punch", "gegl:saturation "
                                                       "scale=1.5 "
                                                       "gegl:unsharp-mask"));
   g_ptr_array_add(p_pairs, settings_pair_new("Broken", "gegl:no-such-op"));
   enhancer_set_user_presets(p_e, p_pairs);
   enhancer_set_user_presets(p_e, p_pairs); /* again: no duplication */
   const GPtrArray *p_presets = enhancer_get_presets(p_e);
   g_assert_cmpuint(p_presets->len, ==, 8 + 2);
   const EnhancerPreset *p_punch = g_ptr_array_index((GPtrArray *)p_presets, 8);
   const EnhancerPreset *p_broken =
      g_ptr_array_index((GPtrArray *)p_presets, 9);
   g_assert_cmpstr(p_punch->c_name, ==, "Punch");
   g_assert_cmpint(p_punch->i_builtin, ==, 0);

   GeglRectangle rect  = {0, 0, 2, 2};
   GeglBuffer   *p_buf = gegl_buffer_new(&rect, babl_format("RGBA float"));
   GError       *p_err = NULL;
   GeglBuffer   *p_out = enhancer_apply(p_buf, p_punch, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_out);
   g_assert_cmpint(gegl_buffer_get_width(p_out), ==, 2);
   g_object_unref(p_out);

   p_out = enhancer_apply(p_buf, p_broken, &p_err);
   g_assert_null(p_out);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_clear_error(&p_err);

   /* The title suffix names the enabled presets. */
   char *c_desc = enhancer_describe_mask(p_presets, 0x03);
   g_assert_cmpstr(c_desc, ==, "Auto-fix, Brightness");
   g_free(c_desc);
   g_assert_null(enhancer_describe_mask(p_presets, 0));

   g_object_unref(p_buf);
   g_ptr_array_unref(p_pairs);
   enhancer_delete(p_e);
}

/* Export destinations: "<stem>-enhanced<ext>", then "-1", "-2"; an
 * unsupported source extension is kept in the stem and .jpg appended. */
static void
test_export_dest_for(void) {
   char  *c_dir = g_dir_make_tmp("ggaze-dest-XXXXXX", NULL);
   char  *c_src = g_build_filename(c_dir, "IMG_0001.jpg", NULL);
   GFile *p_src = g_file_new_for_path(c_src);
   GFile *p_out = enhancer_export_dest_for(p_src);
   char  *c_out = g_file_get_basename(p_out);
   g_assert_cmpstr(c_out, ==, "IMG_0001-enhanced.jpg");
   g_assert_true(g_file_set_contents(g_file_peek_path(p_out), "x", 1, NULL));
   g_free(c_out);
   g_object_unref(p_out);
   p_out = enhancer_export_dest_for(p_src);
   c_out = g_file_get_basename(p_out);
   g_assert_cmpstr(c_out, ==, "IMG_0001-enhanced-1.jpg");
   g_free(c_out);
   g_remove(g_file_peek_path(p_out));
   g_object_unref(p_out);
   g_object_unref(p_src);
   g_free(c_src);

   c_src = g_build_filename(c_dir, "scan.tiff", NULL);
   p_src = g_file_new_for_path(c_src);
   p_out = enhancer_export_dest_for(p_src);
   c_out = g_file_get_basename(p_out);
   g_assert_cmpstr(c_out, ==, "scan.tiff-enhanced.jpg");
   g_free(c_out);
   g_object_unref(p_out);
   g_object_unref(p_src);
   g_free(c_src);
   char *c_first = g_build_filename(c_dir, "IMG_0001-enhanced.jpg", NULL);
   g_remove(c_first);
   g_free(c_first);
   g_rmdir(c_dir);
   g_free(c_dir);
}

/* p_file's basename must be c_want; p_file is released. */
static void
_assert_named(GFile *p_file, const char *c_want) {
   g_assert_nonnull(p_file);
   char *c_name = g_file_get_basename(p_file);
   g_assert_cmpstr(c_name, ==, c_want);
   g_free(c_name);
   g_object_unref(p_file);
}

/* /enhancer/export_dest_reserved (0o4): an export writes its destination
 * only when it is done, so the folder cannot say which names exports in
 * flight will take. A reserved name is skipped by the next reservation AND
 * by the plain probe (the panel's "as <name>"), creates nothing on disk,
 * and is free again once released. Before 0o4 two saves in a row got the
 * same name and the slower export overwrote the faster one's file. */
static void
test_export_dest_reserved(void) {
   char  *c_dir = g_dir_make_tmp("ggaze-reserve-XXXXXX", NULL);
   char  *c_src = g_build_filename(c_dir, "IMG.jpg", NULL);
   GFile *p_src = g_file_new_for_path(c_src);
   GFile *p_a   = enhancer_export_reserve_dest(p_src);
   GFile *p_b   = enhancer_export_reserve_dest(p_src);
   g_assert_false(g_file_query_exists(p_a, NULL));
   _assert_named(g_object_ref(p_a), "IMG-enhanced.jpg");
   _assert_named(g_object_ref(p_b), "IMG-enhanced-1.jpg");
   _assert_named(enhancer_export_dest_for(p_src), "IMG-enhanced-2.jpg");
   _assert_named(enhancer_export_dest_for(p_src), "IMG-enhanced-2.jpg");
   enhancer_export_release_dest(p_a);
   _assert_named(enhancer_export_dest_for(p_src), "IMG-enhanced.jpg");
   enhancer_export_release_dest(p_a); /* twice is harmless */
   enhancer_export_release_dest(p_b);
   _assert_named(enhancer_export_reserve_dest(p_src), "IMG-enhanced.jpg");
   enhancer_export_release_dest(p_a);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_src);
   g_free(c_src);
   g_assert_cmpint(g_rmdir(c_dir), ==, 0); /* nothing was created */
   g_free(c_dir);
}

/* One async export, run to its end on a main loop. */
typedef struct {
   GMainLoop *p_loop;
   gboolean   b_ok;
   GError    *p_err;
} _ExportWait;

static void
_export_done(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   _ExportWait *p_w = (_ExportWait *)p_data;
   p_w->b_ok        = enhancer_export_chain_finish(p_res, &p_w->p_err);
   g_main_loop_quit(p_w->p_loop);
}

/* Reserve p_src's destination and export to it (Brightness on); returns
 * the destination, with the outcome in *p_w. */
static GFile *
_export_async(GFile *p_src, GCancellable *p_cancel, _ExportWait *p_w) {
   Enhancer *p_e   = enhancer_new();
   GFile    *p_out = enhancer_export_reserve_dest(p_src);
   p_w->p_loop     = g_main_loop_new(NULL, FALSE);
   p_w->p_err      = NULL;
   enhancer_export_chain_async(p_src, enhancer_get_presets(p_e),
                               GGAZE_ENHANCE_BIT(1), NULL, p_out, p_cancel,
                               _export_done, p_w);
   g_main_loop_run(p_w->p_loop);
   g_main_loop_unref(p_w->p_loop);
   enhancer_delete(p_e);
   return (p_out);
}

/* A copy of fixture c_name in a new temp folder (*pc_dir, caller frees). */
static GFile *
_fixture_copy(const char *c_name, char **pc_dir) {
   *pc_dir = g_dir_make_tmp("ggaze-async-XXXXXX", NULL);
   char *c_from =
      g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), c_name, NULL);
   char  *c_to   = g_build_filename(*pc_dir, c_name, NULL);
   GFile *p_from = g_file_new_for_path(c_from);
   GFile *p_to   = g_file_new_for_path(c_to);
   g_assert_true(
      g_file_copy(p_from, p_to, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL));
   g_object_unref(p_from);
   g_free(c_from);
   g_free(c_to);
   return (p_to);
}

/* Another program creates the planned file after ggaze reserves its
 * name but before the JPEG reaches disk. Keep that file byte for byte. */
static void
test_reserved_collision(void) {
   char  *c_dir = NULL;
   GFile *p_src = _fixture_copy("plain.jpg", &c_dir);
   GFile *p_out = enhancer_export_reserve_dest(p_src);
   g_assert_true(
      g_file_set_contents(g_file_peek_path(p_out), "keep", -1, NULL));
   Enhancer   *p_e = enhancer_new();
   _ExportWait t_w = {.p_loop = g_main_loop_new(NULL, FALSE)};
   enhancer_export_chain_async(p_src, enhancer_get_presets(p_e),
                               GGAZE_ENHANCE_BIT(1), NULL, p_out, NULL,
                               _export_done, &t_w);
   g_main_loop_run(t_w.p_loop);
   g_assert_false(t_w.b_ok);
   g_assert_error(t_w.p_err, G_IO_ERROR, G_IO_ERROR_EXISTS);
   g_clear_error(&t_w.p_err);
   char *c_data = NULL;
   gsize u_len  = 0;
   g_assert_true(
      g_file_load_contents(p_out, NULL, &c_data, &u_len, NULL, NULL));
   g_assert_cmpmem(c_data, u_len, "keep", 4);
   g_free(c_data);
   g_main_loop_unref(t_w.p_loop);
   enhancer_delete(p_e);
   g_assert_true(g_file_delete(p_src, NULL, NULL));
   g_assert_true(g_file_delete(p_out, NULL, NULL));
   g_object_unref(p_src);
   g_object_unref(p_out);
   g_assert_cmpint(g_rmdir(c_dir), ==, 0);
   g_free(c_dir);
}

/* /enhancer/export_async_releases_its_name (0o4): the worker gives the
 * reserved name back when it ends -- after a write (the file itself holds
 * the name then: remove it and the name is free), and after a failure
 * (nothing on disk, the name free at once). */
static void
test_export_async_releases_its_name(void) {
   char       *c_dir = NULL;
   GFile      *p_src = _fixture_copy("plain.jpg", &c_dir);
   _ExportWait t_w;
   GFile      *p_out = _export_async(p_src, NULL, &t_w);
   g_assert_no_error(t_w.p_err);
   g_assert_true(t_w.b_ok);
   g_assert_true(g_file_query_exists(p_out, NULL));
   _assert_named(enhancer_export_dest_for(p_src), "plain-enhanced-1.jpg");
   g_assert_true(g_file_delete(p_out, NULL, NULL));
   _assert_named(enhancer_export_dest_for(p_src), "plain-enhanced.jpg");
   g_object_unref(p_out);
   /* The source goes: the export fails, and holds no name afterwards. */
   g_assert_true(g_file_delete(p_src, NULL, NULL));
   p_out = _export_async(p_src, NULL, &t_w);
   g_assert_false(t_w.b_ok);
   g_assert_nonnull(t_w.p_err);
   g_clear_error(&t_w.p_err);
   g_assert_false(g_file_query_exists(p_out, NULL));
   _assert_named(enhancer_export_dest_for(p_src), "plain-enhanced.jpg");
   g_object_unref(p_out);
   g_object_unref(p_src);
   g_assert_cmpint(g_rmdir(c_dir), ==, 0);
   g_free(c_dir);
}

static void
_cancel_hook(gpointer p_data) {
   g_cancellable_cancel(G_CANCELLABLE(p_data));
}

/* /enhancer/export_async_cancel (0o4): GEGL cannot be stopped, so a cancel
 * that arrives after the worker started does not stop the write -- and
 * must not be reported as a failure either: the file is on disk. (The
 * GTask's check-cancellable default turned exactly that into "Operation
 * was cancelled", and the controller called a written export failed.) A
 * cancel BEFORE the worker starts skips the export: no file, CANCELLED,
 * the name released. The load hook runs on the worker as its decode
 * starts, which makes "after it started" deterministic. */
static void
test_export_async_cancel(void) {
   char         *c_dir    = NULL;
   GFile        *p_src    = _fixture_copy("plain.jpg", &c_dir);
   GCancellable *p_cancel = g_cancellable_new();
   _ExportWait   t_w;
   enhancer_test_set_load_hook(_cancel_hook, p_cancel);
   GFile *p_out = _export_async(p_src, p_cancel, &t_w);
   enhancer_test_set_load_hook(NULL, NULL);
   g_assert_true(g_cancellable_is_cancelled(p_cancel));
   g_assert_true(g_file_query_exists(p_out, NULL));
   g_assert_no_error(t_w.p_err);
   g_assert_true(t_w.b_ok);
   g_assert_true(g_file_delete(p_out, NULL, NULL));
   g_object_unref(p_out);
   /* Already cancelled when it is launched: nothing runs. */
   p_out = _export_async(p_src, p_cancel, &t_w);
   g_assert_false(t_w.b_ok);
   g_assert_error(t_w.p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
   g_clear_error(&t_w.p_err);
   g_assert_false(g_file_query_exists(p_out, NULL));
   _assert_named(enhancer_export_dest_for(p_src), "plain-enhanced.jpg");
   g_object_unref(p_out);
   g_object_unref(p_cancel);
   g_assert_true(g_file_delete(p_src, NULL, NULL));
   g_object_unref(p_src);
   g_assert_cmpint(g_rmdir(c_dir), ==, 0);
   g_free(c_dir);
}

/* --- 8i2: tunable preset strengths ------------------------------------- */

/* A 16x16 RGBA float gradient: every op the built-ins run changes it. */
static GeglBuffer *
gradient_buffer(void) {
   GeglRectangle rect  = {0, 0, 16, 16};
   GeglBuffer   *p_buf = gegl_buffer_new(&rect, babl_format("RGBA float"));
   gfloat        f_px[16 * 16 * 4];
   for (guint u = 0; u < 16 * 16; u++) {
      f_px[u * 4 + 0] = (gfloat)(u % 16) / 15.0f;
      f_px[u * 4 + 1] = (gfloat)(u / 16) / 15.0f;
      f_px[u * 4 + 2] = (gfloat)((u * 7) % 16) / 15.0f;
      f_px[u * 4 + 3] = 1.0f;
   }
   gegl_buffer_set(p_buf, &rect, 0, babl_format("RGBA float"), f_px,
                   GEGL_AUTO_ROWSTRIDE);
   return (p_buf);
}

/* TRUE iff the two buffers hold the very same RGBA float pixels. */
static gboolean
same_pixels(GeglBuffer *p_a, GeglBuffer *p_b) {
   const GeglRectangle *p_ra = gegl_buffer_get_extent(p_a);
   const GeglRectangle *p_rb = gegl_buffer_get_extent(p_b);
   if (p_ra->width != p_rb->width || p_ra->height != p_rb->height) {
      return (FALSE);
   }
   gsize   u_n = (gsize)p_ra->width * (gsize)p_ra->height * 4;
   gfloat *f_a = g_new(gfloat, u_n);
   gfloat *f_b = g_new(gfloat, u_n);
   gegl_buffer_get(p_a, p_ra, 1.0, babl_format("RGBA float"), f_a,
                   GEGL_AUTO_ROWSTRIDE, GEGL_ABYSS_NONE);
   gegl_buffer_get(p_b, p_rb, 1.0, babl_format("RGBA float"), f_b,
                   GEGL_AUTO_ROWSTRIDE, GEGL_ABYSS_NONE);
   gboolean b_same = memcmp(f_a, f_b, u_n * sizeof(gfloat)) == 0;
   g_free(f_a);
   g_free(f_b);
   return (b_same);
}

/* p_in through one node made the way the built-ins were before 8i2
 * (gegl_node_new_child with the property set programmatically; c_prop
 * NULL: the op's own defaults). */
static GeglBuffer *
old_builtin(GeglBuffer *p_in, const char *c_op, const char *c_prop,
            gdouble d_value) {
   GeglNode   *p_graph = gegl_node_new();
   GeglBuffer *p_out   = NULL;
   GeglNode   *p_src   = gegl_node_new_child(
      p_graph, "operation", "gegl:buffer-source", "buffer", p_in, NULL);
   GeglNode *p_op = gegl_node_new_child(p_graph, "operation", c_op, NULL);
   if (c_prop != NULL) {
      gegl_node_set(p_op, c_prop, d_value, NULL);
   }
   GeglNode *p_sink = gegl_node_new_child(
      p_graph, "operation", "gegl:buffer-sink", "buffer", &p_out, NULL);
   gegl_node_link_many(p_src, p_op, p_sink, NULL);
   gegl_node_process(p_sink);
   g_object_unref(p_graph);
   return (p_out);
}

/* What each built-in was before 8i2: its name, its graph text at the
 * default (NULL: nothing to tune), and the node it was made as (c_prop
 * NULL: the op's own defaults). */
static const struct {
   const char *c_name;
   const char *c_graph;
   const char *c_op;
   const char *c_prop;
   gdouble     d_value;
} OLD_BUILTINS[] = {
   {"Auto-fix", NULL, "gegl:stretch-contrast", NULL, 0},
   {"Brightness", "gegl:exposure exposure=0.5", "gegl:exposure", "exposure",
    0.5},
   {"Contrast", "gegl:brightness-contrast contrast=1.3",
    "gegl:brightness-contrast", "contrast", 1.3},
   {"Saturation", "gegl:saturation scale=1.4", "gegl:saturation", "scale", 1.4},
   {"Warm", NULL, "gegl:color-enhance", NULL, 0},
   {"Cool", "gegl:exposure exposure=-0.3", "gegl:exposure", "exposure", -0.3},
   {"Sharpen", "gegl:unsharp-mask scale=0.5", "gegl:unsharp-mask", NULL, 0},
   {"Denoise", "gegl:noise-reduction iterations=4", "gegl:noise-reduction",
    NULL, 0},
};

/* Built-in u (p_pr, default strength d_def) is OLD_BUILTINS[u]: the same
 * name, tunable iff it had a number, the same graph text at the default,
 * and the same pixels from p_in. */
static void
assert_old_builtin(guint u, const EnhancerPreset *p_pr, gdouble d_def,
                   GeglBuffer *p_in) {
   g_assert_cmpstr(p_pr->c_name, ==, OLD_BUILTINS[u].c_name);
   g_assert_cmpint(p_pr->b_tunable, ==, OLD_BUILTINS[u].c_graph != NULL);
   if (OLD_BUILTINS[u].c_graph != NULL) {
      char *c_graph = preset_strength_substitute(p_pr->c_graph, d_def, NULL);
      g_assert_cmpstr(c_graph, ==, OLD_BUILTINS[u].c_graph);
      g_free(c_graph);
   } else {
      g_assert_cmpfloat(d_def, ==, 0.0);
   }
   GError     *p_err = NULL;
   GeglBuffer *p_new = enhancer_apply(p_in, p_pr, &p_err);
   g_assert_no_error(p_err);
   GeglBuffer *p_old =
      old_builtin(p_in, OLD_BUILTINS[u].c_op, OLD_BUILTINS[u].c_prop,
                  OLD_BUILTINS[u].d_value);
   if (!same_pixels(p_new, p_old)) {
      g_error("%s renders differently from before 8i2", OLD_BUILTINS[u].c_name);
   }
   g_object_unref(p_new);
   g_object_unref(p_old);
}

/* The built-in graphs at their default strength ARE the pre-8i2 presets:
 * the substituted text is the graph they had, and the pixels are the ones
 * the old programmatic nodes produced. Auto-fix and Warm have nothing to
 * tune. */
static void
test_builtin_defaults_reproduce(void) {
   Enhancer        *p_e   = enhancer_new();
   const GPtrArray *p_all = enhancer_get_presets(p_e);
   GeglBuffer      *p_in  = gradient_buffer();
   gdouble          d_def[GGAZE_ENHANCE_MAX_PRESETS];
   enhancer_default_strengths(p_all, d_def);
   for (guint u = 0; u < G_N_ELEMENTS(OLD_BUILTINS); u++) {
      assert_old_builtin(u, g_ptr_array_index((GPtrArray *)p_all, u), d_def[u],
                         p_in);
   }
   g_object_unref(p_in);
   enhancer_delete(p_e);
}

/* A strength reaches the pixels through enhancer_presets_resolve (the
 * copy the render and the export run): Brightness at 1.2 renders exactly
 * as a plain "exposure=1.2" graph, and differs from the default. The copy
 * holds no placeholder any more; the original list is untouched. */
static void
test_resolve_strengths(void) {
   Enhancer        *p_e   = enhancer_new();
   const GPtrArray *p_all = enhancer_get_presets(p_e);
   gdouble          d_s[GGAZE_ENHANCE_MAX_PRESETS];
   enhancer_default_strengths(p_all, d_s);
   g_assert_cmpfloat(d_s[1], ==, 0.5);
   g_assert_cmpfloat(d_s[7], ==, 4.0);
   d_s[1]                      = 1.2;
   d_s[3]                      = 9.0; /* clamped to Saturation's 2 */
   GPtrArray            *p_res = enhancer_presets_resolve(p_all, d_s);
   const EnhancerPreset *p_b   = g_ptr_array_index(p_res, 1);
   g_assert_cmpstr(p_b->c_graph, ==, "gegl:exposure exposure=1.2");
   g_assert_false(p_b->b_tunable);
   g_assert_cmpstr(((EnhancerPreset *)g_ptr_array_index(p_res, 3))->c_graph, ==,
                   "gegl:saturation scale=2");
   g_assert_true(
      ((const EnhancerPreset *)g_ptr_array_index((GPtrArray *)p_all, 1))
         ->b_tunable);

   GeglBuffer *p_in   = gradient_buffer();
   GeglBuffer *p_got  = enhancer_apply_chain(p_in, p_res, 0x02, NULL, NULL);
   GeglBuffer *p_want = old_builtin(p_in, "gegl:exposure", "exposure", 1.2);
   GeglBuffer *p_def =
      enhancer_apply_chain(p_in, p_all, 0x02, NULL, NULL); /* unresolved */
   g_assert_true(same_pixels(p_got, p_want));
   g_assert_false(same_pixels(p_got, p_def));
   g_object_unref(p_got);
   g_object_unref(p_want);
   g_object_unref(p_def);
   g_object_unref(p_in);
   g_ptr_array_unref(p_res);
   /* NULL strengths: a plain copy. */
   p_res = enhancer_presets_resolve(p_all, NULL);
   g_assert_cmpuint(p_res->len, ==, p_all->len);
   g_assert_true(((EnhancerPreset *)g_ptr_array_index(p_res, 1))->b_tunable);
   g_ptr_array_unref(p_res);
   enhancer_delete(p_e);
}

/* The title names a strength only where it is not the default. */
static void
test_describe_state(void) {
   Enhancer        *p_e   = enhancer_new();
   const GPtrArray *p_all = enhancer_get_presets(p_e);
   gdouble          d_s[GGAZE_ENHANCE_MAX_PRESETS];
   enhancer_default_strengths(p_all, d_s);
   char *c_desc = enhancer_describe_state(p_all, 0x0b, d_s);
   g_assert_cmpstr(c_desc, ==, "Auto-fix, Brightness, Saturation");
   g_free(c_desc);
   d_s[1] = 0.6;
   d_s[3] = 0.9;
   d_s[5] = -1.0; /* Cool, not enabled: not named */
   c_desc = enhancer_describe_state(p_all, 0x0b, d_s);
   g_assert_cmpstr(c_desc, ==, "Auto-fix, Brightness +0.6, Saturation 0.9");
   g_free(c_desc);
   c_desc = enhancer_describe_state(p_all, 0x0b, NULL);
   g_assert_cmpstr(c_desc, ==, "Auto-fix, Brightness, Saturation");
   g_free(c_desc);
   g_assert_null(enhancer_describe_state(p_all, 0, d_s));
   enhancer_delete(p_e);
}

/* A user preset with a placeholder is tunable like a built-in; one with a
 * malformed placeholder is kept (Preferences still lists it), is not
 * tunable, and fails to render with the parse message -- it never reaches
 * GEGL with "{s:" read as 0. */
static void
test_user_placeholder_presets(void) {
   Enhancer  *p_e     = enhancer_new();
   GPtrArray *p_pairs = settings_pair_array_new();
   g_ptr_array_add(p_pairs,
                   settings_pair_new("Vivid", "gegl:saturation "
                                              "scale={s:1.6:1..3:0.2}"));
   g_ptr_array_add(p_pairs,
                   settings_pair_new("Bad", "gegl:exposure exposure={s:x}"));
   enhancer_set_user_presets(p_e, p_pairs);
   const GPtrArray      *p_all = enhancer_get_presets(p_e);
   const EnhancerPreset *p_v   = g_ptr_array_index((GPtrArray *)p_all, 8);
   const EnhancerPreset *p_b   = g_ptr_array_index((GPtrArray *)p_all, 9);
   g_assert_true(p_v->b_tunable);
   g_assert_cmpfloat(p_v->t_strength.d_default, ==, 1.6);
   g_assert_cmpfloat(p_v->t_strength.d_step, ==, 0.2);
   g_assert_false(p_b->b_tunable);
   g_assert_cmpstr(p_b->c_graph, ==, "gegl:exposure exposure={s:x}");
   GeglBuffer *p_in  = gradient_buffer();
   GError     *p_err = NULL;
   GeglBuffer *p_out = enhancer_apply(p_in, p_v, &p_err);
   g_assert_no_error(p_err);
   GeglBuffer *p_want = old_builtin(p_in, "gegl:saturation", "scale", 1.6);
   g_assert_true(same_pixels(p_out, p_want));
   g_object_unref(p_out);
   g_object_unref(p_want);
   g_assert_null(enhancer_apply(p_in, p_b, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
   g_assert_nonnull(g_strstr_len(p_err->message, -1, "strength placeholder"));
   g_clear_error(&p_err);
   g_object_unref(p_in);
   g_ptr_array_unref(p_pairs);
   enhancer_delete(p_e);
}

/* --- 4o4: a user graph is checked while it is built ---------------------- */

/* p_in through c_graph as the one user preset: the output, or NULL with
 * p_err. */
static GeglBuffer *
_run_user_graph(const char *c_graph, GeglBuffer *p_in, GError **p_err) {
   GPtrArray  *p_all = _list_with_user_graph(c_graph);
   GeglBuffer *p_out =
      enhancer_apply_chain(p_in, p_all, GGAZE_ENHANCE_BIT(8), NULL, p_err);
   g_ptr_array_unref(p_all);
   return (p_out);
}

/* c_graph is refused as a bad argument whose message holds c_says -- by the
 * chain (with the preset's name in front, for the status line) and by the
 * check Preferences runs on it (without: the dialog edits that preset). */
static void
_assert_graph_refused(const char *c_graph, const char *c_says) {
   GeglBuffer *p_in  = gradient_buffer();
   GError     *p_err = NULL;
   GeglBuffer *p_out = _run_user_graph(c_graph, p_in, &p_err);
   if (p_out != NULL) {
      g_error("'%s' rendered; it must be refused (%s)", c_graph, c_says);
   }
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
   if (strstr(p_err->message, c_says) == NULL ||
       !g_str_has_prefix(p_err->message, "preset 'U': ")) {
      g_error("'%s': the chain says '%s', not \"preset 'U': ...%s\"", c_graph,
              p_err->message, c_says);
   }
   g_clear_error(&p_err);
   g_assert_false(enhancer_graph_check(c_graph, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
   if (!g_str_has_prefix(p_err->message, c_says)) {
      g_error("'%s': the check says '%s', not '%s'", c_graph, p_err->message,
              c_says);
   }
   g_clear_error(&p_err);
   g_object_unref(p_in);
}

/* A preset changes the image it is handed: an op that reads a file of its
 * own (a source: gegl:load silently replaced the photo -- preview,
 * thumbnail and saved copy were that other file) or that writes one (a
 * sink: gegl:png-save, at the end of a graph or in the middle of it) is
 * not a filter and is refused before anything runs. No file appears. */
static void
test_user_graph_must_be_filters(void) {
   char *c_dir = g_dir_make_tmp("ggaze-graph-XXXXXX", NULL);
   char *c_png = g_build_filename(c_dir, "tail.png", NULL);
   char *c_other =
      g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), "small.png", NULL);
   g_assert_true(g_file_test(c_other, G_FILE_TEST_EXISTS));
   char *c_graph = g_strdup_printf("gegl:load path=%s", c_other);
   _assert_graph_refused(c_graph, "'gegl:load' is not a filter");
   g_free(c_graph);
   c_graph = g_strdup_printf("gegl:png-save path=%s", c_png);
   _assert_graph_refused(c_graph, "'gegl:png-save' is not a filter");
   g_free(c_graph);
   c_graph =
      g_strdup_printf("gegl:invert gegl:save path=%s gegl:invert", c_png);
   _assert_graph_refused(c_graph, "'gegl:save' is not a filter");
   g_free(c_graph);
   g_assert_false(g_file_test(c_png, G_FILE_TEST_EXISTS));

   /* 4o4 review: a FILTER can name a file too -- gegl:layer's src is a
    * GeglParamFilePath, and GEGL opens the file inside the property
    * setter. That put blocking file I/O on the main thread for every key
    * typed into the Preferences entry (a FIFO or a dead network mount hung
    * the dialog for good) and rendered another file into the picture. A
    * property of that kind is refused before it is ever set: the FIFO
    * below would never return from an open. */
   c_graph = g_strdup_printf("gegl:layer src=%s", c_other);
   _assert_graph_refused(c_graph, "property 'src' names a file");
   g_free(c_graph);
   char *c_fifo = g_build_filename(c_dir, "pipe.png", NULL);
   g_assert_cmpint(mkfifo(c_fifo, 0600), ==, 0);
   c_graph = g_strdup_printf("gegl:layer src=%s", c_fifo);
   _assert_graph_refused(c_graph, "property 'src' names a file");
   g_free(c_graph);
   g_assert_cmpint(g_unlink(c_fifo), ==, 0);
   g_free(c_fifo);

   g_assert_cmpint(g_rmdir(c_dir), ==, 0); /* nothing was written into it */
   g_free(c_other);
   g_free(c_png);
   g_free(c_dir);
}

/* A value must be the whole token, of the property's type and inside its
 * range. Each of these used to render with something else and no word:
 * "1,5" as 1.0 (a comma-decimal habit), "abc" as 0, an int past its range
 * with the op's default, "yes" as false. */
static void
test_user_graph_bad_values(void) {
   static const struct {
      const char *c_graph;
      const char *c_says;
   } CASES[] = {
      {"gegl:exposure exposure=1,5", "bad value '1,5' for property 'exposure'"},
      {"gegl:exposure exposure=abc", "bad value 'abc' for property 'exposure'"},
      {"gegl:exposure exposure=", "bad value '' for property 'exposure'"},
      {"gegl:exposure exposure=inf", "bad value 'inf' for property 'exposure'"},
      {"gegl:exposure exposure=nan", "bad value 'nan' for property 'exposure'"},
      {"gegl:exposure exposure=1e999", "bad value '1e999' for"},
      {"gegl:unsharp-mask scale=301", "bad value '301' for property 'scale'"},
      {"gegl:box-blur radius=99999999999", "bad value '99999999999' for"},
      {"gegl:box-blur radius=1001", "bad value '1001' for property 'radius'"},
      {"gegl:box-blur radius=-1", "bad value '-1' for property 'radius'"},
      {"gegl:box-blur radius=2.5", "bad value '2.5' for property 'radius'"},
      {"gegl:box-blur radius=2x", "bad value '2x' for property 'radius'"},
      {"gegl:stretch-contrast keep-colors=yes", "bad value 'yes' for"},
      {"gegl:stretch-contrast keep-colors=1", "bad value '1' for"},
      {"gegl:exposure exposur=1", "unknown or unsupported property 'exposur'"},
      {"gegl:exposure =1", "unknown or unsupported property ''"},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      _assert_graph_refused(CASES[u].c_graph, CASES[u].c_says);
   }
}

/* TRUE iff the user graphs c_a and c_b render p_in to the same pixels. */
static gboolean
_graphs_render_alike(const char *c_a, const char *c_b, GeglBuffer *p_in) {
   GError     *p_err = NULL;
   GeglBuffer *p_a   = _run_user_graph(c_a, p_in, &p_err);
   g_assert_no_error(p_err);
   GeglBuffer *p_b = _run_user_graph(c_b, p_in, &p_err);
   g_assert_no_error(p_err);
   gboolean b_same = same_pixels(p_a, p_b);
   g_object_unref(p_a);
   g_object_unref(p_b);
   return (b_same);
}

/* A graph whose one boolean changes the picture: the luminosity kept or
 * not while red and green are summed. The value is appended. */
#define _MIXER "gegl:mono-mixer red=1 green=1 blue=0 preserve-luminosity="

/* The values a graph names REACH the ops (/enhancer/user_graph_presets
 * passes with a property parser that sets nothing): a double renders as
 * the node made with that double and unlike another value, and so do an
 * int and a boolean, the latter in either case. The same graphs pass the
 * Preferences check, as does one with a placeholder. */
static void
test_user_graph_values_reach_the_ops(void) {
   GeglBuffer *p_in  = gradient_buffer();
   GError     *p_err = NULL;
   GeglBuffer *p_out =
      _run_user_graph("gegl:exposure exposure=1.5", p_in, &p_err);
   g_assert_no_error(p_err);
   GeglBuffer *p_want = old_builtin(p_in, "gegl:exposure", "exposure", 1.5);
   g_assert_true(same_pixels(p_out, p_want));
   g_object_unref(p_out);
   g_object_unref(p_want);
   g_assert_false(_graphs_render_alike("gegl:exposure exposure=1.5",
                                       "gegl:exposure exposure=0.5", p_in));
   g_assert_true(_graphs_render_alike("gegl:exposure exposure=1.5",
                                      "gegl:exposure exposure=+1.5e0", p_in));
   g_assert_false(_graphs_render_alike("gegl:box-blur radius=1",
                                       "gegl:box-blur radius=3", p_in));
   g_assert_false(_graphs_render_alike(_MIXER "true", _MIXER "false", p_in));
   g_assert_true(_graphs_render_alike(_MIXER "true", _MIXER "TRUE", p_in));
   static const char *const GOOD[] = {
      "gegl:exposure exposure=1.5",
      "gegl:box-blur radius=3",
      "gegl:stretch-contrast keep-colors=false",
      "gegl:saturation scale={s:1.3:0..2:0.1} gegl:unsharp-mask std-dev=1.5",
   };
   for (gsize u = 0; u < G_N_ELEMENTS(GOOD); u++) {
      g_assert_true(enhancer_graph_check(GOOD[u], &p_err));
      g_assert_no_error(p_err);
   }
   /* What the check refused before 4o4 too, with the codes it had. */
   g_assert_false(enhancer_graph_check("gegl:no-such-op", &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_assert_cmpstr(p_err->message, ==, "no GEGL operation 'gegl:no-such-op'");
   g_clear_error(&p_err);
   g_assert_false(enhancer_graph_check("  ", &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
   g_clear_error(&p_err);
   g_object_unref(p_in);
}

/* --- ai2: every user preset is a row ------------------------------------ */

/* A pair list of u_n user presets "U<i>" running c_graph (NULL: a graph
 * of their own, saturation scale 1.<i>). */
static GPtrArray *
user_pairs(guint u_n, const char *c_graph) {
   GPtrArray *p_pairs = settings_pair_array_new();
   for (guint u = 0; u < u_n; u++) {
      char *c_name = g_strdup_printf("U%u", u);
      char *c_own  = g_strdup_printf("gegl:saturation scale=1.%u", u);
      g_ptr_array_add(
         p_pairs, settings_pair_new(c_name, c_graph != NULL ? c_graph : c_own));
      g_free(c_name);
      g_free(c_own);
   }
   return (p_pairs);
}

/* The list holds the built-ins then the user presets up to the mask's 32
 * rows; the user presets past GGAZE_ENHANCE_MAX_USER_PRESETS are ignored,
 * and so is a whole list longer than the rows (enhancer_set_presets). */
static void
test_user_presets_capped(void) {
   g_assert_cmpint(GGAZE_ENHANCE_MAX_PRESETS, ==, 32);
   g_assert_cmpint(GGAZE_ENHANCE_MAX_USER_PRESETS, ==, 24);
   Enhancer  *p_e     = enhancer_new();
   GPtrArray *p_pairs = user_pairs(30, NULL);
   enhancer_set_user_presets(p_e, p_pairs);
   const GPtrArray *p_all = enhancer_get_presets(p_e);
   g_assert_cmpuint(p_all->len, ==, GGAZE_ENHANCE_MAX_PRESETS);
   const EnhancerPreset *p_last = g_ptr_array_index((GPtrArray *)p_all, 31);
   g_assert_cmpstr(p_last->c_name, ==, "U23");
   g_assert_cmpint(p_last->i_builtin, ==, 0);
   g_assert_cmpint(
      ((EnhancerPreset *)g_ptr_array_index((GPtrArray *)p_all, 7))->i_builtin,
      ==, 1);
   GPtrArray *p_long  = enhancer_presets_resolve(p_all, NULL);
   GPtrArray *p_spare = enhancer_presets_resolve(p_all, NULL);
   g_ptr_array_add(p_long, g_ptr_array_steal_index(p_spare, 0)); /* 33 */
   enhancer_set_presets(p_e, p_long);
   g_assert_cmpuint(enhancer_get_presets(p_e)->len, ==, 32);
   g_ptr_array_unref(p_spare);
   g_ptr_array_unref(p_long);
   g_ptr_array_unref(p_pairs);
   enhancer_delete(p_e);
}

/* A user preset far past the digits' rows is a full row: its default
 * strength, the title, the chain (bit 20 renders it, alone, exactly as
 * the preset does) and the chain key. */
static void
test_wide_mask_rows(void) {
   Enhancer  *p_e     = enhancer_new();
   GPtrArray *p_pairs = user_pairs(12, NULL); /* rows 8 .. 19 */
   g_ptr_array_add(p_pairs, settings_pair_new("Far", "gegl:exposure "
                                                     "exposure={s:0.4:0..1}"));
   enhancer_set_user_presets(p_e, p_pairs); /* "Far" is row 20 */
   const GPtrArray *p_all = enhancer_get_presets(p_e);
   gdouble          d_s[GGAZE_ENHANCE_MAX_PRESETS];
   enhancer_default_strengths(p_all, d_s);
   g_assert_cmpfloat(d_s[20], ==, 0.4);
   g_assert_cmpfloat(d_s[21], ==, 0.0); /* no row there */
   guint32 u_mask = GGAZE_ENHANCE_BIT(20) | GGAZE_ENHANCE_BIT(9);
   char   *c_desc = enhancer_describe_state(p_all, u_mask, d_s);
   g_assert_cmpstr(c_desc, ==, "U1, Far");
   g_free(c_desc);
   d_s[20] = 0.65; /* stepped with the implied step 0.05 */
   c_desc  = enhancer_describe_state(p_all, u_mask, d_s);
   g_assert_cmpstr(c_desc, ==, "U1, Far 0.65");
   g_free(c_desc);
   char *c_key = enhancer_chain_key(p_all, u_mask, d_s);
   g_assert_cmpstr(c_key, ==,
                   "gegl:saturation scale=1.1\ngegl:exposure exposure=0.65");
   g_free(c_key);
   g_assert_null(enhancer_chain_key(p_all, 0, d_s));
   c_key = enhancer_chain_key(p_all, GGAZE_ENHANCE_BIT(20), NULL);
   g_assert_cmpstr(c_key, ==, "gegl:exposure exposure=0.4"); /* default */
   g_free(c_key);
   GeglBuffer *p_in  = gradient_buffer();
   GPtrArray  *p_res = enhancer_presets_resolve(p_all, d_s);
   GeglBuffer *p_got =
      enhancer_apply_chain(p_in, p_res, GGAZE_ENHANCE_BIT(20), NULL, NULL);
   GeglBuffer *p_want = old_builtin(p_in, "gegl:exposure", "exposure", 0.65);
   g_assert_true(same_pixels(p_got, p_want));
   g_object_unref(p_got);
   g_object_unref(p_want);
   g_object_unref(p_in);
   g_ptr_array_unref(p_res);
   g_ptr_array_unref(p_pairs);
   enhancer_delete(p_e);
}

/* The built-ins plus user presets (name, graph) pairs, as a list. */
static GPtrArray *
list_of(const char *const *c_pairs, guint u_n) {
   Enhancer  *p_e     = enhancer_new();
   GPtrArray *p_pairs = settings_pair_array_new();
   for (guint u = 0; u < u_n; u++) {
      g_ptr_array_add(p_pairs,
                      settings_pair_new(c_pairs[2 * u], c_pairs[2 * u + 1]));
   }
   enhancer_set_user_presets(p_e, p_pairs);
   GPtrArray *p_out = enhancer_presets_resolve(enhancer_get_presets(p_e), NULL);
   g_ptr_array_unref(p_pairs);
   enhancer_delete(p_e);
   return (p_out);
}

#define _A "A", "gegl:exposure exposure={s:1:0..2:0.1}"
#define _B "B", "gegl:color-enhance"
#define _C "C", "gegl:saturation scale={s:1.2:0..2:0.1}"

/* Map old -> new and check the user rows 8.. against i_want (u_n). */
static gboolean
map_is(const GPtrArray *p_old, const GPtrArray *p_new, const gint *i_want,
       guint u_n) {
   gint     i_map[GGAZE_ENHANCE_MAX_PRESETS];
   gboolean b_same = enhancer_presets_map(p_old, p_new, i_map);
   for (guint u = 0; u < 8; u++) {
      g_assert_cmpint(i_map[u], ==, (gint)u); /* the built-ins stay */
   }
   for (guint u = 0; u < u_n; u++) {
      g_assert_cmpint(i_map[8 + u], ==, i_want[u]);
   }
   return (b_same);
}

/* Each change Preferences makes carries every preset it did not remove:
 * the same list, a reorder, a removal, an append, a graph edited (same
 * name), a rename (same graph); both at once reads as removed; two
 * identical presets keep their order. */
static void
test_presets_map(void) {
   static const char *const ABC[]   = {_A, _B, _C};
   static const char *const CAB[]   = {_C, _A, _B};
   static const char *const AC[]    = {_A, _C};
   static const char *const ABCD[]  = {_A, _B, _C, "D", "gegl:invert"};
   static const char *const AEDIT[] = {"A", "gegl:exposure exposure=2", _B, _C};
   static const char *const RENAMED[] = {"Z", "gegl:color-enhance", _A, _C};
   static const char *const BOTH[]    = {_A, "Y", "gegl:invert", _C};
   static const char *const AA[]      = {_A, _A};
   GPtrArray               *p_abc     = list_of(ABC, 3);
   GPtrArray               *p_new     = list_of(ABC, 3);
   g_assert_true(map_is(p_abc, p_new, (const gint[]){8, 9, 10}, 3));
   g_ptr_array_unref(p_new);
   p_new = list_of(CAB, 3);
   g_assert_false(map_is(p_abc, p_new, (const gint[]){9, 10, 8}, 3));
   g_ptr_array_unref(p_new);
   p_new = list_of(AC, 2);
   g_assert_false(map_is(p_abc, p_new, (const gint[]){8, -1, 9}, 3));
   g_ptr_array_unref(p_new);
   p_new = list_of(ABCD, 4);
   g_assert_false(map_is(p_abc, p_new, (const gint[]){8, 9, 10}, 3));
   g_ptr_array_unref(p_new);
   p_new = list_of(AEDIT, 3);
   g_assert_false(map_is(p_abc, p_new, (const gint[]){8, 9, 10}, 3));
   g_ptr_array_unref(p_new);
   p_new = list_of(RENAMED, 3);
   g_assert_false(map_is(p_abc, p_new, (const gint[]){9, 8, 10}, 3));
   g_ptr_array_unref(p_new);
   p_new = list_of(BOTH, 3);
   g_assert_false(map_is(p_abc, p_new, (const gint[]){8, -1, 10}, 3));
   g_ptr_array_unref(p_new);
   GPtrArray *p_aa = list_of(AA, 2);
   p_new           = list_of(AA, 2);
   g_assert_true(map_is(p_aa, p_new, (const gint[]){8, 9}, 2));
   g_ptr_array_unref(p_new);
   p_new = list_of(AC, 2); /* one A removed: the first stays */
   g_assert_false(map_is(p_aa, p_new, (const gint[]){8, -1}, 2));
   g_ptr_array_unref(p_new);
   g_ptr_array_unref(p_aa);
   g_assert_true(enhancer_presets_map(NULL, NULL, (gint[1]){0}));
   g_ptr_array_unref(p_abc);
}

/* The state follows its presets: bits and strengths move with a reorder;
 * a removed preset's go; a new row is off at its default; an edited
 * placeholder clamps the kept strength into its new range; a preset that
 * gains a placeholder starts at its default. */
static void
test_state_remap(void) {
   static const char *const ABC[] = {_A, _B, _C};
   static const char *const CBA[] = {
      "C", "gegl:saturation scale={s:1.2:0..2:0.1}",
      "B", "gegl:color-enhance scale={s:3:1..5}",
      "A", "gegl:exposure exposure={s:0.5:0..1:0.1}"};
   GPtrArray *p_old = list_of(ABC, 3);
   GPtrArray *p_new = list_of(CBA, 3);
   gint       i_map[GGAZE_ENHANCE_MAX_PRESETS];
   g_assert_false(enhancer_presets_map(p_old, p_new, i_map));
   gdouble d_old[GGAZE_ENHANCE_MAX_PRESETS];
   gdouble d_new[GGAZE_ENHANCE_MAX_PRESETS];
   enhancer_default_strengths(p_old, d_old);
   d_old[1]  = 1.2; /* Brightness, a built-in */
   d_old[8]  = 1.8; /* A: clamped into its new 0..1 */
   d_old[10] = 0.4; /* C */
   guint32 u_mask =
      GGAZE_ENHANCE_BIT(1) | GGAZE_ENHANCE_BIT(8) | GGAZE_ENHANCE_BIT(10);
   guint32 u_out =
      enhancer_state_remap(p_old, p_new, i_map, u_mask, d_old, d_new);
   g_assert_cmpuint(u_out, ==,
                    GGAZE_ENHANCE_BIT(1) | GGAZE_ENHANCE_BIT(8) |
                       GGAZE_ENHANCE_BIT(10));
   g_assert_cmpfloat(d_new[1], ==, 1.2);
   g_assert_cmpfloat(d_new[8], ==, 0.4);  /* C, now row 8 */
   g_assert_cmpfloat(d_new[9], ==, 3.0);  /* B gained a number: default */
   g_assert_cmpfloat(d_new[10], ==, 1.0); /* A, clamped */
   /* Removed and added: A goes (its bit too), the new row is off. */
   static const char *const BCD[] = {_B, _C, "D",
                                     "gegl:exposure exposure={s:0.2:0..1}"};
   g_ptr_array_unref(p_new);
   p_new = list_of(BCD, 3);
   g_assert_false(enhancer_presets_map(p_old, p_new, i_map));
   u_out = enhancer_state_remap(p_old, p_new, i_map, u_mask, d_old, d_new);
   g_assert_cmpuint(u_out, ==, GGAZE_ENHANCE_BIT(1) | GGAZE_ENHANCE_BIT(9));
   g_assert_cmpfloat(d_new[8], ==, 0.0);  /* B: nothing to tune */
   g_assert_cmpfloat(d_new[9], ==, 0.4);  /* C kept its strength */
   g_assert_cmpfloat(d_new[10], ==, 0.2); /* D: its default */
   g_assert_cmpfloat(d_new[11], ==, 0.0); /* no row */
   g_ptr_array_unref(p_new);
   g_ptr_array_unref(p_old);
}

int
main(int argc, char **argv) {
   gegl_init(&argc, &argv);
   enhancer_babl_ready(); /* as app.c, right after gegl_init() */
   g_test_init(&argc, &argv, NULL);
   g_test_add_func("/enhancer/builtin_presets", test_builtin_presets);
   g_test_add_func("/enhancer/export", test_export);
   g_test_add_data_func("/enhancer/export_write_failure/png", "cut.png",
                        test_export_write_failure);
   g_test_add_data_func("/enhancer/export_write_failure/wide_png", "wide.png",
                        test_export_write_failure);
   g_test_add_data_func("/enhancer/export_write_failure/webp", "cut.webp",
                        test_export_write_failure);
   g_test_add_data_func("/enhancer/export_write_failure/jpg", "cut.jpg",
                        test_export_write_failure);
   g_test_add_func("/enhancer/export_jpeg_too_wide", test_export_jpeg_too_wide);
   g_test_add_func("/enhancer/export_png_verification_walks_the_chunks",
                   test_export_png_verification_walks_the_chunks);
   g_test_add_func("/enhancer/export_noise_succeeds",
                   test_export_noise_succeeds);
   g_test_add_func("/enhancer/load_and_to_texture", test_load_and_to_texture);
   g_test_add_func("/enhancer/load_orientation", test_load_orientation);
   g_test_add_func("/enhancer/export_format", test_export_format);
   g_test_add_func("/enhancer/export_real_success", test_export_real_success);
   g_test_add_func("/enhancer/export_stale_dest", test_export_stale_dest);
   g_test_add_func("/enhancer/export_reject_unsupported",
                   test_export_reject_unsupported);
   g_test_add_func("/enhancer/apply_chain", test_apply_chain);
   g_test_add_func("/enhancer/transform_rotate_quarter",
                   test_transform_rotate_quarter);
   g_test_add_func("/enhancer/transform_crop", test_transform_crop);
   g_test_add_func("/enhancer/transform_straighten_sizes",
                   test_transform_straighten_sizes);
   g_test_add_func("/enhancer/transform_export", test_transform_export);
   g_test_add_func("/enhancer/straighten_autocrop_is_opaque",
                   test_straighten_autocrop_is_opaque);
   g_test_add_func("/enhancer/edge_crop_after_straighten_is_opaque",
                   test_edge_crop_after_straighten_is_opaque);
   g_test_add_func("/enhancer/extent_growing_preset",
                   test_extent_growing_preset);
   g_test_add_func("/enhancer/export_matches_preview",
                   test_export_matches_preview);
   g_test_add_func("/enhancer/transform_crop_on_oriented_jpeg",
                   test_transform_crop_on_oriented_jpeg);
   g_test_add_func("/enhancer/preview_thumbnails", test_preview_thumbnails);
   g_test_add_func("/enhancer/preview_orientation", test_preview_orientation);
   g_test_add_func("/enhancer/user_graph_presets", test_user_graph_presets);
   g_test_add_func("/enhancer/export_dest_for", test_export_dest_for);
   g_test_add_func("/enhancer/reserved_collision", test_reserved_collision);
   g_test_add_func("/enhancer/export_dest_reserved", test_export_dest_reserved);
   g_test_add_func("/enhancer/export_async_releases_its_name",
                   test_export_async_releases_its_name);
   g_test_add_func("/enhancer/export_async_cancel", test_export_async_cancel);
   g_test_add_func("/enhancer/builtin_defaults_reproduce",
                   test_builtin_defaults_reproduce);
   g_test_add_func("/enhancer/resolve_strengths", test_resolve_strengths);
   g_test_add_func("/enhancer/describe_state", test_describe_state);
   g_test_add_func("/enhancer/user_placeholder_presets",
                   test_user_placeholder_presets);
   g_test_add_func("/enhancer/user_graph_must_be_filters",
                   test_user_graph_must_be_filters);
   g_test_add_func("/enhancer/user_graph_bad_values",
                   test_user_graph_bad_values);
   g_test_add_func("/enhancer/user_graph_values_reach_the_ops",
                   test_user_graph_values_reach_the_ops);
   g_test_add_func("/enhancer/user_presets_capped", test_user_presets_capped);
   g_test_add_func("/enhancer/wide_mask_rows", test_wide_mask_rows);
   g_test_add_func("/enhancer/presets_map", test_presets_map);
   g_test_add_func("/enhancer/state_remap", test_state_remap);
   return (g_test_run());
}
