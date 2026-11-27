/*:*
 * ggaze — trash unit test
 *
 * Exercises the ./Trash bin: bin (lazy create + collision suffix), restore
 * (undo), permanent delete, can_undo, and count / empty (only a real .Trash
 * directory's own children). Uses temp dirs; no display.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "trash.h"

#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <unistd.h>

#include "temp_dir.h"

static char *
make_temp_dir(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-trash-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   return (c_dir);
}

static GFile *
write_file(const char *c_dir, const char *c_name) {
   char   *c_path = g_build_filename(c_dir, c_name, NULL);
   GFile  *p_file = g_file_new_for_path(c_path);
   GError *p_err  = NULL;
   g_file_replace_contents(p_file, "x", 1, NULL, FALSE,
                           G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL,
                           &p_err);
   g_assert_no_error(p_err);
   g_free(c_path);
   return (p_file);
}

static void
cleanup_temp_dir(char *c_dir) {
   GFile           *p_dir = g_file_new_for_path(c_dir);
   GFileEnumerator *p_e =
      g_file_enumerate_children(p_dir, "standard::name,standard::type",
                                G_FILE_QUERY_INFO_NONE, NULL, NULL);
   if (p_e != NULL) {
      GFileInfo *p_info;
      while ((p_info = g_file_enumerator_next_file(p_e, NULL, NULL)) != NULL) {
         GFile *p_child = g_file_get_child(p_dir, g_file_info_get_name(p_info));
         if (g_file_info_get_file_type(p_info) == G_FILE_TYPE_DIRECTORY) {
            /* recursively clean a subdir (.Trash) */
            GFileEnumerator *p_e2 = g_file_enumerate_children(
               p_child, "standard::name", G_FILE_QUERY_INFO_NONE, NULL, NULL);
            if (p_e2 != NULL) {
               GFileInfo *p_i2;
               while ((p_i2 = g_file_enumerator_next_file(p_e2, NULL, NULL)) !=
                      NULL) {
                  GFile *p_c2 =
                     g_file_get_child(p_child, g_file_info_get_name(p_i2));
                  g_file_delete(p_c2, NULL, NULL);
                  g_object_unref(p_c2);
                  g_object_unref(p_i2);
               }
               g_object_unref(p_e2);
            }
         }
         g_file_delete(p_child, NULL, NULL);
         g_object_unref(p_child);
         g_object_unref(p_info);
      }
      g_object_unref(p_e);
   }
   g_file_delete(p_dir, NULL, NULL);
   g_object_unref(p_dir);
   g_free(c_dir);
}

static void
test_bin_and_restore(void) {
   char  *c_dir  = make_temp_dir();
   GFile *p_a    = write_file(c_dir, "a.jpg");
   GFile *p_b    = write_file(c_dir, "b.jpg");
   GFile *p_dirf = g_file_new_for_path(c_dir);

   Trash  *p_t   = trash_new(p_dirf);
   GError *p_err = NULL;

   /* Bin a.jpg → moves to .Trash/a.jpg. */
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_no_error(p_err);
   g_assert_false(g_file_query_exists(p_a, NULL)); /* gone from dir */
   g_assert_true(trash_can_undo(p_t));

   /* Restore → a.jpg back at original. */
   g_assert_true(trash_restore_last(p_t, NULL, NULL, &p_err));
   g_assert_no_error(p_err);
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_false(trash_can_undo(p_t));

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   cleanup_temp_dir(c_dir);
}

