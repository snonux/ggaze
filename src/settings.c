/*:*
 * ggaze — GSettings wrapper (org.buetow.ggaze)
 *
 * See settings.h. Typed accessors over the schema's scalar keys and the
 * validated a(ss) lists.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/
#include "settings.h"

#include <glib.h>

#include "pathutil.h"

struct Settings {
   GSettings *p_gs;
};

static GPtrArray *
_new_pair_array(void) {
   return (settings_pair_array_new());
}

/* Read an a(ss) key into a fresh GPtrArray of SettingsPair*. The key is read
 * via g_settings_get_value so the variant type is exact; a missing/empty key
 * yields a zero-length array. Entries that settings_pair_valid refuses are
 * left out, exactly as _set_pairs leaves them out when writing: the store
 * can be edited behind the setters' back (gsettings set, dconf-editor), and
 * a relative destination must use the explicit "./" prefix. */
static GPtrArray *
_get_pairs(GSettings *p_gs, const char *c_key, gboolean b_require_path) {
   GPtrArray   *p_out = _new_pair_array();
   GVariant    *p_v   = g_settings_get_value(p_gs, c_key);
   GVariantIter t_iter;
   g_variant_iter_init(&t_iter, p_v);
   const gchar *c_name;
   const gchar *c_value;
   while (g_variant_iter_next(&t_iter, "(ss)", &c_name, &c_value)) {
      if (settings_pair_valid(c_name, c_value, b_require_path)) {
         g_ptr_array_add(p_out, settings_pair_new(c_name, c_value));
      }
      g_free((gpointer)c_name);
      g_free((gpointer)c_value);
   }
   g_variant_unref(p_v);
   return (p_out);
}

gboolean
settings_pair_valid(const char *c_name, const char *c_value,
                    gboolean b_require_path) {
   if (c_name == NULL || *c_name == '\0' || c_value == NULL ||
       *c_value == '\0') {
      return (FALSE);
   }
   if (b_require_path && !g_path_is_absolute(c_value)) {
      char **a_parts = pathutil_split_subfolder(c_value);
      if (a_parts == NULL) {
         return (FALSE);
      }
      g_strfreev(a_parts);
   }
   return (TRUE);
}

/* Build an a(ss) GVariant from the validated entries of p_pairs and store it.
 * Returns the number of accepted entries. */
static guint
_set_pairs(Settings *p_s, const char *c_key, const GPtrArray *p_pairs,
           gboolean b_require_path) {
   g_return_val_if_fail(p_s != NULL, 0);
   GVariantBuilder *p_b  = g_variant_builder_new(G_VARIANT_TYPE("a(ss)"));
   guint            u_ok = 0;
   if (p_pairs != NULL) {
      for (guint i = 0; i < p_pairs->len; i++) {
         const SettingsPair *pr =
            (const SettingsPair *)g_ptr_array_index((GPtrArray *)p_pairs, i);
         if (pr == NULL) {
            continue;
         }
         if (!settings_pair_valid(pr->c_name, pr->c_value, b_require_path)) {
            continue;
         }
         g_variant_builder_add(p_b, "(ss)", pr->c_name, pr->c_value);
         u_ok++;
      }
   }
   GVariant *p_v = g_variant_builder_end(p_b);
   g_variant_builder_unref(p_b);
   g_settings_set_value(p_s->p_gs, c_key, p_v);
   return (u_ok);
}

/* A wrapper adopting the GSettings p_gs. */
static Settings *
_new_for_gsettings(GSettings *p_gs) {
   g_return_val_if_fail(G_IS_SETTINGS(p_gs), NULL);
   Settings *p_s = g_new0(Settings, 1);
   p_s->p_gs     = p_gs; /* adopt the caller's ref */
   return (p_s);
}

Settings *
settings_new(void) {
   GSettings *p_gs = g_settings_new(GGAZE_SETTINGS_SCHEMA_ID);
   return (_new_for_gsettings(p_gs));
}

void
settings_delete(Settings *p_s) {
   if (p_s == NULL) {
      return;
   }
   g_clear_object(&p_s->p_gs);
   g_free(p_s);
}

GSettings *
settings_get_gsettings(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, NULL);
   return (p_s->p_gs);
}

/* --- scalar keys --------------------------------------------------------- */

GgazeSort
settings_get_sort(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, GGAZE_SORT_NAME);
   return ((GgazeSort)g_settings_get_enum(p_s->p_gs, "sort"));
}

void
settings_set_sort(Settings *p_s, GgazeSort e_sort) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_enum(p_s->p_gs, "sort", (gint)e_sort);
}

gboolean
settings_get_wrap(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, FALSE);
   return (g_settings_get_boolean(p_s->p_gs, "wrap"));
}

void
settings_set_wrap(Settings *p_s, gboolean b_wrap) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_boolean(p_s->p_gs, "wrap", b_wrap);
}

GgazeBackground
settings_get_background(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, GGAZE_BG_DARK);
   return ((GgazeBackground)g_settings_get_enum(p_s->p_gs, "background"));
}

void
settings_set_background(Settings *p_s, GgazeBackground e_bg) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_enum(p_s->p_gs, "background", (gint)e_bg);
}

GgazeScrollBehavior
settings_get_scroll_behavior(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, GGAZE_SCROLL_ZOOM);
   return (
      (GgazeScrollBehavior)g_settings_get_enum(p_s->p_gs, "scroll-behavior"));
}

void
settings_set_scroll_behavior(Settings *p_s, GgazeScrollBehavior e_sb) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_enum(p_s->p_gs, "scroll-behavior", (gint)e_sb);
}

