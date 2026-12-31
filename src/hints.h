#ifndef GGAZE_HINTS_H
#define GGAZE_HINTS_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* Main-thread UI helpers. Bind only the instructional part of a control.
 * Actions, values, failure messages and explicit help remain accessible. */
gboolean hints_enabled(void);
void     hints_toggle(void);
void     hints_bind(GtkWidget *p_widget);
/* Bind a string property. Both strings are copied. */
void hints_bind_text(GtkWidget *p_widget, const char *c_property,
                     const char *c_full, const char *c_quiet);

G_END_DECLS

#endif
