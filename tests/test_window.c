/*:*
 * ggaze — window smoke test (integration)
 *
 * Constructs a GgazeWindow on a real display -- never presented, but not
 * offscreen: there is no offscreen/headless GTK4 backend, so this suite needs
 * a display and skips cleanly without one (see main()). Asserts the two-view
 * stack exists (children "grid" and "large", default visible = "grid"), and
 * that ggaze_window_open titles the window with the file's basename.
 *
 * Also covers gu0: the info overlay (`i`) must never keep showing a
 * PREVIOUS file's EXIF/dimensions after navigation displays a new one. See
 * test_info_follows_navigation() below, plus test_info_hides_on_reopen()
 * for the ggaze_window_open() gap (File->Open / drag-and-drop / single-
 * instance re-activation into a different folder) that the "changed" signal
 * alone does not cover.
 *
 * And 0c2: the card carries an RGB/luminance histogram of the displayed
 * texture, gathered in the same async request as the EXIF text. See
 * test_info_shows_histogram() -- a plot for the image on screen, none from
 * the grid, a different plot after navigating to another image, and no plot
 * left behind by `i` toggling the card off; test_info_no_plot_while_loading()
 * -- `i` during a texturecache-miss decode (the previous picture still on
 * screen) must not pair the new file's text with the old file's plot, and
 * the plot follows the decode once it lands under the card;
 * test_status_clears_plot() -- a status line taking over the card carries no
 * plot under it; and test_toggle_view_follows_card() -- `t` to the grid
 * takes the plot off a card that stays up, `t` back fills it in. (The plot
 * following hold-Space and a landing preset is the GEGL lane's
 * /enhance_flow/info_plots_preview; the overlay's own edge cases -- a
 * dropped late plot, texture_changed(NULL), the auto-hide timer, dispose --
 * and the plot widget's draw path are tests/test_info_overlay.c.)
 *
 * The window is built with g_object_new() (no "application" property): the
 * stack/header are constructed in ggaze_window_init, independent of the app
 * association. Setting GtkWindow:application requires the GApplication
 * ::startup signal to have fired (it does in production via activate/open;
 * not in this isolated smoke test). Needing a display is why this lives in
 * the `integration` suite, which CI runs under `xvfb-run` -- i.e. on the X11
 * backend (.woodpecker/ci.yml).
 *
 * That backend is also why this suite is is_parallel : false in
 * tests/meson.build (5w0): the `a` subtest opens the GEGL preset popover, and
 * an autohide popover takes the display-global X11 seat grab. See
 * tests/meson.build, "suites that need exclusive use of the display's seat
 * grab".
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "window.h"

#include "ggaze-config.h"
#include "gtk_helpers.h"
#include "histogram-view.h"
#include "histogram.h"
#include "loader/animation.h"
#include "shortcuts.h"
#include "temp_dir.h"
#include "viewer.h"

#if GGAZE_HAVE_GEGL
#include <gegl.h>

#include "enhance-ctrl.h"
#include "enhancer-gegl.h"
#endif

#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <string.h>
#include <unistd.h>

#include <adwaita.h>
#include <glib/gstdio.h>

/* Windows built here are torn down with gtk_window_destroy(), never a plain
 * g_object_unref(): GTK4 hands the caller's reference to its internal
 * toplevel list and only destroy() takes the entry back out (it drops that
 * reference too, so the window still finalizes). Full rationale in
 * tests/helpers/gtk_helpers.h, "window teardown". */
static GgazeWindow *
new_window(void) {
   return (GGAZE_WINDOW(g_object_new(GGAZE_TYPE_WINDOW, NULL)));
}

/* --- gu0 helpers: navigate-away-hides-info regression -------------------- */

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

static void
wait_for_load(GgazeWindow *p_win) {
   for (guint u = 0; u < 3000 && ggtest_viewer_texture(p_win) == NULL; u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(ggtest_viewer_texture(p_win));
   ggtest_drain_main(200);
}

/* _show_info gathers the info off the main thread (a GTask) and applies it
 * when it lands, so the info label is not visible the instant win.info is
 * fired. Drain the main loop until the overlay label appears (the decode is
 * fast for the tiny fixtures, but the round-trip still needs the loop to run).
 */
static void
wait_for_info(GgazeWindow *p_win) {
   GtkWidget *p_lbl = ggaze_window_get_info_label(p_win);
   for (guint u = 0; u < 3000 && !gtk_widget_get_visible(p_lbl); u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_true(gtk_widget_get_visible(p_lbl));
   ggtest_drain_main(50);
}

static void
test_stack_has_two_views(void) {
   GgazeWindow *p_win = new_window();
   g_assert_nonnull(p_win);

   GtkWidget *p_child = GTK_WIDGET(ggaze_window_get_stack(p_win));
   g_assert_nonnull(p_child);
   g_assert_true(GTK_IS_STACK(p_child));

   GtkStack   *p_stack = GTK_STACK(p_child);
   GListModel *p_pages = G_LIST_MODEL(gtk_stack_get_pages(p_stack));
   /* grid, large, and the empty-state page shown until something is open. */
   g_assert_cmpint(g_list_model_get_n_items(p_pages), ==, 3);
   g_assert_nonnull(gtk_stack_get_child_by_name(p_stack, "grid"));
   g_assert_nonnull(gtk_stack_get_child_by_name(p_stack, "large"));
   g_assert_nonnull(gtk_stack_get_child_by_name(p_stack, "empty"));
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "empty");
   g_object_unref(p_pages);

   gtk_window_destroy(GTK_WINDOW(p_win));
}

/* ao4: the "Cannot read <folder>" page explains WHY. Its description is
 * Pango markup to AdwStatusPage and the error text carries the folder's
 * path, so a '&' in a folder name ("R&D") made the page drop the whole
 * description (and log a markup parse error). */
static void
test_unreadable_folder_keeps_its_reason(void) {
   if (geteuid() == 0) {
      g_test_skip("root reads a mode-000 folder");
      return;
   }
   char *c_dir = g_dir_make_tmp("ggaze-window-XXXXXX", NULL);
   g_assert_nonnull(c_dir);
   char *c_locked = g_build_filename(c_dir, "R&D <raw>", NULL);
   g_assert_cmpint(g_mkdir(c_locked, 0700), ==, 0);
   g_assert_cmpint(g_chmod(c_locked, 0000), ==, 0);
   GgazeWindow *p_win  = new_window();
   GFile       *p_file = g_file_new_for_path(c_locked);
   ggaze_window_open(p_win, p_file);
   ggtest_drain_main(100);
   GtkStack *p_stack = ggaze_window_get_stack(p_win);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "empty");
   AdwStatusPage *p_page =
      ADW_STATUS_PAGE(gtk_stack_get_child_by_name(p_stack, "empty"));
   const char *c_desc = adw_status_page_get_description(p_page);
   g_assert_nonnull(c_desc);
   g_assert_nonnull(g_strstr_len(c_desc, -1, "Permission denied"));
   g_assert_nonnull(g_strstr_len(c_desc, -1, "R&amp;D &lt;raw&gt;"));
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(100);
   g_object_unref(p_file);
   g_assert_cmpint(g_chmod(c_locked, 0700), ==, 0);
   g_assert_cmpint(g_rmdir(c_locked), ==, 0);
   g_free(c_locked);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Every menu action, including those below the fold, advertises its
 * bindings on the button itself. */
static void
check_menu_keys(GtkWidget *p_root) {
   if (GTK_IS_BUTTON(p_root) &&
       gtk_widget_has_css_class(p_root, "ggaze-shortcut")) {
      const char *c_action =
         gtk_actionable_get_action_name(GTK_ACTIONABLE(p_root));
      char *c_keys = shortcuts_keys_for_action(c_action);
      g_assert_nonnull(c_keys);
      GtkWidget *p_box   = gtk_button_get_child(GTK_BUTTON(p_root));
      GtkWidget *p_badge = gtk_widget_get_last_child(p_box);
      g_assert_true(gtk_widget_get_visible(p_badge));
      g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(p_badge)), ==, c_keys);
      g_free(c_keys);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      check_menu_keys(p_c);
   }
}

