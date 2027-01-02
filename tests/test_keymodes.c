/*:*
 * ggaze — key modes of the ONE key table (unit, no display)
 *
 * shortcuts.c's table scopes rows to the edit panel and the two tools and
 * generates the key-hint bars from them (6i2). These are pure table
 * lookups and string building -- gdk_keyval_* need no display -- so they
 * run in every lane, the minimal one included: which key does what in
 * which mode, the modifier matching (Shift for letters, and on a key that
 * prints nothing only against an explicit Shift twin; Ctrl only when a
 * row names it; Caps Lock never read as Shift), and the exact hint
 * lines (the preset digits as many as there are presets), so a
 * table edit that changes what the bar or the panel buttons say shows up
 * here.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "shortcuts.h"

#include <glib.h>
#include <gtk/gtk.h>
#include <string.h>

#include "ggaze-config.h"

/* The panel's own keys: the digits fire the preset actions only in the
 * PANEL mode; nothing is a panel key while browsing. */
static void
test_panel_keys_are_scoped(void) {
   g_assert_cmpstr(shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_1, 0),
                   ==, "win.enhance-1");
   g_assert_cmpstr(shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_8, 0),
                   ==, "win.enhance-8");
   g_assert_null(shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_9, 0));
   g_assert_null(shortcuts_mode_action(GGAZE_KEY_MODE_NONE, GDK_KEY_1, 0));
   g_assert_null(shortcuts_mode_action(GGAZE_KEY_MODE_CROP, GDK_KEY_1, 0));
   /* 8i2: h / j / k / l are the panel's (test_panel_card_keys); nothing
    * else takes them while browsing. */
   g_assert_null(shortcuts_mode_action(GGAZE_KEY_MODE_NONE, GDK_KEY_h, 0));
   /* A chord is not the digit. */
   g_assert_null(
      shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_1, GDK_CONTROL_MASK));
}

/* 8i2: the selected card's keys -- in the panel's mode alone, and the vi
 * keys alone: j / k select, Enter toggles, h / l step the strength, Shift
 * five steps; Caps Lock is not Shift (`H` + Lock is the one-step `h`).
 * The arrows are NOT the panel's: Left / Right still change the image and
 * Up / Down / Shift+arrows pan, so flicking through a folder with the
 * arrows never moves a strength. Outside the panel the vi keys keep their
 * global meaning (h is win.prev). CARD_KEYS is the panel's answer to
 * each press; test_panel_card_keys checks it and the global side. */
static const struct {
   guint           u_key;
   GdkModifierType e_mods;
   const char     *c_action;
} CARD_KEYS[] = {
   {GDK_KEY_j, 0, "win.edit-select-next"},
   {GDK_KEY_k, 0, "win.edit-select-prev"},
   {GDK_KEY_Return, 0, "win.edit-toggle-selected"},
   {GDK_KEY_KP_Enter, 0, "win.edit-toggle-selected"},
   {GDK_KEY_h, 0, "win.edit-strength-down"},
   {GDK_KEY_l, 0, "win.edit-strength-up"},
   {GDK_KEY_H, GDK_SHIFT_MASK, "win.edit-strength-down-5"},
   {GDK_KEY_h, GDK_SHIFT_MASK, "win.edit-strength-down-5"},
   {GDK_KEY_L, GDK_SHIFT_MASK, "win.edit-strength-up-5"},
   {GDK_KEY_L, 0, "win.edit-strength-up-5"}, /* a real Shift+l */
   {GDK_KEY_H, GDK_LOCK_MASK, "win.edit-strength-down"},
   {GDK_KEY_L, GDK_LOCK_MASK, "win.edit-strength-up"},
   {GDK_KEY_J, GDK_LOCK_MASK, "win.edit-select-next"},
   {GDK_KEY_H, GDK_SHIFT_MASK | GDK_LOCK_MASK, "win.edit-strength-down-5"},
   {GDK_KEY_J, GDK_SHIFT_MASK, NULL}, /* Shift+j is nothing */
   /* Enter has no Shift twin here: Shift is noise on it. */
   {GDK_KEY_Return, GDK_SHIFT_MASK, "win.edit-toggle-selected"},
   {GDK_KEY_h, GDK_CONTROL_MASK, NULL},
   {GDK_KEY_Left, 0, NULL}, /* the arrows stay global */
   {GDK_KEY_Right, 0, NULL},
   {GDK_KEY_Up, 0, NULL},
   {GDK_KEY_Down, 0, NULL},
   {GDK_KEY_Left, GDK_SHIFT_MASK, NULL},
   {GDK_KEY_Right, GDK_SHIFT_MASK, NULL},
};

static void
test_panel_card_keys(void) {
   for (gsize u = 0; u < G_N_ELEMENTS(CARD_KEYS); u++) {
      const char *c_got = shortcuts_mode_action(
         GGAZE_KEY_MODE_PANEL, CARD_KEYS[u].u_key, CARD_KEYS[u].e_mods);
      if (g_strcmp0(c_got, CARD_KEYS[u].c_action) != 0) {
         g_error("case %" G_GSIZE_FORMAT ": %s", u, c_got);
      }
   }
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_h, 0), ==, "win.prev");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Left, 0), ==, "win.prev");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Right, 0), ==, "win.next");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Down, 0), ==,
                   "win.cursor-down");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Page_Down, 0), ==,
                   "win.page-down"); /* next image in the large view */
   /* The tools keep theirs: the crop tool's h still moves, Enter applies. */
   g_assert_cmpint(shortcuts_mode_op(GGAZE_KEY_MODE_CROP, GDK_KEY_h, 0), ==,
                   GGAZE_KEY_OP_CROP_MOVE_LEFT);
   g_assert_null(shortcuts_mode_action(GGAZE_KEY_MODE_CROP, GDK_KEY_h, 0));
}

