/*:*
 * ggaze — edit side-panel widget construction
 *
 * See enhance-ui.h. Pure widget building: no state, no signals, no GEGL.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/
#include "enhance-ui.h"

#include <adwaita.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <string.h>

#include "enhancer.h"
#include "hints.h"
#include "popup_list.h"
#include "shortcuts.h"

/* The box every thumbnail (the Original's and each card's) is drawn in.
 * Small on purpose: the cards are ROWS, so the eight built-ins fit a 800 px
 * tall window without scrolling, and the picture only has to say "warmer" or
 * "more contrast" next to its neighbours -- the large view shows the real
 * thing. */
#define _THUMB_W 60
#define _THUMB_H 40

/* Natural width cap, in characters, for every ellipsizing label in the
 * panel. Without it a long state line or file name is what sizes the
 * panel -- it grew past its width the moment "Unsaved ..." appeared and
 * pushed the viewer aside. With it the labels ellipsize inside the width
 * the panel asked for. */
#define _LABEL_MAX_CHARS 24

/* A one-line label, left-aligned, ellipsized (e_mode) within the panel. */
static GtkWidget *
_line_label(const char *c_text, PangoEllipsizeMode e_mode) {
   GtkWidget *p_lbl = gtk_label_new(c_text);
   gtk_label_set_xalign(GTK_LABEL(p_lbl), 0.0f);
   gtk_label_set_ellipsize(GTK_LABEL(p_lbl), e_mode);
   gtk_label_set_max_width_chars(GTK_LABEL(p_lbl), _LABEL_MAX_CHARS);
   return (p_lbl);
}

/* A section heading ("Presets", "Transform"). */
static GtkWidget *
_section_label(const char *c_text) {
   GtkWidget *p_lbl = gtk_label_new(c_text);
   gtk_label_set_xalign(GTK_LABEL(p_lbl), 0.0f);
   gtk_widget_add_css_class(p_lbl, "caption-heading");
   gtk_widget_add_css_class(p_lbl, "dim-label");
   gtk_widget_set_margin_top(p_lbl, 4);
   return (p_lbl);
}

/* The key a button fires, as a small dim badge (from shortcuts.c's
 * table). */
static GtkWidget *
_key_badge(const char *c_keys) {
   GtkWidget *p_key = gtk_label_new(c_keys);
   hints_bind(p_key);
   gtk_widget_add_css_class(p_key, GGAZE_ENHANCE_KEY_CLASS);
   gtk_widget_add_css_class(p_key, "dim-label");
   return (p_key);
}

/* A fixed _THUMB_W x _THUMB_H box around a GtkPicture (*p_pic_out). A
 * GtkPicture asks for its paintable's full size (the previews are up to
 * 512 px), which would size the whole panel; the two clamps cap that
 * request in both directions, and the size request keeps the box from
 * collapsing before the thumbnail arrives from its worker. CONTAIN keeps
 * the image's aspect inside the box. */
static GtkWidget *
_thumb_box(GtkWidget **p_pic_out) {
   GtkWidget *p_pic = gtk_picture_new();
   gtk_picture_set_content_fit(GTK_PICTURE(p_pic), GTK_CONTENT_FIT_CONTAIN);
   gtk_picture_set_can_shrink(GTK_PICTURE(p_pic), TRUE);
   GtkWidget *p_tall = adw_clamp_new();
   gtk_orientable_set_orientation(GTK_ORIENTABLE(p_tall),
                                  GTK_ORIENTATION_VERTICAL);
   adw_clamp_set_maximum_size(ADW_CLAMP(p_tall), _THUMB_H);
   adw_clamp_set_tightening_threshold(ADW_CLAMP(p_tall), _THUMB_H);
   adw_clamp_set_child(ADW_CLAMP(p_tall), p_pic);
   GtkWidget *p_wide = adw_clamp_new();
   adw_clamp_set_maximum_size(ADW_CLAMP(p_wide), _THUMB_W);
   adw_clamp_set_tightening_threshold(ADW_CLAMP(p_wide), _THUMB_W);
   adw_clamp_set_child(ADW_CLAMP(p_wide), p_tall);
   gtk_widget_set_size_request(p_wide, _THUMB_W, _THUMB_H);
   gtk_widget_set_valign(p_wide, GTK_ALIGN_CENTER);
   *p_pic_out = p_pic;
   return (p_wide);
}