/* Check the actual actionable rows, including those below the fold. */
static gboolean
menu_has_action(GtkWidget *p_root, const char *c_action) {
   if (GTK_IS_ACTIONABLE(p_root) &&
       g_strcmp0(gtk_actionable_get_action_name(GTK_ACTIONABLE(p_root)),
                 c_action) == 0) {
      return (TRUE);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      if (menu_has_action(p_c, c_action)) {
         return (TRUE);
      }
   }
   return (FALSE);
}

/* The first GtkMenuButton below p_root, or NULL. */
static GtkWidget *
find_menu_button(GtkWidget *p_root) {
   for (GtkWidget *p_ch = gtk_widget_get_first_child(p_root); p_ch != NULL;
        p_ch            = gtk_widget_get_next_sibling(p_ch)) {
      GtkWidget *p_hit =
         GTK_IS_MENU_BUTTON(p_ch) ? p_ch : find_menu_button(p_ch);
      if (p_hit != NULL) {
         return (p_hit);
      }
   }
   return (NULL);
}

/* lo4: Refresh (Ctrl+r) is what clears the grey placeholders, and it was
 * reachable by key only: the F10 menu did not list it. */
static void
test_menu_offers_refresh(void) {
   GgazeWindow *p_win = new_window();
   GtkWidget   *p_btn =
      find_menu_button(gtk_window_get_titlebar(GTK_WINDOW(p_win)));
   g_assert_nonnull(p_btn);
   GtkWidget *p_menu =
      GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(p_btn)));
   g_assert_nonnull(p_menu);
   check_menu_keys(p_menu);
   g_assert_true(menu_has_action(p_menu, "win.open")); /* the walk works */
   g_assert_true(menu_has_action(p_menu, "win.refresh"));
   /* qo4: what else only a key reached -- "every action is reachable two
    * ways" -- plus About. Each must also be an action the window has. */
   static const char *const ALSO[] = {
      "win.zoom-in", "win.zoom-out", "win.zoom-reset", "win.mark",
      "win.first",   "win.last",     "win.mark-range", "win.parent-folder",
      "win.about",   "win.filter",   "win.loupe",      "win.marked-only",
   };
   for (gsize u = 0; u < G_N_ELEMENTS(ALSO); u++) {
      g_assert_true(menu_has_action(p_menu, ALSO[u]));
      g_assert_true(g_action_group_has_action(G_ACTION_GROUP(p_win),
                                              ALSO[u] + strlen("win.")));
   }
   /* uo4: the edit entries are offered where editing exists. A build
    * without GEGL listed all nine, and each answered only that it could
    * not do it. */
   static const char *const EDIT[] = {
      "win.enhance",     "win.crop",           "win.straighten",
      "win.rotate-ccw",  "win.rotate-cw",      "win.enhance-save",
      "win.edit-revert", "win.edit-undo",      "win.edit-redo",
      "win.jpeg-export", "win.repeat-enhance",
   };
   for (gsize u = 0; u < G_N_ELEMENTS(EDIT); u++) {
      g_assert_cmpint(menu_has_action(p_menu, EDIT[u]), ==,
                      GGAZE_HAVE_GEGL ? TRUE : FALSE);
   }
   gtk_window_destroy(GTK_WINDOW(p_win));
}

static void
test_open_titles_window(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar       *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GgazeWindow *p_win  = new_window();
   GFile       *p_file = g_file_new_for_path(c_path);
   ggaze_window_open(p_win, p_file);
   /* M2: opening a file lists its parent folder; the header title carries
    * the current filename + "n/total". */
   const gchar *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_nonnull(c_title);
   g_assert_nonnull(g_strstr_len(c_title, -1, "plain.jpg"));
   g_assert_nonnull(g_strstr_len(c_title, -1, "/"));
   g_object_unref(p_file);
   gtk_window_destroy(GTK_WINDOW(p_win));
   g_free(c_path);
}

/* mo4: the info card follows the navigation. It never shows the previous
 * file's data over the new picture -- it goes down the moment the file
 * changes -- and comes back with the NEW file's, so `i` once and then
 * h / l compares shutter, ISO and histogram across a burst. (It used to
 * stay down, and `i` had to be pressed again on every image.) A status
 * line that follows the navigation wins: the card does not come back over
 * it. */
static void
test_info_follows_navigation(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-info-nav-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "plain.jpg"); /* A: 6x3, sorts first */
   copy_fixture(c_dir, "rot6.jpg");  /* B: 8x4 as stored, sorts second */

   char        *c_p0  = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile       *p_f0  = g_file_new_for_path(c_p0);
   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_f0);
   wait_for_load(p_win);

   ggtest_fire(p_win, "win.info");
   GtkWidget *p_lbl = ggaze_window_get_info_label(p_win);
   wait_for_info(p_win);
   g_assert_nonnull(
      g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1, "6×3"));

   ggtest_fire(p_win, "win.next");                /* -> B */
   g_assert_false(gtk_widget_get_visible(p_lbl)); /* A's card is gone ... */
   wait_for_load(p_win);
   wait_for_info(p_win); /* ... and B's comes up by itself */
   g_assert_nonnull(
      g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1, "8×4"));
   g_assert_null(g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1, "6×3"));

   /* `i` still closes it, and then navigation brings nothing up. */
   ggtest_fire(p_win, "win.info");
   g_assert_false(gtk_widget_get_visible(p_lbl));
   ggtest_fire(p_win, "win.prev");
   wait_for_load(p_win);
   ggtest_drain_main(300);
   g_assert_false(gtk_widget_get_visible(p_lbl));

   /* A status line right after the navigation is not overwritten by the
    * card that was on its way. */
   ggtest_fire(p_win, "win.info");
   wait_for_info(p_win);
   ggtest_fire(p_win, "win.next");
   ggtest_fire(p_win, "win.mark"); /* "Marked rot6.jpg ..." */
   wait_for_load(p_win);
   ggtest_drain_main(500);
   g_assert_nonnull(
      g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1, "Marked"));

   g_object_unref(p_f0);
   g_free(c_p0);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* gu0 fresh-context review gap: ggaze_window_open() (File->Open dialog,
 * drag-and-drop, single-instance re-activation onto an existing window)
 * builds a brand-new Navigator and can change the displayed file WITHOUT
 * Navigator's "changed" ever firing -- the signal nav_changed_cb (and hence
 * the fix above) relies on. Here the second folder holds a single file, so
 * navigator_new() already defaults i_current to 0 before
 * navigator_set_current_file() resolves that same file to index 0 too;
 * since i_current already equals the resolved index, navigator_set_current_
 * file() returns early without emitting "changed" (see its early-return
 * guard in navigator.c). This reproduces the reported case (b): a file that
 * sorts first in its folder. ggaze_window_open() must dismiss the overlay
 * unconditionally instead of relying on that signal. */
