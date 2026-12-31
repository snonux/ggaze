/*:*
 * ggaze — searchable keyboard help and menu rows
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#ifndef GGAZE_SEARCH_LIST_H
#define GGAZE_SEARCH_LIST_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* p_groups is a vertical box of sections. Each section holds rows from
 * search_list_row plus an optional heading or separator. The returned
 * widget owns p_entry and p_groups. */
GtkWidget *search_list_new(GtkWidget *p_entry, GtkWidget *p_groups);
/* The first argument is the section heading for help, or the longer
 * action description for fallback matches in the menu. */
GtkWidget *search_list_row(const char *c_group, const char *c_title,
                           const char *c_keys, const char *c_action);

/* Update both the key badge and the index before filtering a menu.
 * NULL omits this action until the next mode change. */
void search_list_row_keys(GtkWidget *p_row, const char *c_keys);

G_END_DECLS

#endif /* GGAZE_SEARCH_LIST_H */
