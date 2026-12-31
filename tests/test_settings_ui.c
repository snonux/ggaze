/*:*
 * ggaze — settings integration test
 *
 * Verifies that scalar settings read through the Settings wrapper flow into a
 * constructed GgazeWindow: changing thumbnail-size before opening a folder
 * changes the grid size the window builds with, and changing sort changes the
 * navigator sort. Also exercises the AdwPreferencesDialog end to end: build,
 * present on a window, close, and check it is really destroyed; and (GEGL
 * builds) the enhance-preset list's cap: Add refused at it, an entry
 * stored past it marked ignored (ai2), and its entry dialog's live check
 * of the graph (4o4).
 * Uses the memory GSettings backend + build-tree schema (set in the meson
 * env), so no dconf is touched. Display-gated; skipped cleanly without a
 * display.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
:*/

#include "enhancer.h"
#include "enhancer-gegl.h" /* empty without GEGL */
#include "ggaze-config.h"
#include "gridview.h"
#include "prefs.h"
#include "settings.h"
#include "window.h"
#include "gtk_helpers.h"

#include <adwaita.h>
#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <string.h>

/* Windows built here are torn down with gtk_window_destroy(), never a plain
 * g_object_unref(): GTK4 hands the caller's reference to its internal
 * toplevel list and only destroy() takes the entry back out (it drops that
 * reference too, so the window still finalizes). Full rationale in
 * tests/helpers/gtk_helpers.h, "window teardown". */
static GgazeWindow *
new_window(void) {
   return (GGAZE_WINDOW(g_object_new(GGAZE_TYPE_WINDOW, NULL)));
}

/* g_object_weak_notify: flips the gboolean the caller passed once the watched
 * object is finalized. */
static void
note_finalized(gpointer p_flag, GObject *p_where) {
   (void)p_where;
   *(gboolean *)p_flag = TRUE;
}

/* Upper bound for a teardown wait. Generous on purpose: it exists so a
 * genuinely stuck teardown fails the suite instead of hanging CI forever, not
 * to time-slice anything. Unloaded, the waits below finish in tens of
 * milliseconds. */
#define TEARDOWN_TIMEOUT_US (10 * G_USEC_PER_SEC)

/* Iterate the default main context until *p_flag (raised by a
 * g_object_weak_ref(..., note_finalized, p_flag)) turns TRUE, or the bound
 * above expires. Returns whether it turned TRUE, so callers assert on it.
 *
 * p_flag is deliberately NOT volatile, and adding volatile here would be cargo
 * cult, not a fix. Two separate reasons, both checked rather than assumed:
 *
 *   - It is not undefined behaviour. note_finalized() writes the flag on THIS
 *     thread: the watched object's last reference is dropped either by the
 *     destroy/close that precedes the loop, or by a callback that this loop's
 *     own g_main_context_iteration() dispatches. There is no second thread,
 *     hence no data race -- and if there were one, volatile would not be the
 *     remedy anyway (an atomic would).
 *   - The load cannot be hoisted out of the loop. The flag's address escapes
 *     into g_object_weak_ref() at the call site, and every iteration calls
 *     functions the compiler cannot see through (g_main_context_iteration(),
 *     g_usleep(), g_get_monotonic_time()), any of which may legally write
 *     through that pointer -- so a fresh load per iteration is required at any
 *     optimisation level, not merely emitted by luck at -O0. Verified by
 *     disassembly, not assumed. In the object the lanes actually build (gcc
 *     16.1.1, -O0) the loop reloads through the parameter at
 *     wait_for_finalized+0x39: "mov -0x18(%rbp),%rax; mov (%rax),%eax". The
 *     same source at -O1 and -Os keeps a standalone wait_for_finalized() and
 *     re-reads through it once per iteration ("cmpl $0x0,0x0(%rbp)"); at -O2
 *     and clang 22 -O2 it is inlined into destroy_window_and_wait(), at -O3
 *     inlined all the way into each subtest, and there the loop re-reads the
 *     caller's stack slot instead ("mov 0xc(%rsp),%edx" under gcc, "cmpl
 *     $0x0,0xc(%rsp)" under clang). Every one of them goes back to memory;
 *     none caches the flag in a register across the calls.
 */
