/*:*
 * ggaze — keyboard shortcut integration test
 *
 * Verifies that the GtkShortcutController installed on the window has
 * GLOBAL scope (the fix for the t/Esc not-firing bug) and that the keyboard
 * shortcut path actually routes the `t` and `Escape` keys to the
 * win.toggle-view / win.back actions and switches the large/grid stack.
 *
 * Why not real GdkKeyEvent injection? GTK 4.22.4 (the version this project
 * targets — see meson.build gtk4_dep) provides no public API to synthesize a
 * GdkKeyEvent: GdkEvent is opaque, has no public constructor, and
 * gtk_test_widget_send_key() is not exported by this GTK build (only
 * gtk_test_widget_wait_for_draw is present in gtktestutils.h). So the most
 * faithful alternative is to exercise the shortcut controller's *trigger
 * matching* directly — by reading each GtkShortcut's GtkKeyvalTrigger
 * keyval/modifiers and GtkNamedAction action name and asserting the key→action
 * binding the controller uses — and then dispatch the shortcut's action
 * through gtk_shortcut_action_activate(), which is the exact call the
 * controller makes when a keyval trigger matches a key press. Needs a display
 * (integration suite; xvfb).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "viewer.h"
#include "window.h"
#include "shortcuts.h"
#include "settings.h"
#include "ggaze-config.h"
#include "gtk_helpers.h"
#include "temp_dir.h"

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>

#if GGAZE_HAVE_GEGL
#include <gegl.h>
#include "enhancer-gegl.h"
#endif

/* --- helpers ------------------------------------------------------------ */

/* Windows built here are torn down with gtk_window_destroy(), never a plain
 * g_object_unref(): GTK4 hands the caller's reference to its internal
 * toplevel list and only destroy() takes the entry back out (it drops that
 * reference too, so the window still finalizes). Full rationale in
 * tests/helpers/gtk_helpers.h, "window teardown". */
static GgazeWindow *
new_window(void) {
   return (GGAZE_WINDOW(g_object_new(GGAZE_TYPE_WINDOW, NULL)));
}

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

/* Find the GtkShortcutController attached to p_widget that owns the ggaze
 * keybinding shortcuts (identified by having a "win.toggle-view" shortcut).
 * GtkApplicationWindow may also install its own built-in shortcut controller
 * (for mnemonics, LOCAL scope); we want ours, not that one. Returns a new ref.
 */
static const char *shortcut_action_name(GtkShortcut *p_s);

static GtkShortcutController *
find_shortcut_controller(GtkWidget *p_widget) {
   GListModel            *p_ctrls = gtk_widget_observe_controllers(p_widget);
   guint                  u_n     = g_list_model_get_n_items(p_ctrls);
   GtkShortcutController *p_sc    = NULL;
   for (guint i = 0; i < u_n && p_sc == NULL; i++) {
      GObject *p_obj = g_list_model_get_item(p_ctrls, i);
      if (GTK_IS_SHORTCUT_CONTROLLER(p_obj)) {
         GtkShortcutController *p_cand = (GtkShortcutController *)p_obj;
         guint u_m = g_list_model_get_n_items(G_LIST_MODEL(p_cand));
         for (guint j = 0; j < u_m; j++) {
            GObject    *p_s    = g_list_model_get_item(G_LIST_MODEL(p_cand), j);
            const char *c_name = shortcut_action_name((GtkShortcut *)p_s);
            g_object_unref(p_s);
            if (g_strcmp0(c_name, "win.toggle-view") == 0) {
               p_sc = p_cand; /* steal the ref; stop both loops */
               break;
            }
         }
         if (p_sc == NULL) {
            g_object_unref(p_cand); /* not ours */
         }
      } else {
         g_object_unref(p_obj);
      }
   }
   g_object_unref(p_ctrls);
   return (p_sc);
}

/* Return the action name of p_s if it is a GtkNamedAction, else NULL. */
static const char *
shortcut_action_name(GtkShortcut *p_s) {
   GtkShortcutAction *p_a = gtk_shortcut_get_action(p_s);
   if (p_a == NULL || !G_TYPE_CHECK_INSTANCE_TYPE(p_a, GTK_TYPE_NAMED_ACTION)) {
      return (NULL);
   }
   return (gtk_named_action_get_action_name(
      G_TYPE_CHECK_INSTANCE_CAST(p_a, GTK_TYPE_NAMED_ACTION, GtkNamedAction)));
}

/* Return TRUE if p_s's trigger is a GtkKeyvalTrigger matching u_keyval+e_mods.
 */
static gboolean
shortcut_trigger_matches(GtkShortcut *p_s, guint u_keyval,
                         GdkModifierType e_mods) {
   GtkShortcutTrigger *p_t = gtk_shortcut_get_trigger(p_s);
   if (p_t == NULL ||
       !G_TYPE_CHECK_INSTANCE_TYPE(p_t, GTK_TYPE_KEYVAL_TRIGGER)) {
      return (FALSE);
   }
   GtkKeyvalTrigger *p_kt = G_TYPE_CHECK_INSTANCE_CAST(
      p_t, GTK_TYPE_KEYVAL_TRIGGER, GtkKeyvalTrigger);
   return (gtk_keyval_trigger_get_keyval(p_kt) == u_keyval &&
           gtk_keyval_trigger_get_modifiers(p_kt) == e_mods);
}

/* Find the shortcut on p_sc whose action name equals c_action. New ref. */
static GtkShortcut *
find_shortcut_by_action(GtkShortcutController *p_sc, const char *c_action) {
   guint u_n = g_list_model_get_n_items(G_LIST_MODEL(p_sc));
   for (guint i = 0; i < u_n; i++) {
      GObject    *p_s    = g_list_model_get_item(G_LIST_MODEL(p_sc), i);
      const char *c_name = shortcut_action_name((GtkShortcut *)p_s);
      if (g_strcmp0(c_name, c_action) == 0) {
         return ((GtkShortcut *)p_s);
      }
      g_object_unref(p_s);
   }
   return (NULL);
}

/* Find the shortcut on p_sc whose keyval trigger is u_keyval+e_mods. New ref.
 */
static GtkShortcut *
find_shortcut_by_key(GtkShortcutController *p_sc, guint u_keyval,
                     GdkModifierType e_mods) {
   guint u_n = g_list_model_get_n_items(G_LIST_MODEL(p_sc));
   for (guint i = 0; i < u_n; i++) {
      GObject *p_s = g_list_model_get_item(G_LIST_MODEL(p_sc), i);
      if (shortcut_trigger_matches((GtkShortcut *)p_s, u_keyval, e_mods)) {
         return ((GtkShortcut *)p_s);
      }
      g_object_unref(p_s);
   }
   return (NULL);
}

/* Dispatch p_s's action through the GtkShortcutAction path — the same
 * gtk_shortcut_action_activate() the controller calls when a keyval trigger
 * matches a real key press. */
static void
fire_shortcut(GtkWidget *p_widget, GtkShortcut *p_s) {
   GtkShortcutAction *p_a = gtk_shortcut_get_action(p_s);
   g_assert_nonnull(p_a);
   g_assert_true(gtk_shortcut_action_activate(p_a, 0, p_widget, NULL));
}

/* --- subtests ----------------------------------------------------------- */

/* The fix: the window's shortcut controller must be GLOBAL scope so its
 * triggers are consulted for every key event at the toplevel, before child
 * key controllers (the viewer has its own) consume them. */
static void
test_shortcut_controller_scope(void) {
   GgazeWindow *p_win = new_window();

   GtkShortcutController *p_sc = find_shortcut_controller(GTK_WIDGET(p_win));
   g_assert_nonnull(p_sc);
   g_assert_cmpint(gtk_shortcut_controller_get_scope(p_sc), ==,
                   GTK_SHORTCUT_SCOPE_GLOBAL);
   g_object_unref(p_sc);

   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
}

/* The keyboard shortcut path: the `t` key must be bound to win.toggle-view
 * and `Escape` to win.back, and dispatching those shortcuts must switch the
 * stack between "large" and "grid". Exercises the controller's trigger
 * matching (keyval→action binding) plus the GtkShortcutAction dispatch. */
