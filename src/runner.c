/*:*
 * ggaze — configurable shell scripts (`!`)
 *
 * Holds the ordered script list (SettingsPair: name + shell command with %f
 * and %d) read from GSettings and runs one via /bin/sh -c as an async
 * GSubprocess, reporting the exit status through a GAsyncReadyCallback. The
 * placeholders become references to the shell's positional parameters and
 * the paths are passed as arguments, never as script text, so a hostile
 * file or folder name cannot run anything in any quoting context. Plain-C,
 * unit-testable.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "runner.h"

#include <gio/gio.h>
#include <glib.h>
#include <string.h>

struct Runner {
   GPtrArray *p_scripts; /* SettingsPair* (owned) */
};

Runner *
runner_new(void) {
   Runner *p_r    = g_new0(Runner, 1);
   p_r->p_scripts = settings_pair_array_new();
   return (p_r);
}

void
runner_delete(Runner *p_r) {
   if (p_r == NULL) {
      return;
   }
   g_ptr_array_unref(p_r->p_scripts);
   g_free(p_r);
}

void
runner_set_scripts(Runner *p_r, const GPtrArray *p_scripts) {
   g_return_if_fail(p_r != NULL);
   g_ptr_array_unref(p_r->p_scripts);
   p_r->p_scripts = settings_pair_array_copy(p_scripts);
}

const GPtrArray *
runner_get_scripts(Runner *p_r) {
   g_return_val_if_fail(p_r != NULL, NULL);
   return (p_r->p_scripts);
}

/* Where the template scan stands in the shell's quoting. */
typedef enum {
   QUOTE_NONE,   /* bare text */
   QUOTE_SINGLE, /* inside '...' */
   QUOTE_DOUBLE, /* inside "..." */
} QuoteState;

/* Advance the quote state over one template character. *p_escaped carries a
 * backslash to the character after it (a backslash is literal inside single
 * quotes, so it escapes nothing there). */
static QuoteState
_quote_step(QuoteState e_state, char c, gboolean *p_escaped) {
   if (*p_escaped) {
      *p_escaped = FALSE;
      return (e_state);
   }
   if (c == '\\' && e_state != QUOTE_SINGLE) {
      *p_escaped = TRUE;
   } else if (c == '\'' && e_state != QUOTE_DOUBLE) {
      return ((e_state == QUOTE_SINGLE) ? QUOTE_NONE : QUOTE_SINGLE);
   } else if (c == '"' && e_state != QUOTE_SINGLE) {
      return ((e_state == QUOTE_DOUBLE) ? QUOTE_NONE : QUOTE_DOUBLE);
   }
   return (e_state);
}

/* Append a reference to positional parameter i_param that expands to
 * exactly one word in the quoting the template is in: "$N" in bare text,
 * $N between the template's own double quotes, and '"$N"' -- out of the
 * single quotes, the expansion, back in -- between its single quotes. */
static void
_append_param(GString *p_out, int i_param, QuoteState e_state) {
   static const char *const FORMATS[] = {
      [QUOTE_NONE]   = "\"$%d\"",
      [QUOTE_SINGLE] = "'\"$%d\"'",
      [QUOTE_DOUBLE] = "$%d",
   };
   g_string_append_printf(p_out, FORMATS[e_state], i_param);
}

/* Turn the template into the shell script to run: %f becomes a reference
 * to positional parameter 1 (the file path) and %d to parameter 2 (the
 * folder path); runner_run hands the two paths to the shell as arguments.
 * The paths are therefore never part of the script TEXT, and the shell
 * does not re-parse what a parameter expands to, so no file or folder
 * name can run a command -- whatever quotes the template's author put
 * around the placeholder. (The paths used to be spliced in as '...' text.
 * That was safe only for a bare %f: "%f" put the path between double
 * quotes, where $(...) still runs, and '%f' closed the template's own
 * quotes around it, leaving it bare.) The quote state is tracked only to
 * keep the path ONE word in each context; getting it wrong for an exotic
 * template could split the path, never execute it. One left-to-right pass;
 * "%%" yields a literal "%"; any other "%x" is copied through unchanged.
 * Caller frees. */
