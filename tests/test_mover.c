/* test_mover.c — move + undo + collision suffixing. */
#include "mover.h"
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <unistd.h>

static char *
make_tmp_dir(void) {
   GError *e = NULL;
   char   *d = g_dir_make_tmp("ggaze-mover-XXXXXX", &e);
   g_assert_no_error(e);
   return (d);
}
static GFile *
write_file(const char *d, const char *n) {
   char  *p = g_build_filename(d, n, NULL);
   GFile *f = g_file_new_for_path(p);
   g_file_replace_contents(f, "x", 1, NULL, FALSE,
                           G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, NULL);
   g_free(p);
   return (f);
}
static void
cleanup_dir(char *d) {
   GFile           *dd = g_file_new_for_path(d);
   GFileEnumerator *e  = g_file_enumerate_children(
      dd, "standard::name", G_FILE_QUERY_INFO_NONE, NULL, NULL);
   if (e) {
      GFileInfo *i;
      while ((i = g_file_enumerator_next_file(e, NULL, NULL))) {
         GFile *c = g_file_get_child(dd, g_file_info_get_name(i));
         g_file_delete(c, NULL, NULL);
         g_object_unref(c);
         g_object_unref(i);
      }
      g_object_unref(e);
   }
   g_file_delete(dd, NULL, NULL);
   g_object_unref(dd);
   g_free(d);
}