static void
test_shortcut_keypath_toggle_and_back(void) {
   GError *p_err = NULL;
   char   *c_dir = g_dir_make_tmp("ggaze-sc-XXXXXX", &p_err);
   g_assert_no_error(p_err);
   copy_fixture(c_dir, "plain.jpg");
   copy_fixture(c_dir, "rot6.jpg");
   copy_fixture(c_dir, "small.png");

   char  *c_plain_path = g_build_filename(c_dir, "plain.jpg", NULL);
   GFile *p_plain      = g_file_new_for_path(c_plain_path);
   g_free(c_plain_path);

   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_plain);

   /* Wait for the FULL image to load. plain.jpg decodes to 6x3 once the
    * JPEG backend's full-decode phase completes; the low-res 1/8 preview
    * (1x1) arrives earlier via the progress callback and only sets the
    * viewer texture, not the stack. Waiting for 6x3 guarantees the
    * load-completion callback (_show_texture) has run and re-asserted the
    * "large" stack, so no later callback will yank the stack back to
    * "large" after we toggle. (See window.c _load_finish_cb/_show_texture;
    * that stack-reset-on-late-load is tracked as a separate window.c
    * concern, out of scope for the shortcut fix.) */
   for (guint u = 0; u < 3000; u++) {
      GdkTexture *p_t = ggtest_viewer_texture(p_win);
      if (p_t != NULL && gdk_texture_get_width(p_t) == 6 &&
          gdk_texture_get_height(p_t) == 3) {
         break;
      }
      g_main_context_iteration(g_main_context_default(), FALSE);
      g_usleep(1000);
   }
   g_assert_cmpint(gdk_texture_get_width(ggtest_viewer_texture(p_win)), ==, 6);
   g_assert_cmpint(gdk_texture_get_height(ggtest_viewer_texture(p_win)), ==, 3);

   GtkStack *p_stack = ggaze_window_get_stack(p_win);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "large");

   GtkShortcutController *p_sc = find_shortcut_controller(GTK_WIDGET(p_win));
   g_assert_nonnull(p_sc);
   g_assert_cmpint(gtk_shortcut_controller_get_scope(p_sc), ==,
                   GTK_SHORTCUT_SCOPE_GLOBAL);

   /* `t` → win.toggle-view: verify the key→action binding both ways, then
    * dispatch the shortcut and assert the stack flips to "grid". */
   {
      GtkShortcut *p_by_key = find_shortcut_by_key(p_sc, GDK_KEY_t, 0);
      g_assert_nonnull(p_by_key);
      g_assert_cmpstr(shortcut_action_name(p_by_key), ==, "win.toggle-view");
      g_object_unref(p_by_key);

      GtkShortcut *p_by_act = find_shortcut_by_action(p_sc, "win.toggle-view");
      g_assert_nonnull(p_by_act);
      g_assert_true(shortcut_trigger_matches(p_by_act, GDK_KEY_t, 0));
      fire_shortcut(GTK_WIDGET(p_win), p_by_act);
      g_object_unref(p_by_act);
   }
   ggtest_drain_main(200);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "grid");

   /* `t` again → back to "large". */
   {
      GtkShortcut *p_s = find_shortcut_by_action(p_sc, "win.toggle-view");
      g_assert_nonnull(p_s);
      g_assert_true(shortcut_trigger_matches(p_s, GDK_KEY_t, 0));
      fire_shortcut(GTK_WIDGET(p_win), p_s);
      g_object_unref(p_s);
   }
   ggtest_drain_main(200);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "large");

   /* `Escape` → win.back: large → grid. Verify binding both ways, dispatch. */
   {
      GtkShortcut *p_by_key = find_shortcut_by_key(p_sc, GDK_KEY_Escape, 0);
      g_assert_nonnull(p_by_key);
      g_assert_cmpstr(shortcut_action_name(p_by_key), ==, "win.back");
      g_object_unref(p_by_key);

      GtkShortcut *p_by_act = find_shortcut_by_action(p_sc, "win.back");
      g_assert_nonnull(p_by_act);
      g_assert_true(shortcut_trigger_matches(p_by_act, GDK_KEY_Escape, 0));
      fire_shortcut(GTK_WIDGET(p_win), p_by_act);
      g_object_unref(p_by_act);
   }
   ggtest_drain_main(200);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_stack), ==, "grid");

   g_object_unref(p_sc);
   g_object_unref(p_plain);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(500);
   ggtest_cleanup_temp_dir(c_dir);
}

/* 6i2: the preset digits are the open edit panel's keys -- rows scoped to
 * GGAZE_KEY_MODE_PANEL, answered by the edit-key router, never bound on
 * this controller -- so a digit with the panel closed does nothing; `r`
 * is straighten now and `R` is free. */
static void
assert_edit_keys_rebound(GtkShortcutController *p_sc) {
   static const char *PANEL_ONLY[] = {
      "win.enhance-1", "win.enhance-2", "win.enhance-3", "win.enhance-4",
      "win.enhance-5", "win.enhance-6", "win.enhance-7", "win.enhance-8",
   };
   for (gsize i = 0; i < G_N_ELEMENTS(PANEL_ONLY); i++) {
      g_assert_null(find_shortcut_by_action(p_sc, PANEL_ONLY[i]));
   }
   GtkShortcut *p_r = find_shortcut_by_key(p_sc, GDK_KEY_r, 0);
   g_assert_nonnull(p_r);
   g_assert_cmpstr(shortcut_action_name(p_r), ==, "win.straighten");
   g_object_unref(p_r);
   g_assert_null(find_shortcut_by_key(p_sc, GDK_KEY_R, GDK_SHIFT_MASK));
   g_assert_null(find_shortcut_by_key(p_sc, GDK_KEY_1, 0));
}

/* Every global binding of the key table (shortcuts_foreach_global: the
 * rows shortcuts_install binds) names an action the window HAS, and is
 * registered on the controller. A key bound to an action nobody registered
 * is a dead key with no error anywhere. This used to be a hand-copied
 * list of 33 action names -- it had not grown with the table, so a new
 * row's action was never looked up -- plus a literal row count to edit
 * with every new key (2p4). Asserted by action name, not by keyval: GTK4
 * normalizes an uppercase keyval in a GtkKeyvalTrigger. */
typedef struct {
   GgazeWindow           *p_win;
   GtkShortcutController *p_sc;
   guint                  u_rows;
} TableCheck;

static void
check_binding_cb(const char *c_action, guint u_keyval, GdkModifierType e_mods,
                 gpointer p_data) {
   (void)u_keyval;
   (void)e_mods;
   TableCheck *p_t = (TableCheck *)p_data;
   if (!g_str_has_prefix(c_action, "win.") ||
       !g_action_group_has_action(G_ACTION_GROUP(p_t->p_win),
                                  c_action + strlen("win."))) {
      g_error("the key table binds '%s', which the window has no action for",
              c_action);
   }
   GtkShortcut *p_s = find_shortcut_by_action(p_t->p_sc, c_action);
   g_assert_nonnull(p_s);
   g_object_unref(p_s);
   p_t->u_rows++;
}

static void
test_shortcut_full_table_registered(void) {
   GgazeWindow           *p_win = new_window();
   GtkShortcutController *p_sc  = find_shortcut_controller(GTK_WIDGET(p_win));
   g_assert_nonnull(p_sc);
   TableCheck t_check = {p_win, p_sc, 0};
   shortcuts_foreach_global(check_binding_cb, &t_check);
   g_assert_cmpuint(t_check.u_rows, >, 60); /* the walk is not empty */
   assert_edit_keys_rebound(p_sc);
   static const struct {
      guint       u_keyval;
      const char *c_action;
   } CURSOR_KEYS[] = {
      {GDK_KEY_Left, "win.prev"},
      {GDK_KEY_Right, "win.next"},
      {GDK_KEY_Down, "win.cursor-down"},
      {GDK_KEY_Up, "win.cursor-up"},
   };
   for (gsize i = 0; i < G_N_ELEMENTS(CURSOR_KEYS); i++) {
      GtkShortcut *p_s = find_shortcut_by_key(p_sc, CURSOR_KEYS[i].u_keyval, 0);
      g_assert_nonnull(p_s);
      g_assert_cmpstr(shortcut_action_name(p_s), ==, CURSOR_KEYS[i].c_action);
      g_object_unref(p_s);
   }
   /* One shortcut per global row, no more and no fewer: nothing is
    * bound that the table does not hold (the help-only rows and the
    * mode-scoped ones -- the panel's digits, the tool keys -- are not). */
   g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(p_sc)), ==,
                    t_check.u_rows);
   g_object_unref(p_sc);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
}

/* Inspect only visible content, including the state after filtering. */
static GtkWidget *
find_visible(GtkWidget *p_root, GType e_type, const char *c_text) {
   if (!gtk_widget_get_visible(p_root)) {
      return (NULL);
   }
   if (G_TYPE_CHECK_INSTANCE_TYPE(p_root, e_type) &&
       (c_text == NULL ||
        g_str_equal(gtk_label_get_text(GTK_LABEL(p_root)), c_text))) {
      return (p_root);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      GtkWidget *p_hit = find_visible(p_c, e_type, c_text);
      if (p_hit != NULL) {
         return (p_hit);
      }
   }
   return (NULL);
}

static void
test_photo_help(void) {
   GtkWindow   *p_help = shortcuts_build_help(NULL);
   GtkWidget   *p_root = gtk_window_get_child(p_help);
   GtkEditable *p_query =
      GTK_EDITABLE(find_visible(p_root, GTK_TYPE_SEARCH_ENTRY, NULL));
   gtk_editable_set_text(p_query, "edge-to-edge uncropped");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Shift+t"));
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_T, GDK_SHIFT_MASK), ==,
                   "win.compact-grid");
   gtk_editable_set_text(p_query, "text size");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl++"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+-"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+0"));
   gtk_editable_set_text(p_query, "loupe size");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+["));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+]"));
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_bracketleft, GDK_ALT_MASK),
                   ==, "win.loupe-smaller");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_bracketright, GDK_ALT_MASK),
                   ==, "win.loupe-larger");
   gtk_editable_set_text(p_query, "mouse");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "F10"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "v"));
   gtk_editable_set_text(p_query, "chooser");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Enter / Space"));
   gtk_editable_set_text(p_query, "marked only");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+m"));
   gtk_editable_set_text(p_query, "relative ./Keep");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+1"));
   gtk_editable_set_text(p_query, "direct destination");
   for (guint u = 1; u <= 9; u++) {
      char *c_key = g_strdup_printf("Alt+%u", u);
      g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, c_key));
      g_free(c_key);
   }
   gtk_editable_set_text(p_query, "batch enhance jpeg");
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL,
                              "Batch RAW export to JPEG (DNG / RAF)"));