static void
test_info_hides_on_reopen(void) {
   GError *p_err  = NULL;
   char   *c_dir1 = g_dir_make_tmp("ggaze-info-open1-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir1, "plain.jpg"); /* A: 6x3 */

   char *c_dir2 = g_dir_make_tmp("ggaze-info-open2-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir2, "rot6.jpg"); /* B: 8x4, sole file -> index 0 */

   char        *c_p0  = g_build_filename(c_dir1, "plain.jpg", NULL);
   GFile       *p_f0  = g_file_new_for_path(c_p0);
   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_f0);
   wait_for_load(p_win);

   ggtest_fire(p_win, "win.info");
   GtkWidget *p_lbl = ggaze_window_get_info_label(p_win);
   wait_for_info(p_win);

   char  *c_p1 = g_build_filename(c_dir2, "rot6.jpg", NULL);
   GFile *p_f1 = g_file_new_for_path(c_p1);
   /* Simulates File->Open / drag-and-drop targeting a different folder on an
    * already-open window. */
   ggaze_window_open(p_win, p_f1);
   g_assert_false(gtk_widget_get_visible(p_lbl));
   wait_for_load(p_win);
   g_assert_false(gtk_widget_get_visible(p_lbl)); /* still hidden after load */

   g_object_unref(p_f1);
   g_free(c_p1);
   g_object_unref(p_f0);
   g_free(c_p0);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir1);
   ggtest_cleanup_temp_dir(c_dir2);
}

/* Drain until the plot is up holding a histogram built from exactly
 * u_samples pixels (the fixtures are small enough that every pixel is read,
 * so the sample count IS the dimensions and pins the plot to the image on
 * screen), and return it. The plot lands asynchronously: with the card's
 * text for a fresh `i`, on its own for a texture change under the card. */
static const Histogram *
wait_for_plot(GgazeWindow *p_win, guint64 u_samples) {
   GtkWidget       *p_plot = ggaze_window_get_info_histogram(p_win);
   const Histogram *p_hist = NULL;
   for (guint u = 0; u < 3000; u++) {
      p_hist = ggaze_histogram_view_get_histogram(GGAZE_HISTOGRAM_VIEW(p_plot));
      if (p_hist != NULL && p_hist->u_samples == u_samples) {
         break;
      }
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_nonnull(p_hist);
   g_assert_cmpuint(p_hist->u_samples, ==, u_samples);
   g_assert_cmpuint(p_hist->u_peak, >, 0);
   g_assert_true(gtk_widget_get_visible(p_plot));
   return (p_hist);
}

/* Drain until the plot holds a histogram of u_samples pixels, asserting at
 * every iteration on the way that it holds nothing else: no histogram at
 * all (plot down) or the wanted one -- never another image's. Fails after
 * 3 s. */
static void
wait_for_plot_never_other(GgazeWindow *p_win, guint64 u_samples) {
   GtkWidget *p_plot = ggaze_window_get_info_histogram(p_win);
   for (guint u = 0; u < 3000; u++) {
      const Histogram *p_hist =
         ggaze_histogram_view_get_histogram(GGAZE_HISTOGRAM_VIEW(p_plot));
      if (p_hist != NULL) {
         g_assert_cmpuint(p_hist->u_samples, ==, u_samples);
         g_assert_true(gtk_widget_get_visible(p_plot));
         return;
      }
      g_assert_false(gtk_widget_get_visible(p_plot));
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_not_reached(); /* no plot within 3 s */
}

/* Fire `i`, wait for the card and return its plot's histogram (see
 * wait_for_plot for what u_samples pins down). */
static const Histogram *
show_info_expect_plot(GgazeWindow *p_win, guint64 u_samples) {
   ggtest_fire(p_win, "win.info");
   wait_for_info(p_win);
   return (wait_for_plot(p_win, u_samples));
}

/* From the grid there is no displayed texture to judge, so `i` brings the
 * card up (dimensions, EXIF) without a plot rather than with the viewer's
 * leftovers. Expects the card to be down on entry. */
static void
assert_grid_card_has_no_plot(GgazeWindow *p_win) {
   GtkWidget *p_plot = ggaze_window_get_info_histogram(p_win);
   ggtest_fire(p_win, "win.toggle-view");
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "grid");
   ggtest_fire(p_win, "win.info");
   wait_for_info(p_win);
   g_assert_false(gtk_widget_get_visible(p_plot));
   g_assert_null(
      ggaze_histogram_view_get_histogram(GGAZE_HISTOGRAM_VIEW(p_plot)));
}

/* The plot is down and holds no histogram (the card may still be up). */
static void
assert_no_plot(GgazeWindow *p_win) {
   GtkWidget *p_plot = ggaze_window_get_info_histogram(p_win);
   g_assert_false(gtk_widget_get_visible(p_plot));
   g_assert_null(
      ggaze_histogram_view_get_histogram(GGAZE_HISTOGRAM_VIEW(p_plot)));
}

/* Open a fresh two-image folder (A plain.jpg 6x3, B rot6.jpg 4x8 upright)
 * on a new window showing A. *pc_dir receives the temp dir to clean up. */
static GgazeWindow *
open_two_image_folder(char **pc_dir) {
   GError *p_err = NULL;
   *pc_dir       = g_dir_make_tmp("ggaze-info-hist-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(*pc_dir, "plain.jpg"); /* A: 6x3, sorts first */
   copy_fixture(*pc_dir, "rot6.jpg");  /* B: 4x8 upright, sorts second */
   char        *c_p0  = g_build_filename(*pc_dir, "plain.jpg", NULL);
   GFile       *p_f0  = g_file_new_for_path(c_p0);
   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_f0);
   wait_for_load(p_win);
   g_object_unref(p_f0);
   g_free(c_p0);
   return (p_win);
}

static void
close_window_and_folder(GgazeWindow *p_win, char *c_dir) {
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* 0c2: `i` in the large view shows a histogram of the displayed texture,
 * built from the texture's actual pixels (plain.jpg is 6x3 -> 18 samples,
 * rot6.jpg lands upright as 4x8 -> 32). Navigating away hides it with the
 * card (gu0), and `i` on the new image yields the new image's plot, not a
 * stale one; from the grid the card carries no plot at all. */
static void
test_info_shows_histogram(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_two_image_folder(&c_dir);
   GtkWidget   *p_lbl = ggaze_window_get_info_label(p_win);
   g_assert_true(
      GGAZE_IS_HISTOGRAM_VIEW(ggaze_window_get_info_histogram(p_win)));
   assert_no_plot(p_win);

   Histogram hist_a = *show_info_expect_plot(p_win, 6 * 3); /* A's bins */

   ggtest_fire(p_win, "win.next"); /* -> B: the card and its plot go with A */
   g_assert_false(gtk_widget_get_visible(p_lbl));
   assert_no_plot(p_win);
   wait_for_load(p_win);

   /* ... and B's card follows by itself (mo4), with B's own plot. */
   wait_for_info(p_win);
   const Histogram *p_b = wait_for_plot(p_win, 4 * 8);
   g_assert_cmpint(memcmp(hist_a.u_bins, p_b->u_bins, sizeof(hist_a.u_bins)),
                   !=, 0);

   /* `i` again toggles B's card off, and the plot goes with it: the widget
    * holds no histogram, not merely a hidden one. */
   ggtest_fire(p_win, "win.info");
   g_assert_false(gtk_widget_get_visible(p_lbl));
   assert_no_plot(p_win);
   assert_grid_card_has_no_plot(p_win);

   close_window_and_folder(p_win, c_dir);
}

/* yb2: on an animated GIF the `i` card plots the FIRST frame -- the one
 * texture the window, the cache and the viewer agree on -- also when the
 * card is raised again after the frames have played, because the frames
 * never become "the texture" and the first frame's pixels never change
 * (review finding 1: on gdk-pixbuf 2.42 they used to be the GIF loader's
 * shared composite buffer, so a gather after playback binned a later
 * frame). anim.gif's first frame is solid (0, 255, 0): all 48 samples in
 * green's top bin and red's bottom one; every later frame bins elsewhere
 * (tests/fixtures/gen.py ANIM_FRAME_RGB). */
static void
assert_first_frame_plot(const Histogram *p_h) {
   g_assert_cmpuint(p_h->u_bins[HISTOGRAM_CHANNEL_G][HISTOGRAM_BINS - 1], ==,
                    48);
   g_assert_cmpuint(p_h->u_bins[HISTOGRAM_CHANNEL_R][0], ==, 48);
}

static void
test_info_plots_animation_first_frame(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-info-anim-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "anim.gif");
   char        *c_path = g_build_filename(c_dir, "anim.gif", NULL);
   GFile       *p_file = g_file_new_for_path(c_path);
   GgazeWindow *p_win  = new_window();
   gtk_window_present(GTK_WINDOW(p_win)); /* mapped: the frames play */
   ggaze_window_open(p_win, p_file);
   wait_for_load(p_win);
   g_object_unref(p_file);
   g_free(c_path);

   GdkTexture *p_tex = ggtest_viewer_texture(p_win);
   g_assert_nonnull(animation_lookup(p_tex));
   assert_first_frame_plot(show_info_expect_plot(p_win, 8 * 6));

   /* Let the playback move on past the first frame... */
   GtkStack    *p_stack = ggaze_window_get_stack(p_win);
   GgazeViewer *p_v =
      GGAZE_VIEWER(gtk_stack_get_child_by_name(p_stack, "large"));
   for (guint u = 0; u < 3000 && ggaze_viewer_get_frame(p_v) == p_tex; u++) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_true(ggaze_viewer_get_frame(p_v) != p_tex); /* playing */
   g_assert_true(ggtest_viewer_texture(p_win) == p_tex);
   /* ... then drop the plot and gather it afresh: a NEW histogram of the
    * texture as it is now, not the one kept from before playback. */
   ggtest_fire(p_win, "win.info"); /* off */
   assert_no_plot(p_win);
   assert_first_frame_plot(show_info_expect_plot(p_win, 8 * 6));

   close_window_and_folder(p_win, c_dir);
}