static gboolean
wait_for_finalized(const gboolean *p_flag) {
   const gint64 i_deadline = g_get_monotonic_time() + TEARDOWN_TIMEOUT_US;
   while (!*p_flag && g_get_monotonic_time() < i_deadline) {
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   return (*p_flag);
}

/* Destroy a window a subtest built and wait until it is REALLY finalized,
 * failing the subtest if it is not (ew0).
 *
 * Why a wait is needed at all. gtk_window_destroy() takes the window back out
 * of GTK's toplevel list synchronously and drops the reference that list held
 * (gtk-4.22.4 gtk/gtkwindow.c:7047-7071 -- g_list_store_remove() at :7065,
 * before it returns), but it does not finalize a window that still has async
 * work in flight: ggaze_window_open() starts a navigator walk plus the
 * thumbnail/texture pipeline, and those hold references until their callbacks
 * run on this thread's main context. So such a window dies only when somebody
 * turns the loop.
 *
 * Before ew0 nobody did, until the LAST subtest. Measured with weak refs on
 * the pre-ew0 file in the minimal lane under Xvfb: entering
 * /settings/prefs_dialog_constructs the windows from
 * /settings/window_thumbnail_size and /settings/open_applies_sort were both
 * still alive (the /settings/preferences_action_present one, which never
 * opens a folder, was already gone) and g_main_context_pending() was TRUE;
 * that subtest's own drain then dispatched the leftovers. The last subtest
 * was running the first subtests' teardown, and anything a teardown logs is
 * attributed by GLib's TAP output to whichever subtest happened to be turning
 * the loop -- which is how ew0 came to be filed against
 * prefs_dialog_constructs in the first place.
 *
 * Why a wait and not a fixed drain. ew0's first fix drained a fixed 200
 * iterations after each destroy, which closes the coupling by margin, not by
 * construction. Measured with a probe keeping that exact budget and recording
 * the iteration the weak ref actually fired on, for the window built by
 * /settings/window_thumbnail_size (all runs on one Xvfb, minimal lane):
 * unloaded it needs 18 of the 200; at 10-way concurrency with 8 CPU burners
 * the mean is 111 and the worst 188 of 200; at 16-way with 16 burners, 23 of
 * 64 runs never finalized inside the budget at all -- the window surviving
 * its own subtest, which is the exact state the drain was added to prevent.
 * And a drain that comes up short says nothing; it just leaks the window
 * onward, silently. This loop instead stops as soon as the window is gone and
 * g_assert_true()s that it was, so a shortfall is a loud failure naming the
 * subtest that caused it. Under that same 16-way / 16-burner load it finishes
 * 64 of 64 runs with every window finalized, 28 of them only after going past
 * where the 200-iteration drain would have quietly given up (worst: 282
 * iterations, 366 ms) -- comfortably inside the bound above.
 *
 * What this does NOT claim. It does not explain the critical ew0 was filed
 * for ("GLib-GObject-FATAL-CRITICAL: invalid unclassed pointer in cast to
 * GtkWidget" in /settings/prefs_dialog_constructs, seen once under concurrent
 * load, never reproduced). That is STILL UNEXPLAINED. What is established is
 * a real cross-subtest coupling, now removed, and better failure attribution.
 * If the critical recurs, do not assume this was its cause.
 *
 * WHY THE FLAG MAY LIVE ON THE STACK. The weak ref stays registered until it
 * fires, so a wait that RETURNED FALSE would leave a notify aimed at this
 * frame, to be written long after the frame is gone. It cannot return FALSE:
 * g_assert_true() does not come back from a failure. That is not the usual
 * "assertions are on in test builds" hand-wave -- checked against
 * glib-2.88.2, whose installed header is byte-identical to the tarball:
 * g_assert_true() is defined at gtestutils.h:227, OUTSIDE the G_DISABLE_ASSERT
 * block at :261-280, which removes only g_assert() and g_assert_not_reached()
 * (compiled both ways, g_assert_true still calls g_assertion_message; NDEBUG
 * does nothing to it either), and g_test_init() itself refuses to run under
 * G_DISABLE_ASSERT -- it prints "Tests were compiled with G_DISABLE_ASSERT and
 * are likely no-ops" and exit(1)s (:364-378), before any subtest starts. The
 * only in-glib way to make g_assert_true() return is non-fatal assertions
 * (g_assertion_message() calls g_test_fail() and returns when they are on,
 * gtestutils.c:3452-3457), and those have no command-line or environment
 * switch: they are reachable solely from source in this file, via
 * g_test_set_nonfatal_assertions() or G_TEST_OPTION_NONFATAL_ASSERTIONS passed
 * to g_test_init(). main() below uses neither.
 *
 * So the coupling is real but is edit-gated, not build-gated. If you ever make
 * this function tolerate a shortfall, give the flag a lifetime that outlives
 * the weak ref FIRST. Do not reach for `static`: one flag shared by the four
 * call sites means a stale weak ref left by an earlier shortfall can raise it
 * for the NEXT wait, which would then report success for a window that never
 * finalized -- a silent vacuous pass, strictly worse than the dangling write
 * it was meant to prevent. Unregistering on the failure path is the honest
 * fix: g_object_weak_unref() is valid exactly there, because a flag still
 * FALSE means the notify has not run and the object is still alive. */
static void
destroy_window_and_wait(GgazeWindow *p_win) {
   gboolean b_finalized = FALSE;
   g_object_weak_ref(G_OBJECT(p_win), note_finalized, &b_finalized);
   gtk_window_destroy(GTK_WINDOW(p_win));
   g_assert_true(wait_for_finalized(&b_finalized));
}

static void
test_window_uses_thumbnail_size(void) {
   /* Set thumbnail-size to a non-default value via a fresh Settings wrapper
    * sharing the same (memory) backend, then build a window and open a
    * folder: the grid is created with that size. */
   Settings *p_cfg = settings_new();
   g_assert_nonnull(p_cfg);
   settings_set_thumbnail_size(p_cfg, 192);
   g_assert_cmpint(settings_get_thumbnail_size(p_cfg), ==, 192);
   settings_delete(p_cfg);

   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);
   gchar       *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GgazeWindow *p_win  = new_window();
   GFile       *p_file = g_file_new_for_path(c_path);
   ggaze_window_open(p_win, p_file);
   GtkStack  *p_stack = ggaze_window_get_stack(p_win);
   GtkWidget *p_grid  = gtk_stack_get_child_by_name(p_stack, "grid");
   g_assert_nonnull(p_grid);
   g_assert_true(GGAZE_IS_GRID(p_grid));
   g_assert_cmpint(ggaze_grid_get_thumbnail_size(GGAZE_GRID(p_grid)), ==, 192);
   g_object_unref(p_file);
   /* Dispose HERE, not in a later subtest -- see destroy_window_and_wait. */
   destroy_window_and_wait(p_win);
   g_free(c_path);
}