static void
test_collision_suffix(void) {
   char  *c_dir  = make_temp_dir();
   GFile *p_a1   = write_file(c_dir, "img.jpg");
   GFile *p_a2   = write_file(c_dir, "img-1.jpg");
   GFile *p_dirf = g_file_new_for_path(c_dir);

   Trash  *p_t   = trash_new(p_dirf);
   GError *p_err = NULL;

   /* Bin img.jpg → .Trash/img.jpg. */
   g_assert_true(trash_bin(p_t, p_a1, &p_err));
   g_assert_no_error(p_err);

   /* Bin img-1.jpg → .Trash/img-1.jpg (no collision yet). */
   g_assert_true(trash_bin(p_t, p_a2, &p_err));
   g_assert_no_error(p_err);

   /* Re-create img.jpg and bin it → .Trash/img-1.jpg would collide? No,
    * img.jpg was already binned. Create a new img.jpg and bin → collision
    * → .Trash/img-1.jpg (suffix). */
   GFile *p_a3 = write_file(c_dir, "img.jpg");
   g_assert_true(trash_bin(p_t, p_a3, &p_err));
   g_assert_no_error(p_err);

   /* Verify .Trash has 3 files. */
   GFile           *p_td = g_file_get_child(p_dirf, ".Trash");
   GFileEnumerator *p_e  = g_file_enumerate_children(
      p_td, "standard::name", G_FILE_QUERY_INFO_NONE, NULL, NULL);
   guint u_count = 0;
   if (p_e != NULL) {
      GFileInfo *p_info;
      while ((p_info = g_file_enumerator_next_file(p_e, NULL, NULL)) != NULL) {
         u_count++;
         g_object_unref(p_info);
      }
      g_object_unref(p_e);
   }
   g_assert_cmpint(u_count, ==, 3);
   g_object_unref(p_td);
   g_object_unref(p_a3);

   trash_delete(p_t);
   g_object_unref(p_a1);
   g_object_unref(p_a2);
   g_object_unref(p_dirf);
   cleanup_temp_dir(c_dir);
}

/* Regression: a '%' in the file name used to be fed to g_strdup_printf as a
 * format on the first collision ("50% off.jpg" was binned as "501ff.jpg-1",
 * "%s%s%s.jpg" crashed). The name must survive verbatim, suffixed on the
 * stem like the mover does: "50% off-1.jpg". */
static void
test_collision_percent_in_name(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a1   = write_file(c_dir, "50% off %s%s%s.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;

   g_assert_true(trash_bin(p_t, p_a1, &p_err));
   g_assert_no_error(p_err);
   GFile *p_a2 = write_file(c_dir, "50% off %s%s%s.jpg");
   g_assert_true(trash_bin(p_t, p_a2, &p_err));
   g_assert_no_error(p_err);

   GFile *p_td  = g_file_get_child(p_dirf, ".Trash");
   GFile *p_exp = g_file_get_child(p_td, "50% off %s%s%s-1.jpg");
   g_assert_true(g_file_query_exists(p_exp, NULL));
   g_object_unref(p_exp);
   g_object_unref(p_td);
   g_object_unref(p_a2);
   trash_delete(p_t);
   g_object_unref(p_a1);
   g_object_unref(p_dirf);
   cleanup_temp_dir(c_dir);
}

static void
test_permanent_delete(void) {
   char  *c_dir  = make_temp_dir();
   GFile *p_a    = write_file(c_dir, "a.jpg");
   GFile *p_dirf = g_file_new_for_path(c_dir);

   Trash  *p_t   = trash_new(p_dirf);
   GError *p_err = NULL;

   g_assert_true(trash_permanently_delete(p_a, &p_err));
   g_assert_no_error(p_err);
   g_assert_false(g_file_query_exists(p_a, NULL));
   g_assert_false(trash_can_undo(p_t)); /* permanent delete is not undoable */

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_dirf);
   cleanup_temp_dir(c_dir);
}

/* Regression for the .Trash-as-symlink hazard: a pre-existing .Trash that is
 * a symlink to another temp dir must make trash_bin() fail safely (a
 * G_IO_ERROR_NOT_DIRECTORY, not silent success), must not move a.jpg through
 * the link, and must not touch (follow/delete) the symlink itself. */