#if GGAZE_HAVE_GEGL
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+Shift+s"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Enter"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Esc"));
   gtk_editable_set_text(p_query, "repeat enhancement");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Shift+a"));
   gtk_editable_set_text(p_query, "save as copy");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+Alt+s"));
   gtk_editable_set_text(p_query, "original unsaved closed");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "x"));
   gtk_editable_set_text(p_query, "revert restore");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "x"));
   gtk_editable_set_text(p_query, "pointer original left current right");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Space"));
#else
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "No matches"));
#endif
   gtk_window_destroy(p_help);
}

static void
test_photo_menu(void) {
   GgazeWindow *p_win  = new_window();
   GtkWidget   *p_bar  = gtk_window_get_titlebar(GTK_WINDOW(p_win));
   GtkWidget   *p_btn  = find_visible(p_bar, GTK_TYPE_MENU_BUTTON, NULL);
   GtkPopover  *p_pop  = gtk_menu_button_get_popover(GTK_MENU_BUTTON(p_btn));
   GtkWidget   *p_root = gtk_popover_get_child(p_pop);
   GtkEditable *p_query =
      GTK_EDITABLE(find_visible(p_root, GTK_TYPE_SEARCH_ENTRY, NULL));
   gtk_editable_set_text(p_query, "help");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL,
                                 "Help · Keyboard shortcuts and mouse"));
   gtk_editable_set_text(p_query, "relative destination");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Preferences"));
   gtk_editable_set_text(p_query, "marked only");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+m"));
#if GGAZE_HAVE_GEGL
   gtk_editable_set_text(p_query, "repeat");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Shift+a"));
#endif
   Settings  *p_settings = settings_new();
   GPtrArray *p_pairs    = settings_pair_array_new();
   g_ptr_array_add(p_pairs, settings_pair_new("Picks", "./Keep"));
   g_assert_cmpint(settings_set_destinations(p_settings, p_pairs), ==, 1);
   gtk_editable_set_text(p_query, "alt+1");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Move to Picks"));
   gtk_editable_set_text(p_query, "./Keep");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+1"));
   g_settings_reset(settings_get_gsettings(p_settings), "destinations");
   gtk_editable_set_text(p_query, "alt+1");
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Move to Picks"));
   g_ptr_array_unref(p_pairs);
   settings_delete(p_settings);
   gtk_window_destroy(GTK_WINDOW(p_win));
}

static void
test_fuzzy_search(void) {
   GtkWindow *p_help  = GTK_WINDOW(shortcuts_build_help(NULL));
   GtkWidget *p_root  = gtk_window_get_child(p_help);
   GtkWidget *p_entry = find_visible(p_root, GTK_TYPE_SEARCH_ENTRY, NULL);
   g_assert_nonnull(p_entry);
   GtkEditable *p_query = GTK_EDITABLE(p_entry);
   gtk_editable_set_text(p_query, "PRVIMG");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Previous image"));
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Next image"));
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "General"));
   gtk_editable_set_text(p_query, "ctrl+r");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Files"));
   gtk_editable_set_text(p_query, "magnify");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "z"));
   gtk_editable_set_text(p_query, "menu next");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+n / Down"));
   gtk_editable_set_text(p_query, "preferences move down");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+j"));
   gtk_editable_set_text(p_query, "raw sidecar");
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Shift+a"));
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Batch enhance JPEGs"));
#if GGAZE_HAVE_RAW
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, ","));
#else
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "No matches"));
#endif
   gtk_editable_set_text(p_query, "batch raw");
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Batch enhance JPEGs"));
#if GGAZE_HAVE_RAW && GGAZE_HAVE_GEGL
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+e"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+a"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+p"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Enter"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Esc"));
   gtk_editable_set_text(p_query, "raf prst alt+p");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+p"));
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+e"));
   g_assert_null(shortcuts_global_action(GDK_KEY_p, GDK_ALT_MASK));
#else
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "No matches"));
#endif
#if GGAZE_HAVE_GEGL
   gtk_editable_set_text(p_query, "zoom original");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Space"));
   gtk_editable_set_text(p_query, "unsaved discard");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Alt+d"));
   gtk_editable_set_text(p_query, "crp mv rect");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Move the rectangle"));
#endif
   gtk_editable_set_text(p_query, "zzzzzz");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "No matches"));
   gtk_editable_set_text(p_query, "");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Next image"));
   gtk_window_destroy(p_help);

   GgazeWindow *p_win = new_window();
   GtkWidget   *p_bar = gtk_window_get_titlebar(GTK_WINDOW(p_win));
   GtkWidget   *p_btn = find_visible(p_bar, GTK_TYPE_MENU_BUTTON, NULL);
   g_assert_nonnull(p_btn);
   GtkPopover *p_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(p_btn));
   p_root            = gtk_popover_get_child(p_pop);
   p_entry           = find_visible(p_root, GTK_TYPE_SEARCH_ENTRY, NULL);
   g_assert_nonnull(p_entry);
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "magnify");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Square loupe"));
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "batch dng jpg");
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Batch enhance JPEGs…"));
#if GGAZE_HAVE_RAW && GGAZE_HAVE_GEGL
   g_assert_nonnull(
      find_visible(p_root, GTK_TYPE_LABEL, "Export RAW to JPEG…"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+e"));
#else
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "No matches"));
#endif
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "batch jpeg");
#if GGAZE_HAVE_GEGL
   g_assert_nonnull(
      find_visible(p_root, GTK_TYPE_LABEL, "Batch enhance JPEGs…"));
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "Ctrl+Shift+s"));
#else
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "No matches"));
#endif
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "kyb shrt");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL,
                                 "Help · Keyboard shortcuts and mouse"));
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Quit"));
   gtk_window_destroy(GTK_WINDOW(p_win));
}

static guint
count_help_rows(GtkWidget *p_root) {
   guint u_n = gtk_widget_has_css_class(p_root, "ggaze-shortcut");
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      u_n += count_help_rows(p_c);
   }
   return (u_n);
}

/* TRUE iff the help under p_root has a group titled c_title. */
static gboolean
help_has_group(GtkWidget *p_root, const char *c_title) {
   return (find_visible(gtk_window_get_child(GTK_WINDOW(p_root)),
                        GTK_TYPE_LABEL, c_title) != NULL);
}

static void
test_help_window_from_table(void) {
   GtkWindow *p_w = GTK_WINDOW(shortcuts_build_help(NULL));
   g_assert_true(gtk_window_get_modal(p_w));
   /* Base actions (58), search (6), confirmations and About (6),
    * Preferences (19), plus the optional groups below. */
   guint u_rows = 58 + 6 + 6 + 19 + 3; /* move setup */
   u_rows += 1 + 10 + 6; /* clear marks, mouse and touch, choosers */
   u_rows += 1 + 2 + 3;  /* compact grid, square loupe and help text size */
#if GGAZE_HAVE_RAW
   u_rows += 2; /* open and reveal pairs */
#if GGAZE_HAVE_GEGL
   u_rows += 7; /* single save and six batch keys */
#endif
#endif
#if GGAZE_HAVE_GEGL
   u_rows += 32 + 4 + 2 + 5; /* edits, save prompt, settings, JPEG batch */
   u_rows += 3;              /* compare and tool gestures */
#endif
#if GGAZE_HAVE_VIDEO
   u_rows += 16; /* transport, file navigation and preferences */
   g_assert_true(help_has_group(GTK_WIDGET(p_w), "Video"));
#else
   g_assert_false(help_has_group(GTK_WIDGET(p_w), "Video"));
#endif
   g_assert_cmpuint(count_help_rows(GTK_WIDGET(p_w)), ==, u_rows);
   g_assert_true(help_has_group(GTK_WIDGET(p_w), "Navigation"));
   g_assert_true(help_has_group(GTK_WIDGET(p_w), "General"));
#if GGAZE_HAVE_GEGL
   g_assert_true(help_has_group(GTK_WIDGET(p_w), "Edit panel"));
#else
   g_assert_false(help_has_group(GTK_WIDGET(p_w), "Edit panel"));
   g_assert_false(help_has_group(GTK_WIDGET(p_w), "Crop tool (c)"));
#endif
   gtk_window_destroy(GTK_WINDOW(p_w));
   ggtest_drain_main(200);
}

/* Route through the edit capture path first, then the installed global
 * shortcut. This preserves the same tool/panel priority as a key press. */
static void
press_key(GgazeWindow *p_win, guint u_key, GdkModifierType e_mods) {
   if (ggaze_window_edit_key(p_win, u_key, e_mods)) {
      return;
   }
   GtkShortcutController *p_sc = find_shortcut_controller(GTK_WIDGET(p_win));
   GtkShortcut           *p_s =
      find_shortcut_by_key(p_sc, gdk_keyval_to_lower(u_key), e_mods);
   g_assert_nonnull(p_s);
   fire_shortcut(GTK_WIDGET(p_win), p_s);
   g_object_unref(p_s);
   g_object_unref(p_sc);
   ggtest_drain_main(50);
}

