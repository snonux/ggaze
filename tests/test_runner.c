/* test_runner.c — %f/%d expansion, injection guard, exit status. */
#include "runner.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>

static GMainLoop *g_loop;
static int        g_exit_code;
static char      *g_why; /* the script's own word on its failure (owned) */

static void
_done_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   (void)p_data;
   GError *e = NULL;
   g_clear_pointer(&g_why, g_free);
   g_exit_code = runner_run_finish(p_res, &g_why, &e);
   g_clear_error(&e);
   g_main_loop_quit(g_loop);
}

static void
run_and_wait(Runner *r, GFile *p_file, GFile *p_dir,
             const SettingsPair *p_script) {
   g_exit_code = -99;
   g_loop      = g_main_loop_new(NULL, FALSE);
   GError *e   = NULL;
   g_assert_true(runner_run(r, p_file, p_dir, p_script, _done_cb, NULL, &e));
   g_assert_no_error(e);
   g_main_loop_run(g_loop);
   g_main_loop_unref(g_loop);
}

static void
test_true_exit_zero(void) {
   Runner      *r = runner_new();
   SettingsPair s = {"true", "true"};
   GFile       *f = g_file_new_for_path("/tmp/nonexistent");
   run_and_wait(r, f, NULL, &s);
   g_assert_cmpint(g_exit_code, ==, 0);
   runner_delete(r);
   g_object_unref(f);
}

static void
test_false_exit_nonzero(void) {
   Runner      *r = runner_new();
   SettingsPair s = {"false", "false"};
   GFile       *f = g_file_new_for_path("/tmp/nonexistent");
   run_and_wait(r, f, NULL, &s);
   g_assert_cmpint(g_exit_code, !=, 0);
   runner_delete(r);
   g_object_unref(f);
}

/* uo4: a failed script's report used to be its exit code and nothing
 * else. What the script wrote to stderr is handed back -- its first
 * non-empty line, as one line of valid UTF-8 -- so the status line can say
 * why. A script that wrote nothing gives NULL; one that succeeded gives
 * its line too (the caller decides what to do with a warning). A child
 * left running in the background with stderr still open must not delay
 * the result: the capture is a file, not a pipe. */
static void
test_failure_carries_the_scripts_own_words(void) {
   Runner *r = runner_new();
   GFile  *f = g_file_new_for_path("/tmp/nonexistent");

   SettingsPair s_why = {
      "why", "echo; echo '  convert: no such file  ' >&2; echo more >&2; "
             "exit 3"};
   run_and_wait(r, f, NULL, &s_why);
   g_assert_cmpint(g_exit_code, ==, 3);
   g_assert_cmpstr(g_why, ==, "convert: no such file");

   SettingsPair s_silent = {"silent", "exit 4"};
   run_and_wait(r, f, NULL, &s_silent);
   g_assert_cmpint(g_exit_code, ==, 4);
   g_assert_null(g_why);

   SettingsPair s_bytes = {"bytes", "printf 'bad \\377 byte\\n' >&2; exit 1"};
   run_and_wait(r, f, NULL, &s_bytes);
   g_assert_cmpint(g_exit_code, ==, 1);
   g_assert_nonnull(g_why);
   g_assert_true(g_utf8_validate(g_why, -1, NULL));

   /* The shell exits at once; the sleeper keeps stderr open for 5 s. */
   SettingsPair s_bg = {"bg", "sleep 5 & echo started >&2; exit 2"};
   gint64       i_t0 = g_get_monotonic_time();
   run_and_wait(r, f, NULL, &s_bg);
   g_assert_cmpint(g_exit_code, ==, 2);
   g_assert_cmpstr(g_why, ==, "started");
   g_assert_cmpint(g_get_monotonic_time() - i_t0, <, 3 * G_USEC_PER_SEC);

   g_clear_pointer(&g_why, g_free);
   runner_delete(r);
   g_object_unref(f);
}