/* Review finding on 0c2: on a texturecache miss viewload keeps the PREVIOUS
 * picture on screen until the new decode lands, so `i` fired in that window
 * used to pair B's EXIF text with A's histogram -- and kept it after B
 * landed. Now the card comes up without a plot while B is decoding, and
 * once B lands the plot follows the picture (second review: the card's plot
 * tracks the displayed texture for as long as the card is up) -- B's own
 * bins, without a second `i`. Toggling the card off and on plots B too. */
static void
test_info_no_plot_while_loading(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_two_image_folder(&c_dir);
   GtkWidget   *p_lbl = ggaze_window_get_info_label(p_win);
   GdkTexture  *p_a = g_object_ref(ggtest_viewer_texture(p_win)); /* see wait */

   ggaze_window_clear_texture_cache(p_win); /* B must decode async */
   ggtest_fire(p_win, "win.next");
   /* A still up: the interval this test is about. Deterministic, no race
    * the test wins -- nothing has iterated the main loop since `next`, and
    * B's decode reaches the viewer only through the main loop, its JPEG
    * partial included (fe2: that one used to be handed over on the decode
    * thread whenever the loop was idle, and replaced A inside `next`). */
   g_assert_true(ggtest_viewer_texture(p_win) == p_a);
   ggtest_fire(p_win, "win.info");
   /* The card's text and B's decode both land within milliseconds and in
    * either order, so the assertion is the invariant, not an instant: from
    * here on the plot is NULL for as long as A is the picture, and B's
    * (32 samples) once B landed -- A's (18) at no point in between. */
   wait_for_plot_never_other(p_win, 4 * 8);
   g_assert_true(ggtest_viewer_texture(p_win) != p_a); /* B did land, upright */
   g_assert_cmpint(gdk_texture_get_width(ggtest_viewer_texture(p_win)), ==, 4);
   /* B's text (rot6.jpg stores 8x4; the card prints stored dimensions). */
   g_assert_true(gtk_widget_get_visible(p_lbl));
   g_assert_nonnull(
      g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1, "8×4"));

   ggtest_fire(p_win, "win.info"); /* off ... */
   g_assert_false(gtk_widget_get_visible(p_lbl));
   show_info_expect_plot(p_win, 4 * 8); /* ... and on: B's own plot */

   g_object_unref(p_a);
   close_window_and_folder(p_win, c_dir);
}

/* A status line reuses the card while it is up (here "Trash is already
 * empty" from `E` on a folder without a .Trash): the text is no longer about
 * the file, so the plot must go with it rather than sit under the status. */
static void
test_status_clears_plot(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_two_image_folder(&c_dir);
   GtkWidget   *p_lbl = ggaze_window_get_info_label(p_win);

   show_info_expect_plot(p_win, 6 * 3);
   ggtest_fire(p_win, "win.empty-trash");
   g_assert_true(gtk_widget_get_visible(p_lbl));
   g_assert_nonnull(g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1,
                                 "Trash is already empty"));
   assert_no_plot(p_win);

   close_window_and_folder(p_win, c_dir);
}

/* TRUE iff the status line / info card currently reads c_part somewhere. */
static gboolean
status_has(GgazeWindow *p_win, const char *c_part) {
   GtkWidget *p_lbl = ggaze_window_get_info_label(p_win);
   return (gtk_widget_get_visible(p_lbl) &&
           g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1, c_part) !=
              NULL);
}

/* 7p4: the window does not close under its own Empty Trash question. A
 * close request used to go through with the dialog still up, leaving a
 * question about a window that was gone; the permanent-delete confirm has
 * always made the user answer first, and this one does the same now. */
