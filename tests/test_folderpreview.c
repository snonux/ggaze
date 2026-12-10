/*:*
 * ggaze — folder-preview unit test (no display)
 *
 * Pins which file a folder cell previews: an image in the folder itself
 * (the navigator's sort, RAW sidecars hidden the same way), and when there
 * is none, the first image a depth-first walk of the sub-folders finds.
 * Dot-folders, cycles, a cancelled walk and the depth / directory bounds
 * are the negative cases.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "folderpreview.h"
#include "navigator.h"

#include <string.h>
#include <unistd.h>

#include <glib.h>

#include "temp_dir.h"

static GFile *
open_root(char **pc_dir) {
   *pc_dir = g_dir_make_tmp("ggaze-folderpreview-XXXXXX", NULL);
   g_assert_nonnull(*pc_dir);
   return (g_file_new_for_path(*pc_dir));
}

static GFile *
mkdir_child(GFile *p_parent, const char *c_name) {
   GFile *p_dir = g_file_get_child(p_parent, c_name);
   g_assert_true(g_file_make_directory(p_dir, NULL, NULL));
   return (p_dir);
}

/* Writes c_name in p_dir. The returned file is owned by the caller. */
static GFile *
create_file(GFile *p_dir, const char *c_name, const char *c_bytes) {
   GFile *p_file = g_file_get_child(p_dir, c_name);
   g_assert_true(g_file_replace_contents(p_file, c_bytes, strlen(c_bytes), NULL,
                                         FALSE, G_FILE_CREATE_NONE, NULL, NULL,
                                         NULL));
   return (p_file);
}

static void
write_file(GFile *p_dir, const char *c_name, const char *c_bytes) {
   GFile *p_file = create_file(p_dir, c_name, c_bytes);
   g_object_unref(p_file);
}

static void
set_mtime(GFile *p_file, guint64 u_sec) {
   g_assert_true(
      g_file_set_attribute_uint64(p_file, G_FILE_ATTRIBUTE_TIME_MODIFIED, u_sec,
                                  G_FILE_QUERY_INFO_NONE, NULL, NULL));
}

static void
assert_base(GFile *p_file, const char *c_base) {
   g_assert_nonnull(p_file);
   char *c_name = g_file_get_basename(p_file);
   g_assert_cmpstr(c_name, ==, c_base);
   g_free(c_name);
}

static void
assert_suffix(GFile *p_file, const char *c_suffix) {
   g_assert_nonnull(p_file);
   char *c_path = g_file_get_path(p_file);
   g_assert_true(g_str_has_suffix(c_path, c_suffix));
   g_free(c_path);
}

/* The preview of a flat folder is the file the navigator would put first. */
static void
assert_matches_navigator(GFile *p_dir, GgazeSort e_sort, gboolean b_hide_raw) {
   GFile     *p_found = folderpreview_find(p_dir, e_sort, b_hide_raw, NULL);
   Navigator *p_nav   = navigator_new(p_dir, e_sort, FALSE, b_hide_raw);
   GFile     *p_first = navigator_get_file(p_nav, 0);
   g_assert_nonnull(p_found);
   g_assert_nonnull(p_first);
   g_assert_true(g_file_equal(p_found, p_first));
   g_object_unref(p_found);
   navigator_delete(p_nav);
}

static void
test_name_predicates(void) {
   g_assert_true(navigator_is_image_file("a.jpg", NULL));
   g_assert_true(navigator_is_image_file("noext", "image/png"));
   g_assert_true(navigator_is_image_file(NULL, "image/gif"));
   g_assert_false(navigator_is_image_file("a.txt", NULL));
   g_assert_false(navigator_is_image_file("a.txt", "text/plain"));
   g_assert_false(navigator_is_image_file(NULL, NULL));
   g_assert_false(navigator_is_image_file(NULL, "text/plain"));
   g_assert_true(navigator_is_jpeg_name("A.JPEG"));
   g_assert_false(navigator_is_jpeg_name("a.png"));
   g_assert_true(navigator_is_raw_name("shot.CR2"));
}