static void
test_preferences_action_present(void) {
   GgazeWindow *p_win = new_window();
   GActionMap  *p_map = G_ACTION_MAP(p_win);
   g_assert_nonnull(g_action_map_lookup_action(p_map, "preferences"));
   /* No folder was opened, so nothing async is pending and this returns at
    * once -- but keep the pattern uniform, and it still proves it. */
   destroy_window_and_wait(p_win);
}

static void
test_open_applies_sort_setting(void) {
   const gchar *c_dir = g_getenv("GGAZE_FIXTURES_DIR");
   g_assert_nonnull(c_dir);

   /* Configure sort=size via the shared memory backend. */
   Settings *p_cfg = settings_new();
   settings_set_sort(p_cfg, GGAZE_SORT_SIZE);
   settings_delete(p_cfg);

   gchar       *c_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GgazeWindow *p_win  = new_window();
   GFile       *p_file = g_file_new_for_path(c_path);
   /* Opening must not abort even though settings are non-default; the
    * navigator is built with the configured sort. */
   ggaze_window_open(p_win, p_file);
   const gchar *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   g_assert_nonnull(c_title);
   g_object_unref(p_file);
   /* Dispose HERE, not in a later subtest -- see destroy_window_and_wait. */
   destroy_window_and_wait(p_win);
   g_free(c_path);
}

/* Build a real preferences dialog bound to a fresh Settings, present it on a
 * window the way the "preferences" action does, then close it. Any critical
 * from construction (bad binding / missing row API) or from presenting aborts
 * the test (main() makes criticals fatal).
 *
 * Presenting used to be skipped here, blamed on "a GTK-internal stale-toplevel
 * critical unrelated to this code". It was this suite's own bug: the earlier
 * subtests released their windows with g_object_unref(), which finalizes the
 * window but leaves it in GTK's toplevel list, and presenting walks that list,
 * so it tripped over a freed window. The route, since it is not obvious (all
 * line numbers libadwaita-1.9.2 / gtk-4.22.4): adw_dialog_present() with a
 * non-AdwDialog-host parent goes to present_as_window() (src/adw-dialog.c:613),
 * which makes the fallback GtkWindow modal (:645); showing a modal window
 * calls gtk_grab_add() (gtk/gtkwindow.c:4035), which reaches gtk_grab_notify()
 * (gtk/gtkmain.c:1827), which does gtk_window_list_toplevels() at :1839 --
 * that builds its GList with g_list_model_get_item() per entry -- and then
 * g_list_foreach(..., g_object_ref, ...) at :1840. Refing a finalized entry is
 * the critical. NOTE that this is specific to 1w0's unref-instead-of-destroy
 * bug: gtk_window_destroy() removes the entry from the list synchronously
 * (gtk/gtkwindow.c:7065), so a merely destroyed window is never walked. With
 * the teardown corrected (1w0) presenting is clean, so the coverage is back.
 * Full rationale in tests/helpers/gtk_helpers.h, "window teardown". */
static void
test_prefs_dialog_constructs(void) {
   Settings             *p_cfg = settings_new();
   AdwPreferencesDialog *p_dlg = prefs_build_dialog(p_cfg);
   g_assert_nonnull(p_dlg);
   g_assert_true(ADW_IS_PREFERENCES_DIALOG(p_dlg));

   /* adw_dialog_present() sinks the floating reference the builder returned
    * and makes the presenting widget the dialog's owner. */
   gboolean     b_finalized = FALSE;
   GgazeWindow *p_win       = new_window();
   g_object_weak_ref(G_OBJECT(p_dlg), note_finalized, &b_finalized);
   adw_dialog_present(ADW_DIALOG(p_dlg), GTK_WIDGET(p_win));
   ggtest_drain_main(200);
   /* Presenting really happened. NOT :visible -- an AdwDialog is already
    * visible=TRUE at construction (measured), so asserting that can never
    * fail and would still pass if present() silently did nothing. These two
    * are both false beforehand (measured: mapped=0, root=NULL) and only
    * present() flips them: it puts the dialog into a host -- here the
    * fallback GtkWindow libadwaita creates because p_win is not itself an
    * AdwDialog host -- and maps it. */
   g_assert_nonnull(gtk_widget_get_root(GTK_WIDGET(p_dlg)));
   g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(p_dlg)));

   /* Closing must actually destroy the dialog -- that is what releases the
    * g_settings bindings and the row closures (each freed via its destroy
    * notify), so the weak notify above is the check that it happened. Wait on
    * the flag rather than draining a fixed count and then asserting: the
    * assertion is identical, but this one is not racing a busy machine. The
    * assertion is also what keeps b_finalized's stack lifetime safe here, for
    * the same reason and under the same conditions as in
    * destroy_window_and_wait() -- see "WHY THE FLAG MAY LIVE ON THE STACK"
    * there before changing either site. */
   adw_dialog_close(ADW_DIALOG(p_dlg));
   g_assert_true(wait_for_finalized(&b_finalized));

   destroy_window_and_wait(p_win);
   settings_delete(p_cfg);
}

/* po4: the window comes back at the size it was closed with. The
 * `window-geometry` key promised "restored on launch" and nothing read or
 * wrote it: every launch was 800x600. */