/* Shift on a key that prints nothing counts only where the same scope has
 * an explicit Shift twin of that key: the global Shift+Left / Shift+Right
 * pan while Left / Right change the image; with no twin Shift is ignored,
 * so Shift+Enter still applies and Shift+Esc still cancels a crop or a
 * straighten (a matcher that always compared Shift there broke both). */
static void
test_shift_on_non_printing_keys(void) {
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Left, GDK_SHIFT_MASK), ==,
                   "win.pan-left");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Right, GDK_SHIFT_MASK), ==,
                   "win.pan-right");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Delete, GDK_SHIFT_MASK), ==,
                   "win.delete");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_Delete, 0), ==, "win.trash");
   static const GgazeKeyMode MODES[] = {GGAZE_KEY_MODE_CROP,
                                        GGAZE_KEY_MODE_STRAIGHTEN};
   for (gsize u = 0; u < G_N_ELEMENTS(MODES); u++) {
      g_assert_cmpint(
         shortcuts_mode_op(MODES[u], GDK_KEY_Return, GDK_SHIFT_MASK), ==,
         GGAZE_KEY_OP_TOOL_APPLY);
      g_assert_cmpint(
         shortcuts_mode_op(MODES[u], GDK_KEY_KP_Enter, GDK_SHIFT_MASK), ==,
         GGAZE_KEY_OP_TOOL_APPLY);
      g_assert_cmpint(
         shortcuts_mode_op(MODES[u], GDK_KEY_Escape, GDK_SHIFT_MASK), ==,
         GGAZE_KEY_OP_TOOL_CANCEL);
      /* Caps Lock stays out of it. */
      g_assert_cmpint(shortcuts_mode_op(MODES[u], GDK_KEY_Escape,
                                        GDK_SHIFT_MASK | GDK_LOCK_MASK),
                      ==, GGAZE_KEY_OP_TOOL_CANCEL);
   }
}

/* 7i2: u / Ctrl+z undo and U / Ctrl+Shift+Z redo an edit step -- in the
 * panel's mode alone. Everywhere else u and Ctrl+z are the global file
 * undo, and U / Ctrl+Shift+Z nothing; a tool's mode does not take them
 * either (the router offers a key the tool leaves alone to the panel, and
 * the window refuses it there under a tool). */
static void
test_edit_undo_keys(void) {
   static const struct {
      guint           u_key;
      GdkModifierType e_mods;
      const char     *c_action;
   } CASES[] = {
      {GDK_KEY_u, 0, "win.edit-undo"},
      {GDK_KEY_z, GDK_CONTROL_MASK, "win.edit-undo"},
      {GDK_KEY_U, GDK_SHIFT_MASK, "win.edit-redo"},
      {GDK_KEY_u, GDK_SHIFT_MASK, "win.edit-redo"},
      {GDK_KEY_Z, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "win.edit-redo"},
      {GDK_KEY_z, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "win.edit-redo"},
      {GDK_KEY_z, 0, NULL}, /* z alone is nothing */
      {GDK_KEY_u, GDK_CONTROL_MASK, NULL},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      g_assert_cmpstr(shortcuts_mode_action(GGAZE_KEY_MODE_PANEL,
                                            CASES[u].u_key, CASES[u].e_mods),
                      ==, CASES[u].c_action);
      g_assert_null(shortcuts_mode_action(GGAZE_KEY_MODE_CROP, CASES[u].u_key,
                                          CASES[u].e_mods));
      g_assert_cmpint(shortcuts_mode_op(GGAZE_KEY_MODE_STRAIGHTEN,
                                        CASES[u].u_key, CASES[u].e_mods),
                      ==, GGAZE_KEY_OP_NONE);
   }
   /* Outside the panel the file undo keeps its keys. */
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_u, 0), ==, "win.undo");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_z, GDK_CONTROL_MASK), ==,
                   "win.undo");
   g_assert_null(shortcuts_global_action(GDK_KEY_U, GDK_SHIFT_MASK));
}

/* Shifted vertical vi keys share the arrows' selection action; plain and
 * Caps Lock letters retain cursor navigation, and Ctrl/Alt are not aliases. */
static void
test_vertical_selection_aliases(void) {
   static const struct {
      guint           u_key;
      GdkModifierType e_mods;
      const char     *c_action;
   } CASES[] = {
      {GDK_KEY_J, GDK_SHIFT_MASK, "win.extend-down"},
      {GDK_KEY_j, GDK_SHIFT_MASK, "win.extend-down"},
      {GDK_KEY_K, GDK_SHIFT_MASK, "win.extend-up"},
      {GDK_KEY_k, GDK_SHIFT_MASK, "win.extend-up"},
      {GDK_KEY_Down, GDK_SHIFT_MASK, "win.extend-down"},
      {GDK_KEY_Up, GDK_SHIFT_MASK, "win.extend-up"},
      {GDK_KEY_j, 0, "win.cursor-down"},
      {GDK_KEY_K, GDK_LOCK_MASK, "win.cursor-up"},
      {GDK_KEY_J, GDK_SHIFT_MASK | GDK_CONTROL_MASK, NULL},
      {GDK_KEY_K, GDK_SHIFT_MASK | GDK_ALT_MASK, NULL},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      g_assert_cmpstr(shortcuts_global_action(CASES[u].u_key, CASES[u].e_mods),
                      ==, CASES[u].c_action);
   }
   g_assert_null(
      shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_J, GDK_SHIFT_MASK));
   g_assert_null(
      shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_K, GDK_SHIFT_MASK));
}