static GgazeGrid *
window_grid(GgazeWindow *p_win) {
   return (GGAZE_GRID(
      gtk_stack_get_child_by_name(ggaze_window_get_stack(p_win), "grid")));
}

static guint
marked_cells(GtkWidget *p_root) {
   guint u_n = gtk_widget_has_css_class(p_root, "ggaze-marked") ? 1 : 0;
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      u_n += marked_cells(p_c);
   }
   return (u_n);
}

static GgazeWindow *
open_shortcut_folder(char **pc_dir) {
   *pc_dir = g_dir_make_tmp("ggaze-shortcut-XXXXXX", NULL);
   g_assert_nonnull(*pc_dir);
   copy_fixture(*pc_dir, "plain.jpg");
   GFile *p_dir = g_file_new_for_path(*pc_dir);
   GFile *p_src = g_file_get_child(p_dir, "plain.jpg");
   for (guint u = 0; u < 16; u++) {
      char  *c_name = g_strdup_printf("image-%02u.jpg", u);
      GFile *p_dst  = g_file_get_child(p_dir, c_name);
      g_assert_true(
         g_file_copy(p_src, p_dst, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL));
      g_object_unref(p_dst);
      g_free(c_name);
   }
   GgazeWindow *p_win = new_window();
   ggaze_window_open(p_win, p_dir);
   gtk_window_set_default_size(GTK_WINDOW(p_win), 600, 500);
   gtk_window_present(GTK_WINDOW(p_win));
   GGTEST_WAIT_FOR_TEXTURE(p_win, 6, 3);
   ggtest_drain_main(200);
   g_object_unref(p_src);
   g_object_unref(p_dir);
   return (p_win);
}

static void
test_keep_shift_range(void) {
   char        *c_dir  = NULL;
   GgazeWindow *p_win  = open_shortcut_folder(&c_dir);
   GtkWidget   *p_grid = GTK_WIDGET(window_grid(p_win));
   press_key(p_win, GDK_KEY_Right, GDK_SHIFT_MASK);
   press_key(p_win, GDK_KEY_Right, GDK_SHIFT_MASK);
   g_assert_cmpuint(marked_cells(p_grid), ==, 3);
   press_key(p_win, GDK_KEY_v, 0);
   press_key(p_win, GDK_KEY_Right, 0);
   g_assert_cmpuint(marked_cells(p_grid), ==, 3);
   press_key(p_win, GDK_KEY_v, 0);
   press_key(p_win, GDK_KEY_Right, 0);
   g_assert_cmpuint(marked_cells(p_grid), ==, 4);
   press_key(p_win, GDK_KEY_L, GDK_SHIFT_MASK);
   press_key(p_win, GDK_KEY_v, 0);
   press_key(p_win, GDK_KEY_Right, 0);
   g_assert_cmpuint(marked_cells(p_grid), ==, 6);
   press_key(p_win, GDK_KEY_Escape, 0);
   g_assert_cmpuint(marked_cells(p_grid), ==, 0);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* J/K use the same row selection as Shift+arrows, including shrinking a
 * range and refusing to cross the first row. Backspace preserves both a
 * range and the highlighted file, including repeated presses at the root. */
static void
test_shift_jk_and_backspace_marks(void) {
   char        *c_dir   = NULL;
   GgazeWindow *p_win   = open_shortcut_folder(&c_dir);
   GgazeGrid   *p_grid  = window_grid(p_win);
   GFile       *p_first = g_object_ref(ggaze_grid_get_selected_file(p_grid));
   press_key(p_win, GDK_KEY_J, GDK_SHIFT_MASK);
   GFile *p_down  = g_object_ref(ggaze_grid_get_selected_file(p_grid));
   guint  u_marks = marked_cells(GTK_WIDGET(p_grid));
   g_assert_false(g_file_equal(p_first, p_down));
   g_assert_cmpuint(u_marks, >, 1);
   press_key(p_win, GDK_KEY_K, GDK_SHIFT_MASK);
   g_assert_true(g_file_equal(p_first, ggaze_grid_get_selected_file(p_grid)));
   g_assert_cmpuint(marked_cells(GTK_WIDGET(p_grid)), ==, 1);
   press_key(p_win, GDK_KEY_K, GDK_SHIFT_MASK); /* first-row boundary */
   g_assert_true(g_file_equal(p_first, ggaze_grid_get_selected_file(p_grid)));
   press_key(p_win, GDK_KEY_Down, GDK_SHIFT_MASK);
   g_assert_true(g_file_equal(p_down, ggaze_grid_get_selected_file(p_grid)));
   g_assert_cmpuint(marked_cells(GTK_WIDGET(p_grid)), ==, u_marks);
   press_key(p_win, GDK_KEY_Return, 0);
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "grid");
   for (guint u = 0; u < 3; u++) {
      press_key(p_win, GDK_KEY_BackSpace, 0);
      g_assert_true(g_file_equal(p_down, ggaze_grid_get_selected_file(p_grid)));
      g_assert_cmpuint(marked_cells(GTK_WIDGET(p_grid)), ==, u_marks);
      g_assert_true(gtk_widget_get_visible(GTK_WIDGET(p_win)));
   }
   /* Escape still clears marks as its own first grid step. */
   press_key(p_win, GDK_KEY_Escape, 0);
   g_assert_cmpuint(marked_cells(GTK_WIDGET(p_grid)), ==, 0);
   g_object_unref(p_down);
   g_object_unref(p_first);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

static void
test_shift_jk_pan_and_slideshow(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_shortcut_folder(&c_dir);
   press_key(p_win, GDK_KEY_Return, 0);
   GgazeViewer *p_viewer = GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   /* A large canvas makes a real pan observable even at the small test
    * window's fit scale; decoding is already verified by the load wait. */
   GBytes *p_bytes =
      g_bytes_new_take(g_malloc0(2000 * 2000 * 4), 2000 * 2000 * 4);
   GdkTexture *p_tex = gdk_memory_texture_new(2000, 2000, GDK_MEMORY_R8G8B8A8,
                                              p_bytes, 2000 * 4);
   ggaze_viewer_set_texture(p_viewer, p_tex);
   ggaze_viewer_toggle_fit_100(p_viewer);
   gdouble d_start, d_down, d_end;
   ggaze_viewer_get_pan(p_viewer, NULL, &d_start);
   press_key(p_win, GDK_KEY_J, GDK_SHIFT_MASK);
   ggaze_viewer_get_pan(p_viewer, NULL, &d_down);
   g_assert_cmpfloat(d_down, !=, d_start);
   press_key(p_win, GDK_KEY_K, GDK_SHIFT_MASK);
   ggaze_viewer_get_pan(p_viewer, NULL, &d_end);
   g_assert_cmpfloat(d_end, ==, d_start);
   g_assert_cmpuint(marked_cells(GTK_WIDGET(window_grid(p_win))), ==, 0);
   press_key(p_win, GDK_KEY_S, GDK_SHIFT_MASK);
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpstr(
      gtk_label_get_text(GTK_LABEL(ggaze_window_get_info_label(p_win))), ==,
      "Slideshow stopped");
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "large");
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "grid");
   g_object_unref(p_tex);
   g_bytes_unref(p_bytes);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Fullscreen is acknowledged asynchronously by the window manager. Bare
 * Xvfb has none; run this subtest under a WM to cover the real transition. */
