/*:*
 * ggaze — RAW development and camera preview regression tests
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/
#include "loader/loader.h"

#include <glib/gstdio.h>
#include <string.h>

#include "ggaze-config.h"
#include "info.h"

#if GGAZE_HAVE_RAW
#include "loader/backends/raw.h"

static void
check_raw(const char *c_path, gint i_w, gint i_h, gboolean b_flip,
          const char *c_model) {
   GFile  *p_file = g_file_new_for_path(c_path);
   GError *p_err  = NULL;
   int     i_found_w, i_found_h;
   g_assert_true(loader_peek_dimensions(p_file, &i_found_w, &i_found_h));
   g_assert_cmpint(i_found_w, ==, i_w);
   g_assert_cmpint(i_found_h, ==, i_h);
   GdkPixbuf *p_thumb = loader_load_pixbuf_scaled(p_file, 48, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_thumb);
   g_assert_cmpint(gdk_pixbuf_get_width(p_thumb), ==, b_flip ? 32 : 48);
   g_assert_cmpint(gdk_pixbuf_get_height(p_thumb), ==, b_flip ? 48 : 32);
   g_object_unref(p_thumb);
   GdkTexture *p_tex = loader_load(p_file, NULL, &p_err);
   g_assert_no_error(p_err);
   g_assert_nonnull(p_tex);
   g_assert_cmpint(gdk_texture_get_width(p_tex), ==, b_flip ? i_h : i_w);
   g_assert_cmpint(gdk_texture_get_height(p_tex), ==, b_flip ? i_w : i_h);
   g_assert_cmpint(gdk_texture_get_format(p_tex), ==, GDK_MEMORY_R16G16B16);
   g_object_unref(p_tex);
   GgazeInfo *p_info = info_new(p_file);
   g_assert_nonnull(p_info->c_camera);
   if (c_model != NULL) {
      g_assert_nonnull(strstr(p_info->c_camera, c_model));
      GdkPixbuf *p_embedded = raw_preview(p_file, 48, NULL);
      g_assert_nonnull(p_embedded);
      g_object_unref(p_embedded);
      g_assert_nonnull(p_info->c_datetime);
      g_assert_nonnull(p_info->c_shutter);
   }
   g_assert_cmpint(p_info->i_orientation, ==, b_flip ? 6 : 1);
   info_delete(p_info);
   GCancellable *p_cancel = g_cancellable_new();
   g_cancellable_cancel(p_cancel);
   g_assert_null(loader_load(p_file, p_cancel, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
   g_clear_error(&p_err);
   g_object_unref(p_cancel);
   g_object_unref(p_file);
}

static void
test_bayer(void) {
   char *c_path =
      g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), "bayer.dng", NULL);
   check_raw(c_path, 96, 64, TRUE, NULL);
   g_free(c_path);
}

/* Opt in with copies only. Never write into a camera directory. */
static void
test_camera(void) {
   const char *c_dir = g_getenv("GGAZE_RAW_SAMPLES");
   if (c_dir == NULL) {
      g_test_skip("Set GGAZE_RAW_SAMPLES for GR IV and X100V samples");
      return;
   }
   char *c_raf = g_build_filename(c_dir, "fuji.RAF", NULL);
   char *c_dng = g_build_filename(c_dir, "ricoh.DNG", NULL);
   check_raw(c_raf, 6240, 4160, FALSE, "X100V");
   check_raw(c_dng, 6192, 4128, FALSE, "GR IV");
   g_free(c_raf);
   g_free(c_dng);
}

static void
test_corrupt_raf(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-raf-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   char *c_path = g_build_filename(c_dir, "broken.RaF", NULL);
   g_assert_true(g_file_set_contents(c_path, "FUJIFILMCCD-RAW ", -1, &p_err));
   GFile *p_file = g_file_new_for_path(c_path);
   g_assert_null(loader_load(p_file, NULL, &p_err));
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);
   g_assert_null(loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err));
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);
   g_object_unref(p_file);
   g_remove(c_path);
   g_rmdir(c_dir);
   g_free(c_path);
   g_free(c_dir);
}

#else
static void
test_no_raw(void) {
   char *c_path =
      g_build_filename(g_getenv("GGAZE_FIXTURES_DIR"), "bayer.dng", NULL);
   GFile  *p_file = g_file_new_for_path(c_path);
   GError *p_err  = NULL;
   g_assert_null(loader_load(p_file, NULL, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_clear_error(&p_err);
   g_assert_null(loader_load_pixbuf_scaled(p_file, 128, NULL, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
   g_clear_error(&p_err);
   g_object_unref(p_file);
   g_free(c_path);
}
#endif

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
#if GGAZE_HAVE_RAW
   g_test_add_func("/raw/bayer", test_bayer);
   g_test_add_func("/raw/camera", test_camera);
   g_test_add_func("/raw/corrupt", test_corrupt_raf);
#else
   g_test_add_func("/raw/disabled", test_no_raw);
#endif
   return (g_test_run());
}
