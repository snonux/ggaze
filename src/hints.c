/*:*
 * ggaze — live visibility of optional keyboard hints
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "hints.h"

#include "settings.h"

/* A single settings object shared by the widgets on this display, even
 * those built before they have a window. GSettings bindings disconnect
 * themselves when their widget dies. No tree walks through a large grid. */
static GSettings *
_hint_settings(void) {
   GObject   *p_display  = G_OBJECT(gdk_display_get_default());
   GSettings *p_settings = g_object_get_data(p_display, "ggaze-hint-settings");
   if (p_settings == NULL) {
      p_settings = g_settings_new(GGAZE_SETTINGS_SCHEMA_ID);
      g_object_set_data_full(p_display, "ggaze-hint-settings", p_settings,
                             g_object_unref);
   }
   return (p_settings);
}

gboolean
hints_enabled(void) {
   return (g_settings_get_boolean(_hint_settings(), "show-hints"));
}

void
hints_toggle(void) {
   g_settings_set_boolean(_hint_settings(), "show-hints", !hints_enabled());
}

#define HINT_BIND_FLAGS (G_SETTINGS_BIND_GET | G_SETTINGS_BIND_NO_SENSITIVITY)

void
hints_bind(GtkWidget *p_widget) {
   g_settings_bind(_hint_settings(), "show-hints", p_widget, "visible",
                   HINT_BIND_FLAGS);
}

static gboolean
_hint_text(GValue *p_value, GVariant *p_enabled, gpointer p_data) {
   char **a_labels = p_data;
   g_value_set_string(p_value,
                      a_labels[g_variant_get_boolean(p_enabled) ? 0 : 1]);
   return (TRUE);
}

void
hints_bind_text(GtkWidget *p_widget, const char *c_property, const char *c_full,
                const char *c_quiet) {
   char **a_labels = g_new0(char *, 3);
   a_labels[0]     = g_strdup(c_full != NULL ? c_full : "");
   a_labels[1]     = g_strdup(c_quiet);
   g_settings_bind_with_mapping(_hint_settings(), "show-hints", p_widget,
                                c_property, HINT_BIND_FLAGS, _hint_text, NULL,
                                a_labels, (GDestroyNotify)g_strfreev);
}