/* A tunable card's strength label: small, dim, right of the name; the
 * caller writes the value in (enhance_ui_set_strength). */
static GtkWidget *
_value_label(void) {
   GtkWidget *p_value = gtk_label_new(NULL);
   gtk_widget_add_css_class(p_value, "caption");
   gtk_widget_add_css_class(p_value, "numeric");
   gtk_widget_add_css_class(p_value, GGAZE_ENHANCE_VALUE_CLASS);
   return (p_value);
}

/* The card's name: "1  Auto-fix" on a row a digit reaches, the name alone
 * past them (ai2) -- a user preset in row 9 must not show "9", which no
 * key toggles (and popup_list's labels go on to 0 and letters). Caller
 * frees. */
static char *
_card_label(guint u_idx, const char *c_name) {
   if (u_idx < GGAZE_ENHANCE_DIGIT_PRESETS) {
      return (popup_list_row_label(u_idx, c_name));
   }
   return (g_strdup(c_name != NULL ? c_name : "(unnamed)"));
}

/* One preset card (idx u_idx): a row -- the thumbnail (thumbnail mode),
 * "1  Auto-fix" (_card_label), the strength label of a tunable preset
 * (*p_value_out, else NULL), and a check mark that the "ggaze-enhance-on" class
 * shows (window.c's CSS) along with the highlight, so on / off reads at a
 * glance and needs no state here. Not focusable -- see the header: a focused
 * button activates on Space, which is hold-to-compare. */
static GtkWidget *
_build_preset_card(guint u_idx, const EnhancerPreset *p_pr,
                   gboolean b_thumbnail, gboolean b_on, GtkWidget **p_pic_out,
                   GtkWidget **p_value_out) {
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   *p_pic_out       = NULL;
   *p_value_out     = NULL;
   if (b_thumbnail) {
      gtk_box_append(GTK_BOX(p_row), _thumb_box(p_pic_out));
   }
   char      *c_lbl   = _card_label(u_idx, p_pr->c_name);
   GtkWidget *p_label = _line_label(c_lbl, PANGO_ELLIPSIZE_END);
   if (u_idx < GGAZE_ENHANCE_DIGIT_PRESETS) {
      hints_bind_text(p_label, "label", c_lbl,
                      p_pr->c_name != NULL ? p_pr->c_name : "(unnamed)");
   }
   g_free(c_lbl);
   gtk_widget_set_hexpand(p_label, TRUE);
   gtk_box_append(GTK_BOX(p_row), p_label);
   if (u_idx >= GGAZE_ENHANCE_DIGIT_PRESETS) {
      gtk_box_append(GTK_BOX(p_row), _key_badge("j/k · Enter"));
   }
   if (p_pr->b_tunable) {
      *p_value_out = _value_label();
      gtk_box_append(GTK_BOX(p_row), *p_value_out);
   }
   GtkWidget *p_check = gtk_image_new_from_icon_name("object-select-symbolic");
   gtk_widget_add_css_class(p_check, GGAZE_ENHANCE_CHECK_CLASS);
   gtk_box_append(GTK_BOX(p_row), p_check);
   GtkWidget *p_btn = gtk_button_new();
   gtk_button_set_child(GTK_BUTTON(p_btn), p_row);
   gtk_widget_set_can_focus(p_btn, FALSE);
   gtk_widget_add_css_class(p_btn, GGAZE_ENHANCE_CARD_CLASS);
   g_object_set_data(G_OBJECT(p_btn), "idx", GINT_TO_POINTER((gint)u_idx));
   if (b_on) {
      gtk_widget_add_css_class(p_btn, "ggaze-enhance-on");
   }
   return (p_btn);
}