/* The digits and `0` are no longer global: only the panel binds 1-8, and
 * `0` is zoom and nothing else. c / r / [ / ] / x / s are global (they
 * open the panel or explain themselves); R is free. */
static void
test_global_keys(void) {
   g_assert_null(shortcuts_global_action(GDK_KEY_1, 0));
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_0, 0), ==, "win.zoom-reset");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_c, 0), ==, "win.crop");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_r, 0), ==, "win.straighten");
   g_assert_null(shortcuts_global_action(GDK_KEY_R, GDK_SHIFT_MASK));
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_x, 0), ==,
                   "win.edit-revert");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_bracketleft, 0), ==,
                   "win.rotate-ccw");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_s, GDK_CONTROL_MASK), ==,
                   "win.enhance-save");
   g_assert_cmpstr(
      shortcuts_global_action(GDK_KEY_s, GDK_CONTROL_MASK | GDK_ALT_MASK), ==,
      "win.enhance-save-as");
   /* Caps Lock does not turn `c` into something else. */
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_c, GDK_LOCK_MASK), ==,
                   "win.crop");
   /* A tool-only row is not global. */
   g_assert_null(shortcuts_global_action(GDK_KEY_h, GDK_CONTROL_MASK));
}

/* The crop tool: h/j/k/l move, Shift grows and Ctrl shrinks the side the
 * key points at -- all four sides -- and `a` cycles the aspect. Shift may
 * arrive as the upper-case keyval (a real press) or as the modifier. */
static void
test_crop_ops(void) {
   static const struct {
      guint           u_key;
      GdkModifierType e_mods;
      GgazeKeyOp      e_op;
   } CASES[] = {
      {GDK_KEY_h, 0, GGAZE_KEY_OP_CROP_MOVE_LEFT},
      {GDK_KEY_l, 0, GGAZE_KEY_OP_CROP_MOVE_RIGHT},
      {GDK_KEY_k, 0, GGAZE_KEY_OP_CROP_MOVE_UP},
      {GDK_KEY_j, 0, GGAZE_KEY_OP_CROP_MOVE_DOWN},
      {GDK_KEY_H, 0, GGAZE_KEY_OP_CROP_GROW_LEFT},
      {GDK_KEY_H, GDK_SHIFT_MASK, GGAZE_KEY_OP_CROP_GROW_LEFT},
      {GDK_KEY_h, GDK_SHIFT_MASK, GGAZE_KEY_OP_CROP_GROW_LEFT},
      {GDK_KEY_L, GDK_SHIFT_MASK, GGAZE_KEY_OP_CROP_GROW_RIGHT},
      {GDK_KEY_K, GDK_SHIFT_MASK, GGAZE_KEY_OP_CROP_GROW_TOP},
      {GDK_KEY_J, GDK_SHIFT_MASK, GGAZE_KEY_OP_CROP_GROW_BOTTOM},
      {GDK_KEY_h, GDK_CONTROL_MASK, GGAZE_KEY_OP_CROP_SHRINK_LEFT},
      {GDK_KEY_l, GDK_CONTROL_MASK, GGAZE_KEY_OP_CROP_SHRINK_RIGHT},
      {GDK_KEY_k, GDK_CONTROL_MASK, GGAZE_KEY_OP_CROP_SHRINK_TOP},
      {GDK_KEY_j, GDK_CONTROL_MASK, GGAZE_KEY_OP_CROP_SHRINK_BOTTOM},
      {GDK_KEY_a, 0, GGAZE_KEY_OP_CROP_ASPECT},
      {GDK_KEY_Return, 0, GGAZE_KEY_OP_TOOL_APPLY},
      {GDK_KEY_KP_Enter, 0, GGAZE_KEY_OP_TOOL_APPLY},
      {GDK_KEY_Escape, 0, GGAZE_KEY_OP_TOOL_CANCEL},
      /* not the crop tool's: */
      {GDK_KEY_H, GDK_CONTROL_MASK | GDK_SHIFT_MASK, GGAZE_KEY_OP_NONE},
      {GDK_KEY_1, 0, GGAZE_KEY_OP_NONE}, /* digits are no aspect keys now */
      {GDK_KEY_0, 0, GGAZE_KEY_OP_NONE}, /* `0` is zoom */
      {GDK_KEY_A, GDK_SHIFT_MASK, GGAZE_KEY_OP_NONE},
      {GDK_KEY_q, GDK_CONTROL_MASK, GGAZE_KEY_OP_NONE},
      {GDK_KEY_minus, 0, GGAZE_KEY_OP_NONE},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      g_assert_cmpint(shortcuts_mode_op(GGAZE_KEY_MODE_CROP, CASES[u].u_key,
                                        CASES[u].e_mods),
                      ==, CASES[u].e_op);
   }
   g_assert_cmpint(shortcuts_mode_op(GGAZE_KEY_MODE_NONE, GDK_KEY_h, 0), ==,
                   GGAZE_KEY_OP_NONE);
}