static void
test_window_size_is_remembered(void) {
   Settings  *p_cfg = settings_new();
   GSettings *p_gs  = settings_get_gsettings(p_cfg);
   g_assert_true(
      g_settings_set(p_gs, "window-geometry", "(iiib)", 1200, 900, 0, FALSE));
   GgazeWindow *p_win = new_window();
   int          i_w   = 0;
   int          i_h   = 0;
   gtk_window_get_default_size(GTK_WINDOW(p_win), &i_w, &i_h);
   g_assert_cmpint(i_w, ==, 1200);
   g_assert_cmpint(i_h, ==, 900);

   /* Closing it stores what it had become. (A window has to be on screen
    * to be closed: gtk_window_close() ignores an unrealized one.) */
   gtk_window_present(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
   gtk_window_set_default_size(GTK_WINDOW(p_win), 1000, 700);
   ggtest_drain_main(200);
   g_object_ref(p_win);
   gtk_window_close(GTK_WINDOW(p_win));
   ggtest_drain_main(100);
   g_object_unref(p_win);
   gboolean b_max = TRUE;
   int      i_fs  = -1;
   g_settings_get(p_gs, "window-geometry", "(iiib)", &i_w, &i_h, &i_fs, &b_max);
   g_assert_cmpint(i_w, ==, 1000);
   g_assert_cmpint(i_h, ==, 700);
   g_assert_false(b_max);

   /* A nonsense value (hand-edited) is brought into range, not obeyed. */
   g_assert_true(
      g_settings_set(p_gs, "window-geometry", "(iiib)", 3, -40, 0, FALSE));
   p_win = new_window();
   gtk_window_get_default_size(GTK_WINDOW(p_win), &i_w, &i_h);
   g_assert_cmpint(i_w, >=, 320);
   g_assert_cmpint(i_h, >=, 240);
   destroy_window_and_wait(p_win);
   g_settings_reset(p_gs, "window-geometry");
   settings_delete(p_cfg);
}

/* ao4: a configured name is TEXT. AdwPreferencesRow's title is Pango markup
 * by default, so a destination named "Keep & Share <best>" made libadwaita
 * log "Couldn't parse markup" (a CRITICAL: fatal in this suite) and left
 * the row without a title. Same teardown as test_prefs_dialog_constructs. */
static void
test_prefs_row_title_is_plain_text(void) {
   Settings *p_cfg = settings_new();
   GVariant *p_in  = g_variant_new_parsed("[('Keep & Share <best>', '/tmp')]");
   g_assert_true(g_settings_set_value(settings_get_gsettings(p_cfg),
                                      "destinations", p_in));
   AdwPreferencesDialog *p_dlg = prefs_build_dialog(p_cfg);
   g_assert_nonnull(p_dlg);
   gboolean     b_finalized = FALSE;
   GgazeWindow *p_win       = new_window();
   g_object_weak_ref(G_OBJECT(p_dlg), note_finalized, &b_finalized);
   adw_dialog_present(ADW_DIALOG(p_dlg), GTK_WIDGET(p_win));
   ggtest_drain_main(200);
   g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(p_dlg)));
   adw_dialog_close(ADW_DIALOG(p_dlg));
   g_assert_true(wait_for_finalized(&b_finalized));
   destroy_window_and_wait(p_win);
   g_settings_reset(settings_get_gsettings(p_cfg), "destinations");
   settings_delete(p_cfg);
}

/* The first AdwActionRow titled c_title under p_root, or NULL. */
static GtkWidget *
find_row(GtkWidget *p_root, const char *c_title) {
   if (ADW_IS_ACTION_ROW(p_root) &&
       g_strcmp0(adw_preferences_row_get_title(ADW_PREFERENCES_ROW(p_root)),
                 c_title) == 0) {
      return (p_root);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      GtkWidget *p_found = find_row(p_c, c_title);
      if (p_found != NULL) {
         return (p_found);
      }
   }
   return (NULL);
}

/* The stored nick predates the label correction. Navigation sorts on
 * the file's modification time, so that is what the row must offer. */
static void
test_prefs_sort_time_label(void) {
   Settings  *p_cfg = settings_new();
   GSettings *p_gs  = settings_get_gsettings(p_cfg);
   g_assert_true(g_settings_set_string(p_gs, "sort", "capture-time"));
   AdwPreferencesDialog *p_dlg       = prefs_build_dialog(p_cfg);
   GgazeWindow          *p_win       = new_window();
   gboolean              b_finalized = FALSE;
   g_object_weak_ref(G_OBJECT(p_dlg), note_finalized, &b_finalized);
   adw_dialog_present(ADW_DIALOG(p_dlg), GTK_WIDGET(p_win));
   ggtest_drain_main(200);
   AdwComboRow *p_row =
      ADW_COMBO_ROW(find_row(GTK_WIDGET(p_dlg), "Sort order"));
   g_assert_nonnull(p_row);
   GtkStringObject *p_item = adw_combo_row_get_selected_item(p_row);
   g_assert_cmpstr(gtk_string_object_get_string(p_item), ==,
                   "Modification time");

   adw_combo_row_set_selected(p_row, GGAZE_SORT_SIZE);
   g_assert_cmpint(settings_get_sort(p_cfg), ==, GGAZE_SORT_SIZE);
   adw_combo_row_set_selected(p_row, GGAZE_SORT_TIME);
   char *c_nick = g_settings_get_string(p_gs, "sort");
   g_assert_cmpstr(c_nick, ==, "capture-time");
   g_free(c_nick);
   adw_dialog_close(ADW_DIALOG(p_dlg));
   g_assert_true(wait_for_finalized(&b_finalized));
   destroy_window_and_wait(p_win);
   g_settings_reset(p_gs, "sort");
   settings_delete(p_cfg);
}

