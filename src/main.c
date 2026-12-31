/*:*
 * ggaze — entry point
 *
 * Builds the GgazeApp, registers the `--version` option and the usage text
 * `--help` prints (GApplication provides the option itself), and hands
 * control to g_application_run. `--version` is handled in
 * handle-local-options and exits before any window is created (so it works
 * headless, which the unit test relies on).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <glib.h>
#include <gtk/gtk.h>
#include <string.h>

#include "app.h"
#include "ggaze-config.h"

static const GOptionEntry GGAZE_OPTIONS[] = {
   {"version", '\0', G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE, NULL,
    "Show version information and exit", NULL},
   {NULL, '\0', G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE, NULL, NULL, NULL},
};

static gint
_on_local_options(GApplication *p_app, GVariantDict *p_opts, gpointer p_data) {
   (void)p_app;
   (void)p_data;
   gboolean b_version = FALSE;
   if (g_variant_dict_lookup(p_opts, "version", "b", &b_version) && b_version) {
      g_print("ggaze %s\n", GGAZE_VERSION);
      return (0); /* exit success, before activate */
   }
   return (-1); /* continue normal startup */
}

/* Say on the terminal which of the paths typed there do not exist. The
 * window reports the same in a status line, but that is gone in a few
 * seconds, and with an instance already running the open is handed to IT
 * -- its terminal, if it has one, is not the one that made the typo. So
 * this runs here, in the launching process, before the application takes
 * over. Arguments starting with '-' are options; after "--" none are. */
static void
_report_missing_paths(int i_argc, char **c_argv) {
   gboolean b_options = TRUE;
   for (int i = 1; i < i_argc; i++) {
      if (b_options && c_argv[i][0] == '-') {
         b_options = (strcmp(c_argv[i], "--") != 0);
         continue;
      }
      GFile *p_file = g_file_new_for_commandline_arg(c_argv[i]);
      if (!g_file_query_exists(p_file, NULL)) {
         g_printerr("ggaze: %s: not found\n", c_argv[i]);
      }
      g_object_unref(p_file);
   }
}

int
main(int i_argc, char **c_argv) {
   g_set_application_name("ggaze");
   GgazeApp *p_app = ggaze_app_new();
   g_application_add_main_option_entries(G_APPLICATION(p_app), GGAZE_OPTIONS);
   /* Without these the usage line reads "ggaze [OPTION...]" and the help
    * never says that ggaze takes a file or a folder at all. */
   g_application_set_option_context_parameter_string(G_APPLICATION(p_app),
                                                     "[FILE\u2026 | FOLDER]");
   g_application_set_option_context_summary(
      G_APPLICATION(p_app),
#if GGAZE_HAVE_VIDEO
      "Review photos and local videos together. In a video, press Space to\n"
      "play or pause and Ctrl+s to save a frame as a new JPEG.\n\n"
#else
      "View and cull a folder of images.\n\n"
#endif
      "  FILE     opens the file in the large view\n"
      "  FOLDER   opens the folder as a thumbnail grid\n"
      "  FILES    opens the first file's folder with that file selected\n"
      "  no path  starts empty. Press o for a file or Shift+o for a folder.\n\n"
      "Press ? in the window for shortcuts and mouse controls.");
   g_signal_connect(p_app, "handle-local-options",
                    G_CALLBACK(_on_local_options), NULL);
   _report_missing_paths(i_argc, c_argv);
   int i_status = g_application_run(G_APPLICATION(p_app), i_argc, c_argv);
   g_object_unref(p_app);
   return (i_status);
}