static void
test_backspace_fullscreen(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_shortcut_folder(&c_dir);
   press_key(p_win, GDK_KEY_Return, 0);
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   press_key(p_win, GDK_KEY_f, 0);
   for (guint u = 0; u < 2000 && !gtk_window_is_fullscreen(GTK_WINDOW(p_win));
        u++) {
      ggtest_drain_main(1);
   }
   if (!gtk_window_is_fullscreen(GTK_WINDOW(p_win))) {
      g_test_skip("Window manager did not acknowledge fullscreen");
   } else {
      press_key(p_win, GDK_KEY_F10, 0);
      ggtest_drain_main(200);
      GtkWidget *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
      GtkWidget *p_menu  = gtk_widget_get_ancestor(p_focus, GTK_TYPE_POPOVER);
      g_assert_nonnull(p_menu);
      g_assert_true(gtk_widget_get_mapped(p_menu));
      gtk_popover_popdown(GTK_POPOVER(p_menu));
      ggtest_drain_main(200);
      press_key(p_win, GDK_KEY_slash, 0);
      ggtest_drain_main(100);
      p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
      GtkWidget *p_search =
         gtk_widget_get_ancestor(p_focus, GTK_TYPE_SEARCH_ENTRY);
      g_assert_nonnull(p_search);
      g_assert_true(gtk_widget_get_mapped(p_search));
      g_signal_emit_by_name(p_search, "stop-search");
      const guint a_keys[] = {GDK_KEY_BackSpace, GDK_KEY_Escape, GDK_KEY_Up};
      for (guint i = 0; i < G_N_ELEMENTS(a_keys); i++) {
         press_key(p_win, a_keys[i], i == 2 ? GDK_ALT_MASK : 0);
         ggtest_drain_main(200);
         g_assert_true(gtk_window_is_fullscreen(GTK_WINDOW(p_win)));
         g_assert_cmpstr(
            gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
            "grid");
         press_key(p_win, GDK_KEY_Return, 0);
      }
      press_key(p_win, GDK_KEY_F11, 0);
      for (guint u = 0; u < 2000 && gtk_window_is_fullscreen(GTK_WINDOW(p_win));
           u++) {
         ggtest_drain_main(1);
      }
      g_assert_false(gtk_window_is_fullscreen(GTK_WINDOW(p_win)));
   }
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Offer the key to the key controllers of p_widget that work in e_phase;
 * TRUE iff one of them took it. */
static gboolean
offer_key(GtkWidget *p_widget, GtkPropagationPhase e_phase, guint u_key,
          GdkModifierType e_mods) {
   GListModel *p_ctrls   = gtk_widget_observe_controllers(p_widget);
   gboolean    b_handled = FALSE;
   for (guint u = 0; u < g_list_model_get_n_items(p_ctrls) && !b_handled; u++) {
      GtkEventController *p_c = g_list_model_get_item(p_ctrls, u);
      if (GTK_IS_EVENT_CONTROLLER_KEY(p_c) &&
          gtk_event_controller_get_propagation_phase(p_c) == e_phase) {
         g_signal_emit_by_name(p_c, "key-pressed", u_key, 0, e_mods,
                               &b_handled);
      }
      g_object_unref(p_c);
   }
   g_object_unref(p_ctrls);
   return (b_handled);
}

static void
help_closed(GSimpleAction *p_action, GVariant *p_param, gpointer p_data) {
   (void)p_action;
   (void)p_param;
   guint *p_calls = p_data;
   (*p_calls)++;
}

static int
font_size(GtkWidget *p_label) {
   PangoContext *p_context = gtk_widget_get_pango_context(p_label);
   return (pango_font_description_get_size(
      pango_context_get_font_description(p_context)));
}

static void
click_label(GtkWidget *p_root, const char *c_label) {
   GtkWidget *p_label = find_visible(p_root, GTK_TYPE_LABEL, c_label);
   g_assert_nonnull(p_label);
   g_signal_emit_by_name(gtk_widget_get_ancestor(p_label, GTK_TYPE_BUTTON),
                         "clicked");
}

static void
check_help_zoom(GtkWidget *p_root) {
   GtkWidget *p_label = find_visible(p_root, GTK_TYPE_LABEL, "Next image");
   g_assert_nonnull(p_label);
   int i_normal = font_size(p_label);
   g_assert_false(shortcuts_text_zoom_key(p_root, GDK_KEY_plus, 0));
   g_assert_false(shortcuts_text_zoom_key(p_root, GDK_KEY_z, GDK_CONTROL_MASK));
   g_assert_true(offer_key(p_root, GTK_PHASE_CAPTURE, GDK_KEY_plus,
                           GDK_CONTROL_MASK | GDK_SHIFT_MASK));
   ggtest_drain_main(100);
   g_assert_cmpint(font_size(p_label), >, i_normal);
   g_assert_true(
      offer_key(p_root, GTK_PHASE_CAPTURE, GDK_KEY_0, GDK_CONTROL_MASK));
   ggtest_drain_main(100);
   g_assert_cmpint(font_size(p_label), ==, i_normal);
   g_assert_true(
      offer_key(p_root, GTK_PHASE_CAPTURE, GDK_KEY_minus, GDK_CONTROL_MASK));
   ggtest_drain_main(100);
   g_assert_cmpint(font_size(p_label), <, i_normal);
   click_label(p_root, "Reset");
   ggtest_drain_main(100);
   g_assert_cmpint(font_size(p_label), ==, i_normal);
}

static void
test_help_overlay(void) {
   GtkWindow          *p_win     = GTK_WINDOW(gtk_window_new());
   GtkWidget          *p_root    = shortcuts_build_help_overlay();
   guint               u_calls   = 0;
   GSimpleActionGroup *p_actions = g_simple_action_group_new();
   GSimpleAction      *p_action  = g_simple_action_new("shortcuts", NULL);
   g_signal_connect(p_action, "activate", G_CALLBACK(help_closed), &u_calls);
   g_action_map_add_action(G_ACTION_MAP(p_actions), G_ACTION(p_action));
   gtk_widget_insert_action_group(GTK_WIDGET(p_win), "win",
                                  G_ACTION_GROUP(p_actions));
   g_object_unref(p_action);
   g_object_unref(p_actions);
   g_assert_null(gtk_widget_get_parent(p_root));
   gtk_window_set_child(p_win, p_root);
   gtk_window_set_default_size(p_win, 980, 780);
   gtk_window_present(p_win);
   ggtest_drain_main(150);
   GtkWidget *p_query = find_visible(p_root, GTK_TYPE_SEARCH_ENTRY, NULL);
   g_assert_nonnull(p_query);
   g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(p_win), p_query));
   for (int i = 0; i < 10; i++) {
      g_assert_true(offer_key(p_root, GTK_PHASE_CAPTURE, GDK_KEY_Tab, 0));
      g_assert_true(
         gtk_widget_is_ancestor(gtk_window_get_focus(p_win), p_root));
   }
   g_assert_true(offer_key(p_root, GTK_PHASE_CAPTURE, GDK_KEY_ISO_Left_Tab,
                           GDK_SHIFT_MASK));
   g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(p_win), p_root));
   GtkWidget *p_card = gtk_widget_get_last_child(p_root);
   g_assert_cmpint(gtk_widget_get_width(p_card), >, 400);
   g_assert_cmpint(gtk_widget_get_width(p_card), <,
                   gtk_widget_get_width(p_root));
   g_assert_cmpint(gtk_widget_get_height(p_card), <,
                   gtk_widget_get_height(p_root));
   check_help_zoom(p_root);
   GtkWidget *p_scroll = find_visible(p_root, GTK_TYPE_SCROLLED_WINDOW, NULL);
   GtkAdjustment *p_adj =
      gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p_scroll));
   g_assert_true(
      offer_key(p_root, GTK_PHASE_CAPTURE, GDK_KEY_n, GDK_CONTROL_MASK));
   g_assert_cmpfloat(gtk_adjustment_get_value(p_adj), >, 0);
   gtk_editable_set_text(GTK_EDITABLE(p_query), "magnify");
   g_assert_nonnull(find_visible(p_root, GTK_TYPE_LABEL, "z"));
   g_assert_null(find_visible(p_root, GTK_TYPE_LABEL, "Next image"));
   g_assert_cmpfloat(gtk_adjustment_get_value(p_adj), ==, 0);
   g_assert_true(offer_key(p_root, GTK_PHASE_CAPTURE, GDK_KEY_Escape, 0));
   g_assert_cmpuint(u_calls, ==, 1);
   click_label(p_root, "Close");
   g_assert_cmpuint(u_calls, ==, 2);
   gtk_window_destroy(p_win);

   p_win = shortcuts_build_help(NULL);
   gtk_window_present(p_win);
   ggtest_drain_main(150);
   check_help_zoom(GTK_WIDGET(p_win));
   gtk_window_destroy(p_win);
}

/* Deliver a key press along the path GTK takes, as far as a test can walk
 * it: the capture-phase key controllers from the window down to the focus
 * widget, the bubble-phase ones back up, and last the window's shortcut
 * table. (press_key above goes to the table directly, which is why no
 * test noticed which handler a key pressed in the grid really reached.)
 * Not walked: the key bindings a GTK widget class installs for itself --
 * GtkFlowBox's arrows, Page keys, Return and Ctrl+a -- which is exactly
 * why those keys must be taken in the capture phase, before the flow box
 * sees them. TRUE iff something took the key. */
static gboolean
deliver_key(GgazeWindow *p_win, guint u_key, GdkModifierType e_mods) {
   GPtrArray *p_path = g_ptr_array_new(); /* focus widget ... window */
   for (GtkWidget *p_w = gtk_root_get_focus(GTK_ROOT(p_win)); p_w != NULL;
        p_w            = gtk_widget_get_parent(p_w)) {
      g_ptr_array_add(p_path, p_w);
   }
   if (p_path->len == 0) {
      g_ptr_array_add(p_path, p_win);
   }
   gboolean b_handled = FALSE;
   for (guint u = p_path->len; u > 0 && !b_handled; u--) {
      b_handled = offer_key(g_ptr_array_index(p_path, u - 1), GTK_PHASE_CAPTURE,
                            u_key, e_mods);
   }
   for (guint u = 0; u < p_path->len && !b_handled; u++) {
      b_handled = offer_key(g_ptr_array_index(p_path, u), GTK_PHASE_BUBBLE,
                            u_key, e_mods);
   }
   g_ptr_array_unref(p_path);
   if (!b_handled) {
      GtkShortcutController *p_sc = find_shortcut_controller(GTK_WIDGET(p_win));
      GtkShortcut           *p_s =
         find_shortcut_by_key(p_sc, gdk_keyval_to_lower(u_key), e_mods);
      if (p_s != NULL) {
         fire_shortcut(GTK_WIDGET(p_win), p_s);
         g_object_unref(p_s);
         b_handled = TRUE;
      }
      g_object_unref(p_sc);
   }
   ggtest_drain_main(50);
   return (b_handled);
}