/* The first button under p_root whose tooltip starts with c_tip. */
static GtkWidget *
find_tip_button(GtkWidget *p_root, const char *c_tip) {
   const char *c_own = gtk_widget_get_tooltip_text(p_root);
   if (GTK_IS_BUTTON(p_root) && c_own != NULL &&
       g_str_has_prefix(c_own, c_tip)) {
      return (p_root);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      GtkWidget *p_found = find_tip_button(p_c, c_tip);
      if (p_found != NULL) {
         return (p_found);
      }
   }
   return (NULL);
}

/* Read the same trigger and invoke the same action as the focused row.
 * Keep a ref during activation since moving rebuilds all the list rows. */
static void
press_local_key(GtkWidget *p_widget, guint u_key, GdkModifierType e_mods) {
   GListModel  *p_ctrls = gtk_widget_observe_controllers(p_widget);
   GtkShortcut *p_match = NULL;
   for (guint u = 0; u < g_list_model_get_n_items(p_ctrls); u++) {
      GObject *p_ctrl = g_list_model_get_item(p_ctrls, u);
      if (GTK_IS_SHORTCUT_CONTROLLER(p_ctrl)) {
         GListModel *p_keys = G_LIST_MODEL(p_ctrl);
         for (guint j = 0; j < g_list_model_get_n_items(p_keys); j++) {
            GtkShortcut        *p_key = g_list_model_get_item(p_keys, j);
            GtkShortcutTrigger *p_t   = gtk_shortcut_get_trigger(p_key);
            if (GTK_IS_KEYVAL_TRIGGER(p_t) &&
                gtk_keyval_trigger_get_keyval(GTK_KEYVAL_TRIGGER(p_t)) ==
                   u_key &&
                gtk_keyval_trigger_get_modifiers(GTK_KEYVAL_TRIGGER(p_t)) ==
                   e_mods) {
               g_assert_null(p_match);
               p_match = g_object_ref(p_key);
            }
            g_object_unref(p_key);
         }
      }
      g_object_unref(p_ctrl);
   }
   g_object_unref(p_ctrls);
   g_assert_nonnull(p_match);
   g_assert_true(gtk_shortcut_action_activate(gtk_shortcut_get_action(p_match),
                                              GTK_SHORTCUT_ACTION_EXCLUSIVE,
                                              p_widget, NULL));
   g_object_unref(p_match);
}

static void
test_prefs_keyboard_hints(void) {
   Settings             *p_cfg       = settings_new();
   GSettings            *p_gs        = settings_get_gsettings(p_cfg);
   GgazeWindow          *p_win       = new_window();
   AdwPreferencesDialog *p_dlg       = prefs_build_dialog(p_cfg);
   gboolean              b_finalized = FALSE;
   g_object_weak_ref(G_OBJECT(p_dlg), note_finalized, &b_finalized);
   adw_dialog_present(ADW_DIALOG(p_dlg), GTK_WIDGET(p_win));
   ggtest_drain_main(200);
   GtkWidget *p_row = find_row(GTK_WIDGET(p_dlg), "Keyboard hints");
   g_assert_nonnull(p_row);
   GtkWidget *p_hint = ggtest_find_label_prefix(p_row, "Space");
   g_assert_nonnull(p_hint);
   g_assert_true(gtk_widget_get_visible(p_hint));
   g_assert_true(adw_switch_row_get_active(ADW_SWITCH_ROW(p_row)));
   adw_switch_row_set_active(ADW_SWITCH_ROW(p_row), FALSE);
   ggtest_drain_main(50);
   g_assert_false(g_settings_get_boolean(p_gs, "show-hints"));
   g_assert_false(gtk_widget_get_visible(p_hint));
   g_assert_nonnull(find_row(GTK_WIDGET(p_dlg), "Compact grid"));
   press_local_key(GTK_WIDGET(p_dlg), GDK_KEY_2, GDK_CONTROL_MASK);
   AdwPreferencesPage *p_page = adw_preferences_dialog_get_visible_page(p_dlg);
   g_assert_cmpstr(adw_preferences_page_get_title(p_page), ==, "Commands");
   press_local_key(GTK_WIDGET(p_dlg), GDK_KEY_F3, 0);
   ggtest_drain_main(50);
   g_assert_true(gtk_widget_get_visible(p_hint));
   g_assert_true(adw_switch_row_get_active(ADW_SWITCH_ROW(p_row)));
   g_assert_cmpstr(adw_preferences_page_get_title(p_page), ==,
                   "Commands  (Ctrl+2)");
   adw_dialog_close(ADW_DIALOG(p_dlg));
   g_assert_true(wait_for_finalized(&b_finalized));
   destroy_window_and_wait(p_win);
   g_settings_reset(p_gs, "show-hints");
   settings_delete(p_cfg);
}