/* The straighten tool: h / - / _ counter-clockwise, l / + / = clockwise,
 * `a` (no longer `A`) the auto-crop. `+` arrives with Shift on most
 * layouts; Shift is part of the keyval there, not a modifier. */
static void
test_straighten_ops(void) {
   GgazeKeyMode e_m = GGAZE_KEY_MODE_STRAIGHTEN;
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_h, 0), ==,
                   GGAZE_KEY_OP_STRAIGHTEN_CCW);
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_underscore, GDK_SHIFT_MASK),
                   ==, GGAZE_KEY_OP_STRAIGHTEN_CCW);
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_plus, GDK_SHIFT_MASK), ==,
                   GGAZE_KEY_OP_STRAIGHTEN_CW);
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_equal, 0), ==,
                   GGAZE_KEY_OP_STRAIGHTEN_CW);
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_a, 0), ==,
                   GGAZE_KEY_OP_STRAIGHTEN_AUTOCROP);
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_A, GDK_SHIFT_MASK), ==,
                   GGAZE_KEY_OP_NONE);
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_h, GDK_CONTROL_MASK), ==,
                   GGAZE_KEY_OP_NONE);
   g_assert_cmpint(shortcuts_mode_op(e_m, GDK_KEY_Escape, 0), ==,
                   GGAZE_KEY_OP_TOOL_CANCEL);
}

/* How the panel buttons and the hint bar print a key. */
static void
test_key_labels(void) {
   static const struct {
      guint           u_key;
      GdkModifierType e_mods;
      const char     *c_label;
   } CASES[] = {
      {GDK_KEY_c, 0, "c"},
      {GDK_KEY_H, GDK_SHIFT_MASK, "Shift+h"},
      {GDK_KEY_H, 0, "Shift+h"},
      {GDK_KEY_l, GDK_CONTROL_MASK, "Ctrl+l"},
      {GDK_KEY_q, GDK_ALT_MASK, "Alt+q"},
      {GDK_KEY_Return, 0, "Enter"},
      {GDK_KEY_KP_Enter, 0, "Enter"},
      {GDK_KEY_Escape, 0, "Esc"},
      {GDK_KEY_space, 0, "Space"},
      {GDK_KEY_bracketleft, 0, "["},
      {GDK_KEY_plus, 0, "+"},
      {GDK_KEY_Left, GDK_SHIFT_MASK, "Shift+Left"},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      char *c_label = shortcuts_key_label(CASES[u].u_key, CASES[u].e_mods);
      g_assert_cmpstr(c_label, ==, CASES[u].c_label);
      g_free(c_label);
   }
}

/* A hint line with its key/label joins (U+00A0, so a wrapped bar never
 * splits a key from its label) read as plain spaces, for comparing whole
 * lines; test_hint_nbsp checks the joins themselves. */
static char *
hint(GgazeKeyMode e_mode, guint u_n, gboolean b_markup) {
   char *c_raw = shortcuts_hint_for_mode(e_mode, u_n, b_markup);
   if (c_raw == NULL) {
      return (NULL);
   }
   char **c_parts = g_strsplit(c_raw, "\u00a0", -1);
   char  *c_out   = g_strjoinv(" ", c_parts);
   g_strfreev(c_parts);
   g_free(c_raw);
   return (c_out);
}

/* Every key is glued to its label by a no-break space, and only there: the
 * " · " separators stay breakable. */
static void
test_hint_nbsp(void) {
   char *c_raw = shortcuts_hint_for_mode(GGAZE_KEY_MODE_CROP, 8, FALSE);
   g_assert_true(g_str_has_prefix(c_raw, "h/j/k/l\u00a0move  ·  "));
   g_assert_nonnull(g_strstr_len(c_raw, -1, "Esc\u00a0cancel"));
   g_free(c_raw);
}

/* The three hint bars, word for word: the order, the merging (a digit run
 * as a range, a shared modifier said once, a/Esc joined) and the labels. */
static void
test_hint_lines(void) {
   char *c_panel = hint(GGAZE_KEY_MODE_PANEL, 8, FALSE);
   g_assert_cmpstr(c_panel, ==,
                   "1–8 presets  ·  j/k select  ·  Enter toggle  ·  "
                   "h/l strength  ·  c crop  ·  r straighten  "
                   "·  [/] rotate  ·  s save  ·  Ctrl+Alt+s save as  ·  "
                   "x revert/restore  ·  u/Shift+u undo/redo  ·  "
                   "Space hold: original  ·  a/Esc close");
   g_free(c_panel);
   char *c_crop = hint(GGAZE_KEY_MODE_CROP, 8, FALSE);
   g_assert_cmpstr(c_crop, ==,
                   "h/j/k/l move  ·  Shift+h/j/k/l grow  ·  "
                   "Ctrl+h/j/k/l shrink  ·  a aspect  ·  "
                   "Enter apply  ·  Esc cancel");
   g_free(c_crop);
   char *c_str = hint(GGAZE_KEY_MODE_STRAIGHTEN, 8, FALSE);
   g_assert_cmpstr(c_str, ==,
                   "h/l/-/+ nudge ½°  ·  a auto-crop  "
                   "·  Enter apply  ·  Esc cancel");
   g_free(c_str);
   g_assert_null(hint(GGAZE_KEY_MODE_NONE, 8, FALSE));
   /* Markup: the keys in bold, the text escaped ("<" never appears raw). */
   char *c_markup = hint(GGAZE_KEY_MODE_CROP, 8, TRUE);
   g_assert_true(g_str_has_prefix(c_markup, "<b>h/j/k/l</b> move"));
   g_free(c_markup);
}