/* The 1-based position the window title shows ("name . 5/17" -> 5). */
static guint
title_position(GgazeWindow *p_win) {
   const char *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   const char *c_slash = (c_title != NULL) ? strrchr(c_title, '/') : NULL;
   g_assert_nonnull(c_slash);
   const char *c_num = c_slash;
   while (c_num > c_title && g_ascii_isdigit(c_num[-1])) {
      c_num--;
   }
   return ((guint)g_ascii_strtoull(c_num, NULL, 10));
}

static gboolean
title_has(GgazeWindow *p_win, const char *c_text) {
   const char *c_title = gtk_window_get_title(GTK_WINDOW(p_win));
   return (c_title != NULL && strstr(c_title, c_text) != NULL);
}

/* xo4: every key the grid answers, pressed with the focus on a cell, does
 * its job through the path a real key press takes. These keys had a
 * handler of their own in the grid (a second copy of the key table that no
 * test ever executed); they are the window's key router's now. */
static void
test_grid_keys_delivered(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_shortcut_folder(&c_dir);
   GtkStack    *p_st  = ggaze_window_get_stack(p_win);
   g_assert_cmpuint(title_position(p_win), ==, 1);
   g_assert_true(deliver_key(p_win, GDK_KEY_Down, 0));
   guint u_row = title_position(p_win); /* 1 + the columns of a row */
   g_assert_cmpuint(u_row, >, 2);
   g_assert_true(deliver_key(p_win, GDK_KEY_Right, 0));
   g_assert_cmpuint(title_position(p_win), ==, u_row + 1);
   g_assert_true(deliver_key(p_win, GDK_KEY_Left, 0));
   g_assert_true(deliver_key(p_win, GDK_KEY_Up, 0));
   g_assert_cmpuint(title_position(p_win), ==, 1);
   g_assert_true(deliver_key(p_win, GDK_KEY_j, 0));
   g_assert_cmpuint(title_position(p_win), ==, u_row);
   g_assert_true(deliver_key(p_win, GDK_KEY_k, 0));
   g_assert_true(deliver_key(p_win, GDK_KEY_Page_Down, 0));
   g_assert_cmpuint(title_position(p_win), >=, u_row);
   g_assert_true(deliver_key(p_win, GDK_KEY_Page_Up, 0));
   g_assert_cmpuint(title_position(p_win), ==, 1);

   /* GtkFlowBox can consume Home/End with a stale cursor after the grid
    * changes layout. Route to first/last just like g and Shift+g. */
   g_assert_true(
      offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_End, 0));
   g_assert_cmpuint(title_position(p_win), ==, 17);
   g_assert_true(
      offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_Home, 0));
   g_assert_cmpuint(title_position(p_win), ==, 1);

   g_assert_true(deliver_key(p_win, GDK_KEY_Right, GDK_SHIFT_MASK));
   g_assert_true(title_has(p_win, "2 marked"));
   g_assert_true(deliver_key(p_win, GDK_KEY_Down, GDK_SHIFT_MASK));
   g_assert_false(title_has(p_win, "2 marked")); /* a row more */
   g_assert_true(title_has(p_win, "marked"));
   g_assert_true(deliver_key(p_win, GDK_KEY_Left, 0)); /* drops the run */
   g_assert_false(title_has(p_win, "marked"));
   g_assert_true(deliver_key(p_win, GDK_KEY_a, GDK_CONTROL_MASK));
   g_assert_true(title_has(p_win, "17 marked"));
   /* GtkFlowBox owns Ctrl+Shift+a too. Catch it before the cell can
    * consume it without clearing ggaze's marks. */
   g_assert_true(offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_A,
                           GDK_CONTROL_MASK | GDK_SHIFT_MASK));
   g_assert_false(title_has(p_win, "marked"));
   g_assert_true(deliver_key(p_win, GDK_KEY_a, GDK_CONTROL_MASK));
   press_key(p_win, GDK_KEY_Escape, 0);
   g_assert_false(title_has(p_win, "marked"));

   g_assert_true(deliver_key(p_win, GDK_KEY_Return, 0));
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_st), ==, "large");
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_st), ==, "grid");
   g_assert_true(deliver_key(p_win, GDK_KEY_KP_Enter, 0));
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_st), ==, "large");
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The first button that fires c_action, or NULL. */
static GtkWidget *
find_action_button(GtkWidget *p_root, const char *c_action) {
   if (GTK_IS_BUTTON(p_root) &&
       g_strcmp0(gtk_actionable_get_action_name(GTK_ACTIONABLE(p_root)),
                 c_action) == 0) {
      return (p_root);
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      GtkWidget *p_hit = find_action_button(p_c, c_action);
      if (p_hit != NULL) {
         return (p_hit);
      }
   }
   return (NULL);
}

#if GGAZE_HAVE_GEGL
static void
test_menu_edit_keys(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_shortcut_folder(&c_dir);
   press_key(p_win, GDK_KEY_Return, 0);
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   for (int i = 0; i < 3; i++) {
      if (i != 0) {
         press_key(p_win, GDK_KEY_a, 0);
      }
      gboolean b_panel = i == 1;
      press_key(p_win, GDK_KEY_F10, 0);
      GtkWidget *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
      GtkWidget *p_pop   = gtk_widget_get_ancestor(p_focus, GTK_TYPE_POPOVER);
      GtkWidget *p_entry =
         gtk_widget_get_ancestor(p_focus, GTK_TYPE_SEARCH_ENTRY);
      gtk_editable_set_text(GTK_EDITABLE(p_entry), "Ctrl+z");
      g_assert_cmpint(
         gtk_widget_get_visible(find_action_button(p_pop, "win.undo")), ==,
         !b_panel);
      g_assert_cmpint(
         gtk_widget_get_visible(find_action_button(p_pop, "win.edit-undo")), ==,
         b_panel);
      gtk_editable_set_text(GTK_EDITABLE(p_entry), "");
      GtkWidget *p_next = find_action_button(p_pop, "win.next");
      g_assert_nonnull(
         find_visible(p_next, GTK_TYPE_LABEL, b_panel ? "Right" : "l / Right"));
      gtk_popover_popdown(GTK_POPOVER(p_pop));
      ggtest_drain_main(200);
   }
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}
#endif

/* F10 takes the window shortcuts off while the menu owns focus. Drive the
 * popover's capture controller directly, before GTK's own entry bindings. */
static void
test_menu_keys(void) {
   char        *c_dir  = NULL;
   GgazeWindow *p_win  = open_shortcut_folder(&c_dir);
   GtkRoot     *p_root = GTK_ROOT(p_win);
   GtkWidget   *p_grid = GTK_WIDGET(window_grid(p_win));
   press_key(p_win, GDK_KEY_F10, 0);
   GtkWidget *p_focus = gtk_root_get_focus(p_root);
   g_assert_nonnull(p_focus);
   GtkWidget *p_entry = gtk_widget_get_ancestor(p_focus, GTK_TYPE_SEARCH_ENTRY);
   g_assert_nonnull(p_entry);
   GtkWidget *p_pop = gtk_widget_get_ancestor(p_entry, GTK_TYPE_POPOVER);
   g_assert_nonnull(p_pop);
   g_assert_true(gtk_widget_get_mapped(p_pop));

   /* A still image must not offer clip-only commands. */
   GtkWidget *p_play = find_action_button(p_pop, "win.video-play");
#if GGAZE_HAVE_VIDEO
   g_assert_nonnull(p_play);
   g_assert_false(gtk_widget_get_visible(p_play));
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "play or pause");
   g_assert_false(gtk_widget_get_visible(p_play));
#else
   g_assert_null(p_play);
#endif

   /* The controller must leave both letters for the focused editable. */
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "mark u");
   ggtest_drain_main(100); /* lay out the newly visible matches */
   g_assert_false(offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_j, 0));
   g_assert_true(gtk_root_get_focus(p_root) == p_focus);
   g_assert_false(offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_k, 0));
   g_assert_true(gtk_root_get_focus(p_root) == p_focus);

   /* Move marked/current and Mark / unmark are in different
    * sections. Navigation must skip the hidden actions between them. */
   GtkWidget *p_move = find_action_button(p_pop, "win.move");
   GtkWidget *p_mark = find_action_button(p_pop, "win.mark");
   g_assert_nonnull(p_move);
   g_assert_nonnull(p_mark);
   g_assert_true(
      offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_n, GDK_CONTROL_MASK));
   g_assert_true(gtk_root_get_focus(p_root) == p_move);
   g_assert_true(
      offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_n, GDK_CONTROL_MASK));
   g_assert_true(gtk_root_get_focus(p_root) == p_mark);
   g_assert_true(
      offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_p, GDK_CONTROL_MASK));
   g_assert_true(gtk_root_get_focus(p_root) == p_move);
   g_assert_true(offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_j, 0));
   g_assert_true(gtk_root_get_focus(p_root) == p_mark);
   g_assert_true(offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_k, 0));
   g_assert_true(gtk_root_get_focus(p_root) == p_move);
   g_assert_true(offer_key(p_pop, GTK_PHASE_CAPTURE, GDK_KEY_j, 0));
   g_assert_true(gtk_root_get_focus(p_root) == p_mark);
   g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(p_entry)), ==, "mark u");

   g_assert_true(gtk_widget_activate(gtk_root_get_focus(p_root)));
   ggtest_drain_main(400);
   g_assert_false(gtk_widget_get_mapped(p_pop));
   g_assert_cmpuint(marked_cells(p_grid), ==, 1);
   g_assert_true(gtk_widget_is_ancestor(gtk_root_get_focus(p_root), p_grid));
   press_key(p_win, GDK_KEY_F10, 0);
   GtkWidget *p_clear = find_action_button(p_pop, "win.clear-marks");
   g_assert_nonnull(p_clear);
   g_assert_nonnull(find_visible(p_clear, GTK_TYPE_LABEL, "Ctrl+Shift+a"));
   g_assert_nonnull(find_action_button(p_pop, "win.back"));
   g_signal_emit_by_name(p_clear, "clicked");
   ggtest_drain_main(200);
   g_assert_cmpuint(marked_cells(p_grid), ==, 0);
   press_key(p_win, GDK_KEY_v, 0);
   press_key(p_win, GDK_KEY_m, GDK_CONTROL_MASK);
   g_assert_cmpuint(marked_cells(p_grid), ==, 1);
   g_assert_true(offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_A,
                           GDK_CONTROL_MASK | GDK_SHIFT_MASK));
   g_assert_cmpuint(marked_cells(p_grid), ==, 0);
   g_assert_null(
      strstr(gtk_window_get_title(GTK_WINDOW(p_win)), "Marked only"));
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(100);
   ggtest_cleanup_temp_dir(c_dir);
}

