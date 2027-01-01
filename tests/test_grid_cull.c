/*:*
 * ggaze — grid cull integration test
 *
 * Opens a folder, toggles to the grid view, counts cells, toggles back, trashes
 * a file (d), verifies .Trash, undoes (u), and verifies the file is restored.
 * An optional ./sample-images variant grids the full 613-image corpus. Needs a
 * display (integration suite; CI uses xvfb).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "gridview.h"
#include "viewer.h"
#include "window.h"
#include "temp_dir.h"
#include "gtk_helpers.h"
#include "wait_until.h"

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>

static void
copy_fixture(const char *c_dir, const char *c_name) {
   const gchar *c_fx = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_fx);
   char   *c_src = g_build_filename(c_fx, c_name, NULL);
   char   *c_dst = g_build_filename(c_dir, c_name, NULL);
   GFile  *p_src = g_file_new_for_path(c_src);
   GFile  *p_dst = g_file_new_for_path(c_dst);
   GError *p_err = NULL;
   g_assert_true(g_file_copy(p_src, p_dst, G_FILE_COPY_OVERWRITE, NULL, NULL,
                             NULL, &p_err));
   g_assert_no_error(p_err);
   g_object_unref(p_src);
   g_object_unref(p_dst);
   g_free(c_src);
   g_free(c_dst);
}

/* Windows built here are torn down with gtk_window_destroy(), never a plain
 * g_object_unref(): GTK4 hands the caller's reference to its internal
 * toplevel list and only destroy() takes the entry back out (it drops that
 * reference too, so the window still finalizes). Full rationale in
 * tests/helpers/gtk_helpers.h, "window teardown". */
/* The first GtkFlowBox reachable below p_root (the grid nests it under a
 * GtkScrolledWindow -> GtkViewport), or NULL. */
static GtkWidget *
find_flow_box(GtkWidget *p_root) {
   for (GtkWidget *p_ch = gtk_widget_get_first_child(p_root); p_ch != NULL;
        p_ch            = gtk_widget_get_next_sibling(p_ch)) {
      if (GTK_IS_FLOW_BOX(p_ch)) {
         return (p_ch);
      }
      GtkWidget *p_inner = find_flow_box(p_ch);
      if (p_inner != NULL) {
         return (p_inner);
      }
   }
   return (NULL);
}

/* The first widget of type e_type carrying c_class (or any, if NULL)
 * below p_root, or NULL. */
static GtkWidget *
find_below(GtkWidget *p_root, GType e_type, const char *c_class) {
   for (GtkWidget *p_ch = gtk_widget_get_first_child(p_root); p_ch != NULL;
        p_ch            = gtk_widget_get_next_sibling(p_ch)) {
      if (G_TYPE_CHECK_INSTANCE_TYPE(p_ch, e_type) &&
          (c_class == NULL || gtk_widget_has_css_class(p_ch, c_class))) {
         return (p_ch);
      }
      GtkWidget *p_inner = find_below(p_ch, e_type, c_class);
      if (p_inner != NULL) {
         return (p_inner);
      }
   }
   return (NULL);
}

/* Borrowed pointer to the box widget of the grid cell whose file equals
 * p_target, or NULL if no such cell is present. The box is the child of the
 * GtkFlowBoxChild and carries the "ggaze-removed" / "ggaze-marked" classes. */
static GtkWidget *
grid_cell_box(GgazeGrid *p_grid, GFile *p_target) {
   GtkWidget *p_flow  = find_flow_box(GTK_WIDGET(p_grid));
   GtkWidget *p_child = gtk_widget_get_first_child(p_flow);
   while (p_child != NULL) {
      GFile *p_f = g_object_get_data(G_OBJECT(p_child), "file");
      if (p_f == NULL) {
         p_f = g_object_get_data(G_OBJECT(p_child), "folder");
      }
      GtkWidget *p_box =
         gtk_flow_box_child_get_child(GTK_FLOW_BOX_CHILD(p_child));
      if (p_f != NULL && p_box != NULL && g_file_equal(p_f, p_target)) {
         return (p_box);
      }
      p_child = gtk_widget_get_next_sibling(p_child);
   }
   return (NULL);
}

static GgazeWindow *
new_window(void) {
   return (GGAZE_WINDOW(g_object_new(GGAZE_TYPE_WINDOW, NULL)));
}

/* Looking up each cell by its original GFile also checks that the display
 * conversion never changes the bytes used to open the image or folder. */
