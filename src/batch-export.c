/*:*
 * ggaze — export selected JPEG or RAW photos one at a time
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "batch-export.h"

#include <gtk/gtk.h>

#include "enhancer-gegl.h"
#include "hints.h"
#include "loader/loader.h"
#include "navigator.h"
#include "texturecache.h"

/* Owned by the dialog. Each export holds the dialog and application
 * until its callback runs. No worker accesses a widget or the navigator. */
typedef struct {
   GtkWindow      *p_dialog;
   GtkLabel       *p_label;
   GtkProgressBar *p_bar;
   GtkWidget      *p_start;
   GtkWidget      *p_save_as;
   EnhanceCtrl    *p_ctrl; /* borrowed while the transient parent is live */
   TextureStamp   *p_stamps;
   gboolean        b_replace;
   GtkButton      *p_cancel;
   GtkCheckButton *p_apply;
   GApplication   *p_app;
   GPtrArray      *p_files;
   GPtrArray      *p_presets;
   guint32         u_mask;
   guint           u_done;
   guint           u_failed;
   char           *c_error;
   gboolean        b_busy;
   gboolean        b_stop;
} BatchExport;

static void _next(BatchExport *p_batch);

static void
_batch_export_delete(gpointer p_data) {
   BatchExport *p_batch = p_data;
   g_free(p_batch->p_stamps);
   g_ptr_array_unref(p_batch->p_files);
   g_ptr_array_unref(p_batch->p_presets);
   g_free(p_batch->c_error);
   g_clear_object(&p_batch->p_app);
   g_free(p_batch);
}

static void
_set_label(BatchExport *p_batch, char *c_text) {
   gtk_label_set_text(p_batch->p_label, c_text);
   g_free(c_text);
}

static void
_failed(BatchExport *p_batch, GFile *p_src, const char *c_reason) {
   p_batch->u_failed++;
   if (p_batch->c_error == NULL) {
      char *c_name     = g_filename_display_basename(g_file_peek_path(p_src));
      p_batch->c_error = g_strdup_printf("%s — %s", c_name, c_reason);
      g_free(c_name);
   }
}

static void
_finished(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   BatchExport *p_batch = p_data;
   GError      *p_err   = NULL;
   if (!enhancer_export_chain_finish(p_res, &p_err)) {
      _failed(p_batch, G_FILE(p_src), p_err->message);
      g_clear_error(&p_err);
   } else if (p_batch->b_replace &&
              gtk_window_get_transient_for(p_batch->p_dialog) != NULL) {
      enhance_ctrl_replaced(p_batch->p_ctrl, G_FILE(p_src), TRUE);
   }
   p_batch->u_done++;
   /* A forced parent destroy can tear down the child widgets even with
    * our reference to the toplevel. Do not start another export then. */
   if (gtk_widget_get_visible(GTK_WIDGET(p_batch->p_dialog))) {
      _next(p_batch);
   }
   if (p_batch->p_app != NULL) {
      g_application_release(p_batch->p_app);
   }
   g_object_unref(p_batch->p_dialog);
}

static void
_complete(BatchExport *p_batch) {
   guint u_total   = p_batch->p_files->len;
   p_batch->b_busy = FALSE;
   gtk_progress_bar_set_fraction(p_batch->p_bar,
                                 (double)p_batch->u_done / u_total);
   _set_label(p_batch, g_strdup_printf(
                          "Saved %u of %u JPEGs · %u failed · %u remaining%s%s",
                          p_batch->u_done - p_batch->u_failed, u_total,
                          p_batch->u_failed, u_total - p_batch->u_done,
                          p_batch->c_error ? "\n" : "",
                          p_batch->c_error ? p_batch->c_error : ""));
   gtk_button_set_label(p_batch->p_cancel,
                        hints_enabled() ? "Close (Esc)" : "Close");
   gtk_widget_set_sensitive(GTK_WIDGET(p_batch->p_cancel), TRUE);
   gtk_widget_grab_focus(GTK_WIDGET(p_batch->p_cancel));
}

static void
_next(BatchExport *p_batch) {
   guint u_total = p_batch->p_files->len;
   while (!p_batch->b_stop && p_batch->u_done < u_total) {
      GFile *p_src = g_ptr_array_index(p_batch->p_files, p_batch->u_done);
      if (p_batch->b_replace &&
          !texturecache_stamp_matches(p_src,
                                      &p_batch->p_stamps[p_batch->u_done])) {
         _failed(p_batch, p_src, "Original changed since selection");
         p_batch->u_done++;
         continue;
      }
      GFile *p_out = p_batch->b_replace ? g_object_ref(p_src)
                                        : enhancer_export_reserve_dest(p_src);
      if (p_out == NULL) {
         _failed(p_batch, p_src, "No available output name");
         p_batch->u_done++;
         continue;
      }
      char *c_name = g_filename_display_basename(g_file_peek_path(p_out));
      _set_label(p_batch,
                 g_strdup_printf("Exporting %u of %u\n%s", p_batch->u_done + 1,
                                 u_total, c_name));
      g_free(c_name);
      gtk_progress_bar_set_fraction(p_batch->p_bar,
                                    (double)p_batch->u_done / u_total);
      g_object_ref(p_batch->p_dialog);
      if (p_batch->p_app != NULL) {
         g_application_hold(p_batch->p_app);
      }
      /* Geometry belongs to one frame. Only the opted-in colour and
       * detail presets transfer to the other photos. */
      enhancer_export_chain_async(p_src, p_batch->p_presets, p_batch->u_mask,
                                  NULL, p_out, NULL, _finished, p_batch);
      g_object_unref(p_out);
      return;
   }
   _complete(p_batch);
}