/* The panel's hint line lists the digits of the presets that exist, never
 * "1–8" over fewer: a range from three on, "1/2" for two, the singular for
 * one, and no presets segment at all for none. */
static void
test_hint_preset_count(void) {
   static const struct {
      guint       u_n;
      const char *c_prefix;
   } CASES[] = {
      {8, "1–8 presets  ·  j/k select"},
      {12, "1–8 presets  ·  j/k select"}, /* the mask stops at 8 */
      {5, "1–5 presets  ·  j/k select"},
      {3, "1–3 presets  ·  j/k select"},
      {2, "1/2 presets  ·  j/k select"},
      {1, "1 preset  ·  j/k select"},
      {0, "j/k select  ·  Enter toggle"},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      char *c_line = hint(GGAZE_KEY_MODE_PANEL, CASES[u].u_n, FALSE);
      if (!g_str_has_prefix(c_line, CASES[u].c_prefix)) {
         g_error("%u presets: \"%s\"", CASES[u].u_n, c_line);
      }
      g_free(c_line);
   }
   /* The tools' lines have no digits to trim. */
   char *c_a = hint(GGAZE_KEY_MODE_CROP, 0, FALSE);
   char *c_b = hint(GGAZE_KEY_MODE_CROP, 8, FALSE);
   g_assert_cmpstr(c_a, ==, c_b);
   g_free(c_a);
   g_free(c_b);
}

/* Caps Lock is not Shift: with it on, a plain `h` arrives as `H` + Lock
 * and must still MOVE the crop rectangle (it used to grow it), `a` must
 * still be the tool's (it fell through to the global `a` and closed the
 * panel under the tool), and `c` the global crop key. Shift with Caps Lock
 * is Shift, in whichever case the keyval arrives. */
static void
test_caps_lock(void) {
   static const struct {
      GgazeKeyMode    e_mode;
      guint           u_key;
      GdkModifierType e_mods;
      GgazeKeyOp      e_op;
   } CASES[] = {
      {GGAZE_KEY_MODE_CROP, GDK_KEY_H, GDK_LOCK_MASK,
       GGAZE_KEY_OP_CROP_MOVE_LEFT},
      {GGAZE_KEY_MODE_CROP, GDK_KEY_J, GDK_LOCK_MASK,
       GGAZE_KEY_OP_CROP_MOVE_DOWN},
      {GGAZE_KEY_MODE_CROP, GDK_KEY_A, GDK_LOCK_MASK, GGAZE_KEY_OP_CROP_ASPECT},
      {GGAZE_KEY_MODE_STRAIGHTEN, GDK_KEY_A, GDK_LOCK_MASK,
       GGAZE_KEY_OP_STRAIGHTEN_AUTOCROP},
      {GGAZE_KEY_MODE_STRAIGHTEN, GDK_KEY_L, GDK_LOCK_MASK,
       GGAZE_KEY_OP_STRAIGHTEN_CW},
      {GGAZE_KEY_MODE_CROP, GDK_KEY_h, GDK_SHIFT_MASK | GDK_LOCK_MASK,
       GGAZE_KEY_OP_CROP_GROW_LEFT},
      {GGAZE_KEY_MODE_CROP, GDK_KEY_H, GDK_SHIFT_MASK | GDK_LOCK_MASK,
       GGAZE_KEY_OP_CROP_GROW_LEFT},
      {GGAZE_KEY_MODE_CROP, GDK_KEY_H, GDK_CONTROL_MASK | GDK_LOCK_MASK,
       GGAZE_KEY_OP_CROP_SHRINK_LEFT},
      /* Shift+a is no crop key, with or without Caps Lock. */
      {GGAZE_KEY_MODE_CROP, GDK_KEY_a, GDK_SHIFT_MASK | GDK_LOCK_MASK,
       GGAZE_KEY_OP_NONE},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      g_assert_cmpint(
         shortcuts_mode_op(CASES[u].e_mode, CASES[u].u_key, CASES[u].e_mods),
         ==, CASES[u].e_op);
   }
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_C, GDK_LOCK_MASK), ==,
                   "win.crop");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_A, GDK_LOCK_MASK), ==,
                   "win.enhance");
   g_assert_cmpstr(
      shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_1, GDK_LOCK_MASK), ==,
      "win.enhance-1");
   /* Shift+Lock+g is G (last image), as Shift+g is. */
   g_assert_cmpstr(
      shortcuts_global_action(GDK_KEY_g, GDK_SHIFT_MASK | GDK_LOCK_MASK), ==,
      "win.last");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_G, GDK_LOCK_MASK), ==,
                   "win.first");
}

/* 7i2: `u` with Caps Lock (`U` + Lock) is undo, not redo; Shift+u under
 * Caps Lock is redo in whichever case it arrives; Ctrl+z + Lock is undo;
 * outside the panel `U` + Lock is the file undo. */