static void
test_bin_rejects_symlink_trash(void) {
   char  *c_dir     = make_temp_dir();
   char  *c_outside = make_temp_dir();
   GFile *p_a       = write_file(c_dir, "a.jpg");
   GFile *p_dirf    = g_file_new_for_path(c_dir);

   char   *c_link     = g_build_filename(c_dir, ".Trash", NULL);
   GFile  *p_link_dst = g_file_new_for_path(c_link);
   GError *p_link_err = NULL;
   g_file_make_symbolic_link(p_link_dst, c_outside, NULL, &p_link_err);
   g_assert_no_error(p_link_err);
   g_object_unref(p_link_dst);

   Trash  *p_t   = trash_new(p_dirf);
   GError *p_err = NULL;

   g_assert_false(trash_bin(p_t, p_a, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
   g_clear_error(&p_err);

   /* a.jpg must still be at its original path -- never moved through the
    * symlink -- and the outside dir must remain empty. */
   g_assert_true(g_file_query_exists(p_a, NULL));
   GFile *p_outside_a = g_file_new_build_filename(c_outside, "a.jpg", NULL);
   g_assert_false(g_file_query_exists(p_outside_a, NULL));
   g_object_unref(p_outside_a);

   /* The symlink itself must be untouched (not followed into a directory,
    * not deleted/replaced). */
   GFile     *p_link_file = g_file_new_for_path(c_link);
   GFileInfo *p_info =
      g_file_query_info(p_link_file, "standard::type",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
   g_assert_nonnull(p_info);
   g_assert_cmpint(g_file_info_get_file_type(p_info), ==,
                   G_FILE_TYPE_SYMBOLIC_LINK);
   g_object_unref(p_info);
   g_object_unref(p_link_file);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_dirf);
   g_unlink(c_link); /* remove the symlink itself, never its target */
   g_free(c_link);
   cleanup_temp_dir(c_dir);
   g_rmdir(c_outside);
   g_free(c_outside);
}

/* A pre-existing .Trash that is a regular file (not a directory) must also
 * fail safely, matching the symlink case. */
static void
test_bin_rejects_regular_file_trash(void) {
   char  *c_dir     = make_temp_dir();
   GFile *p_a       = write_file(c_dir, "a.jpg");
   GFile *p_dirf    = g_file_new_for_path(c_dir);
   GFile *p_trash_f = write_file(c_dir, ".Trash"); /* .Trash as a plain file */

   Trash  *p_t   = trash_new(p_dirf);
   GError *p_err = NULL;

   g_assert_false(trash_bin(p_t, p_a, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
   g_clear_error(&p_err);
   g_assert_true(g_file_query_exists(p_a, NULL)); /* never moved */

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_trash_f);
   g_object_unref(p_dirf);
   cleanup_temp_dir(c_dir);
}

/* A pre-existing .Trash that is a normal, real directory must keep working
 * exactly as before (no regression), including undo. */
static void
test_bin_accepts_preexisting_real_dir(void) {
   char  *c_dir  = make_temp_dir();
   GFile *p_a    = write_file(c_dir, "a.jpg");
   GFile *p_dirf = g_file_new_for_path(c_dir);

   char *c_trash_path = g_build_filename(c_dir, ".Trash", NULL);
   g_assert_cmpint(g_mkdir(c_trash_path, 0700), ==, 0);
   g_free(c_trash_path);

   Trash  *p_t   = trash_new(p_dirf);
   GError *p_err = NULL;

   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_no_error(p_err);
   g_assert_false(g_file_query_exists(p_a, NULL));
   g_assert_true(trash_can_undo(p_t));

   g_assert_true(trash_restore_last(p_t, NULL, NULL, &p_err));
   g_assert_no_error(p_err);
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_false(trash_can_undo(p_t));

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_dirf);
   cleanup_temp_dir(c_dir);
}

/* --- trash_count / trash_empty (jn4) ---------------------------------------
 *
 * "Empty Trash" permanently deletes, so what these pin is the boundary: the
 * children of a REAL <dir>/.Trash and nothing else. Every folder here is a
 * g_dir_make_tmp() one, taken down by the asserting ggtest_cleanup_temp_dir
 * (which unlinks a symlink and never follows it). */

/* TRUE iff c_dir/c_name is still a symbolic link (not followed). */
static gboolean
is_symlink(const char *c_dir, const char *c_name) {
   GFile    *p_f = g_file_new_build_filename(c_dir, c_name, NULL);
   GFileType e_type =
      g_file_query_file_type(p_f, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL);
   g_object_unref(p_f);
   return (e_type == G_FILE_TYPE_SYMBOLIC_LINK);
}

/* The happy path: exactly the binned files go, the folder's own files and
 * the .Trash directory stay, and nothing is left to undo. */
static void
test_empty_deletes_only_trash_children(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_c    = write_file(c_dir, "c.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;

   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_true(trash_bin_more(p_t, p_b, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(trash_count(p_t), ==, 2);
   g_assert_true(trash_can_undo(p_t));

   guint u_done = 99;
   g_assert_true(trash_empty(p_t, &u_done, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(u_done, ==, 2);
   g_assert_cmpuint(trash_count(p_t), ==, 0);
   g_assert_true(g_file_query_exists(p_c, NULL)); /* a sibling of .Trash */
   g_assert_false(g_file_query_exists(p_a, NULL));
   GFile *p_td = g_file_get_child(p_dirf, ".Trash");
   g_assert_cmpint(g_file_query_file_type(p_td, G_FILE_QUERY_INFO_NONE, NULL),
                   ==, G_FILE_TYPE_DIRECTORY); /* emptied, not removed */
   g_object_unref(p_td);

   /* The batch that was restorable is gone with its files. */
   g_assert_false(trash_can_undo(p_t));
   g_assert_false(trash_restore_last(p_t, NULL, NULL, &p_err));
   g_assert_no_error(p_err);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A folder that never binned anything has no .Trash: that is an empty one
 * (TRUE, 0 deleted, no error), and asking does not create it. */
static void
test_empty_missing_trash_is_empty(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;

   g_assert_cmpuint(trash_count(p_t), ==, 0);
   guint u_done = 99;
   g_assert_true(trash_empty(p_t, &u_done, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(u_done, ==, 0);
   g_assert_true(trash_empty(p_t, NULL, NULL)); /* both out-params optional */
   g_assert_true(g_file_query_exists(p_a, NULL));
   GFile *p_td = g_file_get_child(p_dirf, ".Trash");
   g_assert_false(g_file_query_exists(p_td, NULL));
   g_object_unref(p_td);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* jn4, failure path 2: with .Trash a symlink, trash_count counted and
 * trash_empty permanently deleted the regular files of the link's TARGET --
 * a folder the prompt never named -- although trash_bin already refuses such
 * a .Trash (test_bin_rejects_symlink_trash). Both must refuse it the same
 * way: nothing counted, nothing deleted, the link left alone. */
static void
test_empty_refuses_symlink_trash(void) {
   char   *c_dir     = make_temp_dir();
   char   *c_outside = make_temp_dir();
   GFile  *p_keep1   = write_file(c_outside, "keep-1.jpg");
   GFile  *p_keep2   = write_file(c_outside, "keep-2.jpg");
   GFile  *p_dirf    = g_file_new_for_path(c_dir);
   GFile  *p_link    = g_file_get_child(p_dirf, ".Trash");
   GError *p_err     = NULL;
   g_assert_true(g_file_make_symbolic_link(p_link, c_outside, NULL, &p_err));
   g_assert_no_error(p_err);
   Trash *p_t = trash_new(p_dirf);

   g_assert_cmpuint(trash_count(p_t), ==, 0); /* no prompt for a link */
   guint u_done = 99;
   g_assert_false(trash_empty(p_t, &u_done, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
   g_clear_error(&p_err);
   g_assert_cmpuint(u_done, ==, 0);
   g_assert_true(g_file_query_exists(p_keep1, NULL));
   g_assert_true(g_file_query_exists(p_keep2, NULL));
   g_assert_true(is_symlink(c_dir, ".Trash"));

   trash_delete(p_t);
   g_object_unref(p_link);
   g_object_unref(p_keep1);
   g_object_unref(p_keep2);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir); /* unlinks the link, never follows it */
   ggtest_cleanup_temp_dir(c_outside);
}

/* A .Trash that is a plain file is no bin either: refused out loud, where it
 * used to read as an empty Trash that was "emptied" successfully. */
static void
test_empty_refuses_regular_file_trash(void) {
   char   *c_dir     = make_temp_dir();
   GFile  *p_dirf    = g_file_new_for_path(c_dir);
   GFile  *p_trash_f = write_file(c_dir, ".Trash");
   Trash  *p_t       = trash_new(p_dirf);
   GError *p_err     = NULL;

   g_assert_cmpuint(trash_count(p_t), ==, 0);
   guint u_done = 99;
   g_assert_false(trash_empty(p_t, &u_done, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY);
   g_clear_error(&p_err);
   g_assert_cmpuint(u_done, ==, 0);
   g_assert_true(g_file_query_exists(p_trash_f, NULL));

   trash_delete(p_t);
   g_object_unref(p_trash_f);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* --- a restore that cannot put every file back (nn4) ------------------------
 */

/* nn4: one batch a, b, c; c's original path is taken again before the undo.
 * The restore used to return at the first file that would not go back --
 * the newest, c -- so a and b were never tried and stayed in .Trash behind
 * it, for a later Empty Trash to delete. Every file that will go back goes
 * back; the one that will not is still restorable, and is once its name is
 * free. */
static void
test_restore_skips_a_blocked_file(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_c    = write_file(c_dir, "c.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_true(trash_bin_more(p_t, p_b, &p_err));
   g_assert_true(trash_bin_more(p_t, p_c, &p_err));
   g_assert_no_error(p_err);
   g_object_unref(write_file(c_dir, "c.jpg")); /* the name is taken again */

   GList *p_back   = NULL;
   guint  u_failed = 99;
   g_assert_false(trash_restore_last(p_t, &p_back, &u_failed, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_EXISTS);
   g_assert_true(g_str_has_prefix(p_err->message, "c.jpg: ")); /* names it */
   g_clear_error(&p_err);
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_true(g_file_query_exists(p_b, NULL));
   g_assert_cmpuint(u_failed, ==, 1);
   g_assert_cmpuint(g_list_length(p_back), ==, 2); /* in bin order */
   g_assert_true(g_file_equal(G_FILE(p_back->data), p_a));
   g_assert_true(g_file_equal(G_FILE(p_back->next->data), p_b));
   g_list_free_full(p_back, g_object_unref);
   g_assert_cmpuint(trash_count(p_t), ==, 1); /* c's binned copy */
   g_assert_true(trash_can_undo(p_t));

   /* Still blocked: nothing comes back, nothing is forgotten. */
   p_back = NULL;
   g_assert_false(trash_restore_last(p_t, &p_back, &u_failed, NULL));
   g_assert_null(p_back);
   g_assert_cmpuint(u_failed, ==, 1);
   g_assert_true(trash_can_undo(p_t));

   g_assert_true(g_file_delete(p_c, NULL, NULL)); /* the blocker goes */
   g_assert_true(trash_restore_last(p_t, &p_back, &u_failed, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(u_failed, ==, 0);
   g_assert_cmpuint(g_list_length(p_back), ==, 1);
   g_list_free_full(p_back, g_object_unref);
   g_assert_true(g_file_query_exists(p_c, NULL));
   g_assert_cmpuint(trash_count(p_t), ==, 0);
   g_assert_false(trash_can_undo(p_t));

   /* Nothing to undo is FALSE without an error, and says so in numbers. */
   p_back   = NULL;
   u_failed = 99;
   g_assert_false(trash_restore_last(p_t, &p_back, &u_failed, &p_err));
   g_assert_no_error(p_err);
   g_assert_null(p_back);
   g_assert_cmpuint(u_failed, ==, 0);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* --- the undo stack (ho4) ---------------------------------------------------
 */

/* Restore the newest batch and return how many files came back. */
static guint
restore_count(Trash *p_t, gboolean b_expect) {
   GList  *p_back = NULL;
   GError *p_err  = NULL;
   g_assert_true(trash_restore_last(p_t, &p_back, NULL, &p_err) == b_expect);
   g_assert_no_error(p_err);
   guint u_n = g_list_length(p_back);
   g_list_free_full(p_back, g_object_unref);
   return (u_n);
}

/* ho4: `d d` then `u u`. Each trash_bin replaced the one undo batch, so the
 * second restore found nothing and a.jpg stayed in a dot-folder the grid
 * never lists. The batches are a stack: the newest comes back first, then
 * the one before it. */
static void
test_restore_walks_back_batch_by_batch(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_c    = write_file(c_dir, "c.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));      /* batch 1: a */
   g_assert_true(trash_bin(p_t, p_b, &p_err));      /* batch 2: b, c */
   g_assert_true(trash_bin_more(p_t, p_c, &p_err)); /* ... */
   g_assert_no_error(p_err);

   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 2);
   g_assert_true(g_file_query_exists(p_b, NULL));
   g_assert_true(g_file_query_exists(p_c, NULL));
   g_assert_false(g_file_query_exists(p_a, NULL)); /* the batch before */
   g_assert_true(trash_can_undo(p_t));

   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1);
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_false(trash_can_undo(p_t));
   g_assert_cmpuint(restore_count(p_t, FALSE), ==, 0);
   g_assert_cmpuint(trash_count(p_t), ==, 0);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The stack is bounded: past GGAZE_TRASH_UNDO_MAX batches the OLDEST is
 * forgotten (its files stay in .Trash), never the newest. */
static void
test_undo_stack_is_bounded(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   guint   u_n    = GGAZE_TRASH_UNDO_MAX + 2;
   for (guint u = 0; u < u_n; u++) {
      char  *c_name = g_strdup_printf("f%03u.jpg", u);
      GFile *p_f    = write_file(c_dir, c_name);
      g_assert_true(trash_bin(p_t, p_f, &p_err));
      g_assert_no_error(p_err);
      g_object_unref(p_f);
      g_free(c_name);
   }
   for (guint u = 0; u < GGAZE_TRASH_UNDO_MAX; u++) {
      g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1);
   }
   g_assert_false(trash_can_undo(p_t));
   g_assert_cmpuint(restore_count(p_t, FALSE), ==, 0);
   g_assert_cmpuint(trash_count(p_t), ==, 2); /* the two oldest */
   GFile *p_old = g_file_get_child(p_dirf, "f001.jpg");
   GFile *p_new = g_file_get_child(p_dirf, "f002.jpg");
   g_assert_false(g_file_query_exists(p_old, NULL));
   g_assert_true(g_file_query_exists(p_new, NULL));
   g_object_unref(p_old);
   g_object_unref(p_new);

   trash_delete(p_t);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A batch that cannot be put back completely steps aside: what is left of
 * it becomes the OLDEST batch, so the next undo goes on with the batch
 * before it instead of failing on the same file for ever -- and comes back
 * to the leftover last. */
static void
test_blocked_batch_does_not_hide_older_ones(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_true(trash_bin(p_t, p_b, &p_err));
   g_object_unref(write_file(c_dir, "b.jpg")); /* b's name is taken again */

   guint u_failed = 0;
   g_assert_false(trash_restore_last(p_t, NULL, &u_failed, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_EXISTS);
   g_clear_error(&p_err);
   g_assert_cmpuint(u_failed, ==, 1);

   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1); /* a, the older one */
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_true(trash_can_undo(p_t)); /* b is still to come */

   g_assert_true(g_file_delete(p_b, NULL, NULL));
   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1);
   g_assert_false(trash_can_undo(p_t));
   g_assert_cmpuint(trash_count(p_t), ==, 0);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* trash_bin_more extends the batch the last trash_bin started -- not an
 * OLDER batch that an undo in between has brought to the top. */
static void
test_bin_more_after_a_restore_is_a_new_batch(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_c    = write_file(c_dir, "c.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_true(trash_bin(p_t, p_b, &p_err));
   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1); /* b; a's batch on top */
   g_assert_true(trash_bin_more(p_t, p_c, &p_err));
   g_assert_no_error(p_err);

   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1); /* c alone */
   g_assert_true(g_file_query_exists(p_c, NULL));
   g_assert_false(g_file_query_exists(p_a, NULL));
   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1); /* then a */
   g_assert_true(g_file_query_exists(p_a, NULL));

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_c);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Empty Trash takes every batch with it: nothing is left to walk back to. */
static void
test_empty_clears_every_batch(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_true(trash_bin(p_t, p_b, &p_err));
   guint u_done = 0;
   g_assert_true(trash_empty(p_t, &u_done, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(u_done, ==, 2);
   g_assert_false(trash_can_undo(p_t));
   g_assert_cmpuint(restore_count(p_t, FALSE), ==, 0);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
add_restore_tests(void) {
   g_test_add_func("/trash/restore_skips_a_blocked_file",
                   test_restore_skips_a_blocked_file);
   g_test_add_func("/trash/restore_walks_back_batch_by_batch",
                   test_restore_walks_back_batch_by_batch);
   g_test_add_func("/trash/undo_stack_is_bounded", test_undo_stack_is_bounded);
   g_test_add_func("/trash/blocked_batch_does_not_hide_older_ones",
                   test_blocked_batch_does_not_hide_older_ones);
   g_test_add_func("/trash/bin_more_after_a_restore_is_a_new_batch",
                   test_bin_more_after_a_restore_is_a_new_batch);
   g_test_add_func("/trash/empty_clears_every_batch",
                   test_empty_clears_every_batch);
}

/* --- an Empty Trash that does not get through (8p4) -------------------------
 */

/* Make the binned copy .Trash/c_name impossible to delete, for any user: it
 * becomes a directory with a file in it (g_file_delete does not recurse). */
static void
make_undeletable(const char *c_dir, const char *c_name) {
   char *c_path  = g_build_filename(c_dir, ".Trash", c_name, NULL);
   char *c_child = g_build_filename(c_path, "x", NULL);
   g_assert_cmpint(g_unlink(c_path), ==, 0);
   g_assert_cmpint(g_mkdir(c_path, 0700), ==, 0);
   g_assert_true(g_file_set_contents(c_child, "x", 1, NULL));
   g_free(c_child);
   g_free(c_path);
}

/* 8p4: Empty Trash stops at a file it cannot delete. It used to clear the
 * undo all the same, so what was LEFT in .Trash -- the very file the error
 * was about -- could no longer be brought back with `u`. The record is kept
 * for what is still there, and goes once the file really is deleted. */
static void
test_empty_failure_keeps_what_is_left_undoable(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_no_error(p_err);
   make_undeletable(c_dir, "a.jpg");

   guint u_done = 99;
   g_assert_false(trash_empty(p_t, &u_done, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_EMPTY);
   g_clear_error(&p_err);
   g_assert_cmpuint(u_done, ==, 0);
   g_assert_cmpuint(trash_count(p_t), ==, 1);
   g_assert_true(trash_can_undo(p_t)); /* it is still in .Trash */

   char *c_child = g_build_filename(c_dir, ".Trash", "a.jpg", "x", NULL);
   g_assert_cmpint(g_unlink(c_child), ==, 0); /* deletable now */
   g_free(c_child);
   g_assert_true(trash_empty(p_t, &u_done, &p_err));
   g_assert_no_error(p_err);
   g_assert_cmpuint(u_done, ==, 1);
   g_assert_false(trash_can_undo(p_t));

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* 8p4 review: "cannot look at it" is not "deleted". A failed Empty Trash
 * that leaves files it cannot even stat (a .Trash without search
 * permission here; a mount that stops answering in the field) used to
 * forget their undo records -- although they were still in .Trash. */
static void
test_empty_failure_keeps_what_it_cannot_stat(void) {
   if (geteuid() == 0) {
      g_test_skip("root is not stopped by directory permissions");
      return;
   }
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_true(trash_bin_more(p_t, p_b, &p_err));
   g_assert_no_error(p_err);
   char *c_trash = g_build_filename(c_dir, ".Trash", NULL);
   g_assert_cmpint(g_chmod(c_trash, 0600), ==, 0); /* listable, not enterable */

   guint u_done = 99;
   g_assert_false(trash_empty(p_t, &u_done, &p_err));
   g_assert_nonnull(p_err);
   g_clear_error(&p_err);
   g_assert_cmpuint(u_done, ==, 0);
   g_assert_cmpint(g_chmod(c_trash, 0700), ==, 0);
   g_assert_cmpuint(trash_count(p_t), ==, 2);
   g_assert_true(trash_can_undo(p_t)); /* both are still there */
   g_assert_true(trash_restore_last(p_t, NULL, NULL, &p_err));
   g_assert_no_error(p_err);
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_true(g_file_query_exists(p_b, NULL));

   g_free(c_trash);
   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The other half: what a failed Empty Trash DID delete is forgotten, what
 * it left is remembered -- whichever of the two files the directory listing
 * yields first (a.jpg cannot be deleted; b.jpg can, and is if it comes
 * first). Every restore that is still offered must then succeed. */
static void
test_empty_failure_forgets_only_what_it_deleted(void) {
   char   *c_dir  = make_temp_dir();
   GFile  *p_a    = write_file(c_dir, "a.jpg");
   GFile  *p_b    = write_file(c_dir, "b.jpg");
   GFile  *p_dirf = g_file_new_for_path(c_dir);
   Trash  *p_t    = trash_new(p_dirf);
   GError *p_err  = NULL;
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_true(trash_bin(p_t, p_b, &p_err));
   g_assert_no_error(p_err);
   make_undeletable(c_dir, "a.jpg");

   guint u_done = 99;
   g_assert_false(trash_empty(p_t, &u_done, &p_err));
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_EMPTY);
   g_clear_error(&p_err);
   g_assert_cmpuint(u_done, <=, 1);
   guint u_left = trash_count(p_t);
   g_assert_cmpuint(u_left, ==, 2 - u_done);
   g_assert_true(trash_can_undo(p_t));

   guint u_back = 0;
   while (trash_can_undo(p_t)) {
      u_back += restore_count(p_t, TRUE); /* asserts: no failed restore */
   }
   g_assert_cmpuint(u_back, ==, u_left);
   g_assert_true(g_file_query_exists(p_a, NULL));
   g_assert_true(g_file_query_exists(p_b, NULL) == (u_done == 0));
   g_assert_cmpuint(trash_count(p_t), ==, 0);

   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

/* A .Trash that cannot be LISTED is an error, not an empty Trash: nothing
 * is reported as emptied and the undo is left alone. (The listing failing
 * part-way cannot be provoked on a local folder; this is the same contract
 * at its first step.) Not as root, which a permission bit does not stop. */
static void
test_empty_unreadable_trash_is_an_error(void) {
   if (geteuid() == 0) {
      g_test_skip("root can list a directory without the read bit");
      return;
   }
   char   *c_dir   = make_temp_dir();
   GFile  *p_a     = write_file(c_dir, "a.jpg");
   GFile  *p_dirf  = g_file_new_for_path(c_dir);
   Trash  *p_t     = trash_new(p_dirf);
   GError *p_err   = NULL;
   char   *c_trash = g_build_filename(c_dir, ".Trash", NULL);
   g_assert_true(trash_bin(p_t, p_a, &p_err));
   g_assert_no_error(p_err);

   g_assert_cmpint(g_chmod(c_trash, 0300), ==, 0); /* no listing */
   guint    u_done  = 99;
   gboolean b_ok    = trash_empty(p_t, &u_done, &p_err);
   guint    u_count = trash_count(p_t);
   g_assert_cmpint(g_chmod(c_trash, 0700), ==, 0); /* before any assert */
   g_assert_false(b_ok);
   g_assert_error(p_err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
   g_clear_error(&p_err);
   g_assert_cmpuint(u_done, ==, 0);
   g_assert_cmpuint(u_count, ==, 0); /* a lower bound: nothing was listed */
   g_assert_cmpuint(trash_count(p_t), ==, 1);
   g_assert_true(trash_can_undo(p_t));
   g_assert_cmpuint(restore_count(p_t, TRUE), ==, 1);
   g_assert_true(g_file_query_exists(p_a, NULL));

   g_free(c_trash);
   trash_delete(p_t);
   g_object_unref(p_a);
   g_object_unref(p_dirf);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
add_empty_failure_tests(void) {
   g_test_add_func("/trash/empty_failure_keeps_what_is_left_undoable",
                   test_empty_failure_keeps_what_is_left_undoable);
   g_test_add_func("/trash/empty_failure_keeps_what_it_cannot_stat",
                   test_empty_failure_keeps_what_it_cannot_stat);
   g_test_add_func("/trash/empty_failure_forgets_only_what_it_deleted",
                   test_empty_failure_forgets_only_what_it_deleted);
   g_test_add_func("/trash/empty_unreadable_trash_is_an_error",
                   test_empty_unreadable_trash_is_an_error);
}

static void
add_empty_tests(void) {
   g_test_add_func("/trash/empty_deletes_only_trash_children",
                   test_empty_deletes_only_trash_children);
   g_test_add_func("/trash/empty_missing_trash_is_empty",
                   test_empty_missing_trash_is_empty);
   g_test_add_func("/trash/empty_refuses_symlink_trash",
                   test_empty_refuses_symlink_trash);
   g_test_add_func("/trash/empty_refuses_regular_file_trash",
                   test_empty_refuses_regular_file_trash);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/trash/bin_and_restore", test_bin_and_restore);
   g_test_add_func("/trash/collision_suffix", test_collision_suffix);
   g_test_add_func("/trash/collision_percent_in_name",
                   test_collision_percent_in_name);
   g_test_add_func("/trash/permanent_delete", test_permanent_delete);
   g_test_add_func("/trash/bin_rejects_symlink_trash",
                   test_bin_rejects_symlink_trash);
   g_test_add_func("/trash/bin_rejects_regular_file_trash",
                   test_bin_rejects_regular_file_trash);
   g_test_add_func("/trash/bin_accepts_preexisting_real_dir",
                   test_bin_accepts_preexisting_real_dir);
   add_restore_tests();
   add_empty_tests();
   add_empty_failure_tests();
   return (g_test_run());
}