static void
test_prefs_move_entry(void) {
   Settings  *p_cfg = settings_new();
   GSettings *p_gs  = settings_get_gsettings(p_cfg);
   GVariant  *p_in  = g_variant_new_parsed("[('A', './a'), ('B', '/b')]");
   g_assert_true(g_settings_set_value(p_gs, "destinations", p_in));
   GgazeWindow          *p_win       = new_window();
   AdwPreferencesDialog *p_dlg       = prefs_build_dialog(p_cfg);
   gboolean              b_finalized = FALSE;
   g_object_weak_ref(G_OBJECT(p_dlg), note_finalized, &b_finalized);
   adw_dialog_present(ADW_DIALOG(p_dlg), GTK_WIDGET(p_win));
   ggtest_drain_main(200);
   press_local_key(GTK_WIDGET(p_dlg), GDK_KEY_2, GDK_CONTROL_MASK);
   ggtest_drain_main(200);
   GtkWidget *p_row = find_row(GTK_WIDGET(p_dlg), "A");
   g_assert_nonnull(p_row);
   GtkWidget *p_down = find_tip_button(p_row, "Move down");
   g_assert_nonnull(p_down);
   g_assert_true(gtk_widget_get_mapped(p_down));
   GtkWidget *p_hint =
      gtk_widget_get_last_child(gtk_button_get_child(GTK_BUTTON(p_down)));
   g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(p_hint)), ==, "Alt+j");
   g_signal_emit_by_name(p_down, "clicked");
   GVariant *p_now = g_settings_get_value(p_gs, "destinations");
   GVariant *p_expect =
      g_variant_ref_sink(g_variant_new_parsed("[('B', '/b'), ('A', './a')]"));
   g_assert_true(g_variant_equal(p_now, p_expect));
   g_variant_unref(p_expect);
   g_variant_unref(p_now);
   p_row = find_row(GTK_WIDGET(p_dlg), "A");
   g_assert_true(gtk_widget_is_focus(p_row));
   press_local_key(p_row, GDK_KEY_k, GDK_ALT_MASK);
   p_now = g_settings_get_value(p_gs, "destinations");
   p_expect =
      g_variant_ref_sink(g_variant_new_parsed("[('A', './a'), ('B', '/b')]"));
   g_assert_true(g_variant_equal(p_now, p_expect));
   g_variant_unref(p_expect);
   g_variant_unref(p_now);
   adw_dialog_close(ADW_DIALOG(p_dlg));
   g_assert_true(wait_for_finalized(&b_finalized));
   destroy_window_and_wait(p_win);
   g_settings_reset(p_gs, "destinations");
   settings_delete(p_cfg);
}

#if GGAZE_HAVE_GEGL
/* Store u_n presets "P1" .. "P<u_n>" and present a dialog over them on
 * p_win (a dialog's pages only join its widget tree once presented);
 * close_dialog takes it down. */
static AdwPreferencesDialog *
dialog_with_presets(Settings *p_cfg, guint u_n, GgazeWindow *p_win) {
   GPtrArray *p_pairs = settings_pair_array_new();
   for (guint u = 0; u < u_n; u++) {
      char *c_name = g_strdup_printf("P%u", u + 1);
      g_ptr_array_add(p_pairs,
                      settings_pair_new(c_name, "gegl:saturation scale=1.2"));
      g_free(c_name);
   }
   settings_set_enhance_presets(p_cfg, p_pairs);
   g_ptr_array_unref(p_pairs);
   AdwPreferencesDialog *p_dlg = prefs_build_dialog(p_cfg);
   adw_dialog_present(ADW_DIALOG(p_dlg), GTK_WIDGET(p_win));
   ggtest_drain_main(200);
   return (p_dlg);
}

/* Close a presented dialog and wait until it is really gone. */
static void
close_dialog(AdwPreferencesDialog *p_dlg) {
   gboolean b_finalized = FALSE;
   g_object_weak_ref(G_OBJECT(p_dlg), note_finalized, &b_finalized);
   adw_dialog_close(ADW_DIALOG(p_dlg));
   g_assert_true(wait_for_finalized(&b_finalized));
}

/* ai2: every user preset is a row of the edit panel, up to its cap. One
 * short of it, Add is offered; at it, Add is refused and says why; an
 * entry stored past it (by gsettings, say) is marked as ignored, the
 * others are not. */
static void
test_prefs_preset_cap(void) {
   Settings             *p_cfg = settings_new();
   GgazeWindow          *p_win = new_window();
   guint                 u_cap = GGAZE_ENHANCE_MAX_USER_PRESETS;
   AdwPreferencesDialog *p_dlg = dialog_with_presets(p_cfg, u_cap - 1, p_win);
   g_assert_nonnull(find_row(GTK_WIDGET(p_dlg), "P23"));
   g_assert_nonnull(find_tip_button(GTK_WIDGET(p_dlg), "Add entry"));
   /* not at the cap: an ordinary Add */
   g_assert_null(find_tip_button(GTK_WIDGET(p_dlg), "At most "));
   close_dialog(p_dlg);

   p_dlg = dialog_with_presets(p_cfg, u_cap + 1, p_win);
   GtkWidget *p_add;
   p_add = find_tip_button(GTK_WIDGET(p_dlg), "At most 24 presets");
   g_assert_nonnull(p_add);
   g_assert_false(gtk_widget_get_sensitive(p_add));
   GtkWidget *p_last = find_row(GTK_WIDGET(p_dlg), "P24");
   GtkWidget *p_over = find_row(GTK_WIDGET(p_dlg), "P25");
   g_assert_nonnull(p_last);
   g_assert_nonnull(p_over);
   g_assert_false(g_str_has_prefix(
      adw_action_row_get_subtitle(ADW_ACTION_ROW(p_last)), "Ignored"));
   g_assert_true(g_str_has_prefix(
      adw_action_row_get_subtitle(ADW_ACTION_ROW(p_over)), "Ignored: over"));
   close_dialog(p_dlg);
   destroy_window_and_wait(p_win);
   g_settings_reset(settings_get_gsettings(p_cfg), "enhance-presets");
   settings_delete(p_cfg);
}

/* The first widget of GType t_type under p_root (p_root included), or
 * NULL. */
static GtkWidget *
find_of_type(GtkWidget *p_root, GType t_type) {
   if (G_TYPE_CHECK_INSTANCE_TYPE(p_root, t_type)) {
      return (p_root);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      GtkWidget *p_found = find_of_type(p_c, t_type);
      if (p_found != NULL) {
         return (p_found);
      }
   }
   return (NULL);
}