static void
test_caps_lock_edit_undo(void) {
   g_assert_cmpstr(
      shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_U, GDK_LOCK_MASK), ==,
      "win.edit-undo");
   g_assert_cmpstr(shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_U,
                                         GDK_SHIFT_MASK | GDK_LOCK_MASK),
                   ==, "win.edit-redo");
   g_assert_cmpstr(shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_u,
                                         GDK_SHIFT_MASK | GDK_LOCK_MASK),
                   ==, "win.edit-redo");
   g_assert_cmpstr(shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_Z,
                                         GDK_CONTROL_MASK | GDK_LOCK_MASK),
                   ==, "win.edit-undo");
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_U, GDK_LOCK_MASK), ==,
                   "win.undo");
}

/* The F10 menu's short labels; the help keeps the long description. */
static void
test_menu_labels(void) {
   static const struct {
      const char *c_action;
      const char *c_label;
   } CASES[] = {
      {"win.enhance", "Edit panel"},
      {"win.crop", "Crop"},
      {"win.straighten", "Straighten"},
      {"win.rotate-ccw", "Rotate left"},
      {"win.rotate-cw", "Rotate right"},
      {"win.enhance-save", "Save over original"},
      {"win.enhance-save-as", "Save As…"},
      {"win.edit-revert", "Revert or restore edits"},
      {"win.edit-undo", "Undo edit"},
      {"win.edit-redo", "Redo edit"},
      {"win.next", "Next image"}, /* no short label: the title */
      {"win.no-such-action", NULL},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      g_assert_cmpstr(shortcuts_label_for_action(CASES[u].c_action), ==,
                      CASES[u].c_label);
   }
   g_assert_true(g_str_has_prefix(shortcuts_title_for_action("win.crop"),
                                  "Crop tool (Enter applies"));
}

/* What the panel's buttons print, and the mode names on the bar. */
static void
test_button_keys_and_titles(void) {
   static const struct {
      const char *c_action;
      const char *c_keys;
   } CASES[] = {
      {"win.crop", "c"},
      {"win.straighten", "r"},
      {"win.rotate-ccw", "["},
      {"win.rotate-cw", "]"},
      {"win.enhance-save", "s"},
      {"win.edit-revert", "x"},
      {"win.edit-undo", "u"}, /* the bar lists u; Ctrl+z is the help's */
      {"win.edit-redo", "Shift+u"},
      {"win.enhance-3", "3"},
      {"win.enhance", "a"},
      {"win.no-such-action", NULL},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      char *c_keys = shortcuts_hint_keys_for_action(CASES[u].c_action);
      g_assert_cmpstr(c_keys, ==, CASES[u].c_keys);
      g_free(c_keys);
   }
   char *c_close =
      shortcuts_hint_keys(GGAZE_KEY_MODE_PANEL, SHORTCUTS_HINT_CLOSE);
   g_assert_cmpstr(c_close, ==, "a/Esc");
   g_free(c_close);
   g_assert_null(shortcuts_hint_keys(GGAZE_KEY_MODE_NONE, "close"));
   g_assert_null(shortcuts_hint_keys(GGAZE_KEY_MODE_CROP, "no such hint"));
   g_assert_cmpstr(shortcuts_mode_title(GGAZE_KEY_MODE_PANEL), ==, "Edit");
   g_assert_cmpstr(shortcuts_mode_title(GGAZE_KEY_MODE_CROP), ==, "Crop");
   g_assert_cmpstr(shortcuts_mode_title(GGAZE_KEY_MODE_STRAIGHTEN), ==,
                   "Straighten");
   g_assert_null(shortcuts_mode_title(GGAZE_KEY_MODE_NONE));
   /* The panel's digits show in the menu / tooltips like any action. */
   char *c_tip = shortcuts_tooltip_for_action("win.enhance-1");
   g_assert_nonnull(c_tip);
   g_assert_nonnull(g_strstr_len(c_tip, -1, "panel open"));
   g_free(c_tip);
}

/* io4: one key notation. The labels the menu and the tooltips print are
 * the hint bar's ("d", "Shift+d", "Ctrl+s"), not GTK's accelerator labels,
 * which print every letter as a capital: the menu read "Trash (D /
 * Delete)" next to a README and status lines that call that key d. */
static void
test_key_labels_one_notation(void) {
   static const struct {
      const char *c_action;
      const char *c_keys;
   } CASES[] = {
      {"win.trash", "d / Delete"},
      {"win.delete", "Shift+d / Shift+Delete"},
      {"win.enter-large", "Enter"}, /* Return and the keypad's, once */
      {"win.refresh", "Ctrl+r"},
      {"win.empty-trash", "Shift+e"},
      {"win.parent-folder", "Backspace / Alt+Up"},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(CASES); u++) {
      char *c_keys = shortcuts_keys_for_action(CASES[u].c_action);
      g_assert_cmpstr(c_keys, ==, CASES[u].c_keys);
      g_free(c_keys);
   }
   char *c_page = shortcuts_keys_for_action("win.page-up");
   g_assert_nonnull(g_strstr_len(c_page, -1, "PgUp"));
   g_free(c_page);
   g_assert_cmpstr(shortcuts_label_for_action("win.shortcuts"), ==,
                   "Help · Keyboard shortcuts and mouse");
}

/* to4: every action has a vi-style key AND a traditional one. The gaps
 * that were left: copy (y), page moves (Ctrl+b / Ctrl+f), parent folder
 * (Alt+Up, as in Files), zoom on Ctrl+= and the keypad
 * and redo (Ctrl+y, with the edit panel open). */
