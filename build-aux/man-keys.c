/*:*
 * ggaze — build-time helper: the man page from its template
 *
 * Prints the template given as argv[1] with the line "@KEYBINDINGS@"
 * replaced by the key table as roff (shortcuts_dump_roff) and every
 * "@VERSION@" by the project version. data/meson.build runs it to make
 * ggaze.1, so the man page's keys are the ones the binary binds: they
 * used to be typed in by hand and had drifted (keys missing, Backspace
 * described as it was three changes earlier).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <glib.h>
#include <stdio.h>
#include <string.h>

#include "ggaze-config.h"
#include "shortcuts.h"

int
main(int i_argc, char **c_argv) {
   if (i_argc != 2) {
      g_printerr("usage: %s TEMPLATE\n", c_argv[0]);
      return (2);
   }
   char   *c_tmpl = NULL;
   GError *p_err  = NULL;
   if (!g_file_get_contents(c_argv[1], &c_tmpl, NULL, &p_err)) {
      g_printerr("%s: %s\n", c_argv[0], p_err->message);
      g_clear_error(&p_err);
      return (1);
   }
   if (strstr(c_tmpl, "@KEYBINDINGS@\n") == NULL) {
      g_printerr("%s: no @KEYBINDINGS@ line in %s\n", c_argv[0], c_argv[1]);
      g_free(c_tmpl);
      return (1);
   }
   char    *c_keys = shortcuts_dump_roff();
   GString *p_out  = g_string_new(c_tmpl);
   g_string_replace(p_out, "@KEYBINDINGS@\n", c_keys, 1);
   g_string_replace(p_out, "@VERSION@", GGAZE_VERSION, 0);
   fputs(p_out->str, stdout);
   g_string_free(p_out, TRUE);
   g_free(c_keys);
   g_free(c_tmpl);
   return (0);
}