static void
test_injection_guard(void) {
   GError *e = NULL;
   char   *d = g_dir_make_tmp("ggaze-runner-XXXXXX", &e);
   g_assert_no_error(e);
   /* Create a file with a malicious name. */
   char  *p = g_build_filename(d, ";echo HACKED;.jpg", NULL);
   GFile *f = g_file_new_for_path(p);
   g_file_replace_contents(f, "x", 1, NULL, FALSE,
                           G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, NULL);
   g_free(p);
   GFile *dd = g_file_new_for_path(d);

   Runner *r = runner_new();
   /* true %f should succeed regardless of the filename (injection guard).
    * The single-quoted path is a valid argument to true. */
   SettingsPair s = {"true", "true %f"};
   run_and_wait(r, f, dd, &s);
   g_assert_cmpint(g_exit_code, ==, 0);

   runner_delete(r);
   g_object_unref(f);
   g_object_unref(dd);
   GFile           *ddd = g_file_new_for_path(d);
   GFileEnumerator *en  = g_file_enumerate_children(
      ddd, "standard::name", G_FILE_QUERY_INFO_NONE, NULL, NULL);
   if (en) {
      GFileInfo *i;
      while ((i = g_file_enumerator_next_file(en, NULL, NULL))) {
         GFile *c = g_file_get_child(ddd, g_file_info_get_name(i));
         g_file_delete(c, NULL, NULL);
         g_object_unref(c);
         g_object_unref(i);
      }
      g_object_unref(en);
   }
   g_file_delete(ddd, NULL, NULL);
   g_object_unref(ddd);
   g_free(d);
}

/* Observable injection test: a hostile filename containing shell
 * metacharacters that, if executed, would create a sentinel file. The
 * single-quoted %f must prevent the ';' from being interpreted. */
static void
test_hostile_filename(void) {
   GError *e = NULL;
   char   *d = g_dir_make_tmp("ggaze-runner-XXXXXX", &e);
   g_assert_no_error(e);

   /* Sentinel that would be created if the ';' in the name were executed. */
   char  *sentinel_p = g_build_filename(d, "PWNED", NULL);
   GFile *sentinel   = g_file_new_for_path(sentinel_p);

   /* Hostile filename: ;touch <sentinel>; — if unquoted this runs touch. */
   char  *name = g_strdup_printf(";touch %s;", sentinel_p);
   char  *fp   = g_build_filename(d, name, NULL);
   GFile *f    = g_file_new_for_path(fp);
   g_file_replace_contents(f, "x", 1, NULL, FALSE,
                           G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, NULL);
   GFile *dd = g_file_new_for_path(d);

   Runner      *r = runner_new();
   SettingsPair s = {"true", "true %f"};
   run_and_wait(r, f, dd, &s);
   g_assert_cmpint(g_exit_code, ==, 0);
   /* The sentinel must NOT exist: the ';' was quoted, not executed. */
   g_assert_false(g_file_query_exists(sentinel, NULL));

   runner_delete(r);
   g_object_unref(sentinel);
   g_object_unref(f);
   g_object_unref(dd);
   g_free(sentinel_p);
   g_free(name);
   g_free(fp);
   GFile           *ddd = g_file_new_for_path(d);
   GFileEnumerator *en  = g_file_enumerate_children(
      ddd, "standard::name", G_FILE_QUERY_INFO_NONE, NULL, NULL);
   if (en) {
      GFileInfo *i;
      while ((i = g_file_enumerator_next_file(en, NULL, NULL))) {
         GFile *c = g_file_get_child(ddd, g_file_info_get_name(i));
         g_file_delete(c, NULL, NULL);
         g_object_unref(c);
         g_object_unref(i);
      }
      g_object_unref(en);
   }
   g_file_delete(ddd, NULL, NULL);
   g_object_unref(ddd);
   g_free(d);
}

/* Run a command that writes to a temp outfile, wait, then read the outfile
 * back and compare its contents to c_expected. Cleans up the outfile. */
static void
_run_and_check_output(const char *c_command, const char *c_expected) {
   GError *e = NULL;
   char   *d = g_dir_make_tmp("ggaze-runner-XXXXXX", &e);
   g_assert_no_error(e);
   char  *out_p = g_build_filename(d, "out.txt", NULL);
   GFile *dd    = g_file_new_for_path(d);

   /* Interpolate the outfile path via %s wrapped in literal single quotes,
    * e.g. `printf 'hello world\n' > '/tmp/.../out.txt'`. Temp paths from
    * g_dir_make_tmp contain no quotes, so this is safe for the fixtures. */
   char *cmd = g_strdup_printf(c_command, out_p);

   Runner      *r = runner_new();
   SettingsPair s = {"obs", cmd};
   run_and_wait(r, NULL, dd, &s);
   g_assert_cmpint(g_exit_code, ==, 0);

   char *contents = NULL;
   gsize len      = 0;
   g_assert_true(g_file_get_contents(out_p, &contents, &len, &e));
   g_assert_no_error(e);
   g_assert_cmpstr(contents, ==, c_expected);
   g_free(contents);

   g_free(cmd);
   runner_delete(r);
   g_object_unref(dd);
   g_free(out_p);
   GFile           *ddd = g_file_new_for_path(d);
   GFileEnumerator *en  = g_file_enumerate_children(
      ddd, "standard::name", G_FILE_QUERY_INFO_NONE, NULL, NULL);
   if (en) {
      GFileInfo *i;
      while ((i = g_file_enumerator_next_file(en, NULL, NULL))) {
         GFile *c = g_file_get_child(ddd, g_file_info_get_name(i));
         g_file_delete(c, NULL, NULL);
         g_object_unref(c);
         g_object_unref(i);
      }
      g_object_unref(en);
   }
   g_file_delete(ddd, NULL, NULL);
   g_object_unref(ddd);
   g_free(d);
}