/* End then Tab leaves the keyboard on a header button. A vi move must
 * bring it back to the selected cell, or Enter activates the button. */
static void
test_vi_cursor_focus(void) {
   char        *c_dir  = NULL;
   GgazeWindow *p_win  = open_shortcut_folder(&c_dir);
   GtkWidget   *p_grid = GTK_WIDGET(window_grid(p_win));
   GtkWidget   *p_btn  = find_action_button(
      gtk_window_get_titlebar(GTK_WINDOW(p_win)), "win.prev");
   g_assert_nonnull(p_btn);
   const guint a_keys[] = {GDK_KEY_j, GDK_KEY_l, GDK_KEY_k, GDK_KEY_h};
   for (guint u = 0; u < G_N_ELEMENTS(a_keys); u++) {
      guint u_before = title_position(p_win);
      g_assert_true(gtk_widget_grab_focus(p_btn));
      g_assert_true(deliver_key(p_win, a_keys[u], 0));
      g_assert_cmpuint(title_position(p_win), !=, u_before);
      GtkWidget *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
      g_assert_true(gtk_widget_is_ancestor(p_focus, p_grid));
      g_assert_true(
         gtk_flow_box_child_is_selected(GTK_FLOW_BOX_CHILD(p_focus)));
   }
   g_assert_cmpuint(title_position(p_win), ==, 1);
   const guint a_jumps[] = {GDK_KEY_G, GDK_KEY_b, GDK_KEY_f, GDK_KEY_g};
   const GdkModifierType a_mods[] = {GDK_SHIFT_MASK, GDK_CONTROL_MASK,
                                     GDK_CONTROL_MASK, 0};
   for (guint u = 0; u < G_N_ELEMENTS(a_jumps); u++) {
      g_assert_true(gtk_widget_grab_focus(p_btn));
      g_assert_true(deliver_key(p_win, a_jumps[u], a_mods[u]));
      g_assert_true(
         gtk_widget_is_ancestor(gtk_root_get_focus(GTK_ROOT(p_win)), p_grid));
   }
   g_assert_cmpuint(title_position(p_win), ==, 1);
   press_key(p_win, GDK_KEY_slash, 0);
   GtkWidget *p_entry = gtk_root_get_focus(GTK_ROOT(p_win));
   g_assert_true(GTK_IS_EDITABLE(p_entry));
   g_assert_false(
      offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_j, 0));
   g_assert_true(gtk_root_get_focus(GTK_ROOT(p_win)) == p_entry);
   g_signal_emit_by_name(
      gtk_widget_get_ancestor(p_entry, GTK_TYPE_SEARCH_ENTRY), "stop-search");
   g_assert_true(gtk_widget_grab_focus(p_btn));
   g_assert_true(deliver_key(p_win, GDK_KEY_L, GDK_SHIFT_MASK));
   g_assert_cmpuint(marked_cells(p_grid), ==, 2);
   g_assert_true(deliver_key(p_win, GDK_KEY_Return, 0));
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   g_assert_cmpuint(title_position(p_win), ==, 2);
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* The router takes the grid's keys only while the focus is in the grid:
 * with the focus on a header-bar button (Tab), Return must press THAT
 * button, as in any GTK window -- the router must leave it alone. */
static void
test_router_leaves_header_buttons_their_keys(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_shortcut_folder(&c_dir);
   GtkStack    *p_st  = ggaze_window_get_stack(p_win);
   /* In the grid the capture phase takes Return (and the keypad's). */
   g_assert_true(
      offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_KP_Enter, 0));
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_st), ==, "large");
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_st), ==, "grid");

   GtkWidget *p_btn = find_action_button(
      gtk_window_get_titlebar(GTK_WINDOW(p_win)), "win.fullscreen");
   g_assert_nonnull(p_btn);
   g_assert_true(gtk_widget_grab_focus(p_btn));
   ggtest_drain_main(50);
   g_assert_true(gtk_root_get_focus(GTK_ROOT(p_win)) == p_btn);
   g_assert_false(
      offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_Return, 0));
   g_assert_false(
      offer_key(GTK_WIDGET(p_win), GTK_PHASE_CAPTURE, GDK_KEY_Down, 0));
   ggtest_drain_main(50);
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_st), ==, "grid");
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* Repeated Esc backs out of the picture but never closes the grid. */
static void
test_esc_never_quits(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_shortcut_folder(&c_dir);
   GtkStack    *p_st  = ggaze_window_get_stack(p_win);
   g_object_ref(p_win); /* asked about after it closed, below */
   press_key(p_win, GDK_KEY_Escape, 0);
   press_key(p_win, GDK_KEY_Return, 0);
   GGTEST_WAIT_FOR_VIEW(p_win, 6, 3);
   press_key(p_win, GDK_KEY_Escape, 0); /* large -> grid */
   g_assert_cmpstr(gtk_stack_get_visible_child_name(p_st), ==, "grid");
   press_key(p_win, GDK_KEY_Escape, 0);
   ggtest_drain_main(100);
   g_assert_true(ggtest_is_open_toplevel(GTK_WINDOW(p_win)));
   press_key(p_win, GDK_KEY_Escape, 0);
   ggtest_drain_main(100);
   g_assert_true(ggtest_is_open_toplevel(GTK_WINDOW(p_win)));
   press_key(p_win, GDK_KEY_q, 0);
   ggtest_drain_main(100);
   g_assert_false(ggtest_is_open_toplevel(GTK_WINDOW(p_win)));
   g_object_unref(p_win);
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}

/* How many buttons under p_root would take the keyboard focus when
 * clicked; each one is named in the test log. */
static guint
count_focus_grabbing_buttons(GtkWidget *p_root) {
   /* Not ours to configure, or not there to be clicked: GTK's window
    * controls, and what the header bar keeps hidden (libadwaita's own back
    * button, shown only inside a navigation view). */
   if (GTK_IS_WINDOW_CONTROLS(p_root) || !gtk_widget_get_visible(p_root)) {
      return (0);
   }
   guint u_n = (GTK_IS_BUTTON(p_root) || GTK_IS_MENU_BUTTON(p_root)) &&
                     gtk_widget_get_focus_on_click(p_root)
                  ? 1
                  : 0;
   if (u_n != 0) {
      GtkWidget *p_up = gtk_widget_get_parent(p_root);
      g_test_message("takes focus on click: %s in %s (tooltip %s)",
                     G_OBJECT_TYPE_NAME(p_root),
                     (p_up != NULL) ? G_OBJECT_TYPE_NAME(p_up) : "-",
                     gtk_widget_get_tooltip_text(p_root));
   }
   for (GtkWidget *p_c = gtk_widget_get_first_child(p_root); p_c != NULL;
        p_c            = gtk_widget_get_next_sibling(p_c)) {
      u_n += count_focus_grabbing_buttons(p_c);
   }
   return (u_n);
}

static void
test_hint_toggle(void) {
   GgazeWindow *p_win  = new_window();
   GtkWidget   *p_bar  = gtk_window_get_titlebar(GTK_WINDOW(p_win));
   GtkWidget   *p_next = find_action_button(p_bar, "win.next");
   GtkWidget   *p_key =
      gtk_widget_get_last_child(gtk_button_get_child(GTK_BUTTON(p_next)));
   g_assert_true(gtk_widget_get_visible(p_key));
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_F3, 0), ==,
                   "win.toggle-hints");
   ggtest_fire(p_win, "win.toggle-hints");
   g_assert_false(gtk_widget_get_visible(p_key));
   g_assert_null(strstr(gtk_widget_get_tooltip_text(p_next), "Right"));
   g_assert_true(
      gtk_widget_get_visible(find_action_button(p_bar, "win.shortcuts")));
   gtk_window_destroy(GTK_WINDOW(p_win));
   p_win  = new_window();
   p_bar  = gtk_window_get_titlebar(GTK_WINDOW(p_win));
   p_next = find_action_button(p_bar, "win.next");
   p_key  = gtk_widget_get_last_child(gtk_button_get_child(GTK_BUTTON(p_next)));
   g_assert_false(gtk_widget_get_visible(p_key));
   ggtest_fire(p_win, "win.toggle-hints");
   g_assert_true(gtk_widget_get_visible(p_key));
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(100);
}