/* Take the wheel away from a slider: GtkRange answers scroll events with
 * its own GtkEventControllerScroll, so a wheel turned over the selected
 * card's slider moved the strength instead of scrolling the cards' list
 * -- a mouse user scrolling down the panel tuned a preset in passing.
 * With that controller switched off (GTK_PHASE_NONE) the event bubbles
 * on to the scrolled window like one over any other card. The slider is
 * dragged or clicked; h / l are its keys. */
static void
_scale_ignore_scroll(GtkWidget *p_scale) {
   GListModel *p_ctrls = gtk_widget_observe_controllers(p_scale);
   guint       u_n     = g_list_model_get_n_items(p_ctrls);
   for (guint u = 0; u < u_n; u++) {
      GObject *p_c = g_list_model_get_item(p_ctrls, u);
      if (GTK_IS_EVENT_CONTROLLER_SCROLL(p_c)) {
         gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(p_c),
                                                    GTK_PHASE_NONE);
      }
      g_object_unref(p_c);
   }
   g_object_unref(p_ctrls);
}

/* The strength slider of a tunable preset (idx u_idx): its own range and
 * step, a tick at the default (where x brings it back), no value drawn
 * (the card's label has it). Built hidden -- the caller shows the selected
 * card's -- not focusable, like every panel control (Space compares;
 * h / l are its keys), and deaf to the wheel (_scale_ignore_scroll). */
static GtkWidget *
_build_scale(guint u_idx, const PresetStrength *p_s) {
   GtkWidget *p_scale = gtk_scale_new_with_range(
      GTK_ORIENTATION_HORIZONTAL, p_s->d_min, p_s->d_max, p_s->d_step);
   gtk_scale_set_draw_value(GTK_SCALE(p_scale), FALSE);
   gtk_scale_add_mark(GTK_SCALE(p_scale), p_s->d_default, GTK_POS_BOTTOM, NULL);
   gtk_range_set_value(GTK_RANGE(p_scale), p_s->d_default);
   gtk_widget_set_can_focus(p_scale, FALSE);
   gtk_widget_set_focusable(p_scale, FALSE);
   gtk_widget_add_css_class(p_scale, GGAZE_ENHANCE_SCALE_CLASS);
   gtk_widget_set_visible(p_scale, FALSE);
   _scale_ignore_scroll(p_scale);
   g_object_set_data(G_OBJECT(p_scale), "idx", GINT_TO_POINTER((gint)u_idx));
   return (p_scale);
}

/* The Original reference: the untouched image as the cards see it, to
 * compare against -- a small thumbnail beside "Original" and how to see it
 * large. Not a button (no frame, dim text), so it never reads as one more
 * preset: reverting is x / the Revert button. */
static GtkWidget *
_build_original(gboolean b_thumbnail, GtkWidget **p_pic_out) {
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   *p_pic_out       = NULL;
   if (b_thumbnail) {
      gtk_box_append(GTK_BOX(p_row), _thumb_box(p_pic_out));
   }
   GtkWidget *p_text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   gtk_widget_set_valign(p_text, GTK_ALIGN_CENTER);
   gtk_box_append(GTK_BOX(p_text),
                  _line_label("Original", PANGO_ELLIPSIZE_END));
   GtkWidget *p_hint = _line_label("Hold here or Space", PANGO_ELLIPSIZE_END);
   hints_bind_text(p_hint, "label", "Hold here or Space", "Hold here");
   gtk_widget_add_css_class(p_hint, "caption");
   gtk_box_append(GTK_BOX(p_text), p_hint);
   gtk_box_append(GTK_BOX(p_row), p_text);
   gtk_widget_add_css_class(p_row, "dim-label");
   gtk_widget_add_css_class(p_row, GGAZE_ENHANCE_ORIGINAL_CLASS);
   gtk_widget_set_cursor_from_name(p_row, "pointer");
   hints_bind_text(p_row, "tooltip-text",
                   "Hold here or hold Space to compare with the original",
                   "Hold here to compare with the original");
   return (p_row);
}