static void
_start(GtkButton *p_button, gpointer p_data) {
   BatchExport *p_batch = p_data;
   if (p_batch->b_busy || p_batch->u_done != 0) {
      return;
   }
   p_batch->b_busy = TRUE;
   if (p_batch->p_save_as != NULL) {
      p_batch->b_replace = GTK_WIDGET(p_button) == p_batch->p_start;
      gtk_widget_set_visible(p_batch->p_save_as, FALSE);
   }
   if (p_batch->p_apply != NULL &&
       !gtk_check_button_get_active(p_batch->p_apply)) {
      p_batch->u_mask = 0;
   }
   gtk_window_set_default_widget(p_batch->p_dialog, NULL);
   gtk_widget_set_visible(p_batch->p_start, FALSE);
   if (p_batch->p_apply != NULL) {
      gtk_widget_set_visible(GTK_WIDGET(p_batch->p_apply), FALSE);
   }
   gtk_widget_set_visible(GTK_WIDGET(p_batch->p_bar), TRUE);
   gtk_button_set_label(p_batch->p_cancel, hints_enabled()
                                              ? "Stop after this file (Esc)"
                                              : "Stop after this file");
   _next(p_batch);
}

static gboolean
_close(GtkWindow *p_dialog, gpointer p_data) {
   (void)p_dialog;
   BatchExport *p_batch = p_data;
   if (!p_batch->b_busy) {
      return (GDK_EVENT_PROPAGATE);
   }
   p_batch->b_stop = TRUE;
   gtk_button_set_label(p_batch->p_cancel, "Stopping after this file…");
   gtk_widget_set_sensitive(GTK_WIDGET(p_batch->p_cancel), FALSE);
   return (GDK_EVENT_STOP);
}

static gboolean
_key(GtkEventControllerKey *p_keys, guint u_key, guint u_code,
     GdkModifierType e_mods, gpointer p_data) {
   (void)p_keys;
   (void)u_code;
   (void)e_mods;
   BatchExport *p_batch = p_data;
   if (u_key != GDK_KEY_Escape) {
      return (GDK_EVENT_PROPAGATE);
   }
   gtk_window_close(p_batch->p_dialog);
   return (GDK_EVENT_STOP);
}