/* 8o4: a click on a header-bar button must leave the keyboard focus where
 * it was. It used to move onto the button, and the next Return or Space
 * pressed that button again instead of doing its own job (Space is "hold to
 * compare"; after a click on Next it changed the image). */
static void
test_header_buttons_do_not_take_focus(void) {
   GgazeWindow *p_win = new_window();
   GtkWidget   *p_bar = gtk_window_get_titlebar(GTK_WINDOW(p_win));
   g_assert_nonnull(p_bar);
   g_assert_cmpuint(count_focus_grabbing_buttons(p_bar), ==, 0);
   GtkWidget *p_next = find_action_button(p_bar, "win.next");
   g_assert_nonnull(find_visible(p_next, GTK_TYPE_LABEL, "l"));
   g_assert_nonnull(find_visible(p_bar, GTK_TYPE_LABEL, "F10"));
   GtkWidget *p_help = find_action_button(p_bar, "win.shortcuts");
   g_assert_nonnull(p_help);
   g_assert_nonnull(find_visible(p_help, GTK_TYPE_LABEL, "?"));
   g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(p_help), "F1"));
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_F2, 0), ==, "win.about");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_z, 0), ==, "win.loupe");
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(100);
}

static void
test_about_keys(void) {
   GgazeWindow *p_win = new_window();
   gtk_window_present(GTK_WINDOW(p_win));
   ggtest_drain_main(200);
   ggtest_fire(p_win, "win.about");
   ggtest_drain_main(300);
   GtkWindow *p_about = ggtest_find_dialog(GTK_WINDOW(p_win), "Website");
   g_assert_nonnull(p_about);
   GtkWidget  *p_root    = GTK_WIDGET(p_about);
   const char *a_names[] = {"Website", "License"};
   for (guint u = 0; u < G_N_ELEMENTS(a_names); u++) {
      GtkWidget *p_link = ggtest_find_button(p_root, a_names[u]);
      g_assert_true(GTK_IS_LINK_BUTTON(p_link));
      g_assert_true(gtk_button_get_use_underline(GTK_BUTTON(p_link)));
      g_assert_nonnull(strstr(gtk_button_get_label(GTK_BUTTON(p_link)),
                              u == 0 ? "Alt+w" : "Alt+l"));
   }
   ggtest_click_dialog_button(GTK_WINDOW(p_win), "Close (Esc)");
   ggtest_drain_main(300);
   g_assert_null(ggtest_find_dialog(GTK_WINDOW(p_win), "Website"));
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(100);
}

#if GGAZE_HAVE_GEGL
/* Crop J/K still resize the rectangle; Backspace cancels only the tool,
 * then closes the panel without discarding the committed edit. Navigating
 * from the grid afterwards must still ask Save/Discard/Cancel. */
static void
test_backspace_edit_steps(void) {
   char        *c_dir = NULL;
   GgazeWindow *p_win = open_shortcut_folder(&c_dir);
   /* The crop minimum is eight pixels: use a real larger source so both
    * vertical edges have room to shrink and grow. */
   char      *c_path = g_build_filename(c_dir, "crop.png", NULL);
   GdkPixbuf *p_pix  = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 200, 100);
   gdk_pixbuf_fill(p_pix, 0x808080ff);
   g_assert_true(gdk_pixbuf_save(p_pix, c_path, "png", NULL, NULL));
   g_object_unref(p_pix);
   GFile *p_file = g_file_new_for_path(c_path);
   ggaze_window_open(p_win, p_file);
   GGTEST_WAIT_FOR_VIEW(p_win, 200, 100);
   g_object_unref(p_file);
   g_free(c_path);
   press_key(p_win, GDK_KEY_bracketright, 0); /* committed quarter turn */
   g_assert_true(ggaze_window_enhance_is_dirty(p_win));
   press_key(p_win, GDK_KEY_c, 0);
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_CROP);
   for (guint u = 0; u < 5000 && !ggaze_window_enhance_is_settled(p_win); u++) {
      ggtest_drain_main(1);
   }
   g_assert_true(ggaze_window_enhance_is_settled(p_win));
   CropRect t_before, t_after;
   gint     i_w, i_h;
   g_assert_true(ggaze_window_tool_crop_rect(p_win, &t_before, &i_w, &i_h));
   press_key(p_win, GDK_KEY_j, GDK_CONTROL_MASK); /* room to grow */
   press_key(p_win, GDK_KEY_k, GDK_CONTROL_MASK);
   g_assert_true(ggaze_window_tool_crop_rect(p_win, &t_before, &i_w, &i_h));
   press_key(p_win, GDK_KEY_J, GDK_SHIFT_MASK);
   g_assert_true(ggaze_window_tool_crop_rect(p_win, &t_after, &i_w, &i_h));
   g_assert_cmpfloat(t_after.d_h, >, t_before.d_h);
   g_assert_cmpfloat(t_after.d_y, ==, t_before.d_y);
   t_before = t_after;
   press_key(p_win, GDK_KEY_K, GDK_SHIFT_MASK);
   g_assert_true(ggaze_window_tool_crop_rect(p_win, &t_after, &i_w, &i_h));
   g_assert_cmpfloat(t_after.d_h, >, t_before.d_h);
   g_assert_cmpfloat(t_after.d_y, <, t_before.d_y);
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_CROP);
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpint(ggaze_window_get_tool(p_win), ==, GGAZE_TOOL_NONE);
   g_assert_cmpint(ggaze_window_get_key_mode(p_win), ==, GGAZE_KEY_MODE_PANEL);
   g_assert_true(ggaze_window_enhance_is_dirty(p_win));
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpint(ggaze_window_get_key_mode(p_win), ==, GGAZE_KEY_MODE_NONE);
   g_assert_true(ggaze_window_enhance_is_dirty(p_win));
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "large");
   press_key(p_win, GDK_KEY_BackSpace, 0);
   g_assert_cmpstr(
      gtk_stack_get_visible_child_name(ggaze_window_get_stack(p_win)), ==,
      "grid");
   press_key(p_win, GDK_KEY_l, 0);
   GtkWindow *p_dialog = ggtest_wait_for_dialog(GTK_WINDOW(p_win), "Cancel");
   g_assert_nonnull(p_dialog);
   g_assert_true(ggtest_click_dialog_button(GTK_WINDOW(p_win), "Cancel"));
   ggtest_drain_main(100);
   g_assert_true(ggaze_window_enhance_is_dirty(p_win));
   gtk_window_destroy(GTK_WINDOW(p_win));
   ggtest_drain_main(300);
   ggtest_cleanup_temp_dir(c_dir);
}
#endif

int
main(int i_argc, char **c_argv) {
#if GGAZE_HAVE_GEGL
   gegl_init(&i_argc, &c_argv);
   enhancer_babl_ready();
#endif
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
   g_test_add_func("/shortcut/controller_scope",
                   test_shortcut_controller_scope);
   g_test_add_func("/shortcut/keypath_toggle_and_back",
                   test_shortcut_keypath_toggle_and_back);
   g_test_add_func("/shortcut/full_table_registered",
                   test_shortcut_full_table_registered);
   g_test_add_func("/shortcut/fuzzy_search", test_fuzzy_search);
   g_test_add_func("/shortcut/photo_help", test_photo_help);
   g_test_add_func("/shortcut/help_overlay", test_help_overlay);
   g_test_add_func("/shortcut/photo_menu", test_photo_menu);
#if GGAZE_HAVE_GEGL
   g_test_add_func("/shortcut/menu_edit_keys", test_menu_edit_keys);
#endif
   g_test_add_func("/shortcut/menu_keys", test_menu_keys);
   g_test_add_func("/shortcut/help_window_from_table",
                   test_help_window_from_table);
   g_test_add_func("/shortcut/keep_shift_range", test_keep_shift_range);
   g_test_add_func("/shortcut/shift_jk_backspace_marks",
                   test_shift_jk_and_backspace_marks);
   g_test_add_func("/shortcut/backspace_fullscreen", test_backspace_fullscreen);
   g_test_add_func("/shortcut/grid_keys_delivered", test_grid_keys_delivered);
   g_test_add_func("/shortcut/vi_cursor_focus", test_vi_cursor_focus);
   g_test_add_func("/shortcut/router_leaves_header_buttons_their_keys",
                   test_router_leaves_header_buttons_their_keys);
   g_test_add_func("/shortcut/about_keys", test_about_keys);
   g_test_add_func("/shortcut/esc_never_quits", test_esc_never_quits);
   g_test_add_func("/shortcut/hint_toggle", test_hint_toggle);
   g_test_add_func("/shortcut/header_buttons_do_not_take_focus",
                   test_header_buttons_do_not_take_focus);
   g_test_add_func("/shortcut/shift_jk_pan_slideshow",
                   test_shift_jk_pan_and_slideshow);
#if GGAZE_HAVE_GEGL
   g_test_add_func("/shortcut/backspace_edit_steps", test_backspace_edit_steps);
#endif
   return (g_test_run());
}