/* Append one ROW per preset (every row the mask reaches) to p_box: its
 * card and, for a tunable one, its (hidden) slider under it, in a box of
 * their own so that scrolling the row into view brings the slider along.
 * Each is recorded in p_out. */
static void
_build_cards(GtkWidget *p_box, const GPtrArray *p_presets, guint32 u_mask,
             gboolean b_thumbnails, EnhanceUIWidgets *p_out) {
   guint u_n = p_presets != NULL ? p_presets->len : 0;
   if (u_n > G_N_ELEMENTS(p_out->p_btns)) {
      u_n = G_N_ELEMENTS(p_out->p_btns); /* a bit of the mask per row */
   }
   for (guint i = 0; i < u_n; i++) {
      const EnhancerPreset *p_pr = g_ptr_array_index((GPtrArray *)p_presets, i);
      GtkWidget            *p_row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
      p_out->p_rows[i]            = p_row;
      p_out->p_btns[i]            = _build_preset_card(
         i, p_pr, b_thumbnails, (u_mask & GGAZE_ENHANCE_BIT(i)) != 0,
         &p_out->p_pics[i], &p_out->p_values[i]);
      gtk_box_append(GTK_BOX(p_row), p_out->p_btns[i]);
      if (p_pr->b_tunable) {
         p_out->p_scales[i] = _build_scale(i, &p_pr->t_strength);
         gtk_box_append(GTK_BOX(p_row), p_out->p_scales[i]);
      }
      gtk_box_append(GTK_BOX(p_box), p_row);
   }
   p_out->u_n_presets = u_n;
}

/* A non-focusable button on c_action holding p_child, with c_tip as its
 * tooltip -- or, when that is NULL, the table's title + keys, like the
 * header bar's buttons. */
static GtkWidget *
_actionable(const char *c_action, GtkWidget *p_child, const char *c_tip) {
   GtkWidget *p_btn = gtk_button_new();
   gtk_button_set_child(GTK_BUTTON(p_btn), p_child);
   gtk_actionable_set_action_name(GTK_ACTIONABLE(p_btn), c_action);
   char *c_own =
      c_tip == NULL ? shortcuts_tooltip_for_action(c_action) : g_strdup(c_tip);
   hints_bind_text(p_btn, "tooltip-text", c_own,
                   c_tip == NULL ? shortcuts_label_for_action(c_action)
                                 : "Close");
   g_free(c_own);
   gtk_widget_set_can_focus(p_btn, FALSE);
   return (p_btn);
}

/* The content of an action button: an icon, an optional label (NULL: the
 * icon alone), then the key badge. c_keys comes from shortcuts.c's
 * table. */
static GtkWidget *
_button_content(const char *c_icon, const char *c_label, const char *c_keys,
                GtkWidget **pp_label) {
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_append(GTK_BOX(p_row), gtk_image_new_from_icon_name(c_icon));
   if (c_label != NULL) {
      GtkWidget *p_lbl = _line_label(c_label, PANGO_ELLIPSIZE_END);
      if (pp_label != NULL) {
         *pp_label = p_lbl;
      }
      gtk_widget_set_hexpand(p_lbl, TRUE);
      gtk_box_append(GTK_BOX(p_row), p_lbl);
   } else {
      gtk_widget_set_halign(p_row, GTK_ALIGN_CENTER);
   }
   gtk_box_append(GTK_BOX(p_row), _key_badge(c_keys));
   return (p_row);
}

/* A button on c_action showing an icon, c_label (nullable) and the keys
 * the hint bars list for the action. */
static GtkWidget *
_action_button(const char *c_icon, const char *c_label, const char *c_action) {
   char      *c_keys = shortcuts_hint_keys_for_action(c_action);
   GtkWidget *p_btn  = _actionable(
      c_action, _button_content(c_icon, c_label, c_keys, NULL), NULL);
   g_free(c_keys);
   return (p_btn);
}

/* The Transform section: one row of four compact icon buttons -- crop,
 * straighten, the two quarter turns -- each with its key badge and the
 * table's description as its tooltip. */