static void
test_key_gaps_closed(void) {
   static const struct {
      guint           u_key;
      GdkModifierType e_mods;
      const char     *c_action;
   } GLOBAL[] = {
      {GDK_KEY_m, GDK_CONTROL_MASK, "win.marked-only"},
      {GDK_KEY_1, GDK_ALT_MASK, "win.move-1"},
      {GDK_KEY_9, GDK_ALT_MASK, "win.move-9"},
#if GGAZE_HAVE_GEGL
      {GDK_KEY_A, GDK_SHIFT_MASK, "win.repeat-enhance"},
      {GDK_KEY_S, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "win.jpeg-export"},
#endif
      {GDK_KEY_y, 0, "win.copy"},
      {GDK_KEY_b, GDK_CONTROL_MASK, "win.page-up"},
      {GDK_KEY_f, GDK_CONTROL_MASK, "win.page-down"},
      {GDK_KEY_Up, GDK_ALT_MASK, "win.parent-folder"},
      {GDK_KEY_equal, GDK_CONTROL_MASK, "win.zoom-in"},
      {GDK_KEY_KP_Add, 0, "win.zoom-in"},
      {GDK_KEY_KP_Subtract, 0, "win.zoom-out"},
      {GDK_KEY_KP_0, 0, "win.zoom-reset"},
      {GDK_KEY_w, GDK_CONTROL_MASK, NULL},
      {GDK_KEY_q, GDK_CONTROL_MASK, NULL},
      {GDK_KEY_q, 0, "win.quit"},
      /* ... and the neighbours they must not have taken over. */
      {GDK_KEY_f, 0, "win.fullscreen"},
      {GDK_KEY_Up, 0, "win.cursor-up"},
      {GDK_KEY_c, GDK_CONTROL_MASK, "win.copy"},
   };
   for (gsize u = 0; u < G_N_ELEMENTS(GLOBAL); u++) {
      g_assert_cmpstr(
         shortcuts_global_action(GLOBAL[u].u_key, GLOBAL[u].e_mods), ==,
         GLOBAL[u].c_action);
   }
   g_assert_cmpstr(
      shortcuts_mode_action(GGAZE_KEY_MODE_PANEL, GDK_KEY_y, GDK_CONTROL_MASK),
      ==, "win.edit-redo");
   /* Ctrl+y is the panel's only: nothing global answers it. */
   g_assert_null(shortcuts_global_action(GDK_KEY_y, GDK_CONTROL_MASK));
}

/* so4: the one prose key table is docs/ui-and-interactions.md, and every
 * key the table binds globally is written there, in the UI's own notation
 * and in backticks (`Ctrl+r`). The documents used to be kept by hand from
 * memory: the man page lacked a dozen keys, the README described Backspace
 * as it was three commits earlier. Every missing key is listed before the
 * test fails, so one run tells the whole of it. */
typedef struct {
   const char *c_doc;
   GString    *p_missing;
   guint       u_rows;
} DocCheck;

static void
doc_has_key_cb(const char *c_action, guint u_keyval, GdkModifierType e_mods,
               gpointer p_data) {
   DocCheck *p_d     = (DocCheck *)p_data;
   char     *c_label = shortcuts_key_label(u_keyval, e_mods);
   char     *c_quote = g_strdup_printf("`%s`", c_label);
   if (strstr(p_d->c_doc, c_quote) == NULL) {
      g_string_append_printf(p_d->p_missing, " %s (%s)", c_quote, c_action);
   }
   p_d->u_rows++;
   g_free(c_quote);
   g_free(c_label);
}

static void
test_every_bound_key_is_documented(void) {
   const char *c_dir = g_getenv("GGAZE_DOCS_DIR");
   g_assert_nonnull(c_dir);
   char *c_path = g_build_filename(c_dir, "ui-and-interactions.md", NULL);
   char *c_doc  = NULL;
   g_assert_true(g_file_get_contents(c_path, &c_doc, NULL, NULL));
   DocCheck t_check = {c_doc, g_string_new(NULL), 0};
   shortcuts_foreach_global(doc_has_key_cb, &t_check);
   g_assert_cmpuint(t_check.u_rows, >, 60);
   if (t_check.p_missing->len > 0) {
      g_error("%s does not mention these bound keys:%s", c_path,
              t_check.p_missing->str);
   }
   g_string_free(t_check.p_missing, TRUE);
   g_free(c_doc);
   g_free(c_path);
}

/* so4: the man page's KEYBINDINGS section is this text (data/meson.build
 * generates ggaze.1 from it), so every bound key is in the man page by
 * construction: one .SS per help group, one .TP entry per help row with
 * the keys in the UI's notation, and roff's own characters made literal
 * (a hyphen in a key or a title must stay a hyphen). */
static void
roff_has_key_cb(const char *c_action, guint u_keyval, GdkModifierType e_mods,
                gpointer p_data) {
   (void)c_action;
   char    *c_label = shortcuts_key_label(u_keyval, e_mods);
   GString *p_esc   = g_string_new(c_label);
   g_string_replace(p_esc, "-", "\\-", 0);
   if (strstr((const char *)p_data, p_esc->str) == NULL) {
      g_error("the man page text lacks the key '%s'", c_label);
   }
   g_string_free(p_esc, TRUE);
   g_free(c_label);
}