/* The preferences group titled c_title under p_root, or NULL. */
static GtkWidget *
find_group(GtkWidget *p_root, const char *c_title) {
   if (ADW_IS_PREFERENCES_GROUP(p_root) &&
       g_strcmp0(adw_preferences_group_get_title(ADW_PREFERENCES_GROUP(p_root)),
                 c_title) == 0) {
      return (p_root);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      GtkWidget *p_found = find_group(p_c, c_title);
      if (p_found != NULL) {
         return (p_found);
      }
   }
   return (NULL);
}

/* The Add / Edit entry dialog on screen (an AdwAlertDialog in whichever
 * toplevel libadwaita hosts it), or NULL. */
static AdwAlertDialog *
find_entry_dialog(void) {
   GListModel *p_tops = gtk_window_get_toplevels();
   for (guint u = 0; u < g_list_model_get_n_items(p_tops); u++) {
      GtkWidget *p_top   = g_list_model_get_item(p_tops, u);
      GtkWidget *p_found = find_of_type(p_top, ADW_TYPE_ALERT_DIALOG);
      g_object_unref(p_top);
      if (p_found != NULL) {
         return (ADW_ALERT_DIALOG(p_found));
      }
   }
   return (NULL);
}

/* The entry dialog's form: its name and value entries, each under a
 * visible label of its own, and the hint line below (prefs.c _edit_form: a
 * box of exactly those five). The labels are vo4: a placeholder is gone
 * the moment the entry holds text -- always, when editing an entry -- and
 * a screen reader had nothing to announce the field by. */
typedef struct {
   AdwAlertDialog *p_dlg;
   GtkEditable    *p_name;
   GtkEditable    *p_value;
   GtkLabel       *p_hint;
   GtkLabel       *p_value_label; /* what the value is: "GEGL graph", ... */
} EntryForm;

static void
entry_form_find(EntryForm *p_form) {
   p_form->p_dlg = find_entry_dialog();
   g_assert_nonnull(p_form->p_dlg);
   GtkWidget *p_name = find_of_type(GTK_WIDGET(p_form->p_dlg), GTK_TYPE_ENTRY);
   g_assert_nonnull(p_name);
   GtkWidget *p_name_label  = gtk_widget_get_prev_sibling(p_name);
   GtkWidget *p_value_label = gtk_widget_get_next_sibling(p_name);
   g_assert_true(GTK_IS_LABEL(p_name_label));
   g_assert_true(GTK_IS_LABEL(p_value_label));
   g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(p_name_label)), ==,
                   "Name  (Alt+n)");
   g_assert_true(gtk_label_get_mnemonic_widget(GTK_LABEL(p_name_label)) ==
                 p_name);
   GtkWidget *p_value = gtk_widget_get_next_sibling(p_value_label);
   GtkWidget *p_hint  = gtk_widget_get_next_sibling(p_value);
   g_assert_true(GTK_IS_ENTRY(p_value));
   g_assert_true(GTK_IS_LABEL(p_hint));
   g_assert_true(gtk_label_get_mnemonic_widget(GTK_LABEL(p_value_label)) ==
                 p_value);
   p_form->p_name        = GTK_EDITABLE(p_name);
   p_form->p_value       = GTK_EDITABLE(p_value);
   p_form->p_hint        = GTK_LABEL(p_hint);
   p_form->p_value_label = GTK_LABEL(p_value_label);
}

/* Type c_graph as the preset's graph: the hint line must hold c_says and
 * the Add response be refused -- or, c_says NULL, the hint be empty and
 * Add offered. */
static void
assert_graph_hint(const EntryForm *p_form, const char *c_graph,
                  const char *c_says) {
   gtk_editable_set_text(p_form->p_value, c_graph);
   const char *c_hint = gtk_label_get_text(p_form->p_hint);
   gboolean b_ok = adw_alert_dialog_get_response_enabled(p_form->p_dlg, "ok");
   if (c_says == NULL ? (*c_hint != '\0' || !b_ok)
                      : (strstr(c_hint, c_says) == NULL || b_ok)) {
      g_error("graph '%s': hint '%s', Add %s; wanted %s%s", c_graph, c_hint,
              b_ok ? "offered" : "refused",
              c_says != NULL ? "it refused with " : "it offered",
              c_says != NULL ? c_says : "");
   }
}

/* 4o4: the entry dialog checks the GRAPH, not only its strength
 * placeholder -- it dry-builds the chain the render would (the enhancer's
 * own builder), so what cannot run cannot be stored and the hint line
 * says why in the render's words. Before, "gegl:saturaton scale=1.3" was
 * accepted and failed on its first toggle with "Enhance failed". */
