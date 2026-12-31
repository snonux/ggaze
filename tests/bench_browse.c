/*:*
 * ggaze — repeatable, read-only measurements of browsing work
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gio/gio.h>
#include <glib.h>
#include <stdlib.h>

#include "loader/loader.h"
#include "navigator.h"

#define N_SAMPLES 7

static int
_compare(const void *p_a, const void *p_b) {
   gint64 i_a = *(const gint64 *)p_a;
   gint64 i_b = *(const gint64 *)p_b;
   return ((i_a > i_b) - (i_a < i_b));
}

static void
_report(const char *c_operation, gint64 *p_us) {
   qsort(p_us, N_SAMPLES, sizeof(*p_us), _compare);
   g_print("%-20s %8.2f ms\n", c_operation, p_us[N_SAMPLES / 2] / 1000.0);
}

static gboolean
_measure(GFile *p_input, gboolean b_folder, GError **pp_err) {
   gint64 a_main[N_SAMPLES + 1];
   gint64 a_thumb[N_SAMPLES + 1];
   /* Exclude one warm-up, including GIO and codec initialization. */
   for (guint u = 0; u <= N_SAMPLES; u++) {
      gint64 i_start = g_get_monotonic_time();
      if (b_folder) {
         Navigator *p_nav =
            navigator_new(p_input, GGAZE_SORT_NAME, FALSE, TRUE);
         a_main[u] = g_get_monotonic_time() - i_start;
         if (!navigator_is_readable(p_nav)) {
            g_set_error_literal(pp_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                                navigator_get_error(p_nav));
            navigator_delete(p_nav);
            return (FALSE);
         }
         navigator_delete(p_nav);
         continue;
      }
      GdkPixbuf *p_pix = loader_load_pixbuf_scaled(p_input, 256, NULL, pp_err);
      a_thumb[u]       = g_get_monotonic_time() - i_start;
      if (p_pix == NULL) {
         return (FALSE);
      }
      g_object_unref(p_pix);
      i_start           = g_get_monotonic_time();
      GdkTexture *p_tex = loader_load(p_input, NULL, pp_err);
      a_main[u]         = g_get_monotonic_time() - i_start;
      if (p_tex == NULL) {
         return (FALSE);
      }
      g_object_unref(p_tex);
   }
   if (!b_folder) {
      _report("256 px thumbnail", a_thumb + 1);
   }
   _report(b_folder ? "Folder listing" : "Full decode", a_main + 1);
   return (TRUE);
}

int
main(int i_argc, char **c_argv) {
   if (i_argc != 2) {
      g_printerr("Usage: bench_browse IMAGE|FOLDER\n");
      return (2);
   }
   GFile    *p_input = g_file_new_for_commandline_arg(c_argv[1]);
   GFileType e_type =
      g_file_query_file_type(p_input, G_FILE_QUERY_INFO_NONE, NULL);
   GError  *p_err = NULL;
   gboolean b_ok  = FALSE;
   if (e_type == G_FILE_TYPE_REGULAR || e_type == G_FILE_TYPE_DIRECTORY) {
      b_ok = _measure(p_input, e_type == G_FILE_TYPE_DIRECTORY, &p_err);
   }
   if (!b_ok) {
      g_printerr("%s\n",
                 p_err != NULL ? p_err->message : "Expected a file or folder");
   }
   g_clear_error(&p_err);
   g_object_unref(p_input);
   return (b_ok ? 0 : 1);
}