/* Regression: a multi-word command must reach sh -c intact. The buggy
 * g_shell_parse_argv code fed sh -c only the first word ("printf"), so the
 * outfile would never contain "hello world". */
static void
test_multi_word(void) {
   _run_and_check_output("printf 'hello world\\n' > '%s'", "hello world\n");
}

/* Pipeline: '|' must be parsed by sh, not split into argv words. */
static void
test_pipeline(void) {
   _run_and_check_output("echo pipeline | cat > '%s'", "pipeline\n");
}

/* Redirection: '>' must be interpreted by the shell. */
static void
test_redirection(void) {
   _run_and_check_output("echo redir > '%s'", "redir\n");
}

/* Multiple space-separated arguments survive intact. */
static void
test_spaces_in_args(void) {
   _run_and_check_output("printf 'a b c\\n' > '%s'", "a b c\n");
}

/* Regression: a file named with "%d" inside a folder whose name carries shell
 * metacharacters. The old replace-%f-then-%d expansion re-scanned the quoted
 * file path, spliced the folder path into it and let the ';' in the folder
 * name escape its quotes (the injected command ran). The single-pass
 * expansion must hand the script exactly the file's real path. */
static void
test_percent_d_in_filename(void) {
   GError *e = NULL;
   char   *d = g_dir_make_tmp("ggaze-runner-XXXXXX", &e);
   g_assert_no_error(e);
   char *sentinel_p = g_build_filename(d, "PWNED", NULL);
   char *hostile    = g_strdup_printf("%s/pics;touch %s;", d, sentinel_p);
   g_assert_cmpint(g_mkdir_with_parents(hostile, 0700), ==, 0);
   char  *fp = g_build_filename(hostile, "a%d.jpg", NULL);
   GFile *f  = g_file_new_for_path(fp);
   g_file_replace_contents(f, "x", 1, NULL, FALSE,
                           G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, NULL);
   GFile *dd       = g_file_new_for_path(hostile);
   GFile *sentinel = g_file_new_for_path(sentinel_p);

   /* "test -f %f" exits 0 only if the expanded path is the real file. */
   Runner      *r = runner_new();
   SettingsPair s = {"t", "test -f %f && test -d %d && test x%% = x%"};
   run_and_wait(r, f, dd, &s);
   g_assert_cmpint(g_exit_code, ==, 0);
   g_assert_false(g_file_query_exists(sentinel, NULL));

   runner_delete(r);
   g_file_delete(f, NULL, NULL);
   g_file_delete(dd, NULL, NULL);
   g_object_unref(sentinel);
   g_object_unref(f);
   g_object_unref(dd);
   g_rmdir(d);
   g_free(fp);
   g_free(hostile);
   g_free(sentinel_p);
   g_free(d);
}

/* Remove a flat temp dir made with g_dir_make_tmp (files only). */
static void
rm_flat_dir(const char *c_dir) {
   GDir *p_dir = g_dir_open(c_dir, 0, NULL);
   if (p_dir != NULL) {
      const char *c_name;
      while ((c_name = g_dir_read_name(p_dir)) != NULL) {
         char *c_path = g_build_filename(c_dir, c_name, NULL);
         g_assert_cmpint(g_remove(c_path), ==, 0);
         g_free(c_path);
      }
      g_dir_close(p_dir);
   }
   g_assert_cmpint(g_rmdir(c_dir), ==, 0);
}

/* The three ways a user can write the placeholder in a template: bare,
 * inside the template's own double quotes, inside its single quotes. */
static const char *const QUOTINGS[] = {"%s %%f", "%s \"%%f\"", "%s '%%f'"};

/* 7o4: a file name is DATA in every quoting context of the template. The
 * value used to be spliced in as '...' text whatever the context, so
 * `"%f"` put the path between DOUBLE quotes -- where the shell still runs
 * $(...) -- and `'%f'` closed the template's own quotes around it, leaving
 * it bare. Either way a file named $(touch X).png ran touch. */