static void
test_empty_trash_confirm_holds_the_window(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_two_image_folder(&c_dir);
   GFile       *p_binned =
      g_file_new_build_filename(c_dir, ".Trash", "plain.jpg", NULL);
   g_object_ref(p_win);
   gtk_window_present(GTK_WINDOW(p_win)); /* an unrealized window ignores */
   ggtest_drain_main(200);                /* close requests */
   ggtest_fire(p_win, "win.trash");
   ggtest_drain_main(200);
   g_assert_true(g_file_query_exists(p_binned, NULL));

   ggtest_fire(p_win, "win.empty-trash");
   GGTEST_ASSERT_DIALOG_UP(GTK_WINDOW(p_win), "Empty Trash");
   gtk_window_close(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
   g_assert_true(ggtest_is_open_toplevel(GTK_WINDOW(p_win)));
   g_assert_true(ggtest_click_dialog_button(GTK_WINDOW(p_win), "Cancel"));
   ggtest_drain_main(300);
   g_assert_true(g_file_query_exists(p_binned, NULL));

   /* Answered: the window closes as usual. */
   gtk_window_close(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
   g_assert_false(ggtest_is_open_toplevel(GTK_WINDOW(p_win)));

   g_object_unref(p_binned);
   g_object_unref(p_win);
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* jn4: `E` answered through its real confirm, with the folder it asked
 * about still open -- the other half of test_delete_safety's
 * empty_trash_refused_after_folder_replaced, so the guard added there cannot
 * quietly turn Empty Trash into a no-op. "Cancel" keeps the binned file;
 * "Empty Trash" deletes it for good, leaves the folder's own files alone,
 * says how many went, and `u` has nothing left to bring back. */
static void
test_empty_trash_confirm_empties_and_clears_undo(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_two_image_folder(&c_dir);
   GFile       *p_binned =
      g_file_new_build_filename(c_dir, ".Trash", "plain.jpg", NULL);
   GFile *p_other = g_file_new_build_filename(c_dir, "rot6.jpg", NULL);

   ggtest_fire(p_win, "win.trash"); /* `d`: plain.jpg -> .Trash, undoable */
   ggtest_drain_main(200);
   g_assert_true(g_file_query_exists(p_binned, NULL));

   ggtest_fire(p_win, "win.empty-trash");
   g_assert_true(ggtest_click_dialog_button(GTK_WINDOW(p_win), "Cancel"));
   ggtest_drain_main(300);
   g_assert_true(g_file_query_exists(p_binned, NULL)); /* Cancel keeps it */

   ggtest_fire(p_win, "win.empty-trash");
   g_assert_true(ggtest_click_dialog_button(GTK_WINDOW(p_win), "Empty Trash"));
   ggtest_drain_main(300);
   g_assert_false(g_file_query_exists(p_binned, NULL));
   g_assert_true(g_file_query_exists(p_other, NULL)); /* not in the Trash */
   g_assert_true(status_has(p_win, "Emptied Trash (1 file)"));

   ggtest_fire(p_win, "win.undo");
   g_assert_true(status_has(p_win, "Nothing to undo"));

   g_object_unref(p_binned);
   g_object_unref(p_other);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir); /* recursive: the emptied .Trash is left */
}

/* Third review on 0c2: `t` with a file card up used to leave the large
 * view's plot on the card over the grid for the rest of its 5 s, though the
 * grid card has no plot (docs/ui-and-interactions.md). The view switch now
 * syncs the plot like a texture change does: to the grid it goes down at
 * once, the text stays; back to the large view it fills in again from the
 * picture that is still on screen, without a second `i`. */
static void
test_toggle_view_follows_card(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_two_image_folder(&c_dir);
   GtkWidget   *p_lbl = ggaze_window_get_info_label(p_win);

   show_info_expect_plot(p_win, 6 * 3);
   ggtest_fire(p_win, "win.toggle-view"); /* -> grid, card still up */
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "grid");
   g_assert_true(gtk_widget_get_visible(p_lbl));
   assert_no_plot(p_win);
   ggtest_drain_main(100); /* nothing lands later either */
   assert_no_plot(p_win);

   ggtest_fire(p_win, "win.toggle-view"); /* -> large: the plot comes back */
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "large");
   g_assert_true(gtk_widget_get_visible(p_lbl));
   wait_for_plot(p_win, 6 * 3);

   close_window_and_folder(p_win, c_dir);
}

/* tu0 requirement 8: every new enhance UI entry point must stay safe when
 * GEGL is not built in, and say so clearly rather than silently no-op'ing or
 * crashing. Built (and run) in BOTH lanes (unlike tests/test_enhance_flow.c,
 * which is gegl-only) so the disabled behavior is actually exercised by the
 * minimal-lane CI run, not just asserted by inspection. */
#if !GGAZE_HAVE_GEGL
/* 6i2, minimal build: every edit key -- a, c, r, [, ], s and the new x --
 * says "Editing is not available in this build" on its own (the label is
 * cleared before each, so no earlier message can stand in for a silent one); no
 * digit and no mode key is ever claimed, and there is no hint bar. */
static void
assert_edit_keys_say_no_gegl(GgazeWindow *p_win, GtkWidget *p_lbl) {
   static const char *EDIT_ACTIONS[] = {
      "win.enhance",    "win.crop",         "win.straighten", "win.rotate-cw",
      "win.rotate-ccw", "win.enhance-save", "win.edit-revert"};
   for (gsize u = 0; u < G_N_ELEMENTS(EDIT_ACTIONS); u++) {
      gtk_label_set_text(GTK_LABEL(p_lbl), "");
      ggtest_fire(p_win, EDIT_ACTIONS[u]);
      g_assert_nonnull(g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1,
                                    "Editing is not available in this build"));
   }
   g_assert_false(ggaze_window_edit_key(p_win, GDK_KEY_1, 0));
   g_assert_cmpint(ggaze_window_get_key_mode(p_win), ==, GGAZE_KEY_MODE_NONE);
   g_assert_null(ggaze_window_get_hint_text(p_win));
}
#endif

static void
test_enhance_a_is_safe_with_and_without_gegl(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar       *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile       *p_file = g_file_new_for_path(c_path);
   GgazeWindow *p_win  = new_window();
   ggaze_window_open(p_win, p_file);
   wait_for_load(p_win);

   g_assert_false(ggaze_window_enhance_is_dirty(p_win));
   ggtest_fire(p_win, "win.enhance");
#if GGAZE_HAVE_GEGL
   /* GEGL built in: `a` opens the preset popover -- no crash, and nothing
    * was toggled, so still not dirty.
    *
    * This popover is also the ONLY reason the whole suite runs
    * is_parallel : false. In the minimal lanes the #else branch runs
    * instead, no popover opens, and nothing here contends for the X seat
    * grab -- so the serialisation buys those two lanes nothing and costs
    * them 2.3 s. Kept anyway; tests/meson.build (at the `window` test) has
    * the reasoning, so it does not need deriving again. */
   g_assert_false(ggaze_window_enhance_is_dirty(p_win));
#else
   /* GEGL not built in: `a` must be a safe no-op that clearly reports its
    * unavailability (docs/gegl.md, AGENTS.md "Optional features") rather
    * than silently doing nothing or crashing. */
   GtkWidget *p_lbl = ggaze_window_get_info_label(p_win);
   g_assert_true(gtk_widget_get_visible(p_lbl));
   g_assert_nonnull(g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1,
                                 "Editing is not available in this build"));
   g_assert_false(ggaze_window_enhance_is_dirty(p_win));
#endif
   /* Hold-Space and win.enhance-save must also be safe no-ops either way. */
   ggaze_window_set_hold_original(p_win, TRUE);
   ggaze_window_set_hold_original(p_win, FALSE);
   ggtest_fire(p_win, "win.enhance-save");
   /* wb2: the crop / straighten / rotate tools. Both lanes: the hooks are
    * defined either way and a full turn (] then [) is the identity, so the
    * window ends clean. */
   ggtest_fire(p_win, "win.rotate-cw");
   ggtest_fire(p_win, "win.rotate-ccw");
   g_assert_false(ggaze_window_enhance_is_dirty(p_win));
   g_assert_false(ggaze_window_tool_key(p_win, GDK_KEY_h, 0)); /* no tool */
   ggaze_window_tool_drag(p_win, GGAZE_VIEWER_DRAG_BEGIN, 1.0, 1.0);
   ggaze_window_tool_drag(p_win, GGAZE_VIEWER_DRAG_END, 2.0, 2.0);
   ggtest_fire(p_win, "win.crop");
#if GGAZE_HAVE_GEGL
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_CROP);
   ggtest_fire(p_win, "win.back"); /* Esc: cancels the tool, nothing else */
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_NONE);
   ggtest_fire(p_win, "win.straighten");
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_STRAIGHTEN);
   g_assert_true(ggaze_window_tool_key(p_win, GDK_KEY_Escape, 0));
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_NONE);
#else
   /* Without GEGL every tool key reports itself unavailable, like `a`,
    * and no tool can ever be active. */
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_NONE);
   g_assert_nonnull(g_strstr_len(gtk_label_get_text(GTK_LABEL(p_lbl)), -1,
                                 "Editing is not available in this build"));
   ggtest_fire(p_win, "win.straighten");
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_NONE);
   g_assert_false(ggaze_window_tool_key(p_win, GDK_KEY_Return, 0));
   assert_edit_keys_say_no_gegl(p_win, p_lbl);