static void
_build_transform(GtkWidget *p_box) {
   gtk_box_append(GTK_BOX(p_box), _section_label("Transform"));
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
   gtk_box_set_homogeneous(GTK_BOX(p_row), TRUE);
   gtk_box_append(GTK_BOX(p_row),
                  _action_button("edit-cut-symbolic", NULL, "win.crop"));
   gtk_box_append(GTK_BOX(p_row), _action_button("rotation-allowed-symbolic",
                                                 NULL, "win.straighten"));
   gtk_box_append(GTK_BOX(p_row), _action_button("object-rotate-left-symbolic",
                                                 NULL, "win.rotate-ccw"));
   gtk_box_append(GTK_BOX(p_row), _action_button("object-rotate-right-symbolic",
                                                 NULL, "win.rotate-cw"));
   gtk_box_append(GTK_BOX(p_box), p_row);
}

/* The Save button: its key row over the name of the file it will write. */
static GtkWidget *
_build_save(EnhanceUIWidgets *p_out) {
   char      *c_keys = shortcuts_hint_keys_for_action("win.enhance-save");
   GtkWidget *p_col  = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   gtk_box_append(GTK_BOX(p_col), _button_content("document-save-symbolic",
                                                  "Save", c_keys, NULL));
   g_free(c_keys);
   GtkWidget *p_target = _line_label(NULL, PANGO_ELLIPSIZE_MIDDLE);
   gtk_widget_add_css_class(p_target, "caption");
   gtk_box_append(GTK_BOX(p_col), p_target);
   GtkWidget *p_btn = _actionable("win.enhance-save", p_col, NULL);
   gtk_widget_add_css_class(p_btn, "suggested-action");
   gtk_widget_set_hexpand(p_btn, TRUE);
   p_out->p_save_btn    = p_btn;
   p_out->p_save_target = p_target;
   return (p_btn);
}

/* Undo and Redo (7i2) side by side, the same width, each with its key.
 * Built insensitive: a fresh panel's controller says when there is
 * something to step through. */
static GtkWidget *
_build_history(EnhanceUIWidgets *p_out) {
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
   gtk_box_set_homogeneous(GTK_BOX(p_row), TRUE);
   p_out->p_undo_btn =
      _action_button("edit-undo-symbolic", "Undo", "win.edit-undo");
   p_out->p_redo_btn =
      _action_button("edit-redo-symbolic", "Redo", "win.edit-redo");
   gtk_widget_set_sensitive(p_out->p_undo_btn, FALSE);
   gtk_widget_set_sensitive(p_out->p_redo_btn, FALSE);
   gtk_box_append(GTK_BOX(p_row), p_out->p_undo_btn);
   gtk_box_append(GTK_BOX(p_row), p_out->p_redo_btn);
   return (p_row);
}

/* The Actions: the one-line save state, then Save and Revert side by
 * side, then Undo / Redo. Pinned below the card scroller: "how do I keep
 * (or drop, or step back from) this" must never be what scrolled away.
 * Revert shows a "revert" icon now that the undo arrow is Undo's. */
static void
_build_actions(GtkWidget *p_box, EnhanceUIWidgets *p_out) {
   GtkWidget *p_state = _line_label(NULL, PANGO_ELLIPSIZE_MIDDLE);
   gtk_widget_set_margin_top(p_state, 4);
   gtk_box_append(GTK_BOX(p_box), p_state);
   p_out->p_state   = p_state;
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
   gtk_box_append(GTK_BOX(p_row), _build_save(p_out));
   char      *c_keys    = shortcuts_hint_keys_for_action("win.edit-revert");
   GtkWidget *p_content = _button_content("document-revert-symbolic", "Revert",
                                          c_keys, &p_out->p_revert_label);
   g_free(c_keys);
   gtk_box_append(GTK_BOX(p_row),
                  _actionable("win.edit-revert", p_content, NULL));
   gtk_box_append(GTK_BOX(p_box), p_row);
   GtkWidget *p_as = _action_button("document-save-as-symbolic", "Save As…",
                                    "win.enhance-save-as");
   gtk_box_append(GTK_BOX(p_box), p_as);
   g_object_bind_property(p_out->p_save_btn, "sensitive", p_as, "sensitive",
                          G_BINDING_SYNC_CREATE);
   gtk_box_append(GTK_BOX(p_box), _build_history(p_out));
}