gdouble
settings_get_slideshow_delay(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, 3.0);
   return (g_settings_get_double(p_s->p_gs, "slideshow-delay"));
}

void
settings_set_slideshow_delay(Settings *p_s, gdouble d_sec) {
   g_return_if_fail(p_s != NULL);
   /* Written so that a NaN fails the first test and lands on the minimum
    * (CLAMP would pass it through). Out of range, the schema's <range>
    * would refuse the write and keep the old value without a word. */
   if (!(d_sec >= SETTINGS_SLIDESHOW_DELAY_MIN)) {
      d_sec = SETTINGS_SLIDESHOW_DELAY_MIN;
   } else if (d_sec > SETTINGS_SLIDESHOW_DELAY_MAX) {
      d_sec = SETTINGS_SLIDESHOW_DELAY_MAX;
   }
   g_settings_set_double(p_s->p_gs, "slideshow-delay", d_sec);
}

gint
settings_get_thumbnail_size(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, 128);
   return (g_settings_get_int(p_s->p_gs, "thumbnail-size"));
}

void
settings_set_thumbnail_size(Settings *p_s, gint i_px) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_int(
      p_s->p_gs, "thumbnail-size",
      CLAMP(i_px, SETTINGS_THUMBNAIL_SIZE_MIN, SETTINGS_THUMBNAIL_SIZE_MAX));
}

/* The size the window had when it was last closed and whether it was
 * maximized. The size is brought into a range a window can have: the key
 * can be edited by hand, and a 3 x -40 window would not come up usable.
 * (The tuple's third member, fullscreen, is neither restored nor written
 * as anything but 0: coming up fullscreen on the next launch surprises.) */
void
settings_get_window_geometry(Settings *p_s, gint *p_width, gint *p_height,
                             gboolean *p_maximized) {
   g_return_if_fail(p_s != NULL);
   gint     i_w    = 0;
   gint     i_h    = 0;
   gint     i_full = 0;
   gboolean b_max  = FALSE;
   g_settings_get(p_s->p_gs, "window-geometry", "(iiib)", &i_w, &i_h, &i_full,
                  &b_max);
   *p_width     = CLAMP(i_w, GGAZE_WINDOW_MIN_WIDTH, GGAZE_WINDOW_MAX_SIDE);
   *p_height    = CLAMP(i_h, GGAZE_WINDOW_MIN_HEIGHT, GGAZE_WINDOW_MAX_SIDE);
   *p_maximized = b_max;
}

void
settings_set_window_geometry(Settings *p_s, gint i_width, gint i_height,
                             gboolean b_maximized) {
   g_return_if_fail(p_s != NULL);
   g_settings_set(p_s->p_gs, "window-geometry", "(iiib)", i_width, i_height, 0,
                  b_maximized);
}

gboolean
settings_get_compact_grid(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, FALSE);
   return (g_settings_get_boolean(p_s->p_gs, "compact-grid"));
}

void
settings_set_compact_grid(Settings *p_s, gboolean b_compact) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_boolean(p_s->p_gs, "compact-grid", b_compact);
}

gboolean
settings_get_hide_trashed(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, FALSE);
   return (g_settings_get_boolean(p_s->p_gs, "hide-trashed"));
}

void
settings_set_hide_trashed(Settings *p_s, gboolean b_hide) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_boolean(p_s->p_gs, "hide-trashed", b_hide);
}

gboolean
settings_get_hide_raw(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, TRUE);
   return (g_settings_get_boolean(p_s->p_gs, "hide-raw-sidecars"));
}

void
settings_set_hide_raw(Settings *p_s, gboolean b_hide) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_boolean(p_s->p_gs, "hide-raw-sidecars", b_hide);
}

gboolean
settings_get_enhance_preview_thumbnails(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, TRUE);
   return (g_settings_get_boolean(p_s->p_gs, "enhance-preview-thumbnails"));
}

void
settings_set_enhance_preview_thumbnails(Settings *p_s, gboolean b_enabled) {
   g_return_if_fail(p_s != NULL);
   g_settings_set_boolean(p_s->p_gs, "enhance-preview-thumbnails", b_enabled);
}

/* --- ordered a(ss) lists ------------------------------------------------- */

GPtrArray *
settings_get_destinations(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, _new_pair_array());
   return (_get_pairs(p_s->p_gs, "destinations", TRUE));
}

GPtrArray *
settings_get_editors(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, _new_pair_array());
   return (_get_pairs(p_s->p_gs, "editors", FALSE));
}

GPtrArray *
settings_get_scripts(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, _new_pair_array());
   return (_get_pairs(p_s->p_gs, "scripts", FALSE));
}

GPtrArray *
settings_get_enhance_presets(Settings *p_s) {
   g_return_val_if_fail(p_s != NULL, _new_pair_array());
   return (_get_pairs(p_s->p_gs, "enhance-presets", FALSE));
}

guint
settings_set_destinations(Settings *p_s, const GPtrArray *p_pairs) {
   return (_set_pairs(p_s, "destinations", p_pairs, TRUE));
}

guint
settings_set_editors(Settings *p_s, const GPtrArray *p_pairs) {
   return (_set_pairs(p_s, "editors", p_pairs, FALSE));
}

guint
settings_set_scripts(Settings *p_s, const GPtrArray *p_pairs) {
   return (_set_pairs(p_s, "scripts", p_pairs, FALSE));
}

guint
settings_set_enhance_presets(Settings *p_s, const GPtrArray *p_pairs) {
   return (_set_pairs(p_s, "enhance-presets", p_pairs, FALSE));
}