#endif
   g_assert_false(ggaze_window_enhance_is_dirty(p_win));

   g_object_unref(p_file);
   gtk_window_destroy(GTK_WINDOW(p_win));
   g_free(c_path);
   ggtest_drain_main(200);
}

/* xb2: the `i` card names the file's colour space -- the embedded
 * profile's description for swapped.png, the sRGB assumption for the
 * untagged plain.jpg -- in both lanes (the line is info.c's, no GEGL
 * involved; only the "managed" note behind the name differs per build). */
static void
test_info_shows_color_space(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-icc-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "swapped.png");
   char        *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile       *p_file = g_file_new_for_path(c_path);
   GgazeWindow *p_win  = new_window();
   ggaze_window_open(p_win, p_file);
   wait_for_load(p_win);
   GtkWidget *p_lbl = ggaze_window_get_info_label(p_win);

   ggtest_fire(p_win, "win.info");
   wait_for_info(p_win);
   const char *c_text = gtk_label_get_text(GTK_LABEL(p_lbl));
   g_assert_nonnull(g_strstr_len(c_text, -1, "Color space: sRGB (assumed"));

   ggtest_fire(p_win,
               "win.next"); /* -> swapped.png; the card went with plain */
   g_assert_false(gtk_widget_get_visible(p_lbl));
   wait_for_load(p_win);
   wait_for_info(p_win); /* and comes back for the new file (mo4) */
   c_text = gtk_label_get_text(GTK_LABEL(p_lbl));
   g_assert_nonnull(
      g_strstr_len(c_text, -1, "Color space: ggaze swapped RGB (embedded"));
   /* The "may be managed" note only where the enhancer's header-deep gates
    * pass: a GEGL build (the overlay asks enhancer_would_manage), never
    * the minimal lane. */
   gboolean b_note =
      g_strstr_len(c_text, -1, "may be managed on enhance/export") != NULL;
   g_assert_true(b_note == GGAZE_HAVE_GEGL);

   g_object_unref(p_file);
   g_free(c_path);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The action a shortcut runs, when it is a named one. */
static const char *
shortcut_action_name(GtkShortcut *p_shortcut) {
   GtkShortcutAction *p_action = gtk_shortcut_get_action(p_shortcut);
   if (p_action == NULL ||
       !G_TYPE_CHECK_INSTANCE_TYPE(p_action, GTK_TYPE_NAMED_ACTION)) {
      return (NULL);
   }
   return (gtk_named_action_get_action_name(GTK_NAMED_ACTION(p_action)));
}

/* TRUE iff the window still has ggaze's own shortcut controller. A
 * GtkWindow also has one, for its mnemonics; the name-filter prompt
 * takes ours off so a typed letter is text, not `l` (next). */
static gboolean
has_ggaze_shortcuts(GtkWidget *p_widget) {
   GListModel *p_model = gtk_widget_observe_controllers(p_widget);
   gboolean    b_found = FALSE;
   guint       u_n     = g_list_model_get_n_items(p_model);
   for (guint u_i = 0; u_i < u_n && !b_found; u_i++) {
      gpointer p_item = g_list_model_get_item(p_model, u_i);
      if (GTK_IS_SHORTCUT_CONTROLLER(p_item)) {
         GListModel *p_keys = G_LIST_MODEL(p_item);
         guint       u_m    = g_list_model_get_n_items(p_keys);
         for (guint u_j = 0; u_j < u_m && !b_found; u_j++) {
            GtkShortcut *p_s = g_list_model_get_item(p_keys, u_j);
            if (g_strcmp0(shortcut_action_name(p_s), "win.toggle-view") == 0) {
               b_found = TRUE;
            }
            g_object_unref(p_s);
         }
      }
      g_object_unref(p_item);
   }
   g_object_unref(p_model);
   return (b_found);
}

/* A folder of a.jpg and b.png, the window presented so focus is real. */
static GgazeWindow *
open_named_pair(char **pc_dir) {
   *pc_dir = g_dir_make_tmp("ggaze-window-XXXXXX", NULL);
   g_assert_nonnull(*pc_dir);
   char *c_a = g_build_filename(*pc_dir, "a.jpg", NULL);
   char *c_b = g_build_filename(*pc_dir, "b.png", NULL);
   g_assert_true(g_file_set_contents(c_a, "x", 1, NULL));
   g_assert_true(g_file_set_contents(c_b, "y", 1, NULL));
   g_free(c_a);
   g_free(c_b);
   GgazeWindow *p_win = new_window();
   GFile       *p_dir = g_file_new_for_path(*pc_dir);
   gtk_window_present(GTK_WINDOW(p_win));
   ggaze_window_open(p_win, p_dir);
   g_object_unref(p_dir);
   ggtest_drain_main(50);
   return (p_win);
}

static void
test_marked_only(void) {
   char        *c_dir    = NULL;
   GgazeWindow *p_win    = open_named_pair(&c_dir);
   GtkWindow   *p_window = GTK_WINDOW(p_win);
   GtkStack    *p_stack  = ggaze_window_get_stack(p_win);
   ggtest_fire(p_win, "win.mark");
   ggtest_fire(p_win, "win.next");
   ggtest_fire(p_win, "win.marked-only");
   g_assert_nonnull(strstr(gtk_window_get_title(p_window), "a.jpg"));
   g_assert_nonnull(strstr(gtk_window_get_title(p_window), "1/1"));
   g_assert_nonnull(strstr(gtk_window_get_title(p_window), "Marked only"));
   ggtest_fire(p_win, "win.back");
   g_assert_nonnull(strstr(gtk_window_get_title(p_window), "1 marked"));
   g_assert_nonnull(strstr(gtk_window_get_title(p_window), "1/2"));
   ggtest_fire(p_win, "win.marked-only");
   ggtest_fire(p_win, "win.mark");
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "empty");
   ggtest_fire(p_win, "win.marked-only");
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "grid");
   gtk_window_destroy(p_window);
   ggtest_drain_main(50);
   ggtest_cleanup_temp_dir(c_dir);
}

#if GGAZE_HAVE_GEGL
/* Compare with the full-resolution single-file encoder at the selected
 * strength. A plain re-encode or a transferred rotation must fail. */
static void
assert_batch_brightness(GFile *p_src, GFile *p_out, GFile *p_dir) {
   GFile    *p_ref = g_file_get_child(p_dir, "reference.jpg");
   Enhancer *p_e   = enhancer_new();
   gdouble   d_strength[GGAZE_ENHANCE_MAX_PRESETS];
   enhancer_default_strengths(enhancer_get_presets(p_e), d_strength);
   d_strength[1] = 0.6;
   GPtrArray *p_presets =
      enhancer_presets_resolve(enhancer_get_presets(p_e), d_strength);
   GeglBuffer *p_input = enhancer_load(p_src, NULL);
   g_assert_nonnull(p_input);
   g_assert_true(enhancer_export_chain(p_input, p_presets, GGAZE_ENHANCE_BIT(1),
                                       NULL, p_ref, NULL));
   GBytes *p_expected = g_file_load_bytes(p_ref, NULL, NULL, NULL);
   GBytes *p_got      = g_file_load_bytes(p_out, NULL, NULL, NULL);
   g_assert_true(g_bytes_equal(p_expected, p_got));
   g_bytes_unref(p_expected);
   g_bytes_unref(p_got);
   g_object_unref(p_input);
   g_ptr_array_unref(p_presets);
   enhancer_delete(p_e);
   g_object_unref(p_ref);
}