/* The title row: "Edit" (the window title already names the file) and the
 * close button, flat, showing both its keys -- `a` (the same action) and
 * Esc (win.back, which closes the panel first). */
static GtkWidget *
_build_title_row(void) {
   GtkWidget *p_row   = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   GtkWidget *p_title = gtk_label_new("Edit");
   gtk_label_set_xalign(GTK_LABEL(p_title), 0.0f);
   gtk_widget_add_css_class(p_title, "title-4");
   gtk_widget_set_hexpand(p_title, TRUE);
   gtk_box_append(GTK_BOX(p_row), p_title);
   char *c_close =
      shortcuts_hint_keys(GGAZE_KEY_MODE_PANEL, SHORTCUTS_HINT_CLOSE);
   GtkWidget *p_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_append(GTK_BOX(p_content), _key_badge(c_close));
   gtk_box_append(GTK_BOX(p_content),
                  gtk_image_new_from_icon_name("window-close-symbolic"));
   char *c_tip = g_strdup_printf("Close (%s)", c_close);
   gtk_box_append(GTK_BOX(p_row), _actionable("win.enhance", p_content, c_tip));
   gtk_widget_add_css_class(gtk_widget_get_last_child(p_row), "flat");
   g_free(c_tip);
   g_free(c_close);
   return (p_row);
}

/* The panel root: a narrow vertical column with the panel's margins. */
static GtkWidget *
_panel_root(void) {
   GtkWidget *p_panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_widget_set_margin_start(p_panel, 8);
   gtk_widget_set_margin_end(p_panel, 8);
   gtk_widget_set_margin_top(p_panel, 6);
   gtk_widget_set_margin_bottom(p_panel, 8);
   gtk_widget_set_size_request(p_panel, GGAZE_ENHANCE_PANEL_WIDTH, -1);
   gtk_widget_set_hexpand(p_panel, FALSE);
   gtk_widget_set_vexpand(p_panel, TRUE);
   gtk_widget_add_css_class(p_panel, GGAZE_ENHANCE_PANEL_CLASS);
   return (p_panel);
}

/* The preset cards in a vertical scroller as tall as the cards when there
 * is room (propagate-natural-height) and shorter when there is not: the
 * eight built-in rows fit an 800 px window, but user presets (ai2: every
 * one of them is a row) or a short window can outgrow it, and then the
 * cards scroll rather than the tools and the save below them. Nothing
 * expands, so the sections stay packed together at the top and any spare
 * height is left below them. */
static GtkWidget *
_build_card_scroller(const GPtrArray *p_presets, guint32 u_mask,
                     gboolean b_thumbnails, EnhanceUIWidgets *p_out) {
   GtkWidget *p_cards = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   _build_cards(p_cards, p_presets, u_mask, b_thumbnails, p_out);
   GtkWidget *p_scroll = gtk_scrolled_window_new();
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(p_scroll),
                                  GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_scrolled_window_set_propagate_natural_height(
      GTK_SCROLLED_WINDOW(p_scroll), TRUE);
   gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p_scroll), p_cards);
   p_out->p_scroll = p_scroll;
   return (p_scroll);
}

GtkWidget *
enhance_ui_build_panel(const GPtrArray *p_presets, guint32 u_mask,
                       gboolean b_thumbnails, EnhanceUIWidgets *p_out) {
   g_return_val_if_fail(p_out != NULL, NULL);
   memset(p_out, 0, sizeof(*p_out)); /* label-only mode leaves pics NULL */
   GtkWidget *p_panel = _panel_root();
   gtk_box_append(GTK_BOX(p_panel), _build_title_row());
   p_out->p_original = _build_original(b_thumbnails, &p_out->p_original_pic);
   gtk_box_append(GTK_BOX(p_panel), p_out->p_original);
   gtk_box_append(GTK_BOX(p_panel), _section_label("Presets"));
   gtk_box_append(GTK_BOX(p_panel),
                  _build_card_scroller(p_presets, u_mask, b_thumbnails, p_out));
   _build_transform(p_panel);
   _build_actions(p_panel, p_out);
   p_out->p_panel = p_panel;
   return (p_panel);
}