static char *
_expand(const char *c_cmd) {
   GString   *p_out     = g_string_sized_new(strlen(c_cmd) + 16);
   QuoteState e_state   = QUOTE_NONE;
   gboolean   b_escaped = FALSE;
   for (const char *p = c_cmd; *p != '\0'; p++) {
      if (*p != '%') {
         e_state = _quote_step(e_state, *p, &b_escaped);
         g_string_append_c(p_out, *p);
         continue;
      }
      b_escaped = FALSE;
      if (p[1] == 'f' || p[1] == 'd') {
         _append_param(p_out, (p[1] == 'f') ? 1 : 2, e_state);
         p++;
         continue;
      }
      g_string_append_c(p_out, '%');
      if (p[1] == '%') {
         p++;
      }
   }
   return (g_string_free(p_out, FALSE));
}

gboolean
runner_command_uses_file(const char *c_command) {
   g_return_val_if_fail(c_command != NULL, FALSE);
   for (const char *p = c_command; *p != '\0'; p++) {
      if (p[0] != '%') {
         continue;
      }
      if (p[1] == 'f') {
         return (TRUE);
      }
      if (p[1] == '%') {
         p++; /* "%%": a literal %, whatever follows it */
      }
   }
   return (FALSE);
}

/* The path of p_file for the shell's argument list ("" for none). */
static char *
_path_arg(GFile *p_file) {
   char *c_path = (p_file != NULL) ? g_file_get_path(p_file) : NULL;
   return ((c_path != NULL) ? c_path : g_strdup(""));
}

gboolean
runner_run(Runner *p_r, GFile *p_file, GFile *p_dir,
           const SettingsPair *p_script, GAsyncReadyCallback p_cb,
           gpointer p_data, GError **p_err) {
   g_return_val_if_fail(p_r != NULL, FALSE);
   g_return_val_if_fail(p_script != NULL, FALSE);
   char *c_cmd   = _expand(p_script->c_value);
   char *c_fpath = _path_arg(p_file);
   char *c_dpath = _path_arg(p_dir);
   /* The whole script is ONE argv element for sh -c, so pipelines,
    * redirections, && and multi-word arguments are parsed by the shell
    * (g_shell_parse_argv would feed sh -c only the first word). What
    * follows it are the shell's $0 and the positional parameters the
    * script's $1 / $2 references read: the paths travel as data. */
   const char  *c_argv[] = {"/bin/sh", "-c",    c_cmd, "ggaze",
                            c_fpath,   c_dpath, NULL};
   GSubprocess *p_sub =
      g_subprocess_newv(c_argv, G_SUBPROCESS_FLAGS_NONE, p_err);
   g_free(c_cmd);
   g_free(c_fpath);
   g_free(c_dpath);
   if (p_sub == NULL) {
      return (FALSE);
   }
   if (p_cb != NULL) {
      g_subprocess_wait_check_async(p_sub, NULL, p_cb, p_data);
   }
   g_object_unref(p_sub);
   return (TRUE);
}

int
runner_run_finish(GAsyncResult *p_res, GError **p_err) {
   GSubprocess *p_sub = G_SUBPROCESS(g_async_result_get_source_object(p_res));
   if (p_sub == NULL) {
      return (-1);
   }
   gboolean b_ok  = g_subprocess_wait_check_finish(p_sub, p_res, p_err);
   int      i_ret = 0;
   if (!b_ok) {
      /* Distinguish a normal non-zero exit (G_SPAWN_EXIT_ERROR) from a
       * launch/wait failure: report the real exit status in the former so
       * the UI can show "failed (exit N)". -1 means an error (no exit code).
       * The exit status is only valid while p_sub is alive, so read it before
       * unreffing. */
      if (p_err != NULL && *p_err != NULL &&
          (*p_err)->domain == G_SPAWN_EXIT_ERROR) {
         i_ret = (int)g_subprocess_get_exit_status(p_sub);
         g_clear_error(p_err); /* not an error: it just exited non-zero */
      } else {
         i_ret = -1;
      }
   }
   g_object_unref(p_sub);
   return (i_ret);
}