static void
test_jpeg_batch(void) {
   char *c_dir = g_dir_make_tmp("ggaze-jpeg-XXXXXX", NULL);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");
   copy_fixture(c_dir, "small.png");
   GFile       *p_dir    = g_file_new_for_path(c_dir);
   GFile       *p_src    = g_file_get_child(p_dir, "plain.jpg");
   GFile       *p_old    = g_file_get_child(p_dir, "plain-enhanced.jpg");
   GFile       *p_new    = g_file_get_child(p_dir, "plain-enhanced-1.jpg");
   GFile       *p_other  = g_file_get_child(p_dir, "rot6-enhanced.jpg");
   GFile       *p_skip   = g_file_get_child(p_dir, "small-enhanced.png");
   GgazeWindow *p_win    = new_window();
   GtkWindow   *p_parent = GTK_WINDOW(p_win);
   ggaze_window_open(p_win, p_src);
   wait_for_load(p_win);
   ggtest_fire(p_win, "win.mark-all");
   ggtest_fire(p_win, "win.jpeg-export");
   g_assert_null(ggtest_find_dialog(p_parent, "Save (Enter)"));
   ggtest_fire(p_win, "win.enhance");
   ggtest_fire(p_win, "win.enhance-2");
   ggtest_fire(p_win, "win.edit-strength-up");
   ggtest_fire(p_win, "win.rotate-cw");
   ggtest_drain_main(200);
   g_assert_true(ggaze_window_enhance_is_dirty(p_win));
   g_assert_true(
      g_file_set_contents(g_file_peek_path(p_old), "keep", -1, NULL));
   ggtest_fire(p_win, "win.jpeg-export");
   g_assert_true(ggtest_click_dialog_button(p_parent, "Cancel (Esc)"));
   g_assert_false(g_file_query_exists(p_new, NULL));
   ggtest_fire(p_win, "win.jpeg-export");
   g_assert_true(ggtest_click_dialog_button(p_parent, "Save _As (Alt+a)"));
   g_assert_true(ggtest_click_dialog_button(p_parent, "Close (Esc)"));
   g_assert_true(g_file_query_exists(p_new, NULL));
   g_assert_true(g_file_query_exists(p_other, NULL));
   g_assert_false(g_file_query_exists(p_skip, NULL));
   g_assert_nonnull(
      ggtest_find_label_prefix(GTK_WIDGET(p_win), "Replace plain.jpg"));
   assert_batch_brightness(p_src, p_new, p_dir);
   char *c_contents = NULL;
   g_assert_true(
      g_file_load_contents(p_old, NULL, &c_contents, NULL, NULL, NULL));
   g_assert_cmpstr(c_contents, ==, "keep");
   g_free(c_contents);
   g_assert_true(ggaze_window_enhance_is_dirty(p_win));
   /* Save writes the same pixels back to the marked JPEGs. The
    * rotation was excluded from the batch so it stays dirty. */
   ggtest_fire(p_win, "win.jpeg-export");
   g_assert_true(ggtest_click_dialog_button(p_parent, "Save (Enter)"));
   g_assert_true(ggtest_click_dialog_button(p_parent, "Close (Esc)"));
   GBytes *p_saved = g_file_load_bytes(p_src, NULL, NULL, NULL);
   GBytes *p_copy  = g_file_load_bytes(p_new, NULL, NULL, NULL);
   g_assert_true(g_bytes_equal(p_saved, p_copy));
   g_bytes_unref(p_saved);
   g_bytes_unref(p_copy);
   g_assert_true(ggaze_window_enhance_is_dirty(p_win));
   g_assert_cmpuint(enhance_ctrl_get_mask(ggaze_window_get_enhance_ctrl(p_win)),
                    ==, 0);
   gtk_window_destroy(p_parent);
   ggtest_drain_main(250);
   g_object_unref(p_skip);
   g_object_unref(p_other);
   g_object_unref(p_new);
   g_object_unref(p_old);
   g_object_unref(p_src);
   g_object_unref(p_dir);
   ggtest_cleanup_temp_dir(c_dir);
}
#endif

static GtkWidget *
filter_title_widget(GgazeWindow *p_win) {
   GtkWidget *p_bar = gtk_window_get_titlebar(GTK_WINDOW(p_win));
   return (adw_header_bar_get_title_widget(ADW_HEADER_BAR(p_bar)));
}

/* A keyboard-opened menu must give the grid Enter back. Otherwise it
 * activates the header button again after the user dismisses help. */
static void
test_menu_focus(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_named_pair(&c_dir);
   GtkWidget   *p_btn =
      find_menu_button(gtk_window_get_titlebar(GTK_WINDOW(p_win)));
   GtkMenuButton *p_menu = GTK_MENU_BUTTON(p_btn);
   GtkWidget     *p_pop  = GTK_WIDGET(gtk_menu_button_get_popover(p_menu));
   GtkWidget     *p_grid =
      gtk_stack_get_child_by_name(ggaze_window_get_stack(p_win), "grid");
   for (int i = 0; i < 2; i++) {
      ggtest_fire(p_win, "win.menu");
      ggtest_drain_main(100);
      g_assert_true(gtk_widget_get_mapped(p_pop));
      g_assert_false(has_ggaze_shortcuts(GTK_WIDGET(p_win)));
      GtkWidget *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
      GtkWidget *p_entry =
         gtk_widget_get_ancestor(p_focus, GTK_TYPE_SEARCH_ENTRY);
      g_assert_nonnull(p_entry);
      g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(p_entry)), ==, "");
      if (i == 0) {
         gtk_editable_set_text(GTK_EDITABLE(p_entry), "kyb shrt");
         gtk_menu_button_popdown(p_menu);
      } else {
         /* Activate the first match as Enter would. The menu must
          * release the keyboard to the new prompt, then to the grid. */
         gtk_editable_set_text(GTK_EDITABLE(p_entry), "fltr name");
         GtkWidget *p_list = gtk_popover_get_child(GTK_POPOVER(p_pop));
         g_assert_true(gtk_widget_child_focus(p_list, GTK_DIR_TAB_FORWARD));
         p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
         g_assert_true(GTK_IS_BUTTON(p_focus));
         g_assert_cmpstr(
            gtk_actionable_get_action_name(GTK_ACTIONABLE(p_focus)), ==,
            "win.filter");
         g_assert_true(gtk_widget_activate(p_focus));
         ggtest_drain_main(400);
         g_assert_false(gtk_widget_get_mapped(p_pop));
         GtkWidget *p_filter = filter_title_widget(p_win);
         g_assert_true(GTK_IS_SEARCH_ENTRY(p_filter));
         g_assert_false(has_ggaze_shortcuts(GTK_WIDGET(p_win)));
         g_signal_emit_by_name(p_filter, "stop-search");
      }
      ggtest_drain_main(100);
      g_assert_true(has_ggaze_shortcuts(GTK_WIDGET(p_win)));
      p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
      g_assert_nonnull(p_focus);
      g_assert_true(gtk_widget_is_ancestor(p_focus, p_grid));
   }
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(50);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Request fullscreen before mapping so even Xvfb without a window
 * manager can exercise the in-window help path. */