static void
test_man_page_keys_come_from_the_table(void) {
   char *c_roff = shortcuts_dump_roff();
   g_assert_nonnull(strstr(c_roff, ".SS Navigation\n"));
   g_assert_nonnull(strstr(c_roff, ".SS General\n"));
   g_assert_nonnull(strstr(c_roff, ".TP\n.B h / Left\nPrevious image\n"));
   g_assert_nonnull(strstr(c_roff, "Ctrl+\\-")); /* zoom out: a real hyphen */
   g_assert_null(strstr(c_roff, "Ctrl+-"));
   g_assert_null(strstr(c_roff, "Enter / Enter"));
#if GGAZE_HAVE_GEGL
   shortcuts_foreach_global(roff_has_key_cb, c_roff);
#else
   /* Without GEGL the edit groups are left out of the help and the man
    * page, while their keys stay bound (to say why nothing happens): "["
    * is bound and not listed. The complete walk runs in the GEGL lanes. */
   (void)roff_has_key_cb;
   g_assert_null(strstr(c_roff, ".SS Edit panel\n"));
#endif
   for (const char *c_p = c_roff; (c_p = strchr(c_p, '\n')) != NULL; c_p++) {
      g_assert_true(c_p[1] != '\'' && (c_p[1] != '.' || c_p[2] == 'S' ||
                                       c_p[2] == 'T' || c_p[2] == 'B'));
   }
   g_free(c_roff);
}

static void
test_video_keys(void) {
#if GGAZE_HAVE_VIDEO
   static const struct {
      guint           u_key;
      GdkModifierType e_mods;
      const char     *c_action;
   } keys[] = {
      {GDK_KEY_space, 0, "win.video-play"},
      {GDK_KEY_M, GDK_SHIFT_MASK, "win.video-mute"},
      {GDK_KEY_p, 0, "win.video-autoplay"},
      {GDK_KEY_k, 0, "win.video-back"},
      {GDK_KEY_j, 0, "win.video-forward"},
      {GDK_KEY_K, GDK_SHIFT_MASK, "win.video-back-long"},
      {GDK_KEY_J, GDK_SHIFT_MASK, "win.video-forward-long"},
      {GDK_KEY_comma, 0, "win.video-prev-frame"},
      {GDK_KEY_period, 0, "win.video-next-frame"},
      {GDK_KEY_bracketleft, 0, "win.video-slower"},
      {GDK_KEY_bracketright, 0, "win.video-faster"},
      {GDK_KEY_backslash, 0, "win.video-reset-rate"},
      {GDK_KEY_s, GDK_CONTROL_MASK, "win.video-save"},
   };
   for (guint u = 0; u < G_N_ELEMENTS(keys); u++) {
      g_assert_cmpstr(shortcuts_mode_action(GGAZE_KEY_MODE_VIDEO, keys[u].u_key,
                                            keys[u].e_mods),
                      ==, keys[u].c_action);
      char *c_tip = shortcuts_tooltip_for_action(keys[u].c_action);
      g_assert_nonnull(c_tip);
      g_free(c_tip);
   }
   g_assert_null(shortcuts_mode_action(GGAZE_KEY_MODE_VIDEO, GDK_KEY_l, 0));
#else
   g_assert_null(shortcuts_title_for_action("win.video-play"));
#endif
   g_assert_cmpstr(shortcuts_global_action(GDK_KEY_comma, 0), ==,
                   "win.preferences");
}

int
main(int i_argc, char **c_argv) {
   g_test_init(&i_argc, &c_argv, NULL);
   g_log_set_always_fatal(G_LOG_LEVEL_ERROR | G_LOG_LEVEL_CRITICAL);
   g_test_add_func("/keymodes/video", test_video_keys);
   g_test_add_func("/keymodes/panel_card_keys", test_panel_card_keys);
   g_test_add_func("/keymodes/shift_on_non_printing_keys",
                   test_shift_on_non_printing_keys);
   g_test_add_func("/keymodes/panel_keys_are_scoped",
                   test_panel_keys_are_scoped);
   g_test_add_func("/keymodes/global_keys", test_global_keys);
   g_test_add_func("/keymodes/vertical_selection_aliases",
                   test_vertical_selection_aliases);
   g_test_add_func("/keymodes/edit_undo_keys", test_edit_undo_keys);
   g_test_add_func("/keymodes/crop_ops", test_crop_ops);
   g_test_add_func("/keymodes/straighten_ops", test_straighten_ops);
   g_test_add_func("/keymodes/key_labels", test_key_labels);
   g_test_add_func("/keymodes/hint_nbsp", test_hint_nbsp);
   g_test_add_func("/keymodes/hint_lines", test_hint_lines);
   g_test_add_func("/keymodes/button_keys_and_titles",
                   test_button_keys_and_titles);
   g_test_add_func("/keymodes/hint_preset_count", test_hint_preset_count);
   g_test_add_func("/keymodes/caps_lock", test_caps_lock);
   g_test_add_func("/keymodes/caps_lock_edit_undo", test_caps_lock_edit_undo);
   g_test_add_func("/keymodes/menu_labels", test_menu_labels);
   g_test_add_func("/keymodes/key_labels_one_notation",
                   test_key_labels_one_notation);
   g_test_add_func("/keymodes/key_gaps_closed", test_key_gaps_closed);
   g_test_add_func("/keymodes/man_page_keys_come_from_the_table",
                   test_man_page_keys_come_from_the_table);
   g_test_add_func("/keymodes/every_bound_key_is_documented",
                   test_every_bound_key_is_documented);
   return (g_test_run());
}