static void
_assert_caption(GgazeGrid *p_grid, GFile *p_file, const char *c_expected) {
   GtkWidget *p_box = grid_cell_box(p_grid, p_file);
   g_assert_nonnull(p_box);
   GtkWidget *p_label = find_below(p_box, GTK_TYPE_LABEL, "caption");
   g_assert_nonnull(p_label);
   g_assert_true(gtk_widget_get_mapped(p_label));
   const char *c_text = gtk_label_get_text(GTK_LABEL(p_label));
   g_assert_true(g_utf8_validate(c_text, -1, NULL));
   g_assert_cmpstr(c_text, ==, c_expected);
}

static void
_test_display_names(gconstpointer p_data) {
   const char *c_base = p_data;
   char       *c_name = g_strconcat("photo-", c_base, ".jpg", NULL);
   char       *c_dir  = g_dir_make_tmp("ggaze-names-XXXXXX", NULL);
   g_assert_nonnull(c_dir);
   GFile *p_dir    = g_file_new_for_path(c_dir);
   GFile *p_folder = g_file_get_child(p_dir, c_base);
   GFile *p_file   = g_file_get_child(p_dir, c_name);

   GFile *p_src = g_file_new_build_filename(g_getenv("GGAZE_FIXTURES_DIR"),
                                            "plain.jpg", NULL);
   g_assert_true(g_file_make_directory(p_folder, NULL, NULL));
   g_assert_true(
      g_file_copy(p_src, p_file, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL));

   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_dir);
   gtk_window_present(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
   GtkStack  *p_stack = GTK_STACK(ggaze_window_get_stack(p_win));
   GgazeGrid *p_grid = GGAZE_GRID(gtk_stack_get_child_by_name(p_stack, "grid"));

   char *c_image  = g_filename_display_name(c_name);
   char *c_folder = g_filename_display_name(c_base);
   _assert_caption(p_grid, p_file, c_image);
   _assert_caption(p_grid, p_folder, c_folder);
   const char *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_true(g_utf8_validate(c_title, -1, NULL));
   g_assert_true(g_str_has_prefix(c_title, c_image));

   ggaze_window_open(p_win, p_file);
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   ggtest_fire(p_win, "win.mark");
   GtkLabel   *p_label  = GTK_LABEL(ggaze_window_get_info_label(p_win));
   const char *c_status = gtk_label_get_text(p_label);
   g_assert_true(g_utf8_validate(c_status, -1, NULL));
   g_assert_nonnull(g_strstr_len(c_status, -1, c_image));

   ggaze_window_open(p_win, p_folder);
   c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_true(g_utf8_validate(c_title, -1, NULL));
   g_assert_true(g_str_has_prefix(c_title, c_folder));
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
   g_free(c_image);
   g_free(c_folder);
   g_free(c_name);
   g_object_unref(p_src);
   g_object_unref(p_file);
   g_object_unref(p_folder);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_compact_grid(void) {
   char *c_dir = g_dir_make_tmp("ggaze-compact-XXXXXX", NULL);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");
   GFile       *p_dir  = g_file_new_for_path(c_dir);
   GFile       *p_file = g_file_get_child(p_dir, "plain.jpg");
   GgazeWindow *p_win  = new_window();
   ggaze_window_open(p_win, p_dir);
   gtk_window_present(GTK_WINDOW(p_win));
   ggtest_drain_main(350);
   GgazeGrid *p_grid = GGAZE_GRID(
      gtk_stack_get_child_by_name(ggaze_window_get_stack(p_win), "grid"));
   GtkWidget *p_box   = grid_cell_box(p_grid, p_file);
   GtkWidget *p_pic   = find_below(p_box, GTK_TYPE_PICTURE, NULL);
   GtkWidget *p_label = gtk_widget_get_last_child(p_box);
   g_assert_true(gtk_widget_get_mapped(p_label));
   g_assert_true(
      gtk_widget_activate_action(GTK_WIDGET(p_win), "win.compact-grid", NULL));
   ggtest_drain_main(200);
   g_assert_false(gtk_widget_get_visible(p_label));
   g_assert_cmpint(gtk_picture_get_content_fit(GTK_PICTURE(p_pic)), ==,
                   GTK_CONTENT_FIT_COVER);
   graphene_rect_t t_before, t_after;
   g_assert_true(
      gtk_widget_compute_bounds(p_pic, GTK_WIDGET(p_grid), &t_before));
   ggtest_fire(p_win, "win.next");
   ggtest_drain_main(100);
   g_assert_true(
      gtk_widget_compute_bounds(p_pic, GTK_WIDGET(p_grid), &t_after));
   g_assert_true(graphene_rect_equal(&t_before, &t_after));
   ggtest_fire(p_win, "win.compact-grid");
   ggtest_drain_main(150);
   g_assert_true(gtk_widget_get_mapped(p_label));
   g_assert_cmpint(gtk_picture_get_content_fit(GTK_PICTURE(p_pic)), ==,
                   GTK_CONTENT_FIT_CONTAIN);
   gtk_window_destroy(GTK_WINDOW(p_win));
   g_object_unref(p_dir);
   g_object_unref(p_file);
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
assert_preview(GtkWidget *p_grid, GtkWidget *p_pic) {
   GtkSnapshot *p_snap = gtk_snapshot_new();
   GTK_WIDGET_GET_CLASS(p_grid)->snapshot(p_grid, p_snap);
   GskRenderNode *p_root = gtk_snapshot_free_to_node(p_snap);
   g_assert_nonnull(p_root);
   g_assert_cmpint(gsk_render_node_get_node_type(p_root), ==,
                   GSK_CONTAINER_NODE);
   /* The uncropped preview is painted last, above the scrolled tiles. */
   guint          u_count = gsk_container_node_get_n_children(p_root);
   GskRenderNode *p_top   = gsk_container_node_get_child(p_root, u_count - 1);
   g_assert_cmpint(gsk_render_node_get_node_type(p_top), ==, GSK_TEXTURE_NODE);
   g_assert_true(GDK_PAINTABLE(gsk_texture_node_get_texture(p_top)) ==
                 gtk_picture_get_paintable(GTK_PICTURE(p_pic)));
   gsk_render_node_unref(p_root);
}

static void
hover_at(GtkWidget *p_widget, double d_x, double d_y) {
   GListModel *p_ctrls = gtk_widget_observe_controllers(p_widget);
   for (guint u = 0; u < g_list_model_get_n_items(p_ctrls); u++) {
      GtkEventController *p_ctrl = g_list_model_get_item(p_ctrls, u);
      if (GTK_IS_EVENT_CONTROLLER_MOTION(p_ctrl)) {
         g_signal_emit_by_name(p_ctrl, "motion", d_x, d_y);
      }
      g_object_unref(p_ctrl);
   }
   g_object_unref(p_ctrls);
}

static gboolean
grid_allocated(gpointer p_data) {
   return (gtk_widget_get_mapped(p_data) && gtk_widget_get_height(p_data) > 0);
}

static GtkWidget *
set_grid_picture(GtkWidget *p_grid, GFile *p_file) {
   GtkWidget  *p_box = grid_cell_box(GGAZE_GRID(p_grid), p_file);
   GtkWidget  *p_pic = find_below(p_box, GTK_TYPE_PICTURE, NULL);
   GdkTexture *p_tex = gdk_texture_new_from_file(p_file, NULL);
   g_assert_nonnull(p_tex);
   gtk_picture_set_paintable(GTK_PICTURE(p_pic), GDK_PAINTABLE(p_tex));
   g_object_unref(p_tex);
   return (p_pic);
}

static void
test_compact_scroll(void) {
   char *c_dir = g_dir_make_tmp("ggaze-hover-XXXXXX", NULL);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");
   copy_fixture(c_dir, "rgba.png");
   copy_fixture(c_dir, "small.png");
   GFile     *p_dir = g_file_new_for_path(c_dir);
   Navigator *p_nav = navigator_new(p_dir, GGAZE_SORT_NAME, FALSE, FALSE);
   /* One column, with two distinct pictures set synchronously. No thumbnail
    * worker or deferred decode can change either during the scroll. */
   GtkWidget *p_grid = ggaze_grid_new(p_nav, NULL, 128, FALSE);
   ggaze_grid_set_compact(GGAZE_GRID(p_grid), TRUE);
   GtkWidget *p_flow = find_flow_box(p_grid);
   gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(p_flow), 1);
   GtkWidget *p_a   = set_grid_picture(p_grid, navigator_get_file(p_nav, 1));
   GtkWidget *p_b   = set_grid_picture(p_grid, navigator_get_file(p_nav, 2));
   GtkWindow *p_win = GTK_WINDOW(gtk_window_new());
   gtk_window_set_default_size(p_win, 168, 360);
   gtk_window_set_child(p_win, p_grid);
   gtk_window_present(p_win);
   g_assert_true(ggtest_wait_until(grid_allocated, p_b, 5 * G_USEC_PER_SEC));
   graphene_rect_t t_a, t_b;
   g_assert_true(gtk_widget_compute_bounds(p_a, p_grid, &t_a));
   g_assert_true(gtk_widget_compute_bounds(p_b, p_grid, &t_b));
   double d_x = t_a.origin.x + t_a.size.width / 2;
   double d_y = t_a.origin.y + t_a.size.height / 2;
   /* Before scrolling the flow and viewport coordinates agree. Deliver
    * motion once to both, then scroll and lay out without another motion. */
   hover_at(p_flow, d_x, d_y);
   hover_at(p_grid, d_x, d_y);
   assert_preview(p_grid, p_a);
   GtkWidget *p_scroll =
      gtk_widget_get_ancestor(p_flow, GTK_TYPE_SCROLLED_WINDOW);
   GtkAdjustment *p_adj =
      gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p_scroll));
   gtk_adjustment_set_value(p_adj, t_b.origin.y - t_a.origin.y);
   gtk_widget_allocate(p_grid, gtk_widget_get_width(p_grid),
                       gtk_widget_get_height(p_grid), -1, NULL);
   g_assert_true(gtk_widget_compute_bounds(p_b, p_grid, &t_b));
   g_assert_cmpfloat(t_b.origin.y, ==, t_a.origin.y);
   g_test_message("A new row has moved under the stationary pointer");
   assert_preview(p_grid, p_b);
   g_assert_true(g_file_equal(ggaze_grid_get_selected_file(GGAZE_GRID(p_grid)),
                              navigator_get_file(p_nav, 0)));
   /* Changing the selection hands the preview back to the keyboard.
    * GTK can repeat the last motion as the cells scroll underneath it. */
   ggaze_grid_move_cursor(GGAZE_GRID(p_grid), 1);
   g_assert_true(g_file_equal(ggaze_grid_get_selected_file(GGAZE_GRID(p_grid)),
                              navigator_get_file(p_nav, 1)));
   assert_preview(p_grid, p_a);
   hover_at(p_grid, d_x, d_y);
   assert_preview(p_grid, p_a);
   hover_at(p_grid, d_x + 1, d_y);
   assert_preview(p_grid, p_b);
   ggaze_grid_detach(GGAZE_GRID(p_grid));
   gtk_window_destroy(p_win);
   navigator_delete(p_nav);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_grid_cull_temp(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-grid-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");
   copy_fixture(c_dir, "small.png");

   char  *c_plain_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile *p_plain      = g_file_new_for_path(c_plain_path);
   g_free(c_plain_path);
   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_plain);

   /* Wait for the first image to load. */
   for (guint u = 0; u < 3000 && ggtest_viewer_texture(p_win) == NULL; u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(ggtest_viewer_texture(p_win));

   /* The grid exists in the stack with 3 cells (count without toggling to
    * avoid realizing cells and firing async thumbnail requests that can't
    * complete before exit under ASan). */
   GtkWidget *p_stack = GTK_WIDGET(ggaze_window_get_stack(p_win));
   GgazeGrid *p_grid =
      GGAZE_GRID(gtk_stack_get_child_by_name(GTK_STACK(p_stack), "grid"));
   g_assert_nonnull(p_grid);
   g_assert_cmpint(ggaze_grid_get_count(p_grid), ==, 3);

   /* Trash the current file (d). */
   GFile *p_dirf  = g_file_new_for_path(c_dir);
   GFile *p_trash = g_file_get_child(p_dirf, ".Trash");
   g_assert_false(g_file_query_exists(p_trash, NULL));
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.trash", NULL);
   ggtest_drain_main(500);
   g_assert_true(g_file_query_exists(p_trash, NULL)); /* .Trash created */

   /* The trashed cell stays in the grid (dimmed, not removed): count is
    * unchanged and the cell carries the "ggaze-removed" class. Before the
    * fix the in-place "changed" handler only refreshed mark badges, so the
    * cell was never dimmed -- it stayed full-opacity but unselectable. */
   g_assert_cmpint(ggaze_grid_get_count(p_grid), ==, 3);
   GtkWidget *p_box = grid_cell_box(p_grid, p_plain);
   g_assert_nonnull(p_box);
   g_assert_true(gtk_widget_has_css_class(p_box, "ggaze-removed"));
   /* The grey box says how to clear it, in place of the picture, and names
    * the refresh key the key table binds (lo4). */
   GtkWidget *p_hint = find_below(p_box, GTK_TYPE_LABEL, "ggaze-removed-hint");
   GtkWidget *p_pic  = find_below(p_box, GTK_TYPE_PICTURE, NULL);
   g_assert_nonnull(p_hint);
   g_assert_nonnull(p_pic);
   g_assert_true(gtk_widget_get_visible(p_hint));
   g_assert_false(gtk_widget_get_visible(p_pic));
   const char *c_hint = gtk_label_get_text(GTK_LABEL(p_hint));
   g_assert_nonnull(g_strstr_len(c_hint, -1, "refresh"));
   g_assert_nonnull(g_strstr_len(c_hint, -1, "Ctrl"));

   /* Undo (u). */
   gtk_widget_activate_action(GTK_WIDGET(p_win), "win.undo", NULL);
   ggtest_drain_main(500);
   g_assert_true(g_file_query_exists(p_plain, NULL)); /* file restored */
   /* The restored cell is un-dimmed in place. */
   p_box = grid_cell_box(p_grid, p_plain);
   g_assert_nonnull(p_box);
   g_assert_false(gtk_widget_has_css_class(p_box, "ggaze-removed"));
   /* ... and shows its picture again instead of the notice. */
   g_assert_false(gtk_widget_get_visible(
      find_below(p_box, GTK_TYPE_LABEL, "ggaze-removed-hint")));
   g_assert_true(
      gtk_widget_get_visible(find_below(p_box, GTK_TYPE_PICTURE, NULL)));
   g_object_unref(p_plain);

   g_object_unref(p_trash);
   g_object_unref(p_dirf);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(500);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_grid_sample(void) {
   const gchar *c_dir = g_getenv("GGAZE_SAMPLE_DIR");
   if (c_dir == NULL || *c_dir == '\0' ||
       !g_file_test(c_dir, G_FILE_TEST_IS_DIR)) {
      g_test_skip("GGAZE_SAMPLE_DIR unset/absent (./sample-images)");
      return;
   }
   GDir *p_d = g_dir_open(c_dir, 0, NULL);
   g_assert_nonnull(p_d);
   const gchar *c_name;
   while ((c_name = g_dir_read_name(p_d)) != NULL) {
      if (g_str_has_suffix(c_name, ".jpg") ||
          g_str_has_suffix(c_name, ".png")) {
         break;
      }
   }
   char *c_path =
      (c_name != NULL) ? g_build_filename(c_dir, c_name, NULL) : NULL;
   g_dir_close(p_d);
   if (c_path == NULL) {
      g_test_skip("no sample image found");
      return;
   }

   GgazeWindow *p_win  = new_window();
   GFile       *p_file = g_file_new_for_path(c_path);
   ggaze_window_open(p_win, p_file);
   g_object_unref(p_file);
   g_free(c_path);

   /* Wait for the first image. */
   for (guint u = 0; u < 3000 && ggtest_viewer_texture(p_win) == NULL; u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(ggtest_viewer_texture(p_win));

   /* The grid exists in the stack (created on open) with hundreds of cells,
    * but we don't toggle to it (that would realize cells and fire thumbnail
    * requests that can't all complete before exit under ASan). */
   GtkWidget *p_stack = GTK_WIDGET(ggaze_window_get_stack(p_win));
   GgazeGrid *p_grid =
      GGAZE_GRID(gtk_stack_get_child_by_name(GTK_STACK(p_stack), "grid"));
   g_assert_nonnull(p_grid);
   g_assert_cmpint(ggaze_grid_get_count(p_grid), >, 100);

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(500);
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_log_set_always_fatal(G_LOG_LEVEL_ERROR | G_LOG_LEVEL_CRITICAL);
   if (!gtk_init_check()) {
      /* Exit 77 is meson's "skipped". Returning g_test_run() here
       * instead exits 0 after a "1..0" plan -- a lane that reports OK
       * while running nothing, which is how displayless runs used to
       * hide the GDK backend leaks. See tests/meson.build "Lane
       * determinism" (1w0). */
      g_print("1..0 # SKIP no display available (run under xvfb)\n");
      return (77);
   }
   g_test_add_func("/grid/compact", test_compact_grid);
   g_test_add_func("/grid/compact_scroll", test_compact_scroll);
   g_test_add_func("/grid/cull_temp", test_grid_cull_temp);
   g_test_add_data_func("/grid/non_utf8", "caf\xe9", _test_display_names);
   g_test_add_data_func("/grid/utf8", "café", _test_display_names);
   g_test_add_func("/grid/sample", test_grid_sample);
   return (g_test_run());
}