static void
test_fullscreen_help(void) {
   GgazeWindow *p_win = new_window();
   gtk_window_fullscreen(GTK_WINDOW(p_win));
   g_assert_true(gtk_window_is_fullscreen(GTK_WINDOW(p_win)));
   GListModel *p_tops  = gtk_window_get_toplevels();
   guint       u_count = g_list_model_get_n_items(p_tops);
   ggtest_fire(p_win, "win.shortcuts");
   g_assert_cmpuint(g_list_model_get_n_items(p_tops), ==, u_count);
   g_assert_false(has_ggaze_shortcuts(GTK_WIDGET(p_win)));
   ggtest_fire(p_win, "win.shortcuts");
   g_assert_true(has_ggaze_shortcuts(GTK_WIDGET(p_win)));
   ggtest_fire(p_win, "win.back");
   g_assert_true(gtk_window_is_fullscreen(GTK_WINDOW(p_win)));
   ggtest_fire(p_win, "win.fullscreen");
   g_assert_false(gtk_window_is_fullscreen(GTK_WINDOW(p_win)));
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(50);
}

/* `/` puts the prompt in the header and takes the shortcuts off the
 * window. Enter keeps the filter; Esc clears it. The title is the seam:
 * it names the current file and, while a filter is on, "· /query". */
static void
test_name_filter_prompt(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_named_pair(&c_dir);
   g_assert_true(has_ggaze_shortcuts(GTK_WIDGET(p_win)));

   ggtest_fire(p_win, "win.filter");
   GtkWidget *p_entry = filter_title_widget(p_win);
   g_assert_true(GTK_IS_SEARCH_ENTRY(p_entry));
   g_assert_cmpstr(
      gtk_search_entry_get_placeholder_text(GTK_SEARCH_ENTRY(p_entry)), ==,
      "Image names");
   g_assert_false(has_ggaze_shortcuts(GTK_WIDGET(p_win)));

   gtk_editable_set_text(GTK_EDITABLE(p_entry), "b");
   const char *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_nonnull(g_strstr_len(c_title, -1, "b.png"));
   g_assert_nonnull(g_strstr_len(c_title, -1, "/b"));
   g_assert_false(has_ggaze_shortcuts(GTK_WIDGET(p_win)));

   g_signal_emit_by_name(p_entry, "activate"); /* Enter keeps it */
   g_assert_null(filter_title_widget(p_win));
   c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_nonnull(g_strstr_len(c_title, -1, "/b"));
   g_assert_true(has_ggaze_shortcuts(GTK_WIDGET(p_win)));

   ggtest_fire(p_win, "win.filter"); /* reopen with the query selected */
   p_entry = filter_title_widget(p_win);
   g_assert_true(GTK_IS_SEARCH_ENTRY(p_entry));
   g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(p_entry)), ==, "b");
   g_signal_emit_by_name(p_entry, "stop-search"); /* Esc clears it */
   c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_null(g_strstr_len(c_title, -1, "/b"));
   g_assert_nonnull(g_strstr_len(c_title, -1, "b.png"));
   g_assert_nonnull(g_strstr_len(c_title, -1, "2/2"));
   g_assert_true(has_ggaze_shortcuts(GTK_WIDGET(p_win)));

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(50);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Nothing matches: the empty page says so, and Esc (the prompt already
 * closed) clears the filter and brings the images back. */
static void
test_name_filter_empty(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_named_pair(&c_dir);
   ggtest_fire(p_win, "win.filter");
   GtkWidget *p_entry = filter_title_widget(p_win);
   g_assert_true(GTK_IS_SEARCH_ENTRY(p_entry));
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "zzz");
   g_signal_emit_by_name(p_entry, "activate");

   GtkStack *p_stack = ggaze_window_get_stack(p_win);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "empty");
   AdwStatusPage *p_page =
      ADW_STATUS_PAGE(gtk_stack_get_child_by_name(p_stack, "empty"));
   g_assert_nonnull(
      g_strstr_len(adw_status_page_get_title(p_page), -1, "Nothing matches"));
   g_assert_nonnull(
      g_strstr_len(adw_status_page_get_description(p_page), -1, "Esc"));

   ggtest_fire(p_win, "win.back");
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "grid");
   const char *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_null(g_strstr_len(c_title, -1, "/zzz"));
   g_assert_nonnull(g_strstr_len(c_title, -1, "a.jpg"));
   g_assert_nonnull(g_strstr_len(c_title, -1, "1/2"));

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(50);
   ggtest_cleanup_temp_dir(c_dir);
}

int
main(int i_argc, char **c_argv) {
#if GGAZE_HAVE_GEGL
   /* Production always calls gegl_init() at GApplication startup (app.c) well
    * before any window/enhance action exists; this bare test window (built via
    * g_object_new, bypassing GgazeApp) needs the same explicit call
    * test_enhancer.c and test_enhance_flow.c already make.
    *
    * Newly required here: the `a` subtest used to only open the preset
    * popover, which touched no GEGL. The popover now populates per-preset
    * preview thumbnails, and that work runs enhancer_load() on a GTask thread
    * pool -- where an uninitialised operation registry makes GEGL's own
    * gegl_operations_update_visible() abort on a NULL hash table, off the main
    * thread and with no hint that the registry was the problem. */
   gegl_init(&i_argc, &c_argv);
   enhancer_babl_ready(); /* as app.c, right after gegl_init() */
#endif
   g_test_init(&i_argc, &c_argv, NULL);

   /* Tolerate host GTK WARNINGs (e.g. an unknown gtk-modules key delivered
    * by the live GNOME session via XSettings) that g_test_init makes fatal.
    * Keep CRITICALs fatal — those are real bugs. */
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

   g_test_add_func("/window/stack_has_two_views", test_stack_has_two_views);
   g_test_add_func("/window/open_titles_window", test_open_titles_window);
   g_test_add_func("/window/menu_offers_refresh", test_menu_offers_refresh);
   g_test_add_func("/window/unreadable_folder_keeps_its_reason",
                   test_unreadable_folder_keeps_its_reason);
   g_test_add_func("/window/info_follows_navigation",
                   test_info_follows_navigation);
   g_test_add_func("/window/info_hides_on_reopen", test_info_hides_on_reopen);
   g_test_add_func("/window/info_shows_histogram", test_info_shows_histogram);
   g_test_add_func("/window/info_shows_color_space",
                   test_info_shows_color_space);
   g_test_add_func("/window/info_plots_animation_first_frame",
                   test_info_plots_animation_first_frame);
   g_test_add_func("/window/info_no_plot_while_loading",
                   test_info_no_plot_while_loading);
   g_test_add_func("/window/status_clears_plot", test_status_clears_plot);
   g_test_add_func("/window/empty_trash_confirm_holds_the_window",
                   test_empty_trash_confirm_holds_the_window);
   g_test_add_func("/window/empty_trash_confirm_empties_and_clears_undo",
                   test_empty_trash_confirm_empties_and_clears_undo);
   g_test_add_func("/window/toggle_view_follows_card",
                   test_toggle_view_follows_card);
   g_test_add_func("/window/enhance_a_is_safe_with_and_without_gegl",
                   test_enhance_a_is_safe_with_and_without_gegl);
   g_test_add_func("/window/menu_focus", test_menu_focus);
   g_test_add_func("/window/fullscreen_help", test_fullscreen_help);
   g_test_add_func("/window/name_filter_prompt", test_name_filter_prompt);
   g_test_add_func("/window/marked_only", test_marked_only);
#if GGAZE_HAVE_GEGL
   g_test_add_func("/window/jpeg_batch", test_jpeg_batch);
#endif
   g_test_add_func("/window/name_filter_empty", test_name_filter_empty);
   return (g_test_run());
}