static void
_build(BatchExport *p_batch, guint u_skipped, const char *c_edits) {
   GtkWindow *p_dialog = p_batch->p_dialog;
   gtk_window_set_title(p_dialog,
                        c_edits ? "Batch enhance JPEGs" : "Export RAW to JPEG");
   gtk_window_set_modal(p_dialog, TRUE);
   gtk_window_set_destroy_with_parent(p_dialog, TRUE);
   GtkWidget *p_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
   gtk_widget_set_margin_top(p_box, 24);
   gtk_widget_set_margin_bottom(p_box, 24);
   gtk_widget_set_margin_start(p_box, 24);
   gtk_widget_set_margin_end(p_box, 24);
   gtk_window_set_child(p_dialog, p_box);
   p_batch->p_label = GTK_LABEL(gtk_label_new(NULL));
   gtk_label_set_wrap(p_batch->p_label, TRUE);
   gtk_label_set_wrap_mode(p_batch->p_label, PANGO_WRAP_WORD_CHAR);
   gtk_label_set_max_width_chars(p_batch->p_label, 48);
   _set_label(p_batch,
              g_strdup_printf(
                 "%s photos to export — %u · Skipped — %u\n"
                 "%s%s%s"
                 "%s Crop, rotation and straightening are skipped.",
                 c_edits ? "JPEG" : "RAW", p_batch->p_files->len, u_skipped,
                 c_edits ? "Apply " : "", c_edits ? c_edits : "",
                 c_edits ? "\n" : "",
                 c_edits ? "Save replaces the original JPEGs. Save As writes "
                           "copies beside them. JPEG metadata may be lost."
                         : "Save full-size JPEG copies beside the RAW files."));
   gtk_box_append(GTK_BOX(p_box), GTK_WIDGET(p_batch->p_label));
   gboolean b_hints = hints_enabled();
   if (c_edits == NULL && p_batch->u_mask != 0) {
      p_batch->p_apply = GTK_CHECK_BUTTON(gtk_check_button_new_with_mnemonic(
         b_hints ? "Apply active _presets (Alt+p)" : "Apply active _presets"));
      gtk_box_append(GTK_BOX(p_box), GTK_WIDGET(p_batch->p_apply));
   }
   p_batch->p_bar = GTK_PROGRESS_BAR(gtk_progress_bar_new());
   gtk_widget_set_visible(GTK_WIDGET(p_batch->p_bar), FALSE);
   gtk_box_append(GTK_BOX(p_box), GTK_WIDGET(p_batch->p_bar));
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
   gtk_widget_set_halign(p_row, GTK_ALIGN_END);
   gtk_box_append(GTK_BOX(p_box), p_row);
   p_batch->p_cancel = GTK_BUTTON(
      gtk_button_new_with_label(b_hints ? "Cancel (Esc)" : "Cancel"));
   const char *c_start = c_edits ? (b_hints ? "Save (Enter)" : "Save")
                                 : (b_hints ? "Export (Enter)" : "Export");
   p_batch->p_start    = gtk_button_new_with_label(c_start);
   gtk_widget_add_css_class(p_batch->p_start, "suggested-action");
   gtk_box_append(GTK_BOX(p_row), GTK_WIDGET(p_batch->p_cancel));
   if (c_edits != NULL) {
      p_batch->p_save_as = gtk_button_new_with_mnemonic(
         b_hints ? "Save _As (Alt+a)" : "Save _As");
      gtk_box_append(GTK_BOX(p_row), p_batch->p_save_as);
      g_signal_connect(p_batch->p_save_as, "clicked", G_CALLBACK(_start),
                       p_batch);
   }
   gtk_box_append(GTK_BOX(p_row), p_batch->p_start);
   gtk_window_set_default_widget(p_dialog, p_batch->p_start);
   gtk_window_set_focus(p_dialog, p_batch->p_start);
   g_signal_connect(p_batch->p_start, "clicked", G_CALLBACK(_start), p_batch);
   g_signal_connect_swapped(p_batch->p_cancel, "clicked",
                            G_CALLBACK(gtk_window_close), p_dialog);
   g_signal_connect(p_dialog, "close-request", G_CALLBACK(_close), p_batch);
   GtkEventController *p_keys = gtk_event_controller_key_new();
   g_signal_connect(p_keys, "key-pressed", G_CALLBACK(_key), p_batch);
   gtk_widget_add_controller(GTK_WIDGET(p_dialog), p_keys);
}

GtkWindow *
batch_export_new(GtkWindow *p_parent, GList *p_files, EnhanceCtrl *p_ctrl,
                 gboolean b_raw) {
   GPtrArray *p_targets = g_ptr_array_new_with_free_func(g_object_unref);
   guint      u_skipped = 0;
   for (GList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      GFile      *p_file = p_it->data;
      const char *c_path = g_file_peek_path(p_file);
      if (c_path != NULL &&
          (b_raw ? loader_raw_name(c_path) : navigator_is_jpeg_name(c_path))) {
         g_ptr_array_add(p_targets, g_object_ref(p_file));
      } else {
         u_skipped++;
      }
   }
   if (p_targets->len == 0) {
      g_ptr_array_unref(p_targets);
      return (NULL);
   }
   BatchExport *p_batch = g_new0(BatchExport, 1);
   p_batch->p_dialog    = GTK_WINDOW(gtk_window_new());
   p_batch->p_files     = p_targets;
   p_batch->p_ctrl      = p_ctrl;
   if (!b_raw) {
      p_batch->p_stamps = g_new(TextureStamp, p_targets->len);
      for (guint u = 0; u < p_targets->len; u++) {
         texturecache_stamp_read(g_ptr_array_index(p_targets, u),
                                 &p_batch->p_stamps[u]);
      }
   }
   p_batch->u_mask    = enhance_ctrl_get_mask(p_ctrl);
   p_batch->p_presets = enhancer_presets_resolve(
      enhance_ctrl_get_presets(p_ctrl), enhance_ctrl_get_strengths(p_ctrl));
   GtkApplication *p_app = gtk_window_get_application(p_parent);
   if (p_app != NULL) {
      p_batch->p_app = g_object_ref(G_APPLICATION(p_app));
   }
   gtk_window_set_transient_for(p_batch->p_dialog, p_parent);
   g_object_set_data_full(G_OBJECT(p_batch->p_dialog), "ggaze-batch-export",
                          p_batch, _batch_export_delete);
   char *c_edits = NULL;
   if (!b_raw) {
      c_edits = enhancer_describe_state(enhance_ctrl_get_presets(p_ctrl),
                                        p_batch->u_mask,
                                        enhance_ctrl_get_strengths(p_ctrl));
   }
   _build(p_batch, u_skipped, c_edits);
   g_free(c_edits);
   return (p_batch->p_dialog);
}