static void
test_image_in_the_folder_wins(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   GFile *p_sub  = mkdir_child(p_root, "a");
   write_file(p_root, "notes.txt", "x");
   write_file(p_root, "b.jpg", "bb");
   write_file(p_root, "a.jpg", "a");
   write_file(p_sub, "z.jpg", "z");
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_base(p_found, "a.jpg");
   g_object_unref(p_found);
   g_object_unref(p_sub);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_sort_matches_the_navigator(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   GFile *p_two  = create_file(p_root, "img2.jpg", "two");
   GFile *p_ten  = create_file(p_root, "img10.jpg", "ten-bytes");
   set_mtime(p_two, 2000);
   set_mtime(p_ten, 1000);
   /* Name: img2 before img10. Time: the older img10. Size: the shorter
    * img2. Each is also what the navigator lists first. */
   assert_matches_navigator(p_root, GGAZE_SORT_NAME, FALSE);
   assert_matches_navigator(p_root, GGAZE_SORT_TIME, FALSE);
   assert_matches_navigator(p_root, GGAZE_SORT_SIZE, FALSE);
   GFile *p_name = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   GFile *p_time = folderpreview_find(p_root, GGAZE_SORT_TIME, FALSE, NULL);
   GFile *p_size = folderpreview_find(p_root, GGAZE_SORT_SIZE, FALSE, NULL);
   assert_base(p_name, "img2.jpg");
   assert_base(p_time, "img10.jpg");
   assert_base(p_size, "img2.jpg");
   g_object_unref(p_size);
   g_object_unref(p_time);
   g_object_unref(p_name);
   g_object_unref(p_ten);
   g_object_unref(p_two);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_hide_raw_drops_a_twin_only(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   GFile *p_raw  = create_file(p_root, "twin.RAF", "r");
   GFile *p_jpg  = create_file(p_root, "twin.jpg", "jpeg-bytes");
   GFile *p_only = create_file(p_root, "only.nef", "n");
   set_mtime(p_raw, 1000); /* older, so time-sort would pick it */
   set_mtime(p_jpg, 5000);
   set_mtime(p_only, 9000);
   GFile *p_hidden = folderpreview_find(p_root, GGAZE_SORT_TIME, TRUE, NULL);
   GFile *p_shown  = folderpreview_find(p_root, GGAZE_SORT_TIME, FALSE, NULL);
   assert_base(p_hidden, "twin.jpg");
   assert_base(p_shown, "twin.RAF");
   assert_matches_navigator(p_root, GGAZE_SORT_TIME, TRUE);
   assert_matches_navigator(p_root, GGAZE_SORT_TIME, FALSE);
   g_object_unref(p_shown);
   g_object_unref(p_hidden);
   g_object_unref(p_raw);
   /* A RAW with no JPEG twin is the preview even while sidecars are
    * hidden: the grid would list it. */
   g_assert_true(g_file_delete(p_jpg, NULL, NULL));
   g_object_unref(p_jpg);
   GFile *p_lone = folderpreview_find(p_root, GGAZE_SORT_NAME, TRUE, NULL);
   assert_base(p_lone, "only.nef");
   g_object_unref(p_lone);
   g_object_unref(p_only);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_depth_first_when_the_folder_has_no_image(void) {
   char  *c_dir    = NULL;
   GFile *p_root   = open_root(&c_dir);
   GFile *p_b      = mkdir_child(p_root, "b");
   GFile *p_a      = mkdir_child(p_root, "a");
   GFile *p_nested = mkdir_child(p_a, "nested");
   write_file(p_root, "readme.txt", "not an image");
   write_file(p_b, "z.jpg", "z");
   write_file(p_nested, "late.jpg", "late");
   GFile *p_other = create_file(p_a, "other.jpg", "other");
   /* a/ is entered before b/. other.jpg is IN a/, so it wins over both
    * the nested image and b/z.jpg. */
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_suffix(p_found, "/a/other.jpg");
   g_object_unref(p_found);
   g_assert_true(g_file_delete(p_other, NULL, NULL));
   g_object_unref(p_other);
   p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_suffix(p_found, "/a/nested/late.jpg");
   g_object_unref(p_found);
   g_object_unref(p_nested);
   g_object_unref(p_a);
   g_object_unref(p_b);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_dot_names_are_skipped(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   GFile *p_dot  = mkdir_child(p_root, ".Trash");
   write_file(p_dot, "secret.jpg", "s");
   write_file(p_root, ".hidden.jpg", "h");
   GFile *p_none = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   g_assert_null(p_none);
   GFile *p_shown = mkdir_child(p_root, "shown");
   write_file(p_shown, "a.jpg", "a");
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_suffix(p_found, "/shown/a.jpg");
   g_object_unref(p_found);
   g_object_unref(p_shown);
   g_object_unref(p_dot);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_symlink_cycle_still_finds_a_later_image(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   GFile *p_loop = g_file_get_child(p_root, "a");
   /* "a" points at the folder itself. Entering it must not recurse. */
   g_assert_true(g_file_make_symbolic_link(p_loop, ".", NULL, NULL));
   GFile *p_z = mkdir_child(p_root, "z");
   write_file(p_z, "z.jpg", "z");
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_suffix(p_found, "/z/z.jpg");
   g_object_unref(p_found);
   g_object_unref(p_z);
   g_object_unref(p_loop);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_symlink_to_a_folder_is_followed(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   GFile *p_real = mkdir_child(p_root, "real");
   write_file(p_real, "img.jpg", "i");
   GFile *p_link = g_file_get_child(p_root, "link");
   g_assert_true(g_file_make_symbolic_link(p_link, "real", NULL, NULL));
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_base(p_found, "img.jpg");
   g_object_unref(p_found);
   g_object_unref(p_link);
   g_object_unref(p_real);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static GFile *
nest(GFile *p_start, int i_n) {
   GFile *p_at = g_object_ref(p_start);
   for (int i_i = 0; i_i < i_n; i_i++) {
      GFile *p_next = mkdir_child(p_at, "d");
      g_object_unref(p_at);
      p_at = p_next;
   }
   return (p_at);
}

static void
test_depth_bound(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   GFile *p_deep = nest(p_root, GGAZE_FOLDERPREVIEW_MAX_DEPTH);
   write_file(p_deep, "deep.jpg", "d");
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_base(p_found, "deep.jpg");
   g_object_unref(p_found);
   g_object_unref(p_deep);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);

   p_root = open_root(&c_dir);
   p_deep = nest(p_root, GGAZE_FOLDERPREVIEW_MAX_DEPTH + 1);
   write_file(p_deep, "too-deep.jpg", "d");
   p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   g_assert_null(p_found);
   g_object_unref(p_deep);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Direct children are d000, d001, ... The folder itself is the first
 * directory entered, so the last child still entered is index MAX-2 and
 * the next one is past the bound. */
static void
fill_children(GFile *p_root, guint u_count, guint u_with_image) {
   for (guint u_i = 0; u_i < u_count; u_i++) {
      char c_name[8];
      g_snprintf(c_name, sizeof(c_name), "d%03u", u_i);
      GFile *p_dir = mkdir_child(p_root, c_name);
      if (u_i == u_with_image) {
         write_file(p_dir, "pic.jpg", "p");
      }
      g_object_unref(p_dir);
   }
}

static void
test_directory_bound(void) {
   char  *c_dir  = NULL;
   GFile *p_root = open_root(&c_dir);
   guint  u_last = GGAZE_FOLDERPREVIEW_MAX_DIRS - 2;
   fill_children(p_root, u_last + 1, u_last);
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   assert_suffix(p_found, "/pic.jpg");
   g_object_unref(p_found);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);

   p_root = open_root(&c_dir);
   fill_children(p_root, GGAZE_FOLDERPREVIEW_MAX_DIRS,
                 GGAZE_FOLDERPREVIEW_MAX_DIRS - 1);
   p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   g_assert_null(p_found);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_cancel_empty_and_not_a_directory(void) {
   char  *c_dir   = NULL;
   GFile *p_root  = open_root(&c_dir);
   GFile *p_empty = mkdir_child(p_root, "empty");
   g_assert_null(folderpreview_find(p_empty, GGAZE_SORT_NAME, FALSE, NULL));
   g_object_unref(p_empty);
   GFile        *p_file   = create_file(p_root, "only.jpg", "o");
   GCancellable *p_cancel = g_cancellable_new();
   g_cancellable_cancel(p_cancel);
   g_assert_null(folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, p_cancel));
   g_object_unref(p_cancel);
   GFile *p_found = folderpreview_find(p_file, GGAZE_SORT_NAME, FALSE, NULL);
   g_assert_null(p_found);
   GFile *p_missing = g_file_get_child(p_root, "no-such");
   g_assert_null(folderpreview_find(p_missing, GGAZE_SORT_NAME, FALSE, NULL));
   g_object_unref(p_missing);
   g_object_unref(p_file);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_unreadable_subdir_is_skipped(void) {
   if (geteuid() == 0) {
      g_test_skip("root reads a mode-000 folder");
      return;
   }
   char  *c_dir    = NULL;
   GFile *p_root   = open_root(&c_dir);
   GFile *p_secret = mkdir_child(p_root, "secret");
   write_file(p_secret, "hidden.jpg", "h");
   g_assert_true(
      g_file_set_attribute_uint32(p_secret, G_FILE_ATTRIBUTE_UNIX_MODE, 0,
                                  G_FILE_QUERY_INFO_NONE, NULL, NULL));
   GFile *p_shown = mkdir_child(p_root, "shown");
   write_file(p_shown, "a.jpg", "a");
   GFile *p_found = folderpreview_find(p_root, GGAZE_SORT_NAME, FALSE, NULL);
   /* Restore before asserting, so a failure can still delete the tree. */
   g_file_set_attribute_uint32(p_secret, G_FILE_ATTRIBUTE_UNIX_MODE, 0755,
                               G_FILE_QUERY_INFO_NONE, NULL, NULL);
   assert_suffix(p_found, "/shown/a.jpg");
   g_object_unref(p_found);
   g_object_unref(p_shown);
   g_object_unref(p_secret);
   g_object_unref(p_root);
   ggtest_cleanup_temp_dir(c_dir);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_test_add_func("/folderpreview/name_predicates", test_name_predicates);
   g_test_add_func("/folderpreview/image_in_the_folder_wins",
                   test_image_in_the_folder_wins);
   g_test_add_func("/folderpreview/sort_matches_the_navigator",
                   test_sort_matches_the_navigator);
   g_test_add_func("/folderpreview/hide_raw_drops_a_twin_only",
                   test_hide_raw_drops_a_twin_only);
   g_test_add_func("/folderpreview/depth_first_when_the_folder_has_no_image",
                   test_depth_first_when_the_folder_has_no_image);
   g_test_add_func("/folderpreview/dot_names_are_skipped",
                   test_dot_names_are_skipped);
   g_test_add_func("/folderpreview/symlink_cycle_still_finds_a_later_image",
                   test_symlink_cycle_still_finds_a_later_image);
   g_test_add_func("/folderpreview/symlink_to_a_folder_is_followed",
                   test_symlink_to_a_folder_is_followed);
   g_test_add_func("/folderpreview/depth_bound", test_depth_bound);
   g_test_add_func("/folderpreview/directory_bound", test_directory_bound);
   g_test_add_func("/folderpreview/cancel_empty_and_not_a_directory",
                   test_cancel_empty_and_not_a_directory);
   g_test_add_func("/folderpreview/unreadable_subdir_is_skipped",
                   test_unreadable_subdir_is_skipped);
   return (g_test_run());
}