void
enhance_ui_set_save_state(GtkWidget *p_state, GtkWidget *p_save_btn,
                          gboolean b_active, gboolean b_saved,
                          const char *c_saved, const char *c_saving,
                          gboolean b_rendering) {
   g_return_if_fail(GTK_IS_LABEL(p_state));
   char *c_text = NULL;
   if (c_saving != NULL) {
      /* First: for as long as it runs the export is the news, whatever
       * the edit has become meanwhile (2o4). */
      c_text = g_strdup_printf("Saving %s…", c_saving);
   } else if (!b_active) {
      c_text = g_strdup("No edits yet");
   } else if (b_saved) {
      c_text = c_saved != NULL ? g_strdup_printf("Saved as %s", c_saved)
                               : g_strdup("Saved");
   } else {
      c_text = g_strdup("Unsaved edits");
   }
   if (b_rendering) {
      char *c_busy = g_strconcat(c_text, " · rendering…", NULL);
      g_free(c_text);
      c_text = c_busy;
   }
   gtk_label_set_text(GTK_LABEL(p_state), c_text);
   gtk_widget_set_tooltip_text(p_state, c_text); /* when it is ellipsized */
   g_free(c_text);
   if (p_save_btn != NULL) {
      gtk_widget_set_sensitive(p_save_btn, b_active);
   }
}

/* The row's bounds are read against the viewport the scroller wraps the
 * cards in, which moves its child by the scroll offset: a row above the
 * view has a negative y, one below it a y past the page. */
void
enhance_ui_scroll_to_row(GtkWidget *p_scroll, GtkWidget *p_row) {
   if (!GTK_IS_SCROLLED_WINDOW(p_scroll) || p_row == NULL) {
      return;
   }
   GtkWidget *p_view =
      gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(p_scroll));
   graphene_rect_t r_row;
   if (p_view == NULL || !gtk_widget_compute_bounds(p_row, p_view, &r_row)) {
      return;
   }
   GtkAdjustment *p_adj =
      gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p_scroll));
   gdouble d_value  = gtk_adjustment_get_value(p_adj);
   gdouble d_page   = gtk_adjustment_get_page_size(p_adj);
   gdouble d_top    = d_value + r_row.origin.y;
   gdouble d_bottom = d_top + r_row.size.height;
   if (d_top < d_value) {
      gtk_adjustment_set_value(p_adj, d_top);
   } else if (d_bottom > d_value + d_page) {
      gtk_adjustment_set_value(p_adj, MIN(d_top, d_bottom - d_page));
   }
}

void
enhance_ui_set_save_target(GtkWidget *p_target, const char *c_name) {
   g_return_if_fail(GTK_IS_LABEL(p_target));
   char *c_text = c_name != NULL ? g_strdup_printf("Replace %s", c_name)
                                 : g_strdup("Save As…");
   gtk_label_set_text(GTK_LABEL(p_target), c_text);
   /* The label middle-ellipsizes a long name; the tooltip has all of it. */
   gtk_widget_set_tooltip_text(p_target, c_name);
   g_free(c_text);
}

void
enhance_ui_set_strength(GtkWidget *p_value, GtkWidget *p_scale,
                        const PresetStrength *p_s, gdouble d_value) {
   g_return_if_fail(p_s != NULL);
   if (p_value != NULL) {
      char *c_text = preset_strength_label(p_s, d_value);
      gtk_label_set_text(GTK_LABEL(p_value), c_text);
      g_free(c_text);
   }
   if (p_scale != NULL) {
      gtk_range_set_value(GTK_RANGE(p_scale), d_value);
   }
}