static void
test_substitution_in_any_quotes(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-runner-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   char  *c_sentinel = g_build_filename(c_dir, "PWNED", NULL);
   char  *c_name     = g_strdup_printf("$(touch PWNED) `touch PWNED`.png");
   char  *c_path     = g_build_filename(c_dir, c_name, NULL);
   GFile *p_file     = g_file_new_for_path(c_path);
   GFile *p_dir      = g_file_new_for_path(c_dir);
   g_assert_true(g_file_set_contents(c_path, "x", 1, NULL));
   Runner *p_r = runner_new();
   for (guint u = 0; u < G_N_ELEMENTS(QUOTINGS); u++) {
      /* cd into the folder so a substitution that DID run would leave its
       * sentinel there; then the file must be found under its real name. */
      char        *c_test = g_strdup_printf(QUOTINGS[u], "test -f");
      char        *c_cmd  = g_strconcat("cd %d && ", c_test, NULL);
      SettingsPair st     = {"t", c_cmd};
      run_and_wait(p_r, p_file, p_dir, &st);
      g_assert_cmpint(g_exit_code, ==, 0);
      g_assert_false(g_file_test(c_sentinel, G_FILE_TEST_EXISTS));
      g_free(c_cmd);
      g_free(c_test);
   }
   runner_delete(p_r);
   g_object_unref(p_file);
   g_object_unref(p_dir);
   g_free(c_path);
   g_free(c_name);
   g_free(c_sentinel);
   rm_flat_dir(c_dir);
   g_free(c_dir);
}

/* A path with spaces, quotes and a glob character is ONE argument in every
 * quoting context: no word splitting, no globbing, no stray quote. */
static void
test_awkward_name_is_one_argument(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze runner XXXXXX", &p_err);
   g_assert_no_error(p_err);
   char  *c_path = g_build_filename(c_dir, "a  b's \"c\" *.jpg", NULL);
   GFile *p_file = g_file_new_for_path(c_path);
   GFile *p_dir  = g_file_new_for_path(c_dir);
   g_assert_true(g_file_set_contents(c_path, "x", 1, NULL));
   Runner *p_r = runner_new();
   for (guint u = 0; u < G_N_ELEMENTS(QUOTINGS); u++) {
      char        *c_cmd = g_strdup_printf(QUOTINGS[u], "test -f");
      SettingsPair st    = {"t", c_cmd};
      run_and_wait(p_r, p_file, p_dir, &st);
      g_assert_cmpint(g_exit_code, ==, 0);
      g_free(c_cmd);
   }
   /* Quote state survives an escaped quote and a quoted % before it. */
   SettingsPair st_esc = {"t", "test \"a\\\"b\" = 'a\"b' && test -f \"%f\""};
   run_and_wait(p_r, p_file, p_dir, &st_esc);
   g_assert_cmpint(g_exit_code, ==, 0);
   runner_delete(p_r);
   g_object_unref(p_file);
   g_object_unref(p_dir);
   g_free(c_path);
   rm_flat_dir(c_dir);
   g_free(c_dir);
}

/* co4: whether a template names the image (%f), so the caller can refuse
 * to run it with none. "%%f" is a literal "%f", not the placeholder. */
static void
test_command_uses_file(void) {
   g_assert_true(runner_command_uses_file("identify %f"));
   g_assert_true(runner_command_uses_file("cp \"%f\" %d/keep/"));
   g_assert_true(runner_command_uses_file("echo 100%%%f"));
   g_assert_false(runner_command_uses_file("~/bin/usbimport %d"));
   g_assert_false(runner_command_uses_file("printf '%%f\\n'"));
   g_assert_false(runner_command_uses_file("true"));
   g_assert_false(runner_command_uses_file(""));
}

int
main(int argc, char **argv) {
   g_test_init(&argc, &argv, NULL);
   g_test_add_func("/runner/true_exit_zero", test_true_exit_zero);
   g_test_add_func("/runner/false_exit_nonzero", test_false_exit_nonzero);
   g_test_add_func("/runner/injection_guard", test_injection_guard);
   g_test_add_func("/runner/hostile_filename", test_hostile_filename);
   g_test_add_func("/runner/percent_d_in_filename", test_percent_d_in_filename);
   g_test_add_func("/runner/multi_word", test_multi_word);
   g_test_add_func("/runner/pipeline", test_pipeline);
   g_test_add_func("/runner/redirection", test_redirection);
   g_test_add_func("/runner/spaces_in_args", test_spaces_in_args);
   g_test_add_func("/runner/command_uses_file", test_command_uses_file);
   g_test_add_func("/runner/failure_carries_the_scripts_own_words",
                   test_failure_carries_the_scripts_own_words);
   g_test_add_func("/runner/substitution_in_any_quotes",
                   test_substitution_in_any_quotes);
   g_test_add_func("/runner/awkward_name_is_one_argument",
                   test_awkward_name_is_one_argument);
   return (g_test_run());
}