static void
test_prefs_preset_graph_is_checked(void) {
   Settings             *p_cfg = settings_new();
   GgazeWindow          *p_win = new_window();
   AdwPreferencesDialog *p_dlg = dialog_with_presets(p_cfg, 1, p_win);
   GtkWidget *p_group          = find_group(GTK_WIDGET(p_dlg), "Edit presets");
   g_assert_nonnull(p_group);
   GtkWidget *p_add = find_tip_button(p_group, "Add entry");
   g_assert_nonnull(p_add);
   press_local_key(GTK_WIDGET(p_dlg), GDK_KEY_2, GDK_CONTROL_MASK);
   ggtest_drain_main(200);
   AdwPreferencesPage *p_page = adw_preferences_dialog_get_visible_page(p_dlg);
   press_local_key(GTK_WIDGET(p_page), GDK_KEY_4, GDK_ALT_MASK);
   ggtest_drain_main(200);
   EntryForm t_form;
   entry_form_find(&t_form);
   g_assert_cmpstr(adw_alert_dialog_get_response_label(t_form.p_dlg, "cancel"),
                   ==, "Cancel  (Esc)");
   g_assert_cmpstr(adw_alert_dialog_get_response_label(t_form.p_dlg, "ok"), ==,
                   "Add  (Enter)");
   g_assert_true(gtk_entry_get_activates_default(GTK_ENTRY(t_form.p_name)));
   g_assert_cmpstr(gtk_label_get_text(t_form.p_value_label), ==,
                   "GEGL graph  (Alt+g)");
   gtk_editable_set_text(t_form.p_name, "Mine");
   assert_graph_hint(&t_form, "gegl:saturation scale=1.3", NULL);
   assert_graph_hint(&t_form, "gegl:saturaton scale=1.3",
                     "no GEGL operation 'gegl:saturaton'");
   assert_graph_hint(&t_form, "gegl:exposure exposure=1,5",
                     "bad value '1,5' for property 'exposure'");
   assert_graph_hint(&t_form, "gegl:load path=/tmp/other.png",
                     "'gegl:load' is not a filter");
   assert_graph_hint(&t_form, "gegl:saturation scal=1.3",
                     "unknown or unsupported property 'scal'");
   /* the placeholder check is still the first one, in its own words */
   assert_graph_hint(&t_form, "gegl:saturation scale={s:1.3}",
                     "strength placeholder");
   assert_graph_hint(&t_form,
                     "gegl:saturation scale={s:1.3:0..2:0.1} "
                     "gegl:unsharp-mask std-dev=1.5",
                     NULL);
   gboolean b_finalized = FALSE;
   g_object_weak_ref(G_OBJECT(t_form.p_dlg), note_finalized, &b_finalized);
   adw_dialog_close(ADW_DIALOG(t_form.p_dlg)); /* Cancel: nothing stored */
   g_assert_true(wait_for_finalized(&b_finalized));
   /* Hiding reminders must preserve mnemonic navigation and validation. */
   press_local_key(GTK_WIDGET(p_dlg), GDK_KEY_F3, 0);
   ggtest_drain_main(50);
   press_local_key(GTK_WIDGET(p_page), GDK_KEY_4, GDK_ALT_MASK);
   ggtest_drain_main(200);
   AdwAlertDialog *p_quiet = find_entry_dialog();
   g_assert_nonnull(p_quiet);
   g_assert_cmpstr(adw_alert_dialog_get_response_label(p_quiet, "ok"), ==,
                   "Add");
   GtkWidget *p_name = find_of_type(GTK_WIDGET(p_quiet), GTK_TYPE_ENTRY);
   g_assert_nonnull(p_name);
   GtkLabel *p_label = GTK_LABEL(gtk_widget_get_prev_sibling(p_name));
   g_assert_cmpstr(gtk_label_get_text(p_label), ==, "Name");
   g_assert_cmpuint(gdk_keyval_to_lower(gtk_label_get_mnemonic_keyval(p_label)),
                    ==, GDK_KEY_n);
   g_assert_true(gtk_label_get_mnemonic_widget(p_label) == p_name);
   g_assert_nonnull(
      ggtest_find_label_prefix(GTK_WIDGET(p_quiet), "A name is required."));
   b_finalized = FALSE;
   g_object_weak_ref(G_OBJECT(p_quiet), note_finalized, &b_finalized);
   adw_dialog_close(ADW_DIALOG(p_quiet));
   g_assert_true(wait_for_finalized(&b_finalized));
   g_settings_reset(settings_get_gsettings(p_cfg), "show-hints");
   GPtrArray *p_now = settings_get_enhance_presets(p_cfg);
   g_assert_cmpuint(p_now->len, ==, 1);
   g_ptr_array_unref(p_now);
   close_dialog(p_dlg);
   destroy_window_and_wait(p_win);
   g_settings_reset(settings_get_gsettings(p_cfg), "enhance-presets");
   settings_delete(p_cfg);
}
#endif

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
#if GGAZE_HAVE_GEGL
   /* As app.c at startup: the preset entry's check builds a GEGL chain. */
   gegl_init(&i_argc, &c_argv);
   enhancer_babl_ready();
#endif

   g_test_add_func("/settings/prefs_move_entry", test_prefs_move_entry);
   g_test_add_func("/settings/prefs_keyboard_hints", test_prefs_keyboard_hints);
   g_test_add_func("/settings/window_thumbnail_size",
                   test_window_uses_thumbnail_size);
   g_test_add_func("/settings/preferences_action_present",
                   test_preferences_action_present);
   g_test_add_func("/settings/open_applies_sort",
                   test_open_applies_sort_setting);
   g_test_add_func("/settings/prefs_dialog_constructs",
                   test_prefs_dialog_constructs);
   g_test_add_func("/settings/prefs_sort_time_label",
                   test_prefs_sort_time_label);
   g_test_add_func("/settings/window_size_is_remembered",
                   test_window_size_is_remembered);
   g_test_add_func("/settings/prefs_row_title_is_plain_text",
                   test_prefs_row_title_is_plain_text);
#if GGAZE_HAVE_GEGL
   g_test_add_func("/settings/prefs_preset_cap", test_prefs_preset_cap);
   g_test_add_func("/settings/prefs_preset_graph_is_checked",
                   test_prefs_preset_graph_is_checked);
#endif
   return (g_test_run());
}
