/*:*
 * ggaze — searchable keyboard help and menu rows
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "search-list.h"

#include "hints.h"

/* Match each word as a subsequence, independently of word order. Keep
 * matches within a field so "ctrl" cannot span a title and an unrelated
 * key. All inputs are case-folded UTF-8. */
static gboolean
_contains(const char *c_text, const char *c_word) {
   while (*c_word && *c_text) {
      if (g_utf8_get_char(c_text) == g_utf8_get_char(c_word)) {
         c_word = g_utf8_next_char(c_word);
      }
      c_text = g_utf8_next_char(c_text);
   }
   return (*c_word == 0);
}

static gboolean
_matches(char **a_fields, char **a_words, gboolean b_include_context) {
   for (guint u = 0; a_words[u] != NULL; u++) {
      if ((!b_include_context || !_contains(a_fields[0], a_words[u])) &&
          !_contains(a_fields[1], a_words[u]) &&
          !_contains(a_fields[2], a_words[u])) {
         return (FALSE);
      }
   }
   return (TRUE);
}

/* Menu rows use the context field for longer descriptions. Allow these
 * only when no visible label or key matches. Otherwise even "fltr name"
 * can select Back before Filter by name. Help headings always count. */
static gboolean
_filter(GtkWidget *p_groups, char **a_words, gboolean b_descriptions) {
   gboolean b_any = FALSE;
   for (GtkWidget *p_group       = gtk_widget_get_first_child(p_groups);
        p_group != NULL; p_group = gtk_widget_get_next_sibling(p_group)) {
      gboolean b_show = FALSE;
      for (GtkWidget *p_row     = gtk_widget_get_first_child(p_group);
           p_row != NULL; p_row = gtk_widget_get_next_sibling(p_row)) {
         char **a_fields = g_object_get_data(G_OBJECT(p_row), "search-fields");
         if (a_fields != NULL) {
            gboolean b_match =
               !g_object_get_data(G_OBJECT(p_row), "inactive-mode") &&
               gtk_widget_get_sensitive(p_row) &&
               _matches(a_fields, a_words,
                        b_descriptions || !GTK_IS_BUTTON(p_row));
            gtk_widget_set_visible(p_row, b_match);
            b_show |= b_match;
         }
      }
      gtk_widget_set_visible(p_group, b_show);
      b_any |= b_show;
   }
   return (b_any);
}

static void
_changed_cb(GtkEditable *p_entry, gpointer p_data) {
   GtkWidget *p_groups = p_data;
   char      *c_query  = g_utf8_casefold(gtk_editable_get_text(p_entry), -1);
   char     **a_words  = g_strsplit_set(c_query, " \t", -1);
   gboolean   b_any =
      _filter(p_groups, a_words, FALSE) || _filter(p_groups, a_words, TRUE);
   g_strfreev(a_words);
   g_free(c_query);
   GtkWidget *p_scroll =
      gtk_widget_get_ancestor(p_groups, GTK_TYPE_SCROLLED_WINDOW);
   GtkAdjustment *p_adj =
      gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p_scroll));
   gtk_adjustment_set_value(p_adj, 0);
   gtk_widget_set_visible(gtk_widget_get_prev_sibling(p_scroll), !b_any);
}

GtkWidget *
search_list_new(GtkWidget *p_entry, GtkWidget *p_groups) {
   GtkWidget *p_box    = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   GtkWidget *p_empty  = gtk_label_new("No matches");
   GtkWidget *p_scroll = gtk_scrolled_window_new();
   gtk_widget_set_visible(p_empty, FALSE);
   gtk_widget_add_css_class(p_empty, "dim-label");
   gtk_widget_set_vexpand(p_scroll, TRUE);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(p_scroll),
                                  GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p_scroll), p_groups);
   gtk_box_append(GTK_BOX(p_box), p_entry);
   gtk_box_append(GTK_BOX(p_box), p_empty);
   gtk_box_append(GTK_BOX(p_box), p_scroll);
   /* An action may have become unavailable since the menu last opened,
    * even when the query stayed empty (e.g. moving from a clip to a photo). */
   g_signal_connect_object(p_entry, "map", G_CALLBACK(_changed_cb), p_groups,
                           0);
   g_signal_connect_object(p_entry, "changed", G_CALLBACK(_changed_cb),
                           p_groups, 0);
   return (p_box);
}

/* Menu buttons run their GtkActionable action after clicked. Drop the
 * grab first so dialogs and other popovers can take focus immediately. */
static void
_clicked_cb(GtkButton *p_button, gpointer p_data) {
   (void)p_data;
   GtkWidget *p_pop =
      gtk_widget_get_ancestor(GTK_WIDGET(p_button), GTK_TYPE_POPOVER);
   gtk_popover_popdown(GTK_POPOVER(p_pop));
}

GtkWidget *
search_list_row(const char *c_group, const char *c_title, const char *c_keys,
                const char *c_action) {
   GtkWidget *p_box   = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
   GtkWidget *p_title = gtk_label_new(c_title);
   gtk_widget_set_hexpand(p_title, TRUE);
   gtk_label_set_xalign(GTK_LABEL(p_title), 0);
   gtk_label_set_wrap(GTK_LABEL(p_title), TRUE);
   gtk_box_append(GTK_BOX(p_box), p_title);
   if (c_keys != NULL) {
      GtkWidget *p_keys = gtk_label_new(c_keys);
      gtk_widget_add_css_class(p_keys, "monospace");
      gtk_label_set_wrap(GTK_LABEL(p_keys), TRUE);
      gtk_label_set_xalign(GTK_LABEL(p_keys), 1);
      /* Explicit help always shows the keys. */
      if (c_action != NULL) {
         hints_bind(p_keys);
      }
      gtk_box_append(GTK_BOX(p_box), p_keys);
   }

   GtkWidget *p_row = p_box;
   if (c_action != NULL) {
      p_row = gtk_button_new();
      gtk_button_set_child(GTK_BUTTON(p_row), p_box);
      gtk_widget_add_css_class(p_row, "flat");
      gtk_actionable_set_action_name(GTK_ACTIONABLE(p_row), c_action);
      g_signal_connect(p_row, "clicked", G_CALLBACK(_clicked_cb), NULL);
   }
   gtk_widget_add_css_class(p_row, "ggaze-shortcut");
   char **a_fields = g_new0(char *, 4);
   a_fields[0]     = g_utf8_casefold(c_group, -1);
   a_fields[1]     = g_utf8_casefold(c_title, -1);
   a_fields[2]     = g_utf8_casefold(c_keys != NULL ? c_keys : "", -1);
   g_object_set_data_full(G_OBJECT(p_row), "search-fields", a_fields,
                          (GDestroyNotify)g_strfreev);
   return (p_row);
}

void
search_list_row_keys(GtkWidget *p_row, const char *c_keys) {
   /* A row with no keys in the active mode must stay out of searches. */
   g_object_set_data(G_OBJECT(p_row), "inactive-mode",
                     GINT_TO_POINTER(c_keys == NULL));
   if (c_keys != NULL) {
      GtkWidget *p_box   = gtk_button_get_child(GTK_BUTTON(p_row));
      GtkLabel  *p_label = GTK_LABEL(gtk_widget_get_last_child(p_box));
      if (!g_str_equal(gtk_label_get_text(p_label), c_keys)) {
         gtk_label_set_text(p_label, c_keys);
         char **a_fields = g_object_get_data(G_OBJECT(p_row), "search-fields");
         g_free(a_fields[2]);
         a_fields[2] = g_utf8_casefold(c_keys, -1);
      }
   }
}