static void
test_move_and_undo(void) {
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *b       = write_file(src_dir, "b.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GList       *files   = g_list_prepend(g_list_prepend(NULL, a), b);
   GError      *e       = NULL;
   g_assert_true(mover_move(m, files, &dest, &e));
   g_assert_no_error(e);
   g_assert_false(g_file_query_exists(a, NULL));
   g_assert_false(g_file_query_exists(b, NULL));
   g_assert_true(mover_can_undo(m));
   g_assert_true(mover_undo_last(m, NULL, NULL, &e));
   g_assert_true(g_file_query_exists(a, NULL));
   g_assert_true(g_file_query_exists(b, NULL));
   g_assert_false(mover_can_undo(m));
   g_list_free(files);
   mover_delete(m);
   g_object_unref(a);
   g_object_unref(b);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

static void
test_relative_move_and_undo(void) {
   char  *c_a          = make_tmp_dir();
   char  *c_b          = make_tmp_dir();
   GFile *p_a          = write_file(c_a, "a.jpg");
   GFile *p_b          = write_file(c_b, "a.jpg");
   GFile *p_c          = write_file(c_b, "c.jpg");
   GList *p_files      = g_list_prepend(NULL, p_a);
   p_files             = g_list_prepend(g_list_prepend(p_files, p_b), p_c);
   Mover       *p_m    = mover_new();
   SettingsPair t_dest = {"Print", "./Keep/For print"};
   GError      *p_err  = NULL;
   g_assert_true(mover_move(p_m, p_files, &t_dest, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(mover_get_moved_count(p_m), ==, 3);
   g_assert_false(g_file_query_exists(p_a, NULL));
   GFile *p_out_a =
      g_file_new_build_filename(c_a, "Keep", "For print", "a.jpg", NULL);
   GFile *p_out_b =
      g_file_new_build_filename(c_b, "Keep", "For print", "a.jpg", NULL);
   g_assert_true(g_file_query_exists(p_out_a, NULL));
   g_assert_true(g_file_query_exists(p_out_b, NULL));
   g_assert_true(mover_undo_last(p_m, NULL, NULL, &p_err));
   g_assert_no_error(p_err);
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_true(g_file_query_exists(p_b, NULL));
   g_assert_true(g_file_query_exists(p_c, NULL));
   /* Reusing existing subfolders also works without an error output. */
   g_assert_true(mover_move(p_m, p_files, &t_dest, NULL));
   g_assert_true(mover_undo_last(p_m, NULL, NULL, NULL));
   g_object_unref(p_out_a);
   g_object_unref(p_out_b);
   g_list_free(p_files);
   mover_delete(p_m);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   cleanup_dir(g_build_filename(c_a, "Keep", NULL));
   cleanup_dir(g_build_filename(c_b, "Keep", NULL));
   cleanup_dir(c_a);
   cleanup_dir(c_b);
}

static void
test_collision(void) {
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *p_dst_a = write_file(dst_dir, "a.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GList       *files   = g_list_prepend(NULL, a);
   GError      *e       = NULL;
   g_assert_true(mover_move(m, files, &dest, &e));
   GFile *p_dd = g_file_new_for_path(dst_dir);
   GFile *p_a1 = g_file_get_child(p_dd, "a-1.jpg");
   g_assert_true(g_file_query_exists(p_a1, NULL));
   g_object_unref(p_a1);
   g_object_unref(p_dd);
   g_list_free(files);
   mover_delete(m);
   g_object_unref(p_dst_a);
   g_object_unref(a);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

/* A destination that already exists as a symlink (pointing elsewhere) must
 * be rejected -- never followed -- so no file is moved through it and the
 * symlink itself is left untouched. Mirrors test_trash.c's
 * test_bin_rejects_symlink_trash for the identical mover.c hazard. */
static void
test_move_rejects_symlink_dest(void) {
   char  *src_dir     = make_tmp_dir();
   char  *outside_dir = make_tmp_dir();
   GFile *a           = write_file(src_dir, "a.jpg");

   char   *link_path = g_build_filename(src_dir, "dst-link", NULL);
   GFile  *link_file = g_file_new_for_path(link_path);
   GError *link_err  = NULL;
   g_file_make_symbolic_link(link_file, outside_dir, NULL, &link_err);
   g_assert_no_error(link_err);
   g_object_unref(link_file);

   Mover       *m     = mover_new();
   SettingsPair dest  = {"dst", link_path};
   GList       *files = g_list_prepend(NULL, a);
   GError      *e     = NULL;
   g_assert_false(mover_move(m, files, &dest, &e));
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
   g_clear_error(&e);

   /* Reject a symlink at an intermediate component before creating a
    * subfolder, and refuse a direct caller's invalid path as well. */
   dest.c_value = "./dst-link/Print";
   g_assert_false(mover_move(m, files, &dest, &e));
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
   g_clear_error(&e);
   GFile *p_print = g_file_new_build_filename(outside_dir, "Print", NULL);
   g_assert_false(g_file_query_exists(p_print, NULL));
   g_object_unref(p_print);
   dest.c_value = "./dst-link/../Print";
   g_assert_false(mover_move(m, files, &dest, &e));
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
   g_clear_error(&e);

   /* a.jpg must still be at its original path -- never moved through the
    * symlink -- and the outside dir must remain empty. */
   g_assert_true(g_file_query_exists(a, NULL));
   GFile *outside_a = g_file_new_build_filename(outside_dir, "a.jpg", NULL);
   g_assert_false(g_file_query_exists(outside_a, NULL));
   g_object_unref(outside_a);

   /* The symlink itself must be untouched (not followed, not deleted). */
   GFile     *check_link = g_file_new_for_path(link_path);
   GFileInfo *info =
      g_file_query_info(check_link, "standard::type",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
   g_assert_nonnull(info);
   g_assert_cmpint(g_file_info_get_file_type(info), ==,
                   G_FILE_TYPE_SYMBOLIC_LINK);
   g_object_unref(info);
   g_object_unref(check_link);

   g_list_free(files);
   mover_delete(m);
   g_object_unref(a);
   g_free(link_path);
   cleanup_dir(src_dir);
   cleanup_dir(outside_dir); /* untouched by mover_move -- just remove it */
}

/* A destination that already exists as a regular file (not a directory)
 * must also be rejected safely. */
static void
test_move_rejects_regular_file_dest(void) {
   char  *src_dir  = make_tmp_dir();
   GFile *a        = write_file(src_dir, "a.jpg");
   char  *dst_path = g_build_filename(src_dir, "dst-file", NULL);
   GFile *dst_file = g_file_new_for_path(dst_path);
   g_file_replace_contents(dst_file, "x", 1, NULL, FALSE,
                           G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, NULL);

   Mover       *m     = mover_new();
   SettingsPair dest  = {"dst", dst_path};
   GList       *files = g_list_prepend(NULL, a);
   GError      *e     = NULL;
   g_assert_false(mover_move(m, files, &dest, &e));
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
   g_clear_error(&e);
   g_assert_true(g_file_query_exists(a, NULL)); /* never moved */

   g_list_free(files);
   mover_delete(m);
   g_object_unref(a);
   g_object_unref(dst_file);
   g_free(dst_path);
   cleanup_dir(src_dir);
}

/* A destination that already exists as a normal, real directory must keep
 * working exactly as before (no regression). */
static void
test_move_accepts_preexisting_real_dir(void) {
   char  *src_dir = make_tmp_dir();
   char  *dst_dir = make_tmp_dir(); /* already a real dir before the move */
   GFile *a       = write_file(src_dir, "a.jpg");

   Mover       *m     = mover_new();
   SettingsPair dest  = {"dst", dst_dir};
   GList       *files = g_list_prepend(NULL, a);
   GError      *e     = NULL;
   g_assert_true(mover_move(m, files, &dest, &e));
   g_assert_no_error(e);
   g_assert_false(g_file_query_exists(a, NULL));
   g_assert_true(mover_can_undo(m));

   g_assert_true(mover_undo_last(m, NULL, NULL, &e));
   g_assert_no_error(e);
   g_assert_true(g_file_query_exists(a, NULL));
   g_assert_false(mover_can_undo(m));

   g_list_free(files);
   mover_delete(m);
   g_object_unref(a);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

/* Regression: an undo that fails part-way (one moved file was deleted from
 * the destination behind our back) must keep only the still-moved files
 * queued, so a retry restores them instead of failing forever on the file
 * that already came back. */
static void
test_undo_partial_failure_retries(void) {
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *b       = write_file(src_dir, "b.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GList       *files   = g_list_append(g_list_append(NULL, a), b);
   GError      *e       = NULL;
   g_assert_true(mover_move(m, files, &dest, &e));
   g_assert_no_error(e);

   /* Sabotage: remove the moved-in a.jpg so restoring it must fail. */
   GFile *p_dd = g_file_new_for_path(dst_dir);
   GFile *p_da = g_file_get_child(p_dd, "a.jpg");
   g_assert_true(g_file_delete(p_da, NULL, NULL));

   /* First undo: b.jpg (restored last-to-first) comes back, a.jpg fails. */
   g_assert_false(mover_undo_last(m, NULL, NULL, &e));
   g_assert_nonnull(e);
   g_clear_error(&e);
   g_assert_true(g_file_query_exists(b, NULL));
   g_assert_true(mover_can_undo(m)); /* only a.jpg is still queued */

   /* Put a.jpg back in the destination; the retry must now succeed. */
   g_file_replace_contents(p_da, "x", 1, NULL, FALSE,
                           G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, NULL);
   g_assert_true(mover_undo_last(m, NULL, NULL, &e));
   g_assert_no_error(e);
   g_assert_true(g_file_query_exists(a, NULL));
   g_assert_false(mover_can_undo(m));

   g_object_unref(p_da);
   g_object_unref(p_dd);
   g_list_free(files);
   mover_delete(m);
   g_object_unref(a);
   g_object_unref(b);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

/* nn4: a, b, c moved as one set; c's original path is taken again before
 * the undo. The undo used to return at the first file that would not go
 * back -- the last one moved, c -- so a and b were never tried. Every file
 * that will go back goes back; the blocked one stays recorded and goes back
 * once its name is free. */
static void
test_undo_skips_a_blocked_file(void) {
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *b       = write_file(src_dir, "b.jpg");
   GFile       *c       = write_file(src_dir, "c.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GError      *e       = NULL;
   GList       *files   = g_list_append(NULL, a);
   files                = g_list_append(g_list_append(files, b), c);
   g_assert_true(mover_move(m, files, &dest, &e));
   g_assert_no_error(e);
   g_object_unref(write_file(src_dir, "c.jpg")); /* the name is taken again */

   guint u_undone = 99;
   guint u_failed = 99;
   g_assert_false(mover_undo_last(m, &u_undone, &u_failed, &e));
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_EXISTS);
   g_assert_true(g_str_has_prefix(e->message, "c.jpg: ")); /* names it */
   g_clear_error(&e);
   g_assert_true(g_file_query_exists(a, NULL));
   g_assert_true(g_file_query_exists(b, NULL));
   g_assert_cmpuint(u_undone, ==, 2);
   g_assert_cmpuint(u_failed, ==, 1);
   g_assert_true(mover_can_undo(m)); /* c is still in the destination */

   g_assert_true(g_file_delete(c, NULL, NULL)); /* the blocker goes */
   g_assert_true(mover_undo_last(m, &u_undone, &u_failed, &e));
   g_assert_no_error(e);
   g_assert_cmpuint(u_undone, ==, 1);
   g_assert_cmpuint(u_failed, ==, 0);
   g_assert_true(g_file_query_exists(c, NULL));
   g_assert_false(mover_can_undo(m));

   /* Nothing to undo is FALSE without an error, and says so in numbers. */
   u_undone = 99;
   g_assert_false(mover_undo_last(m, &u_undone, &u_failed, &e));
   g_assert_no_error(e);
   g_assert_cmpuint(u_undone, ==, 0);
   g_assert_cmpuint(u_failed, ==, 0);

   g_list_free(files);
   mover_delete(m);
   g_object_unref(a);
   g_object_unref(b);
   g_object_unref(c);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

/* pn4: mover_get_moved_count is the count of the most recent CALL -- the
 * files before the one that failed, and 0 for a call that failed before
 * moving anything, even while an earlier move is still recorded for undo. */
static void
test_moved_count_is_per_call(void) {
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *b       = write_file(src_dir, "b.jpg");
   GFile       *c       = write_file(src_dir, "c.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GError      *e       = NULL;
   g_assert_cmpuint(mover_get_moved_count(m), ==, 0);

   /* a moves, b is gone already: one moved, then the failure. */
   g_assert_true(g_file_delete(b, NULL, NULL));
   GList *files = g_list_prepend(g_list_prepend(NULL, b), a);
   g_assert_false(mover_move(m, files, &dest, &e));
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
   g_clear_error(&e);
   g_assert_cmpuint(mover_get_moved_count(m), ==, 1);
   g_list_free(files);

   /* A destination that is a plain file: nothing moved by THIS call, and
    * the earlier move is still the one `u` undoes. */
   GFile       *blocker = write_file(dst_dir, "not-a-folder");
   char        *blocked = g_file_get_path(blocker);
   SettingsPair bad     = {"bad", blocked};
   files                = g_list_prepend(NULL, c);
   g_assert_false(mover_move(m, files, &bad, &e));
   g_clear_error(&e);
   g_assert_cmpuint(mover_get_moved_count(m), ==, 0);
   g_assert_true(mover_can_undo(m));
   g_assert_true(mover_undo_last(m, NULL, NULL, &e));
   g_assert_no_error(e);
   g_assert_true(g_file_query_exists(a, NULL));
   g_list_free(files);

   g_free(blocked);
   g_object_unref(blocker);
   mover_delete(m);
   g_object_unref(a);
   g_object_unref(b);
   g_object_unref(c);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

/* qn4: a move that moves NOTHING must leave the previous move's undo record
 * alone. mover_move cleared the record as soon as the destination folder
 * was known to be usable, before any file had moved -- so a failed second
 * move (here: the only file is gone) left a.jpg in the destination with `u`
 * answering "Nothing to undo". */
static void
test_failed_move_keeps_the_previous_undo(void) {
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *b       = write_file(src_dir, "b.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GError      *e       = NULL;
   GList       *files   = g_list_prepend(NULL, a);
   g_assert_true(mover_move(m, files, &dest, &e));
   g_assert_no_error(e);
   g_list_free(files);

   g_assert_true(g_file_delete(b, NULL, NULL)); /* gone before its move */
   files = g_list_prepend(NULL, b);
   g_assert_false(mover_move(m, files, &dest, &e));
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
   g_clear_error(&e);
   g_assert_cmpuint(mover_get_moved_count(m), ==, 0);
   g_list_free(files);

   g_assert_true(mover_can_undo(m)); /* the move of a.jpg */
   guint u_undone = 0;
   g_assert_true(mover_undo_last(m, &u_undone, NULL, &e));
   g_assert_no_error(e);
   g_assert_cmpuint(u_undone, ==, 1);
   g_assert_true(g_file_query_exists(a, NULL));
   g_assert_false(mover_can_undo(m));

   mover_delete(m);
   g_object_unref(a);
   g_object_unref(b);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

/* The same through the path the task names: the destination is there and a
 * real directory, but read-only, so the move itself is refused. Not as
 * root, which a permission bit does not stop. */
static void
test_rejected_move_keeps_the_previous_undo(void) {
   if (geteuid() == 0) {
      g_test_skip("root ignores the read-only destination");
      return;
   }
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *b       = write_file(src_dir, "b.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GError      *e       = NULL;
   GList       *files   = g_list_prepend(NULL, a);
   g_assert_true(mover_move(m, files, &dest, &e));
   g_assert_no_error(e);
   g_list_free(files);

   g_assert_cmpint(g_chmod(dst_dir, 0555), ==, 0);
   files            = g_list_prepend(NULL, b);
   gboolean b_moved = mover_move(m, files, &dest, &e);
   g_assert_cmpint(g_chmod(dst_dir, 0755), ==, 0); /* before any assert */
   g_assert_false(b_moved);
   g_assert_error(e, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
   g_clear_error(&e);
   g_assert_true(g_file_query_exists(b, NULL));
   g_list_free(files);

   g_assert_true(mover_can_undo(m));
   g_assert_true(mover_undo_last(m, NULL, NULL, &e));
   g_assert_no_error(e);
   g_assert_true(g_file_query_exists(a, NULL));

   mover_delete(m);
   g_object_unref(a);
   g_object_unref(b);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

/* A move that moves SOME files is the new record, even though it failed:
 * `u` brings back what it moved, and the earlier move is no longer
 * reachable (one level of move undo). */
static void
test_partial_move_replaces_the_previous_undo(void) {
   char        *src_dir = make_tmp_dir();
   char        *dst_dir = make_tmp_dir();
   GFile       *a       = write_file(src_dir, "a.jpg");
   GFile       *b       = write_file(src_dir, "b.jpg");
   GFile       *c       = write_file(src_dir, "c.jpg");
   Mover       *m       = mover_new();
   SettingsPair dest    = {"dst", dst_dir};
   GError      *e       = NULL;
   GList       *files   = g_list_prepend(NULL, a);
   g_assert_true(mover_move(m, files, &dest, &e));
   g_list_free(files);

   g_assert_true(g_file_delete(c, NULL, NULL));
   files = g_list_prepend(g_list_prepend(NULL, c), b); /* b moves, c fails */
   g_assert_false(mover_move(m, files, &dest, &e));
   g_clear_error(&e);
   g_assert_cmpuint(mover_get_moved_count(m), ==, 1);
   g_list_free(files);

   g_assert_true(mover_undo_last(m, NULL, NULL, &e));
   g_assert_no_error(e);
   g_assert_true(g_file_query_exists(b, NULL));
   g_assert_false(g_file_query_exists(a, NULL)); /* the older move stays */
   g_assert_false(mover_can_undo(m));

   mover_delete(m);
   g_object_unref(a);
   g_object_unref(b);
   g_object_unref(c);
   cleanup_dir(src_dir);
   cleanup_dir(dst_dir);
}

int
main(int argc, char **argv) {
   g_test_init(&argc, &argv, NULL);
   g_test_add_func("/mover/move_undo", test_move_and_undo);
   g_test_add_func("/mover/relative_move_undo", test_relative_move_and_undo);
   g_test_add_func("/mover/moved_count_is_per_call",
                   test_moved_count_is_per_call);
   g_test_add_func("/mover/collision", test_collision);
   g_test_add_func("/mover/undo_partial_failure_retries",
                   test_undo_partial_failure_retries);
   g_test_add_func("/mover/undo_skips_a_blocked_file",
                   test_undo_skips_a_blocked_file);
   g_test_add_func("/mover/failed_move_keeps_the_previous_undo",
                   test_failed_move_keeps_the_previous_undo);
   g_test_add_func("/mover/rejected_move_keeps_the_previous_undo",
                   test_rejected_move_keeps_the_previous_undo);
   g_test_add_func("/mover/partial_move_replaces_the_previous_undo",
                   test_partial_move_replaces_the_previous_undo);
   g_test_add_func("/mover/rejects_symlink_dest",
                   test_move_rejects_symlink_dest);
   g_test_add_func("/mover/rejects_regular_file_dest",
                   test_move_rejects_regular_file_dest);
   g_test_add_func("/mover/accepts_preexisting_real_dir",
                   test_move_accepts_preexisting_real_dir);
   return (g_test_run());
}
