/*:*
 * ggaze — GEGL quick-enhance presets (optional, feature-gated)
 *
 * The preset engine: a list of EnhancerPreset (built-ins from BUILTINS[]
 * below plus the user's graph presets from Preferences) and the GEGL
 * operations that apply, chain, preview and export them. Every operation is
 * a pure function of its arguments; the Enhancer instance only owns the
 * list. A preset -- built-in or the user's -- is a whitespace-separated
 * chain of GEGL operations, each "op:name" optionally followed by
 * "prop=value" pairs, e.g. "gegl:saturation scale=1.3 gegl:unsharp-mask
 * std-dev=1.5"; one value may be a tunable {s:DEFAULT:MIN..MAX[:STEP]}
 * placeholder (8i2, preset-strength.h), which the caller's strengths
 * replace (enhancer_presets_resolve) and the chain otherwise fills with
 * its default.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* renameat2 */
#endif

#include "enhancer.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <math.h>
#include <unistd.h> /* W_OK */

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <lcms2.h>

#include "enhancer-gegl.h"
#include "enhancer-private.h"
#include "ggaze-config.h"
#include "icc.h"                /* is there a profile to manage at all? */
#include "info.h"               /* EXIF Orientation for the GEGL decode */
#include "loader/detect.h"      /* format sniff + the shared size caps */
#include "loader/intact.h"      /* GEGL's loaders spin on a truncated file */
#include "loader/loader.h"      /* orientation-aware load -> upright texture */
#include "loader/pixbuf-util.h" /* the orientation permutation */
#include "pathutil.h"
#include "preview-scale.h" /* which properties are pixel lengths */
#include "streamread.h"    /* bounded reads + CRC-32 for the PNG check */
#include "texturecache.h"
#include "transform.h"

/* GEGL's own property kinds: which of a user graph's properties name a
 * file (after ggaze-config.h, which says whether there is a GEGL). */
#if GGAZE_HAVE_GEGL
#include <gegl-paramspecs.h>
#endif

/* The export's JPEG encoder, where the `jpeg` feature gives a libjpeg to
 * link (as loader/intact.c: after ggaze-config.h, which says so). */
#if GGAZE_HAVE_JPEG
#include <jpeglib.h>
#include <setjmp.h>
#endif

/* Test seam (enhancer-gegl.h): an op name to treat as not installed. */
static char *c_missing_op = NULL;

void
enhancer_test_set_missing_op(const char *c_op) {
   g_free(c_missing_op);
   c_missing_op = g_strdup(c_op);
}

/* Test seams (enhancer-gegl.h): a hook run as each managed load starts,
 * and the number of loader-path decodes so far. */
static EnhancerTestHook p_load_hook      = NULL;
static gpointer         p_load_hook_data = NULL;
static gint             i_loader_decodes = 0;

void
enhancer_test_set_load_hook(EnhancerTestHook p_hook, gpointer p_data) {
   p_load_hook      = p_hook;
   p_load_hook_data = p_data;
}

guint
enhancer_test_loader_decodes(void) {
   return ((guint)g_atomic_int_get(&i_loader_decodes));
}

/* gegl_has_operation(), unless the test seam hides c_op. */
static gboolean
_has_op(const char *c_op) {
   return (g_strcmp0(c_op, c_missing_op) != 0 && gegl_has_operation(c_op));
}

struct Enhancer {
   GPtrArray *p_presets;
};

/* --- built-in preset table ------------------------------------------------
 *
 * Adding a built-in is one row here: the name the UI shows and its GEGL
 * graph -- the same text a user preset is, run by the same parser, so
 * nothing else switches on the preset kind. The tunable numbers (8i2,
 * preset-strength.h) DEFAULT to the exact values the built-ins were made
 * with before (then as gegl_node_new_child properties), so the panel at
 * its defaults renders the same pixels (tests/test_enhancer.c compares
 * them); the ranges stay inside each op's own ui range (gegl 0.4.72:
 * exposure's -10..10, brightness-contrast's contrast 0..2, saturation's
 * scale 0..2, unsharp-mask's scale 0..10, noise-reduction's iterations
 * 0..32) where a step still visibly changes the picture. Auto-fix and Warm
 * have no number to tune: stretch-contrast and color-enhance take none.
 * Sharpen and Denoise had no properties set; their defaults are the ops'
 * own (unsharp-mask scale 0.5, noise-reduction iterations 4). */
static const struct {
   const char *c_name;
   const char *c_graph;
} BUILTINS[] = {
   {"Auto-fix", "gegl:stretch-contrast"},
   {"Brightness", "gegl:exposure exposure={s:0.5:-2..2:0.1}"},
   {"Contrast", "gegl:brightness-contrast contrast={s:1.3:0..2:0.05}"},
   {"Saturation", "gegl:saturation scale={s:1.4:0..2:0.1}"},
   {"Warm", "gegl:color-enhance"},
   {"Cool", "gegl:exposure exposure={s:-0.3:-2..0:0.1}"},
   {"Sharpen", "gegl:unsharp-mask scale={s:0.5:0..3:0.1}"},
   {"Denoise", "gegl:noise-reduction iterations={s:4:1..12:1}"},
};

/* The header's row budget counts these rows (enhancer.h), and the mask
 * holds a bit per row. */
G_STATIC_ASSERT(G_N_ELEMENTS(BUILTINS) == GGAZE_ENHANCE_N_BUILTINS);
G_STATIC_ASSERT(GGAZE_ENHANCE_MAX_PRESETS <= 32);

/* --- preset list --------------------------------------------------------- */

static void
_preset_free(gpointer p) {
   EnhancerPreset *p_pr = (EnhancerPreset *)p;
   if (p_pr != NULL) {
      g_free(p_pr->c_name);
      g_free(p_pr->c_graph);
      g_free(p_pr);
   }
}

/* A preset of c_name running c_graph; its tunable number, if any, is
 * parsed here once (a malformed placeholder leaves it on / off only -- the
 * render reports the parse error). */
static EnhancerPreset *
_preset_new(const char *c_name, const char *c_graph, int i_builtin) {
   EnhancerPreset *p_pr = g_new0(EnhancerPreset, 1);
   p_pr->c_name         = g_strdup(c_name);
   p_pr->c_graph        = g_strdup(c_graph != NULL ? c_graph : "");
   p_pr->i_builtin      = i_builtin;
   if (!preset_strength_parse(p_pr->c_graph, &p_pr->b_tunable,
                              &p_pr->t_strength, NULL)) {
      p_pr->b_tunable = FALSE;
   }
   return (p_pr);
}

/* Deep-copy p_src into a new GPtrArray of EnhancerPreset* (NULL/empty ->
 * empty array). Shared by enhancer_set_presets and the async paths (which
 * snapshot the preset list before handing it to a worker thread, so a
 * concurrent enhancer_set_presets() cannot race it). */
GPtrArray *
enhancer_priv_presets_copy(const GPtrArray *p_src) {
   GPtrArray *p_out = g_ptr_array_new_with_free_func(_preset_free);
   for (guint u = 0;
        p_src != NULL && u < p_src->len && u < GGAZE_ENHANCE_MAX_PRESETS; u++) {
      const EnhancerPreset *p_s = g_ptr_array_index((GPtrArray *)p_src, u);
      g_ptr_array_add(p_out,
                      _preset_new(p_s->c_name, p_s->c_graph, p_s->i_builtin));
   }
   return (p_out);
}

static void
_add_builtins(GPtrArray *p_list) {
   for (gsize u = 0; u < G_N_ELEMENTS(BUILTINS); u++) {
      g_ptr_array_add(p_list,
                      _preset_new(BUILTINS[u].c_name, BUILTINS[u].c_graph, 1));
   }
}

Enhancer *
enhancer_new(void) {
   Enhancer *p_e  = g_new0(Enhancer, 1);
   p_e->p_presets = g_ptr_array_new_with_free_func(_preset_free);
   _add_builtins(p_e->p_presets);
   return (p_e);
}

void
enhancer_delete(Enhancer *p_e) {
   if (p_e == NULL) {
      return;
   }
   g_ptr_array_unref(p_e->p_presets);
   g_free(p_e);
}

void
enhancer_set_presets(Enhancer *p_e, const GPtrArray *p_presets) {
   g_return_if_fail(p_e != NULL);
   GPtrArray *p_copy = enhancer_priv_presets_copy(p_presets);
   g_ptr_array_unref(p_e->p_presets);
   p_e->p_presets = p_copy;
}

void
enhancer_set_user_presets(Enhancer *p_e, const GPtrArray *p_pairs) {
   g_return_if_fail(p_e != NULL);
   GPtrArray *p_list = g_ptr_array_new_with_free_func(_preset_free);
   _add_builtins(p_list);
   for (guint u = 0; p_pairs != NULL && u < p_pairs->len &&
                     u < GGAZE_ENHANCE_MAX_USER_PRESETS;
        u++) {
      const SettingsPair *p_pr = g_ptr_array_index((GPtrArray *)p_pairs, u);
      g_ptr_array_add(p_list, _preset_new(p_pr->c_name, p_pr->c_value, 0));
   }
   g_ptr_array_unref(p_e->p_presets);
   p_e->p_presets = p_list;
}

const GPtrArray *
enhancer_get_presets(Enhancer *p_e) {
   return (p_e != NULL ? p_e->p_presets : NULL);
}

char *
enhancer_describe_mask(const GPtrArray *p_presets, guint32 u_mask) {
   return (enhancer_describe_state(p_presets, u_mask, NULL));
}

/* Append preset p_pr's title name to p_str: its name, and its strength
 * when it has one that is not its default (d_value). */
static void
_append_name(GString *p_str, const EnhancerPreset *p_pr, gdouble d_value) {
   if (p_str->len > 0) {
      g_string_append(p_str, ", ");
   }
   g_string_append(p_str, p_pr->c_name);
   if (p_pr->b_tunable && preset_strength_clamp(&p_pr->t_strength, d_value) !=
                             preset_strength_clamp(&p_pr->t_strength, NAN)) {
      char *c_label = preset_strength_label(&p_pr->t_strength, d_value);
      g_string_append_printf(p_str, " %s", c_label);
      g_free(c_label);
   }
}

char *
enhancer_describe_state(const GPtrArray *p_presets, guint32 u_mask,
                        const gdouble *pd_strength) {
   if (p_presets == NULL || u_mask == 0) {
      return (NULL);
   }
   GString *p_str = g_string_new(NULL);
   for (guint u = 0; u < p_presets->len && u < GGAZE_ENHANCE_MAX_PRESETS; u++) {
      if ((u_mask & GGAZE_ENHANCE_BIT(u)) != 0) {
         _append_name(p_str, g_ptr_array_index((GPtrArray *)p_presets, u),
                      pd_strength != NULL ? pd_strength[u] : NAN);
      }
   }
   if (p_str->len == 0) {
      g_string_free(p_str, TRUE);
      return (NULL);
   }
   return (g_string_free(p_str, FALSE));
}

void
enhancer_default_strengths(const GPtrArray *p_presets, gdouble *pd_out) {
   g_return_if_fail(pd_out != NULL);
   for (guint u = 0; u < GGAZE_ENHANCE_MAX_PRESETS; u++) {
      const EnhancerPreset *p_pr =
         p_presets != NULL && u < p_presets->len
            ? g_ptr_array_index((GPtrArray *)p_presets, u)
            : NULL;
      pd_out[u] = p_pr != NULL && p_pr->b_tunable
                     ? preset_strength_clamp(&p_pr->t_strength, NAN)
                     : 0.0;
   }
}

GPtrArray *
enhancer_presets_resolve(const GPtrArray *p_presets,
                         const gdouble   *pd_strength) {
   GPtrArray *p_out = enhancer_priv_presets_copy(p_presets);
   for (guint u = 0;
        pd_strength != NULL && u < p_out->len && u < GGAZE_ENHANCE_MAX_PRESETS;
        u++) {
      EnhancerPreset *p_pr       = g_ptr_array_index(p_out, u);
      char           *c_resolved = NULL;
      if (p_pr->b_tunable) {
         c_resolved =
            preset_strength_substitute(p_pr->c_graph, pd_strength[u], NULL);
      }
      if (c_resolved != NULL) {
         g_free(p_pr->c_graph);
         p_pr->c_graph   = c_resolved; /* no placeholder left, so */
         p_pr->b_tunable = FALSE;      /* nothing to tune in the copy */
      }
   }
   return (p_out);
}

/* Row u's graph as the chain runs it: its strength written in (the
 * default when pd_strength is NULL), or the graph as it is when it has no
 * well-formed placeholder. Caller frees. */
static char *
_resolved_graph(const EnhancerPreset *p_pr, const gdouble *pd_strength,
                guint u) {
   char *c_out = NULL;
   if (p_pr->b_tunable) {
      c_out = preset_strength_substitute(
         p_pr->c_graph, pd_strength != NULL ? pd_strength[u] : NAN, NULL);
   }
   return (c_out != NULL ? c_out : g_strdup(p_pr->c_graph));
}

char *
enhancer_chain_key(const GPtrArray *p_presets, guint32 u_mask,
                   const gdouble *pd_strength) {
   if (p_presets == NULL || u_mask == 0) {
      return (NULL);
   }
   GString *p_key = NULL;
   for (guint u = 0; u < p_presets->len && u < GGAZE_ENHANCE_MAX_PRESETS; u++) {
      if ((u_mask & GGAZE_ENHANCE_BIT(u)) == 0) {
         continue;
      }
      char *c_graph = _resolved_graph(
         g_ptr_array_index((GPtrArray *)p_presets, u), pd_strength, u);
      if (p_key == NULL) {
         p_key = g_string_new(c_graph);
      } else {
         g_string_append_printf(p_key, "\n%s", c_graph);
      }
      g_free(c_graph);
   }
   return (p_key != NULL ? g_string_free(p_key, FALSE) : NULL);
}

/* --- carrying an edit across a new preset list (ai2) ---------------------- */

/* How two presets are "the same one" in each pass of enhancer_presets_map. */
typedef gboolean (*_SameFn)(const EnhancerPreset *p_a,
                            const EnhancerPreset *p_b);

static gboolean
_same_both(const EnhancerPreset *p_a, const EnhancerPreset *p_b) {
   return (g_strcmp0(p_a->c_name, p_b->c_name) == 0 &&
           g_strcmp0(p_a->c_graph, p_b->c_graph) == 0);
}

static gboolean
_same_name(const EnhancerPreset *p_a, const EnhancerPreset *p_b) {
   return (g_strcmp0(p_a->c_name, p_b->c_name) == 0);
}

static gboolean
_same_graph(const EnhancerPreset *p_a, const EnhancerPreset *p_b) {
   return (g_strcmp0(p_a->c_graph, p_b->c_graph) == 0);
}

/* The rows a mask can address in p (NULL: none). */
static guint
_rows(const GPtrArray *p) {
   return (p != NULL ? MIN(p->len, (guint)GGAZE_ENHANCE_MAX_PRESETS) : 0);
}

/* One matching pass: every old row still unmatched takes the first new
 * row not taken yet that fn calls the same. Old rows in order, so two
 * identical presets keep their order. */
static void
_map_pass(const GPtrArray *p_old, const GPtrArray *p_new, gint *pi_map,
          gboolean *pb_taken, _SameFn fn) {
   for (guint i = 0; i < _rows(p_old); i++) {
      const EnhancerPreset *p_o = g_ptr_array_index((GPtrArray *)p_old, i);
      for (guint j = 0; pi_map[i] < 0 && j < _rows(p_new); j++) {
         if (!pb_taken[j] &&
             fn(p_o, g_ptr_array_index((GPtrArray *)p_new, j))) {
            pi_map[i]   = (gint)j;
            pb_taken[j] = TRUE;
         }
      }
   }
}

gboolean
enhancer_presets_map(const GPtrArray *p_old, const GPtrArray *p_new,
                     gint *pi_map) {
   g_return_val_if_fail(pi_map != NULL, FALSE);
   gboolean b_taken[GGAZE_ENHANCE_MAX_PRESETS] = {FALSE};
   gboolean b_same                             = _rows(p_old) == _rows(p_new);
   for (guint i = 0; i < _rows(p_old); i++) {
      pi_map[i] = -1;
   }
   _map_pass(p_old, p_new, pi_map, b_taken, _same_both);
   for (guint i = 0; i < _rows(p_old); i++) {
      b_same = b_same && pi_map[i] == (gint)i;
   }
   _map_pass(p_old, p_new, pi_map, b_taken, _same_name);
   _map_pass(p_old, p_new, pi_map, b_taken, _same_graph);
   return (b_same);
}

/* Old row i's strength in its new row p_to: the value kept when both
 * have a tunable number (clamped into the new range: an edited
 * placeholder may have moved it), the new default when only the new one
 * has, 0 when the new one has none. */
static gdouble
_carried_strength(const EnhancerPreset *p_from, const EnhancerPreset *p_to,
                  gdouble d_old) {
   if (!p_to->b_tunable) {
      return (0.0);
   }
   return (preset_strength_clamp(&p_to->t_strength,
                                 p_from->b_tunable ? d_old : NAN));
}

guint32
enhancer_state_remap(const GPtrArray *p_old, const GPtrArray *p_new,
                     const gint *pi_map, guint32 u_mask, const gdouble *pd_old,
                     gdouble *pd_new) {
   g_return_val_if_fail(pi_map != NULL && pd_old != NULL && pd_new != NULL, 0);
   enhancer_default_strengths(p_new, pd_new); /* every new row, off */
   guint32 u_out = 0;
   for (guint i = 0; i < _rows(p_old); i++) {
      gint j = pi_map[i];
      if (j < 0 || (guint)j >= _rows(p_new)) {
         continue; /* gone: its bit and strength with it */
      }
      pd_new[j] =
         _carried_strength(g_ptr_array_index((GPtrArray *)p_old, i),
                           g_ptr_array_index((GPtrArray *)p_new, j), pd_old[i]);
      if ((u_mask & GGAZE_ENHANCE_BIT(i)) != 0) {
         u_out |= GGAZE_ENHANCE_BIT(j);
      }
   }
   return (u_out);
}

/* --- export destination --------------------------------------------------- */

/* TRUE iff the saver can write files with this extension (".jpg", ...). */
static gboolean
_ext_supported(const char *c_ext) {
   return (c_ext != NULL && (g_ascii_strcasecmp(c_ext, ".jpg") == 0 ||
                             g_ascii_strcasecmp(c_ext, ".jpeg") == 0 ||
                             g_ascii_strcasecmp(c_ext, ".png") == 0 ||
                             g_ascii_strcasecmp(c_ext, ".webp") == 0));
}

/* The destinations of exports in flight (0o4). An export writes its
 * destination only at its very end (zn4: temp file, then rename), so for
 * its whole run the folder does not show the name as taken. A second save
 * that only probed the folder got the SAME name, and the two workers wrote
 * one file -- the slower one last, whichever edit it carried. A name handed
 * out by enhancer_export_reserve_dest() is therefore kept here until its
 * export ends (_export_thread releases it) and every probe skips it.
 * Nothing is created on disk for it: a placeholder file would be a broken
 * image in the folder for as long as the export runs, the very thing the
 * temp file avoids. The final no-replace rename also protects files
 * created by other processes in the meantime. Keys are URIs (owned). */
static GMutex      m_reserved;
static GHashTable *p_reserved = NULL;

/* PathutilTakenFn: an export in flight will write p_candidate. Called with
 * m_reserved held. */
static gboolean
_dest_reserved(GFile *p_candidate, gpointer p_unused) {
   (void)p_unused;
   char    *c_uri = g_file_get_uri(p_candidate);
   gboolean b_hit =
      p_reserved != NULL && g_hash_table_contains(p_reserved, c_uri);
   g_free(c_uri);
   return (b_hit);
}

static void
_reserve_locked(GFile *p_out) {
   if (p_reserved == NULL) {
      p_reserved = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   g_hash_table_add(p_reserved, g_file_get_uri(p_out));
}

gboolean
enhancer_export_reserve_file(GFile *p_out) {
   g_return_val_if_fail(G_IS_FILE(p_out), FALSE);
   if (!g_file_is_native(p_out) || g_file_query_exists(p_out, NULL)) {
      return (FALSE);
   }
   g_mutex_lock(&m_reserved);
   gboolean b_free = !_dest_reserved(p_out, NULL);
   if (b_free) {
      _reserve_locked(p_out);
   }
   g_mutex_unlock(&m_reserved);
   return (b_free);
}

gboolean
enhancer_can_replace(GFile *p_src) {
   const char *c_path = g_file_peek_path(p_src);
   return (c_path != NULL && _ext_supported(strrchr(c_path, '.')));
}

/* The first free "<c_prefix>[-<n>]<c_ext>" in p_dir that no export in
 * flight holds; with b_reserve it is held from here on. */
static GFile *
_free_dest(GFile *p_dir, const char *c_prefix, const char *c_ext,
           gboolean b_reserve) {
   g_mutex_lock(&m_reserved);
   GFile *p_out = pathutil_unique_child_where(p_dir, c_prefix, c_ext, 1,
                                              _dest_reserved, NULL);
   if (b_reserve && p_out != NULL) {
      _reserve_locked(p_out);
   }
   g_mutex_unlock(&m_reserved);
   return (p_out);
}

void
enhancer_export_release_dest(GFile *p_out) {
   g_return_if_fail(G_IS_FILE(p_out));
   char *c_uri = g_file_get_uri(p_out);
   g_mutex_lock(&m_reserved);
   if (p_reserved != NULL) {
      g_hash_table_remove(p_reserved, c_uri);
   }
   g_mutex_unlock(&m_reserved);
   g_free(c_uri);
}

/* The export destination for p_src (see enhancer.h), reserved or not. */
static GFile *
_dest_for(GFile *p_src, gboolean b_reserve) {
   char       *c_base = g_file_get_basename(p_src);
   char       *c_stem = NULL;
   const char *c_ext  = NULL;
   pathutil_split_ext(c_base, &c_stem, &c_ext);
   if (loader_raw_name(c_base)) {
      c_ext = ".jpg";
   } else if (!_ext_supported(c_ext)) {
      /* An unsupported source extension is part of the stem ("a.tiff" ->
       * "a.tiff-enhanced.jpg"), so nothing about the original name is lost. */
      g_free(c_stem);
      c_stem = g_strdup(c_base);
      c_ext  = ".jpg";
   }
   char  *c_prefix = g_strconcat(c_stem, "-enhanced", NULL);
   GFile *p_dir    = g_file_get_parent(p_src);
   GFile *p_out    = _free_dest(p_dir, c_prefix, c_ext, b_reserve);
   g_clear_object(&p_dir);
   g_free(c_prefix);
   g_free(c_stem);
   g_free(c_base);
   return (p_out);
}

GFile *
enhancer_export_dest_for(GFile *p_src) {
   g_return_val_if_fail(G_IS_FILE(p_src), NULL);
   return (_dest_for(p_src, FALSE));
}

GFile *
enhancer_export_reserve_dest(GFile *p_src) {
   g_return_val_if_fail(G_IS_FILE(p_src), NULL);
   return (_dest_for(p_src, TRUE));
}

/* --- graph building ------------------------------------------------------- */

/* The messages of this section reach the user -- the status line of a
 * failed render, the hint line of the Preferences entry -- so they carry
 * no "enhancer: " prefix (enhancer-gegl.h, "What a preset graph must be to
 * run"). */

/* c_text, all of it, as a finite C-locale double within [d_min, d_max].
 * An end pointer, not the bare g_ascii_strtod the parser used to call:
 * that read "1,5" as 1 and "abc" as 0 without a word. */
static gboolean
_parse_double(const char *c_text, gdouble d_min, gdouble d_max,
              gdouble *pd_out) {
   char   *c_end = NULL;
   gdouble d     = g_ascii_strtod(c_text, &c_end);
   if (c_end == c_text || *c_end != '\0' || !isfinite(d) || d < d_min ||
       d > d_max) {
      return (FALSE);
   }
   *pd_out = d;
   return (TRUE);
}

/* c_text, all of it, as a decimal integer within [i_min, i_max] -- judged
 * as a gint64, so a number past gint's range is refused rather than
 * truncated into it. */
static gboolean
_parse_int(const char *c_text, gint i_min, gint i_max, gint *pi_out) {
   char *c_end = NULL;
   errno       = 0;
   gint64 i    = g_ascii_strtoll(c_text, &c_end, 10);
   if (c_end == c_text || *c_end != '\0' || errno == ERANGE || i < i_min ||
       i > i_max) {
      return (FALSE);
   }
   *pi_out = (gint)i;
   return (TRUE);
}

/* What became of a value's text (_value_from_text). */
typedef enum {
   _VALUE_OK = 0,
   _VALUE_BAD,        /* not a value of the property's type and range */
   _VALUE_NAMES_FILE, /* a file path or URI: a preset reads no files */
   _VALUE_UNSUPPORTED /* a property type the graph text cannot carry */
} _ValueResult;

/* c_text as a value of p_spec's type into *p_val (initialised to it): a
 * double or an int inside the property's own range, a boolean spelled
 * true or false (either case; anything else used to mean false), a string
 * as it is. */
static _ValueResult
_value_from_text(GParamSpec *p_spec, const char *c_text, GValue *p_val) {
   /* Before the string branch they would otherwise fall into: GEGL opens
    * the file INSIDE the property setter (gegl:layer src=, gegl:
    * convert-space path=, ...), so merely building the chain -- which
    * Preferences does on the main thread for every key typed -- would do
    * blocking file I/O (a FIFO or a stalled mount hung the dialog), and a
    * preset would paint another file into the picture. */
   if (GEGL_IS_PARAM_SPEC_FILE_PATH(p_spec) || GEGL_IS_PARAM_SPEC_URI(p_spec)) {
      return (_VALUE_NAMES_FILE);
   }
   if (G_IS_PARAM_SPEC_DOUBLE(p_spec)) {
      const GParamSpecDouble *p_d = G_PARAM_SPEC_DOUBLE(p_spec);
      gdouble                 d   = 0.0;
      if (!_parse_double(c_text, p_d->minimum, p_d->maximum, &d)) {
         return (_VALUE_BAD);
      }
      g_value_set_double(p_val, d);
   } else if (G_IS_PARAM_SPEC_INT(p_spec)) {
      const GParamSpecInt *p_i = G_PARAM_SPEC_INT(p_spec);
      gint                 i   = 0;
      if (!_parse_int(c_text, p_i->minimum, p_i->maximum, &i)) {
         return (_VALUE_BAD);
      }
      g_value_set_int(p_val, i);
   } else if (G_IS_PARAM_SPEC_BOOLEAN(p_spec)) {
      gboolean b_true = g_ascii_strcasecmp(c_text, "true") == 0;
      if (!b_true && g_ascii_strcasecmp(c_text, "false") != 0) {
         return (_VALUE_BAD);
      }
      g_value_set_boolean(p_val, b_true);
   } else if (G_IS_PARAM_SPEC_STRING(p_spec)) {
      g_value_set_string(p_val, c_text);
   } else {
      return (_VALUE_UNSUPPORTED);
   }
   return (_VALUE_OK);
}

/* Set one "prop=value" pair on p_node, converting the text to the
 * property's type. A property the op does not have, one of a type the
 * text cannot carry, and a value that is not wholly one of that type and
 * range are each refused with a message naming them: nothing falls back
 * to a default any more, since a preset that silently ran with another
 * number looked like one that worked (4o4). */
static gboolean
_set_prop(GeglNode *p_node, const char *c_pair, GError **p_err) {
   const char *c_eq = strchr(c_pair, '=');
   if (c_eq == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                  "expected prop=value, got '%s'", c_pair);
      return (FALSE);
   }
   char        *c_prop = g_strndup(c_pair, (gsize)(c_eq - c_pair));
   GParamSpec  *p_spec = gegl_node_find_property(p_node, c_prop);
   _ValueResult e_res  = _VALUE_UNSUPPORTED;
   if (p_spec != NULL) {
      GValue t_val = G_VALUE_INIT;
      g_value_init(&t_val, p_spec->value_type);
      e_res = _value_from_text(p_spec, c_eq + 1, &t_val);
      if (e_res == _VALUE_OK) {
         gegl_node_set_property(p_node, c_prop, &t_val);
      }
      g_value_unset(&t_val);
   }
   if (e_res == _VALUE_BAD) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                  "bad value '%s' for property '%s'", c_eq + 1, c_prop);
   } else if (e_res == _VALUE_NAMES_FILE) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                  "property '%s' names a file \u2014 a preset works on the "
                  "image alone",
                  c_prop);
   } else if (e_res == _VALUE_UNSUPPORTED) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                  "unknown or unsupported property '%s'", c_prop);
   }
   g_free(c_prop);
   return (e_res == _VALUE_OK);
}

/* p_spec's value on p_node as a length on an image scaled by d_scale
 * (preview-scale.h), within the property's own range: an int is rounded
 * -- a 1 px box blur on a fifth-size source is no blur, which is what the
 * export's 1 px blur looks like at that size. */
static void
_scale_length(GeglNode *p_node, GParamSpec *p_spec, gdouble d_scale) {
   GValue t_val = G_VALUE_INIT;
   g_value_init(&t_val, p_spec->value_type);
   gegl_node_get_property(p_node, p_spec->name, &t_val);
   if (G_IS_PARAM_SPEC_DOUBLE(p_spec)) {
      const GParamSpecDouble *p_d = G_PARAM_SPEC_DOUBLE(p_spec);
      gdouble d_v = preview_scale_length(g_value_get_double(&t_val), d_scale,
                                         p_d->minimum);
      g_value_set_double(&t_val, MIN(d_v, p_d->maximum));
   } else if (G_IS_PARAM_SPEC_INT(p_spec)) {
      const GParamSpecInt *p_i = G_PARAM_SPEC_INT(p_spec);
      gdouble              d_v =
         preview_scale_length(g_value_get_int(&t_val), d_scale, p_i->minimum);
      g_value_set_int(&t_val,
                      CLAMP((gint)lround(d_v), p_i->minimum, p_i->maximum));
   } else {
      g_value_unset(&t_val);
      return;
   }
   gegl_node_set_property(p_node, p_spec->name, &t_val);
   g_value_unset(&t_val);
}

/* Scale every pixel length of p_node's op (its value as the preset set it,
 * or the op's default) by d_scale: the preset then looks on a scaled-down
 * preview source as it will on the full-resolution export (8l2). 1 leaves
 * the node untouched -- the export's chain is built exactly as before. */
static void
_scale_lengths(GeglNode *p_node, gdouble d_scale) {
   if (p_node == NULL || d_scale == 1.0) {
      return;
   }
   const char  *c_op = gegl_node_get_operation(p_node);
   guint        u_n  = 0;
   GParamSpec **pp_spec =
      c_op != NULL ? gegl_operation_list_properties(c_op, &u_n) : NULL;
   for (guint u = 0; u < u_n; u++) {
      if (preview_scale_is_length(c_op, pp_spec[u]->name)) {
         _scale_length(p_node, pp_spec[u], d_scale);
      }
   }
   g_free(pp_spec);
}

/* A node of the operation c_op linked after p_prev, or NULL with p_err.
 * The op must be installed and must be a FILTER -- an "input" and an
 * "output" pad: a preset changes the image it is handed. A source has no
 * input (gegl_node_link then warned and left it unlinked, so
 * "gegl:load path=..." fed ITS file to the rest of the chain: the preview,
 * the card and the saved copy were another picture), and a sink has no
 * output ("gegl:png-save path=..." wrote a file from inside a preview
 * render and broke the chain after it). With both pads there the link
 * cannot fail -- p_prev is the buffer source or a node that passed this
 * check -- which is as well: gegl_node_link returns nothing to test. */
static GeglNode *
_append_op(GeglNode *p_graph, GeglNode *p_prev, const char *c_op,
           GError **p_err) {
   if (!_has_op(c_op)) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "no GEGL operation '%s'", c_op);
      return (NULL);
   }
   GeglNode *p_node = gegl_node_new_child(p_graph, "operation", c_op, NULL);
   if (!gegl_node_has_pad(p_node, "input") ||
       !gegl_node_has_pad(p_node, "output")) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                  "'%s' is not a filter (it does not take the image and "
                  "hand it on)",
                  c_op);
      return (NULL); /* the node goes with p_graph, which the caller drops */
   }
   gegl_node_link(p_prev, p_node);
   return (p_node);
}

/* Parse a graph string ("gegl:op prop=v gegl:op2 ...") into nodes chained
 * after p_prev, checking it as it goes (enhancer-gegl.h, "What a preset
 * graph must be to run"): every op a filter (_append_op), every value a
 * whole one of its property's type and range (_set_prop). A tunable number
 * still in it (a preset list that was not resolved,
 * enhancer_presets_resolve) runs at its default; a malformed placeholder
 * fails with its message rather than reaching the property parser. Each
 * node's pixel lengths are scaled by d_px_scale once its properties are
 * set (_scale_lengths; 1 for a full-resolution chain). Returns the last
 * node, or NULL with p_err -- nothing has been processed then. */
static GeglNode *
_make_user_chain(GeglNode *p_graph, GeglNode *p_prev, const char *c_graph,
                 gdouble d_px_scale, GError **p_err) {
   char *c_plain = preset_strength_substitute(c_graph, NAN, p_err);
   if (c_plain == NULL) {
      return (NULL);
   }
   char **pp_tok = g_strsplit_set(c_plain, " \t\n", -1);
   g_free(c_plain);
   GeglNode *p_last = p_prev; /* NULL once a token was refused */
   GeglNode *p_node = NULL;   /* the op whose properties are being set */
   for (guint u = 0; p_last != NULL && pp_tok[u] != NULL; u++) {
      const char *c_tok = pp_tok[u];
      if (*c_tok == '\0') {
         continue;
      }
      if (strchr(c_tok, '=') != NULL && p_node != NULL) {
         p_last = _set_prop(p_node, c_tok, p_err) ? p_last : NULL;
         continue;
      }
      _scale_lengths(p_node, d_px_scale); /* the previous op is complete */
      p_node = _append_op(p_graph, p_last, c_tok, p_err);
      p_last = p_node;
   }
   g_strfreev(pp_tok);
   if (p_last == NULL) {
      return (NULL);
   }
   _scale_lengths(p_node, d_px_scale);
   if (p_last == p_prev) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                  "empty graph");
      return (NULL);
   }
   return (p_last);
}

/* Append p_preset's node(s) after p_prev in p_graph; returns the new tail
 * or NULL with p_err. Built-ins and user presets are both graph strings
 * (BUILTINS[] above). */
static GeglNode *
_append_preset(GeglNode *p_graph, GeglNode *p_prev,
               const EnhancerPreset *p_preset, gdouble d_px_scale,
               GError **p_err) {
   return (
      _make_user_chain(p_graph, p_prev, p_preset->c_graph, d_px_scale, p_err));
}

/* The dry build: the chain builder itself on a pixel of nothing, so the
 * check and the render cannot disagree about a graph. Nothing is
 * processed -- the nodes are made, checked and dropped. */
gboolean
enhancer_graph_check(const char *c_graph, GError **p_err) {
   g_return_val_if_fail(c_graph != NULL, FALSE);
   GeglRectangle t_one   = {0, 0, 1, 1};
   GeglBuffer   *p_buf   = gegl_buffer_new(&t_one, babl_format("R'G'B'A u8"));
   GeglNode     *p_graph = gegl_node_new();
   GeglNode     *p_src   = gegl_node_new_child(
      p_graph, "operation", "gegl:buffer-source", "buffer", p_buf, NULL);
   gboolean b_ok =
      _make_user_chain(p_graph, p_src, c_graph, 1.0, p_err) != NULL;
   g_object_unref(p_graph);
   g_object_unref(p_buf);
   return (b_ok);
}

/* --- geometric transform nodes (decision #35) ---------------------------
 *
 * Measured with a 3x2 probe on gegl 0.4.72: gegl:rotate's positive degrees
 * turn the image COUNTER-clockwise on screen (y down), and its output extent
 * is offset -- with origin 0,0 a +90 turn lands at x=0,y=-3, and a small
 * angle about the centre gets a bounding box padded by a pixel or two for
 * the sampler. So the Transform's clockwise angles are negated here, and
 * every op that needs coordinates (auto-crop, the user's crop) reads the
 * live bounding box of its input node and offsets by its origin, cropping
 * to the analytic transform_base_size so the output is exactly the size the
 * crop tool laid its rectangle out on. */

/* A gegl:crop of the analytic size d_w x d_h centred on the point (d_cx,
 * d_cy) the straighten turned about -- NOT on the rotated node's bounding
 * box, which GEGL pads asymmetrically for the sampler (measured: a 400x300
 * at 1 degree gets a -3,-4 origin and a 406x308 extent), so centring on it
 * shifted the crop by up to a pixel and let antialiased edge pixels in.
 * Whole-pixel offsets: an integer crop cannot be truer than that, and the
 * half-pixel this rounding can cost is inside TRANSFORM_AUTOCROP_INSET. */
static GeglNode *
_append_centred_crop(GeglNode *p_graph, GeglNode *p_prev, gdouble d_cx,
                     gdouble d_cy, gdouble d_w, gdouble d_h) {
   gdouble   d_x = round(d_cx - d_w / 2.0);
   gdouble   d_y = round(d_cy - d_h / 2.0);
   GeglNode *p_crop =
      gegl_node_new_child(p_graph, "operation", "gegl:crop", "x", d_x, "y", d_y,
                          "width", d_w, "height", d_h, NULL);
   gegl_node_link(p_prev, p_crop);
   return (p_crop);
}

/* `[` / `]`: i_quarter clockwise quarter turns. Origin (0, 0) with the
 * nearest sampler makes it a pure pixel permutation -- no resampling blur,
 * which a centre origin would introduce for an odd width - height. */
static GeglNode *
_append_quarter_turn(GeglNode *p_graph, GeglNode *p_prev, gint i_quarter) {
   GeglNode *p_rot = gegl_node_new_child(
      p_graph, "operation", "gegl:rotate", "degrees", -90.0 * i_quarter,
      "origin-x", 0.0, "origin-y", 0.0, "sampler", GEGL_SAMPLER_NEAREST, NULL);
   gegl_node_link(p_prev, p_rot);
   return (p_rot);
}

/* `r`: the straighten angle about the image centre, then a crop to the size
 * transform_straighten_size promises -- the inset inscribed rectangle
 * (auto-crop) or the rotated bounding box -- about that same centre, so the
 * output is exactly transform_base_size and every auto-cropped pixel is
 * fully opaque (tests/test_enhancer.c straighten_autocrop_is_opaque). */
static GeglNode *
_append_straighten(GeglNode *p_graph, GeglNode *p_prev, const Transform *p_xf) {
   GeglRectangle t_bbox = gegl_node_get_bounding_box(p_prev);
   gdouble       d_cx   = t_bbox.x + t_bbox.width / 2.0;
   gdouble       d_cy   = t_bbox.y + t_bbox.height / 2.0;
   GeglNode     *p_rot  = gegl_node_new_child(
      p_graph, "operation", "gegl:rotate", "degrees", -p_xf->d_degrees,
      "origin-x", d_cx, "origin-y", d_cy, NULL);
   gegl_node_link(p_prev, p_rot);
   gdouble d_w, d_h;
   transform_straighten_size(t_bbox.width, t_bbox.height, p_xf->d_degrees,
                             p_xf->b_autocrop, &d_w, &d_h);
   return (_append_centred_crop(p_graph, p_rot, d_cx, d_cy, d_w, d_h));
}

/* `c`: the user's crop, clamped into the base image it was drawn on
 * (transform_effective_crop) and offset by that image's origin. An empty
 * result -- a crop the straighten has pushed entirely outside its base --
 * crops nothing rather than emitting an empty image: the controller keeps
 * such a crop in the state (the title says "crop (outside view)") so a
 * nudge back applies it again, and this skip is what makes that safe. */
static GeglNode *
_append_user_crop(GeglNode *p_graph, GeglNode *p_prev, const Transform *p_xf) {
   GeglRectangle t_bbox = gegl_node_get_bounding_box(p_prev);
   CropRect      t_crop;
   if (!transform_effective_crop(p_xf, t_bbox.width, t_bbox.height, &t_crop)) {
      return (p_prev);
   }
   GeglNode *p_crop = gegl_node_new_child(
      p_graph, "operation", "gegl:crop", "x", t_bbox.x + t_crop.d_x, "y",
      t_bbox.y + t_crop.d_y, "width", t_crop.d_w, "height", t_crop.d_h, NULL);
   gegl_node_link(p_prev, p_crop);
   return (p_crop);
}

/* Append p_xf's ops after p_prev in decision #35's order; returns the new
 * tail (p_prev itself for NULL / the identity). */
static GeglNode *
_append_transform(GeglNode *p_graph, GeglNode *p_prev, const Transform *p_xf) {
   if (p_xf == NULL || transform_is_identity(p_xf)) {
      return (p_prev);
   }
   if (p_xf->i_quarter != 0) {
      p_prev = _append_quarter_turn(p_graph, p_prev, p_xf->i_quarter);
   }
   if (p_xf->d_degrees != 0.0) {
      p_prev = _append_straighten(p_graph, p_prev, p_xf);
   }
   if (p_xf->b_crop) {
      p_prev = _append_user_crop(p_graph, p_prev, p_xf);
   }
   return (p_prev);
}

/* Append the presets enabled in u_mask after p_prev, their pixel lengths
 * scaled by d_px_scale; returns the new tail, or NULL with p_err, whose
 * message then starts with the preset that could not be built ("preset
 * 'Punch': no GEGL operation ..."): with several presets on, the cause
 * alone does not say which one to fix. *p_any is set when at least one
 * was appended. */
static GeglNode *
_append_presets(GeglNode *p_graph, GeglNode *p_prev, const GPtrArray *p_presets,
                guint32 u_mask, gdouble d_px_scale, gboolean *p_any,
                GError **p_err) {
   for (guint u = 0; u < p_presets->len && u < GGAZE_ENHANCE_MAX_PRESETS; u++) {
      if ((u_mask & GGAZE_ENHANCE_BIT(u)) == 0) {
         continue;
      }
      const EnhancerPreset *p_pr = g_ptr_array_index((GPtrArray *)p_presets, u);
      p_prev = _append_preset(p_graph, p_prev, p_pr, d_px_scale, p_err);
      if (p_prev == NULL) {
         g_prefix_error(p_err, "preset '%s': ", p_pr->c_name);
         return (NULL);
      }
      *p_any = TRUE;
   }
   return (p_prev);
}

/* The presets' output cut back to p_in's extent (3o4). A colour op leaves
 * the extent alone, but an area op in a user preset grows it -- measured:
 * gegl:box-blur radius=4 turns 64x48 into (-4,-4) 72x56, a drop shadow
 * adds its offset -- and everything after the presets reads the size of
 * what it is handed: the export wrote the padded image, the quarter turn
 * and the straighten took the padded box for the image, and the user's
 * crop, offset by the box's origin, came out shifted by the radius, while
 * the controller, the logical size and the crop overlay all work from the
 * image's own size (transform_output_size). So the picture the presets
 * make is the image's rectangle and nothing else. Only appended when the
 * box really differs: a chain of colour presets is built exactly as
 * before. Returns the new tail (p_prev itself when nothing grew). */
static GeglNode *
_append_extent_crop(GeglNode *p_graph, GeglNode *p_prev, GeglBuffer *p_in) {
   const GeglRectangle *p_ext  = gegl_buffer_get_extent(p_in);
   GeglRectangle        t_bbox = gegl_node_get_bounding_box(p_prev);
   if (gegl_rectangle_equal(&t_bbox, p_ext)) {
      return (p_prev);
   }
   GeglNode *p_crop = gegl_node_new_child(
      p_graph, "operation", "gegl:crop", "x", (gdouble)p_ext->x, "y",
      (gdouble)p_ext->y, "width", (gdouble)p_ext->width, "height",
      (gdouble)p_ext->height, NULL);
   gegl_node_link(p_prev, p_crop);
   return (p_crop);
}

/* Run p_in through the presets enabled in u_mask (bit i: row i, in row
 * order) and then the transform p_xf (nullable), and return the sink buffer.
 * The presets' result is cut back to p_in's extent before the transform
 * (_append_extent_crop), so the transform always works on an image of
 * p_in's size. gegl:buffer-sink allocates the output itself: handing it a
 * pre-created buffer leaked one GeglBuffer per apply (the sink replaced the
 * pointer). d_px_scale is how p_in compares with the full-resolution image:
 * the presets' pixel lengths are scaled by it (1: the image itself -- the
 * export, and every chain before 8l2). p_xf must already be in p_in's
 * pixels (transform_scale). */
GeglBuffer *
enhancer_priv_run_chain(GeglBuffer *p_in, const GPtrArray *p_presets,
                        guint32 u_mask, const Transform *p_xf,
                        gdouble d_px_scale, GError **p_err) {
   GeglNode *p_graph = gegl_node_new();
   GeglNode *p_prev  = gegl_node_new_child(
      p_graph, "operation", "gegl:buffer-source", "buffer", p_in, NULL);
   gboolean b_any = FALSE;
   p_prev = _append_presets(p_graph, p_prev, p_presets, u_mask, d_px_scale,
                            &b_any, p_err);
   if (p_prev == NULL) {
      g_object_unref(p_graph);
      return (NULL);
   }
   if (b_any) {
      p_prev = _append_extent_crop(p_graph, p_prev, p_in);
   }
   if (p_xf != NULL && !transform_is_identity(p_xf)) {
      p_prev = _append_transform(p_graph, p_prev, p_xf);
      b_any  = TRUE;
   }
   if (!b_any) {
      g_object_unref(p_graph);
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "enhancer: no preset enabled and no transform");
      return (NULL);
   }
   GeglBuffer *p_out  = NULL;
   GeglNode   *p_sink = gegl_node_new_child(
      p_graph, "operation", "gegl:buffer-sink", "buffer", &p_out, NULL);
   gegl_node_link(p_prev, p_sink);
   gegl_node_process(p_sink);
   g_object_unref(p_graph);
   if (p_out == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "enhancer: processing produced no buffer");
   }
   return (p_out);
}

GeglBuffer *
enhancer_apply_chain(GeglBuffer *p_in, const GPtrArray *p_presets,
                     guint32 u_mask, const Transform *p_xf, GError **p_err) {
   g_return_val_if_fail(p_in != NULL, NULL);
   g_return_val_if_fail(p_presets != NULL, NULL);
   return (enhancer_priv_run_chain(p_in, p_presets, u_mask, p_xf, 1.0, p_err));
}

GeglBuffer *
enhancer_apply(GeglBuffer *p_in, const EnhancerPreset *p_preset,
               GError **p_err) {
   g_return_val_if_fail(p_in != NULL, NULL);
   g_return_val_if_fail(p_preset != NULL, NULL);
   /* A chain of one: the preset is index 0 of a one-entry list. */
   GPtrArray *p_one = g_ptr_array_new();
   g_ptr_array_add(p_one, (gpointer)p_preset);
   GeglBuffer *p_out =
      enhancer_priv_run_chain(p_in, p_one, 1, NULL, 1.0, p_err);
   g_ptr_array_unref(p_one);
   return (p_out);
}

/* --- export (decision #45: the profile travels with the pixels) ---------
 *
 * The buffer's babl format carries the image's colour space (see the
 * ICC-aware load below). gegl:png-save and the JPEG encoder below (as
 * gegl:jpg-save did before zn4, see further down) embed that space's
 * profile, i.e. the bytes babl keeps for the space: the source's own when
 * babl made the space from them, but babl answers a profile equivalent to
 * one it has seen (the same curves, primaries within 0.001:
 * babl_space_match_trc_matrix) with the earlier space and ITS bytes, and
 * re-copies the latest profile onto a grey space it already has. So the
 * export carries an equivalent profile -- same colours, possibly another
 * file's description -- and the source's bytes only when it was the first
 * of its kind this process met. Embedding the source's own bytes would mean
 * carrying them beside the buffer down to the savers; not
 * worth it for identical colours. gegl:webp-save embeds nothing -- and needs no
 * conversion node for it: it reads the buffer as "R'G'B'A u8" with no space,
 * i.e. sRGB, so babl converts the pixels on the way out (a test with
 * gegl:convert-space hidden proves it), and an untagged WebP is exactly what
 * every viewer reads as sRGB. An sRGB buffer (every file without a managed
 * profile) exports exactly as before.
 *
 * How the file reaches the disk (zn4). Nothing appears at the destination
 * until the whole file exists: every format is written to a hidden sibling
 * temp file (the same folder, so the final rename is atomic and needs no
 * space of its own; the navigator lists no dotfile), checked there, and
 * renamed into place. On any failure the temp file is unlinked,
 * the destination is left as it was, and the GError says what the OS
 * said.
 *
 * PNG and WebP are written by GEGL's savers, which report a failed write
 * as a g_warning and nothing else: they returned over a truncated file,
 * which the check this replaces ("a new non-empty file appeared") called a
 * success -- status "Saved", preview no longer dirty, the edit gone. So the
 * temp file is verified (_png_whole, _webp_whole), and when it is not
 * whole the OS is asked why with one more byte (_can_append).
 *
 * JPEG is no longer written by gegl:jpg-save: it runs libjpeg under the
 * default error manager, whose error_exit() calls exit(). A write that
 * failed ("Suspension not allowed here") or a side over 65500 pixels ended
 * the whole process from the export worker, leaving a partial file. ggaze
 * encodes the JPEG itself, with gegl:jpg-save's settings: libjpeg under a
 * longjmp handler (the pattern of loader/intact.c), or gdk-pixbuf's encoder
 * in a build without the `jpeg` feature; an oversized image is refused
 * before either sees it. */

/* The export's own JPEG encoder (_save_jpeg), in the place of a GEGL saver
 * op's name. Compared by pointer. */
static const char SAVER_JPEG[] = "ggaze:jpeg";

#define ENHANCER_JPEG_QUALITY 95
/* The most a side of a JPEG may be (libjpeg's JPEG_MAX_DIMENSION). */
#define ENHANCER_JPEG_MAX_SIDE 65500

/* Pick the saver from the output extension: a GEGL op's name for PNG and
 * WebP, SAVER_JPEG for JPEG. NULL if the extension is unsupported / the op
 * is not installed. ju0: never write JPEG bytes into a .png. */
static const char *
_saver_for_ext(GFile *p_out) {
   char       *c_base = g_file_get_basename(p_out);
   const char *c_dot  = strrchr(c_base, '.');
   const char *c_op   = NULL;
   if (_ext_supported(c_dot)) {
      if (g_ascii_strcasecmp(c_dot, ".png") == 0) {
         c_op = "gegl:png-save";
      } else if (g_ascii_strcasecmp(c_dot, ".webp") == 0) {
         c_op = "gegl:webp-save";
      } else {
         c_op = SAVER_JPEG;
      }
   }
   g_free(c_base);
   /* webp-save ships as a plugin; only promise it if installed. */
   if (c_op != NULL && c_op != SAVER_JPEG && !_has_op(c_op)) {
      return (NULL);
   }
   return (c_op);
}

/* What a failed write or open is reported as: GIO's error, which carries
 * the OS's own words ("Error writing to file: No space left on device")
 * under the matching G_IO_ERROR code, behind what the export was doing. */
#define WRITE_FAILED "enhancer: cannot write the export: "

/* --- the JPEG encoder ---------------------------------------------------- */

#if GGAZE_HAVE_JPEG

/* libjpeg's error manager with a way back: error_exit() longjmps instead
 * of calling exit(). */
typedef struct {
   struct jpeg_error_mgr pub;
   jmp_buf               buf;
} _JpegErr;

static void
_jpeg_error_exit(j_common_ptr p_cinfo) {
   longjmp(((_JpegErr *)p_cinfo->err)->buf, 1);
}

/* The destination manager: libjpeg fills c_block, which goes straight to
 * the temp file's stream, so the encoded file is never held in memory and
 * a failed write is known by its own error (p_write_err; NULL when the
 * longjmp was for an error of libjpeg's). On the heap, so what is set
 * after setjmp() can be read after the longjmp. */
typedef struct {
   struct jpeg_destination_mgr pub;
   GOutputStream              *p_os; /* borrowed */
   GError                     *p_write_err;
   JOCTET                      c_block[65536];
} _JpegDest;

static void
_jpeg_dest_init(j_compress_ptr p_c) {
   _JpegDest *p_dest            = (_JpegDest *)p_c->dest;
   p_dest->pub.next_output_byte = p_dest->c_block;
   p_dest->pub.free_in_buffer   = sizeof(p_dest->c_block);
}

/* Write the first u_len bytes of the block and start it over. A failed
 * write leaves through the error handler with its error kept: returning
 * FALSE would only make libjpeg raise "Suspension not allowed here". */
static void
_jpeg_dest_flush(j_compress_ptr p_c, gsize u_len) {
   _JpegDest *p_dest = (_JpegDest *)p_c->dest;
   if (!g_output_stream_write_all(p_dest->p_os, p_dest->c_block, u_len, NULL,
                                  NULL, &p_dest->p_write_err)) {
      longjmp(((_JpegErr *)p_c->err)->buf, 1);
   }
   _jpeg_dest_init(p_c);
}

/* libjpeg calls this with the block FULL, whatever free_in_buffer says. */
static boolean
_jpeg_dest_empty(j_compress_ptr p_c) {
   _jpeg_dest_flush(p_c, sizeof(((_JpegDest *)p_c->dest)->c_block));
   return (TRUE);
}

static void
_jpeg_dest_term(j_compress_ptr p_c) {
   _JpegDest *p_dest = (_JpegDest *)p_c->dest;
   _jpeg_dest_flush(p_c, sizeof(p_dest->c_block) - p_dest->pub.free_in_buffer);
}

/* gegl:jpg-save's settings, so the copy is the file it always was: RGB
 * rows, quality 95, optimised Huffman tables, progressive, no chroma
 * subsampling. */
static void
_jpeg_configure(j_compress_ptr p_c, _JpegDest *p_dest, gint i_w, gint i_h) {
   p_dest->pub.init_destination    = _jpeg_dest_init;
   p_dest->pub.empty_output_buffer = _jpeg_dest_empty;
   p_dest->pub.term_destination    = _jpeg_dest_term;
   p_c->dest                       = &p_dest->pub;
   p_c->image_width                = (JDIMENSION)i_w;
   p_c->image_height               = (JDIMENSION)i_h;
   p_c->input_components           = 3;
   p_c->in_color_space             = JCS_RGB;
   jpeg_set_defaults(p_c);
   jpeg_set_quality(p_c, ENHANCER_JPEG_QUALITY, TRUE);
   p_c->optimize_coding = TRUE;
   jpeg_simple_progression(p_c);
   for (gint i = 0; i < 3; i++) {
      p_c->comp_info[i].h_samp_factor = 1;
      p_c->comp_info[i].v_samp_factor = 1;
   }
}

/* One APP2 segment holds this much of a profile: 65533 bytes of payload
 * less the 14 of "ICC_PROFILE\0", the segment's number and their count. */
#define JPEG_ICC_PART 65519

/* Embed p_space's ICC profile (the bytes babl keeps for it, see "export"
 * above) as APP2 segments, right after the header as the ICC spec asks.
 * A profile past 255 segments cannot be numbered and is left out. */
static void
_jpeg_write_icc(j_compress_ptr p_c, const Babl *p_space) {
   static const char TAG[12] = "ICC_PROFILE";
   int               i_len   = 0;
   const char       *p_icc   = babl_space_get_icc(p_space, &i_len);
   guint             u_len   = p_icc != NULL && i_len > 0 ? (guint)i_len : 0;
   guint             u_parts = (u_len + JPEG_ICC_PART - 1) / JPEG_ICC_PART;
   for (guint u = 0; u_parts <= 255 && u < u_parts; u++) {
      const char *p_part = p_icc + (gsize)u * JPEG_ICC_PART;
      guint       u_part = MIN(u_len - u * JPEG_ICC_PART, JPEG_ICC_PART);
      jpeg_write_m_header(p_c, JPEG_APP0 + 2, u_part + 14);
      for (guint i = 0; i < sizeof(TAG); i++) {
         jpeg_write_m_byte(p_c, TAG[i]);
      }
      jpeg_write_m_byte(p_c, (int)u + 1);
      jpeg_write_m_byte(p_c, (int)u_parts);
      for (guint i = 0; i < u_part; i++) {
         jpeg_write_m_byte(p_c, (guchar)p_part[i]);
      }
   }
}

/* What the longjmp was for: the failed write (taken from p_dest), else
 * libjpeg's own message. */
static void
_jpeg_set_error(j_compress_ptr p_c, _JpegDest *p_dest, GError **p_err) {
   if (p_dest->p_write_err != NULL) {
      g_propagate_prefixed_error(p_err, g_steal_pointer(&p_dest->p_write_err),
                                 WRITE_FAILED);
      return;
   }
   char c_msg[JMSG_LENGTH_MAX] = "";
   (*p_c->err->format_message)((j_common_ptr)p_c, c_msg);
   g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
               "enhancer: JPEG encoder: %s", c_msg);
}

/* Encode p_buf to p_os as a JPEG, a row at a time (as gegl:jpg-save read
 * it), in the buffer's own colour space with that space's profile
 * embedded. FALSE with p_err set when a write fails or libjpeg gives up;
 * never exits. No local set after setjmp() is read after the longjmp. */
static gboolean
_encode_jpeg(GeglBuffer *p_buf, GOutputStream *p_os, GError **p_err) {
   const GeglRectangle *p_ext = gegl_buffer_get_extent(p_buf);
   const Babl *p_space = babl_format_get_space(gegl_buffer_get_format(p_buf));
   const Babl *p_fmt   = babl_format_with_space("R'G'B' u8", p_space);
   struct jpeg_compress_struct t_c;
   _JpegErr                    t_err;
   _JpegDest                  *p_dest = g_new0(_JpegDest, 1);
   JSAMPLE                    *p_row  = g_malloc((gsize)p_ext->width * 3);
   p_dest->p_os                       = p_os;
   t_c.err                            = jpeg_std_error(&t_err.pub);
   t_err.pub.error_exit               = _jpeg_error_exit;
   if (setjmp(t_err.buf)) {
      _jpeg_set_error(&t_c, p_dest, p_err);
      jpeg_destroy_compress(&t_c);
      g_free(p_row);
      g_free(p_dest);
      return (FALSE);
   }
   jpeg_create_compress(&t_c);
   _jpeg_configure(&t_c, p_dest, p_ext->width, p_ext->height);
   jpeg_start_compress(&t_c, TRUE);
   _jpeg_write_icc(&t_c, p_space);
   while (t_c.next_scanline < t_c.image_height) {
      GeglRectangle t_line = {p_ext->x, p_ext->y + (gint)t_c.next_scanline,
                              p_ext->width, 1};
      gegl_buffer_get(p_buf, &t_line, 1.0, p_fmt, p_row, GEGL_AUTO_ROWSTRIDE,
                      GEGL_ABYSS_NONE);
      jpeg_write_scanlines(&t_c, &p_row, 1);
   }
   jpeg_finish_compress(&t_c);
   jpeg_destroy_compress(&t_c);
   g_free(p_row);
   g_free(p_dest);
   return (TRUE);
}

#else /* !GGAZE_HAVE_JPEG */

/* The same JPEG from gdk-pixbuf's encoder, for a build without the `jpeg`
 * feature (no libjpeg to link): quality 95 and the space's profile, but
 * the encoder's own sampling and scan layout, and the whole image held as
 * RGB8 beside the encoded file while it runs. It reports a failure as a
 * GError and never exits, which is what matters here. */
static gboolean
_encode_jpeg(GeglBuffer *p_buf, GOutputStream *p_os, GError **p_err) {
   const GeglRectangle *p_ext = gegl_buffer_get_extent(p_buf);
   const Babl *p_space = babl_format_get_space(gegl_buffer_get_format(p_buf));
   const Babl *p_fmt   = babl_format_with_space("R'G'B' u8", p_space);
   gint        i_w = p_ext->width, i_h = p_ext->height, i_len = 0;
   guchar     *p_px = g_malloc((gsize)i_w * i_h * 3);
   gegl_buffer_get(p_buf, p_ext, 1.0, p_fmt, p_px, i_w * 3, GEGL_ABYSS_NONE);
   GdkPixbuf *p_pix = gdk_pixbuf_new_from_data(
      p_px, GDK_COLORSPACE_RGB, FALSE, 8, i_w, i_h, i_w * 3, NULL, NULL);
   const char *p_icc = babl_space_get_icc(p_space, &i_len);
   char       *c_icc = p_icc != NULL && i_len > 0
                          ? g_base64_encode((const guchar *)p_icc, (gsize)i_len)
                          : NULL;
   char       *c_q   = g_strdup_printf("%d", ENHANCER_JPEG_QUALITY);
   gchar      *p_out = NULL;
   gsize       u_out = 0;
   gboolean    b_ok  = gdk_pixbuf_save_to_buffer(
      p_pix, &p_out, &u_out, "jpeg", p_err, "quality", c_q,
      c_icc != NULL ? "icc-profile" : NULL, c_icc, NULL);
   if (!b_ok) {
      g_prefix_error(p_err, "enhancer: JPEG encoder: ");
   } else if (!g_output_stream_write_all(p_os, p_out, u_out, NULL, NULL,
                                         p_err)) {
      g_prefix_error(p_err, WRITE_FAILED);
      b_ok = FALSE;
   }
   g_free(p_out);
   g_free(c_q);
   g_free(c_icc);
   g_object_unref(p_pix);
   g_free(p_px);
   return (b_ok);
}

#endif /* GGAZE_HAVE_JPEG */

/* Encode p_buf as a JPEG into the NEW file c_tmp (created exclusively,
 * with the mode any new file gets). A side JPEG cannot hold is refused
 * here, before any encoder runs (libjpeg's own refusal was the exit()
 * described above). */
static gboolean
_save_jpeg(GeglBuffer *p_buf, const char *c_tmp, GError **p_err) {
   gint i_w = gegl_buffer_get_width(p_buf);
   gint i_h = gegl_buffer_get_height(p_buf);
   if (i_w < 1 || i_h < 1 || i_w > ENHANCER_JPEG_MAX_SIDE ||
       i_h > ENHANCER_JPEG_MAX_SIDE) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "enhancer: a JPEG holds 1 to %d pixels a side "
                  "(the image is %dx%d)",
                  ENHANCER_JPEG_MAX_SIDE, i_w, i_h);
      return (FALSE);
   }
   GFile             *p_tmp = g_file_new_for_path(c_tmp);
   GFileOutputStream *p_os =
      g_file_create(p_tmp, G_FILE_CREATE_NONE, NULL, p_err);
   g_object_unref(p_tmp);
   if (p_os == NULL) {
      g_prefix_error(p_err, WRITE_FAILED);
      return (FALSE);
   }
   gboolean b_ok = _encode_jpeg(p_buf, G_OUTPUT_STREAM(p_os), p_err);
   if (b_ok && !g_output_stream_close(G_OUTPUT_STREAM(p_os), NULL, p_err)) {
      g_prefix_error(p_err, WRITE_FAILED);
      b_ok = FALSE;
   }
   g_object_unref(p_os); /* closes it, if a failure above left it open */
   return (b_ok);
}

/* --- GEGL's savers (PNG, WebP) and the check of what they wrote ---------- */

/* Run the save graph: buffer-source -> the saver op at c_path. The op
 * reports nothing: see _save_via_gegl. */
static void
_run_save_graph(GeglBuffer *p_buf, const char *c_op, const char *c_path) {
   GeglNode *p_graph = gegl_node_new();
   GeglNode *p_src   = gegl_node_new_child(
      p_graph, "operation", "gegl:buffer-source", "buffer", p_buf, NULL);
   GeglNode *p_save =
      gegl_node_new_child(p_graph, "operation", c_op, "path", c_path, NULL);
   gegl_node_link(p_src, p_save);
   gegl_node_process(p_save);
   g_object_unref(p_graph);
}

/* Read u_n bytes of c_path into p_out -- its last u_n with b_tail, else its
 * first -- and its size into *pu_size. FALSE if it cannot be read or is
 * shorter than that. */
static gboolean
_read_edge(const char *c_path, gboolean b_tail, guint8 *p_out, gsize u_n,
           guint64 *pu_size) {
   GFile            *p_file = g_file_new_for_path(c_path);
   GFileInputStream *p_in   = g_file_read(p_file, NULL, NULL);
   GSeekable        *p_seek = (GSeekable *)p_in;
   gsize             u_got  = 0;
   gboolean          b_ok   = FALSE;
   g_object_unref(p_file);
   if (p_in == NULL) {
      return (FALSE);
   }
   if (g_seekable_seek(p_seek, 0, G_SEEK_END, NULL, NULL)) {
      *pu_size = (guint64)g_seekable_tell(p_seek);
      b_ok     = *pu_size >= u_n;
   }
   if (b_ok) {
      goffset i_at = b_tail ? (goffset)(*pu_size - u_n) : 0;
      b_ok         = g_seekable_seek(p_seek, i_at, G_SEEK_SET, NULL, NULL);
   }
   if (b_ok) {
      g_input_stream_read_all(G_INPUT_STREAM(p_in), p_out, u_n, &u_got, NULL,
                              NULL);
      b_ok = u_got == u_n;
   }
   g_object_unref(p_in);
   return (b_ok);
}

/* How a PNG file starts. */
static const guint8 PNG_SIGNATURE[8] = {0x89, 'P',  'N',  'G',
                                        '\r', '\n', 0x1a, '\n'};

/* Chunk data is read through the CRC in blocks of this size. */
#define PNG_WALK_BLOCK 65536u

/* The big-endian 32-bit number at p (byte by byte: p is not aligned). */
static guint32
_be32(const guint8 *p) {
   return (((guint32)p[0] << 24) | ((guint32)p[1] << 16) |
           ((guint32)p[2] << 8) | (guint32)p[3]);
}

/* Read one chunk of the PNG on p_in and check its CRC. TRUE with
 * *pb_end set iff it was IEND; FALSE (p_err set) when the stream ends
 * inside it, cannot be read, or the stored CRC does not match the type and
 * data read. */
static gboolean
_png_chunk_sound(GInputStream *p_in, guint8 *p_block, gboolean *pb_end,
                 GError **p_err) {
   guint8 c_head[8];
   guint8 c_crc[4];
   if (streamread_exact(p_in, c_head, sizeof(c_head), p_err) != STREAMREAD_OK) {
      return (FALSE);
   }
   guint64 u_left = _be32(c_head);
   guint32 u_crc  = streamread_crc32(STREAMREAD_CRC32_INIT, c_head + 4, 4);
   while (u_left > 0) {
      gsize u_n = (gsize)MIN(u_left, (guint64)PNG_WALK_BLOCK);
      if (streamread_exact(p_in, p_block, u_n, p_err) != STREAMREAD_OK) {
         return (FALSE);
      }
      u_crc = streamread_crc32(u_crc, p_block, u_n);
      u_left -= u_n;
   }
   if (streamread_exact(p_in, c_crc, sizeof(c_crc), p_err) != STREAMREAD_OK) {
      return (FALSE);
   }
   if ((u_crc ^ STREAMREAD_CRC32_INIT) != _be32(c_crc)) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                  "a PNG chunk failed its checksum");
      return (FALSE);
   }
   *pb_end = (memcmp(c_head + 4, "IEND", 4) == 0);
   return (TRUE);
}

/* TRUE iff the stream is a PNG signature followed by chunks that each pass
 * their CRC, the last of them IEND with nothing behind it. No size limit
 * and no inflating: this is the check for an export too large for
 * intact_png's caps, and what it has to notice is a write that was lost --
 * which breaks a chunk's CRC or the chunk framing, wherever it fell. */
static gboolean
_png_stream_sound(GInputStream *p_in, GError **p_err) {
   guint8   c_sig[sizeof(PNG_SIGNATURE)];
   guint8  *p_block = g_malloc(PNG_WALK_BLOCK);
   gboolean b_end   = FALSE;
   gboolean b_ok =
      streamread_exact(p_in, c_sig, sizeof(c_sig), p_err) == STREAMREAD_OK &&
      memcmp(c_sig, PNG_SIGNATURE, sizeof(c_sig)) == 0;
   while (b_ok && !b_end) {
      b_ok = _png_chunk_sound(p_in, p_block, &b_end, p_err);
   }
   if (b_ok) { /* IEND must be the end of the file */
      b_ok = streamread_exact(p_in, c_sig, 1, NULL) == STREAMREAD_EOF;
   }
   g_free(p_block);
   if (!b_ok && p_err != NULL && *p_err == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                  "the PNG is incomplete");
   }
   return (b_ok);
}

/* _png_stream_sound on the file c_tmp. */
static gboolean
_png_chunks_sound(const char *c_tmp, GError **p_err) {
   GFile            *p_file = g_file_new_for_path(c_tmp);
   GFileInputStream *p_raw  = g_file_read(p_file, NULL, p_err);
   g_object_unref(p_file);
   if (p_raw == NULL) {
      return (FALSE);
   }
   GInputStream *p_in = g_buffered_input_stream_new(G_INPUT_STREAM(p_raw));
   gboolean      b_ok = _png_stream_sound(p_in, p_err);
   g_object_unref(p_in);
   g_object_unref(p_raw);
   return (b_ok);
}

/* TRUE iff the PNG just written to c_tmp is whole. intact_png is the full
 * check (structure, CRCs, the image data inflated to its exact size), but
 * it applies the LOADER's size caps, and an export may exceed them (a side
 * over 32768 px, or over 100 MP: e.g. a 9000x7000 picture straightened
 * without auto-crop). Such a file is checked chunk by chunk instead. It
 * used to be accepted when its last 12 bytes were IEND -- but
 * gegl:png-save does not stop at a failed write (it prints a warning and
 * libpng carries on), so ONE lost write followed by good ones left a hole
 * in a file that still ended in IEND, and it was reported "Saved". */
static gboolean
_png_whole(const char *c_tmp, GError **p_err) {
   GFile   *p_tmp = g_file_new_for_path(c_tmp);
   GError  *p_why = NULL;
   gboolean b_ok  = intact_png(p_tmp, NULL, NULL, &p_why);
   g_object_unref(p_tmp);
   if (!b_ok && g_error_matches(p_why, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
      g_clear_error(&p_why);
      b_ok = _png_chunks_sound(c_tmp, &p_why);
   }
   if (!b_ok) {
      g_propagate_error(p_err, p_why);
   }
   return (b_ok);
}

gboolean
enhancer_test_png_is_whole(const char *c_path, GError **p_err) {
   return (_png_whole(c_path, p_err));
}

/* TRUE iff the WebP at c_tmp is whole: the RIFF header (which libwebp
 * writes first, with the final size in it) accounts for exactly the
 * file's length. The saver only ever appends, so any write that failed
 * leaves the file shorter than that; no decode is needed to tell, and no
 * WebP decoder is certain to be installed. */
static gboolean
_webp_whole(const char *c_tmp, GError **p_err) {
   guint8  c_hdr[12];
   guint64 u_size = 0;
   guint32 u_riff = 0;
   if (_read_edge(c_tmp, FALSE, c_hdr, sizeof(c_hdr), &u_size)) {
      memcpy(&u_riff, c_hdr + 4, sizeof(u_riff));
      if (memcmp(c_hdr, "RIFF", 4) == 0 && memcmp(c_hdr + 8, "WEBP", 4) == 0 &&
          (guint64)GUINT32_FROM_LE(u_riff) + 8 == u_size) {
         return (TRUE);
      }
   }
   g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
               "WebP is missing or cut short");
   return (FALSE);
}

/* Why could the saver not write c_tmp whole? GEGL keeps the reason to
 * itself, so ask the OS the same question: append one byte (creating the
 * file if the saver never could). FALSE with that write's error -- what a
 * full disk, a quota, a read-only or missing folder answer -- or TRUE when
 * the write now goes through. The caller unlinks c_tmp either way. */
static gboolean
_can_append(const char *c_tmp, GError **p_err) {
   GFile             *p_tmp = g_file_new_for_path(c_tmp);
   GFileOutputStream *p_os  = NULL;
   gboolean           b_ok  = FALSE;
   p_os = g_file_append_to(p_tmp, G_FILE_CREATE_NONE, NULL, p_err);
   g_object_unref(p_tmp);
   if (p_os == NULL) {
      return (FALSE);
   }
   if (g_output_stream_write_all(G_OUTPUT_STREAM(p_os), "", 1, NULL, NULL,
                                 p_err)) {
      b_ok = g_output_stream_close(G_OUTPUT_STREAM(p_os), NULL, p_err);
   }
   g_object_unref(p_os);
   return (b_ok);
}

/* Have the GEGL saver c_op write p_buf to c_tmp and verify the file: the
 * op itself returns nothing to go by. FALSE with the OS's reason when
 * there is one, else with what the check found. */
static gboolean
_save_via_gegl(GeglBuffer *p_buf, const char *c_op, const char *c_tmp,
               GError **p_err) {
   GError *p_why = NULL;
   _run_save_graph(p_buf, c_op, c_tmp);
   gboolean b_ok = g_str_equal(c_op, "gegl:png-save")
                      ? _png_whole(c_tmp, &p_why)
                      : _webp_whole(c_tmp, &p_why);
   if (b_ok) {
      return (TRUE);
   }
   if (!_can_append(c_tmp, p_err)) {
      g_prefix_error(p_err, WRITE_FAILED);
   } else {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "enhancer: the export was not written whole (%s)",
                  p_why->message);
   }
   g_clear_error(&p_why);
   return (FALSE);
}

/* --- temp file, then rename ---------------------------------------------- */

/* An error for a call that failed with i_errno: c_what, then the OS's own
 * words for it, under the matching G_IO_ERROR code. */
static void
_set_errno_error(GError **p_err, const char *c_what, int i_errno) {
   g_set_error(p_err, G_IO_ERROR, g_io_error_from_errno(i_errno),
               "enhancer: %s: %s", c_what, g_strerror(i_errno));
}

/* A destination that already exists must be one the user may overwrite.
 * The rename below would replace a read-only file as readily as any other
 * (the FOLDER's permissions decide a rename), which a saver opening the
 * destination itself never did (ku0). */
static gboolean
_dest_writable(const char *c_path, GError **p_err) {
   if (g_access(c_path, F_OK) != 0 || g_access(c_path, W_OK) == 0) {
      return (TRUE);
   }
   _set_errno_error(p_err, "cannot replace the file there", errno);
   return (FALSE);
}

/* A hidden name beside c_path for the file in the making. Short and
 * fixed-length, so a destination near NAME_MAX still gets one. */
static char *
_temp_sibling(const char *c_path) {
   char *c_dir  = g_path_get_dirname(c_path);
   char *c_name = g_strdup_printf(".ggaze-save-%08x.part", g_random_int());
   char *c_tmp  = g_build_filename(c_dir, c_name, NULL);
   g_free(c_name);
   g_free(c_dir);
   return (c_tmp);
}

/* A reserved name was free when Save was pressed. Only an atomic
 * no-replace operation can guarantee another writer did not win the
 * race while we were rendering. Explicit, unreserved destinations
 * retain the low-level API's replace semantics. */
static int
_publish(const char *c_tmp, const char *c_path, gboolean b_reserved) {
   if (!b_reserved) {
      return (g_rename(c_tmp, c_path));
   }
#if defined(__linux__) && defined(RENAME_NOREPLACE)
   return (renameat2(AT_FDCWD, c_tmp, AT_FDCWD, c_path, RENAME_NOREPLACE));
#else
   if (link(c_tmp, c_path) != 0) {
      return (-1);
   }
   g_unlink(c_tmp);
   return (0);
#endif
}

/* Write p_buf with saver c_op to a temp file beside c_path and rename it
 * into place. TRUE iff c_path is now the whole new file; otherwise the
 * temp file is gone, c_path is untouched and p_err names the cause. */
static gboolean
_write_export(GeglBuffer *p_buf, const char *c_op, const char *c_path,
              gboolean b_reserved, GError **p_err) {
   if (!_dest_writable(c_path, p_err)) {
      return (FALSE);
   }
   char    *c_tmp = _temp_sibling(c_path);
   gboolean b_ok  = c_op == SAVER_JPEG
                       ? _save_jpeg(p_buf, c_tmp, p_err)
                       : _save_via_gegl(p_buf, c_op, c_tmp, p_err);
   if (b_ok && _publish(c_tmp, c_path, b_reserved) != 0) {
      _set_errno_error(p_err, "cannot put the export in place", errno);
      b_ok = FALSE;
   }
   if (!b_ok) {
      g_unlink(c_tmp);
   }
   g_free(c_tmp);
   return (b_ok);
}

/* Save p_buf to p_out with the format chosen by the output extension
 * (ju0: jpg q95 / png / webp), through a temp file (zn4, "export" above).
 * Returns TRUE iff p_out is the complete new file. */
static gboolean
_save_buffer(GeglBuffer *p_buf, GFile *p_out, GError **p_err) {
   char *c_path = g_file_get_path(p_out);
   if (c_path == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "enhancer: non-local export path");
      return (FALSE);
   }
   const char *c_op = _saver_for_ext(p_out);
   if (c_op == NULL) {
      g_free(c_path);
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                  "enhancer: unsupported export extension");
      return (FALSE);
   }
   g_mutex_lock(&m_reserved);
   gboolean b_reserved = _dest_reserved(p_out, NULL);
   g_mutex_unlock(&m_reserved);
   gboolean b_ok = _write_export(p_buf, c_op, c_path, b_reserved, p_err);
   g_free(c_path);
   return (b_ok);
}

gboolean
enhancer_export(GeglBuffer *p_in, const EnhancerPreset *p_preset, GFile *p_out,
                GError **p_err) {
   g_return_val_if_fail(p_in != NULL, FALSE);
   g_return_val_if_fail(p_out != NULL, FALSE);
   GeglBuffer *p_buf = enhancer_apply(p_in, p_preset, p_err);
   if (p_buf == NULL) {
      return (FALSE);
   }
   gboolean b_ok = _save_buffer(p_buf, p_out, p_err);
   g_object_unref(p_buf);
   return (b_ok);
}

/* Export p_in with the enabled-preset chain (u_mask) and the transform
 * composed, to p_out. */
gboolean
enhancer_export_chain(GeglBuffer *p_in, const GPtrArray *p_presets,
                      guint32 u_mask, const Transform *p_xf, GFile *p_out,
                      GError **p_err) {
   g_return_val_if_fail(p_in != NULL, FALSE);
   g_return_val_if_fail(p_out != NULL, FALSE);
   g_return_val_if_fail(p_presets != NULL, FALSE);
   GeglBuffer *p_buf =
      enhancer_apply_chain(p_in, p_presets, u_mask, p_xf, p_err);
   if (p_buf == NULL) {
      return (FALSE);
   }
   gboolean b_ok = _save_buffer(p_buf, p_out, p_err);
   g_object_unref(p_buf);
   return (b_ok);
}

/* --- async export (the `s` key / Save button) ---------------------------- */

typedef struct {
   GFile       *p_src;       /* owned */
   GFile       *p_out;       /* owned */
   char        *c_stage_dir; /* private sibling directory for in-place saves */
   TextureStamp t_source;
   GPtrArray   *p_presets; /* owned deep copy */
   guint32      u_mask;
   Transform    t_xf; /* by value: a snapshot the tools cannot nudge under
                       * the worker */
} _ExportReq;

static void
_export_req_free(_ExportReq *p_req) {
   if (p_req->c_stage_dir != NULL) {
      g_unlink(g_file_peek_path(p_req->p_out));
      g_rmdir(p_req->c_stage_dir);
      g_free(p_req->c_stage_dir);
   }
   g_clear_object(&p_req->p_src);
   g_clear_object(&p_req->p_out);
   g_clear_pointer(&p_req->p_presets, g_ptr_array_unref);
   g_free(p_req);
}

/* A still PNG reaches IDAT without an animation control chunk. Skip
 * metadata by length rather than scanning pixel or profile bytes. */
static gboolean
_still_png(FILE *p_file) {
   guint8 a_chunk[8];
   if (fseek(p_file, 8, SEEK_SET) != 0) {
      return (FALSE);
   }
   while (fread(a_chunk, 1, 8, p_file) == 8) {
      if (memcmp(a_chunk + 4, "IDAT", 4) == 0) {
         return (TRUE);
      }
      guint32 u_size = _be32(a_chunk);
      if (memcmp(a_chunk + 4, "acTL", 4) == 0 || u_size > G_MAXINT - 4 ||
          fseek(p_file, u_size + 4, SEEK_CUR) != 0) {
         break;
      }
   }
   return (FALSE);
}

/* Loader dispatch uses magic bytes, the encoder uses the extension. Never
 * replace a differently encoded image or flatten a multiframe source. */
static gboolean
_matching_still(GFile *p_src) {
   const char *c_path = g_file_peek_path(p_src);
   FILE       *p_file = g_fopen(c_path, "rb");
   if (p_file == NULL) {
      return (FALSE);
   }
   guint8      a_head[32];
   gsize       u_n   = fread(a_head, 1, sizeof(a_head), p_file);
   GgazeFormat e_fmt = detect_format(a_head, u_n);
   const char *c_ext = strrchr(c_path, '.');
   gboolean    b_ok;
   if (g_ascii_strcasecmp(c_ext, ".png") == 0) {
      b_ok = e_fmt == GGAZE_FMT_PNG && _still_png(p_file);
   } else if (g_ascii_strcasecmp(c_ext, ".webp") == 0) {
      b_ok = e_fmt == GGAZE_FMT_WEBP && u_n > 20 &&
             (memcmp(a_head + 12, "VP8X", 4) != 0 || !(a_head[20] & 2));
   } else {
      b_ok = e_fmt == GGAZE_FMT_JPEG;
   }
   fclose(p_file);
   return (b_ok);
}

/* Render out of sight on the same filesystem. Only finish() can commit,
 * after the caller has checked that the requested edit is still current. */
static gboolean
_stage_replacement(_ExportReq *p_req, GError **p_err) {
   const char *c_path = g_file_peek_path(p_req->p_src);
   GStatBuf    t_stat;
   if (!enhancer_can_replace(p_req->p_src) || g_lstat(c_path, &t_stat) != 0 ||
       !S_ISREG(t_stat.st_mode) || !_matching_still(p_req->p_src)) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Cannot replace this file. Use Save As instead.");
      return (FALSE);
   }
   if (!_dest_writable(c_path, p_err)) {
      return (FALSE);
   }
   char *c_dir   = g_path_get_dirname(c_path);
   char *c_stage = g_build_filename(c_dir, ".ggaze-save-XXXXXX", NULL);
   g_free(c_dir);
   if (g_mkdtemp(c_stage) == NULL) {
      _set_errno_error(p_err, "cannot prepare save", errno);
      g_free(c_stage);
      return (FALSE);
   }
   p_req->c_stage_dir = c_stage;
   GFile *p_dir       = g_file_new_for_path(c_stage);
   char  *c_name      = g_file_get_basename(p_req->p_src);
   g_object_unref(p_req->p_out);
   p_req->p_out = g_file_get_child(p_dir, c_name);
   g_free(c_name);
   g_object_unref(p_dir);
   return (TRUE);
}

static gboolean
_commit_replacement(_ExportReq *p_req, GError **p_err) {
   const char *c_path = g_file_peek_path(p_req->p_src);
   const char *c_tmp  = g_file_peek_path(p_req->p_out);
   GStatBuf    t_stat;
   if (g_lstat(c_path, &t_stat) != 0 || !S_ISREG(t_stat.st_mode) ||
       !texturecache_stamp_matches(p_req->p_src, &p_req->t_source)) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                          "The original changed during save. Please retry.");
      return (FALSE);
   }
   if (!_dest_writable(c_path, p_err)) {
      return (FALSE);
   }
   if (g_chmod(c_tmp, t_stat.st_mode & 0777) || g_rename(c_tmp, c_path)) {
      _set_errno_error(p_err, "cannot replace original", errno);
      return (FALSE);
   }
   return (TRUE);
}

/* The export worker. A cancel is honoured only HERE, before any work: the
 * decode, the chain and the write cannot be stopped, and once they ran the
 * outcome is the write's (the task does not re-check the cancellable, see
 * enhancer_export_chain_async). The destination's reservation (0o4) ends
 * with the export on every path: after a write the file itself holds the
 * name, after a failure or a cancel the name is free again. */
static void
_export_thread(GTask *p_task, gpointer p_src, gpointer p_task_data,
               GCancellable *p_cancel) {
   (void)p_src;
   (void)p_cancel;
   _ExportReq *p_req = (_ExportReq *)p_task_data;
   if (g_task_return_error_if_cancelled(p_task)) {
      enhancer_export_release_dest(p_req->p_out);
      return;
   }
   GError *p_err = NULL;
   if (g_file_equal(p_req->p_src, p_req->p_out) &&
       !_stage_replacement(p_req, &p_err)) {
      g_task_return_error(p_task, p_err);
      return;
   }
   GeglBuffer *p_buf = enhancer_load(p_req->p_src, &p_err);
   gboolean    b_ok  = FALSE;
   if (p_buf != NULL) {
      /* Developing a RAW is a useful export on its own. In that case
       * encode the 16-bit source directly, without an empty edit chain. */
      if (p_req->u_mask == 0 && transform_is_identity(&p_req->t_xf) &&
          loader_raw_name(g_file_peek_path(p_req->p_src))) {
         b_ok = _save_buffer(p_buf, p_req->p_out, &p_err);
      } else {
         b_ok = enhancer_export_chain(p_buf, p_req->p_presets, p_req->u_mask,
                                      &p_req->t_xf, p_req->p_out, &p_err);
      }
      g_object_unref(p_buf);
   }
   enhancer_export_release_dest(p_req->p_out);
   if (!b_ok) {
      if (p_err == NULL) {
         g_set_error(&p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                     "enhancer: export failed (no detail)");
      }
      g_task_return_error(p_task, p_err);
   } else {
      g_task_return_boolean(p_task, TRUE);
   }
}

/* Copy p_xf into *p_dst, the identity when p_xf is NULL. */
void
enhancer_priv_snapshot_transform(Transform *p_dst, const Transform *p_xf) {
   if (p_xf != NULL) {
      *p_dst = *p_xf;
   } else {
      transform_init(p_dst);
   }
}

void
enhancer_export_chain_async(GFile *p_src, const GPtrArray *p_presets,
                            guint32 u_mask, const Transform *p_xf, GFile *p_out,
                            GCancellable *p_cancel, GAsyncReadyCallback p_cb,
                            gpointer p_data) {
   g_return_if_fail(G_IS_FILE(p_src));
   g_return_if_fail(G_IS_FILE(p_out));
   _ExportReq *p_req = g_new0(_ExportReq, 1);
   p_req->p_src      = (GFile *)g_object_ref(p_src);
   p_req->p_out      = (GFile *)g_object_ref(p_out);
   if (g_file_equal(p_src, p_out)) {
      texturecache_stamp_read(p_src, &p_req->t_source);
   }
   p_req->p_presets = enhancer_priv_presets_copy(p_presets);
   p_req->u_mask    = u_mask;
   enhancer_priv_snapshot_transform(&p_req->t_xf, p_xf);
   GTask *p_task = g_task_new(p_src, p_cancel, p_cb, p_data);
   g_task_set_task_data(p_task, p_req, (GDestroyNotify)_export_req_free);
   /* The worker decides what a cancel means (_export_thread). Left on, a
    * cancel after the write turned its TRUE into "Operation was
    * cancelled": a failure reported for a file that is on disk (0o4). */
   g_task_set_check_cancellable(p_task, FALSE);
   g_task_run_in_thread(p_task, _export_thread);
   g_object_unref(p_task);
}

gboolean
enhancer_export_chain_finish(GAsyncResult *p_res, GError **p_err) {
   g_return_val_if_fail(G_IS_TASK(p_res), FALSE);
   _ExportReq *p_req = g_task_get_task_data(G_TASK(p_res));
   return (g_task_propagate_boolean(G_TASK(p_res), p_err) &&
           (p_req->c_stage_dir == NULL || _commit_replacement(p_req, p_err)));
}

#if GGAZE_HAVE_GEGL

/* --- load ------------------------------------------------------------------
 *
 * Both paths give an upright GeglBuffer whose babl format carries the
 * colour space. RAW uses RGB16 and other images use RGBA8.
 *
 * The MANAGED path (decision #45) is for a local PNG or JPEG that embeds
 * an ICC profile babl parses to a space other than sRGB. It decodes
 * through GEGL's own gegl:png-load / gegl:jpg-load, which read that profile
 * and TAG the buffer's format with the space it describes -- they never
 * convert a pixel. That tag is the whole of the colour management: the
 * preset chain runs in the image's own space (GEGL's ops negotiate their
 * formats with the input's space), enhancer_buffer_to_texture() asks babl
 * for sRGB pixels and so gets the colorimetric conversion the preview
 * needs, and the savers write the space's profile back into the export.
 * Why not ggaze's loader plus a tag: gdk-pixbuf may or may not have
 * converted the pixels already (a glycin desktop does, fedora:40's native
 * loaders do not), and tagging converted pixels would manage them twice.
 * The EXIF Orientation is applied here, since GEGL's loaders do not.
 *
 * The managed path is an UPGRADE, never a new verdict: it either yields a
 * buffer it can vouch for or declines, and a declined file takes the
 * LOADER path -- ggaze's own loader, the same decode and the same errors
 * every file got before xb2, its pixels copied as sRGB. (Copied RIGHT
 * since xb2: before it the copy swapped red and blue and kept premultiplied
 * alpha -- see enhancer_priv_load_via_loader -- so the enhance preview of
 * every file, untagged ones included, changed visibly with xb2: it is now
 * what the file holds.) It declines
 *   - a file with no profile, one babl cannot use (a LUT-only RGB profile:
 *     GEGL's loader would tag it sRGB anyway) or one babl identifies as
 *     sRGB -- nothing to manage, and the loader path is faster;
 *   - a profile for another number of colour components than the image
 *     stores (a grey profile on an RGB JPEG, an RGB one on a CMYK file):
 *     it cannot describe these pixels (_space_fits);
 *   - a non-local file (GEGL's loaders take a path) and a build whose GEGL
 *     lacks the loader op;
 *   - whatever the loader's own decode gate refuses (the same sniff, the
 *     same size caps), so the loader then refuses it with its usual error;
 *   - a file loader/intact.h does not vouch for: a truncated container
 *     (gegl:png-load / gegl:jpg-load start the file over on EOF and never
 *     return), a PNG whose image data libpng would reject (the op logs
 *     "failed to open file" and yields a black / partial buffer of the
 *     header's size, with no error), or a JPEG libjpeg gives up on or
 *     that ends before libjpeg is done with it (gegl:jpg-load has no
 *     longjmp handler: libjpeg's default exits the process, and at EOF its
 *     reader starts the file over into "two SOI markers") -- which, in a
 *     build without the `jpeg` feature, is every JPEG, since there is no
 *     libjpeg to check with. A camera-truncated JPEG (no EOI) decodes on
 *     the loader path as it always did;
 *   - a decode whose extent is not the header's (a corrupt header the
 *     checks above could not see);
 *   - a PNG whose iCCP libpng would drop, or that carries a gAMA, cHRM
 *     or sRGB chunk (icc_png_applied_profile): gegl:png-load would tag it
 *     with a space built from those chunks -- outside the slot cap below
 *     -- or with none, not with the profile vetted here.
 *
 * The file-swap window: the managed path opens the file four times for a
 * PNG, five for a JPEG -- the sniff, the profile walk, the completeness
 * walk, the libjpeg pass, GEGL's own open (libexif reads the orientation
 * once more) -- and only the walks before GEGL's vouch for the bytes GEGL
 * then reads. A file REPLACED between them by a truncated one can still
 * spin GEGL's loader in a worker that cannot be cancelled (GEGL processing
 * never can), and one replaced by a JPEG libjpeg gives up on can still
 * exit the process. Holding one descriptor would need GEGL to read from
 * it, which its loaders cannot; the window is kept to the time between
 * the last walk and GEGL's open (the completeness walk also reads the
 * stored size, so no separate header peek opens the file), and the same
 * race exists for gdk-pixbuf's path-taking calls on the loader path
 * (tech-stack.md). The same window lets a swapped-in file's profile (or
 * gAMA) reach babl through GEGL without the profile gate or the slot cap
 * below: a crafted profile could then crash babl or add a space outside
 * the cap. Nothing cheap narrows that further -- re-reading the profile
 * after GEGL's decode would only tell the damage afterwards -- so it is
 * documented (docs/gegl.md) rather than claimed closed.
 *
 * The checks that read a whole file (the PNG inflate, the libjpeg pass)
 * take the worker's GCancellable, so a superseded render stops checking
 * between blocks and declines; GEGL's decode itself, once started, runs to
 * its end. */

/* The loader path (section comment above): ggaze's own loader, so the EXIF
 * Orientation every backend honors (decision #26) is applied, pixels
 * copied into a GeglBuffer tagged sRGB (these decoders make no other
 * promise). Except for native RGB16, pixels use explicit R8G8B8A8 via a
 * texture downloader, which converts whatever memory format the texture
 * has: gdk_texture_download() hands back GDK_MEMORY_DEFAULT --
 * premultiplied B8G8R8A8 on a little-endian host -- and copying that into
 * an "R'G'B'A u8" buffer swapped red and blue (found by xb2's WebP round
 * trip). The downloader is also why there is no gegl:load fallback for a
 * texture that is not RGBA8 any more: every texture converts. */
GeglBuffer *
enhancer_priv_load_via_loader(GFile *p_file, GCancellable *p_cancel,
                              GError **p_err) {
   g_atomic_int_inc(&i_loader_decodes);
   GdkTexture *p_tex = loader_load(p_file, p_cancel, p_err);
   if (p_tex == NULL) {
      return (NULL);
   }
   GeglBuffer *p_buf = enhancer_priv_buffer_from_texture(p_tex, 1.0);
   g_object_unref(p_tex);
   return (p_buf);
}

/* Keep LibRaw's 16-bit samples through the GEGL input. Other textures
 * use straight RGBA8. Wrap scaled inputs without a full-size copy. */
GeglBuffer *
enhancer_priv_buffer_from_texture(GdkTexture *p_tex, gdouble d_scale) {
   gboolean      b_raw = gdk_texture_get_format(p_tex) == GDK_MEMORY_R16G16B16;
   const Babl   *p_fmt = babl_format(b_raw ? "R'G'B' u16" : "R'G'B'A u8");
   GeglRectangle rect  = {0, 0, gdk_texture_get_width(p_tex),
                          gdk_texture_get_height(p_tex)};
   GdkTextureDownloader *p_dl = gdk_texture_downloader_new(p_tex);
   gdk_texture_downloader_set_format(p_dl, b_raw ? GDK_MEMORY_R16G16B16
                                                 : GDK_MEMORY_R8G8B8A8);
   gsize   u_stride = 0;
   GBytes *p_bytes  = gdk_texture_downloader_download_bytes(p_dl, &u_stride);
   gdk_texture_downloader_free(p_dl);
   GeglBuffer *p_buf = NULL;
   if (d_scale >= 1.0) {
      p_buf = gegl_buffer_new(&rect, p_fmt);
      gegl_buffer_set(p_buf, &rect, 0, p_fmt, g_bytes_get_data(p_bytes, NULL),
                      (gint)u_stride);
      g_bytes_unref(p_bytes);
      return (p_buf);
   }
   /* No destroy notify: the wrap is dropped right after the one read, and
    * the bytes outlive it here (GEGL calls a buffer's destroy_fn with two
    * arguments through a one-argument type, which no cast makes clean). */
   GeglBuffer *p_wrap = gegl_buffer_linear_new_from_data(
      (gpointer)g_bytes_get_data(p_bytes, NULL), p_fmt, &rect, (gint)u_stride,
      NULL, NULL);
   p_buf = enhancer_priv_downscale(p_wrap, d_scale);
   g_object_unref(p_wrap);
   g_bytes_unref(p_bytes);
   return (p_buf);
}

/* p_in scaled by d_scale (< 1) into a new tiled buffer of the same format
 * (its colour space included): gegl_buffer_get's scaled read, which boxes
 * down through GEGL's mipmap levels. The 5 s gegl:scale-size took on a
 * 64 MP photo (the old card thumbnails' downscale) is what this replaces. */
GeglBuffer *
enhancer_priv_downscale(GeglBuffer *p_in, gdouble d_scale) {
   const Babl          *p_fmt = gegl_buffer_get_format(p_in);
   const GeglRectangle *p_ext = gegl_buffer_get_extent(p_in);
   gint                 i_w, i_h;
   preview_scale_size(p_ext->width, p_ext->height, d_scale, &i_w, &i_h);
   gint          i_bpp    = babl_format_get_bytes_per_pixel(p_fmt);
   gint          i_stride = i_w * i_bpp;
   guint8       *p_px     = g_malloc((gsize)i_stride * (gsize)i_h);
   GeglRectangle t_out    = {0, 0, i_w, i_h};
   gegl_buffer_get(p_in, &t_out, d_scale, p_fmt, p_px, i_stride,
                   GEGL_ABYSS_CLAMP);
   GeglBuffer *p_out = gegl_buffer_new(&t_out, p_fmt);
   gegl_buffer_set(p_out, &t_out, 0, p_fmt, p_px, i_stride);
   g_free(p_px);
   return (p_out);
}

/* GEGL's ICC-aware loader for p_file, or NULL (with *pe_fmt) when the
 * managed path does not apply: the loader's decode gate on the first
 * bytes (read_all, as the loader reads them), then PNG / JPEG only, and
 * only when the op is installed (both ship with core GEGL). */
static const char *
_gegl_loader_for(GFile *p_file, GgazeFormat *pe_fmt) {
   guint8 c_head[GGAZE_DETECT_SNIFF_LEN];
   gssize i_n = loader_read_header(p_file, NULL, c_head, sizeof(c_head), NULL);
   const char *c_op = NULL;
   *pe_fmt          = GGAZE_FMT_UNKNOWN;
   if (i_n < 0 || !loader_sniff_bytes(c_head, (gsize)i_n, pe_fmt, NULL)) {
      return (NULL);
   }
   if (*pe_fmt == GGAZE_FMT_PNG) {
      c_op = "gegl:png-load";
   } else if (*pe_fmt == GGAZE_FMT_JPEG) {
      c_op = "gegl:jpg-load";
   }
   return (c_op != NULL && _has_op(c_op) ? c_op : NULL);
}

/* --- which profiles babl sees ---------------------------------------------
 *
 * babl_space_from_icc() is not safe on untrusted bytes, in four ways, and
 * the managed path hands it nothing it has not first vetted:
 *   - it reads tag data unchecked, and what it builds from some well-formed
 *     curves overruns its own buffers, trips its assertions or -- for a
 *     curve it cannot invert -- aborts a later conversion:
 *     icc_profile_is_sane() (icc.c) vouches for every tag babl reads and
 *     every curve it builds first;
 *   - on a CMYK profile it keeps whatever LCMS gives back, a NULL
 *     transform included, and the first conversion through that space
 *     crashes: the transform the decode converts through is built here
 *     first (_cmyk_profile_opens), and a profile it fails for declines;
 *   - its space and tone-curve tables are fixed arrays of 100 entries
 *     that are never freed (babl itself fills ~20 spaces and ~5 curves),
 *     and a full space table makes the next babl_space_from_icc()
 *     dereference NULL. So only GGAZE_ENHANCER_MAX_PROFILES distinct
 *     profiles per process that may grow them get to babl, each worth at
 *     most one space and four curves (babl parses rTRC, gTRC, bTRC AND
 *     kTRC of every profile, whatever its colour space): at most 16 + 20
 *     spaces and 64 + 5 curves. A profile costs its slot when babl is
 *     asked about it, whatever babl answers -- a declined one may have
 *     added its curves -- UNLESS babl provably added nothing: it answered
 *     with a space it already had (sRGB, or one an earlier slot's profile
 *     gave, whose curves it therefore had too) and the profile carries no
 *     curve that space does not use (a kTRC on an RGB profile is a new
 *     curve even then). So camera files whose sRGB profiles differ only
 *     in their bytes cost nothing, while no profile the enhancer hands
 *     babl adds to its tables without costing a slot. Past the cap a new
 *     profile is declined -- its file takes the loader path, sRGB, as
 *     before xb2. What GEGL's own loaders make of a file is held to the
 *     same bound by only letting them see files whose profile they will
 *     use: gegl:png-load builds a space and curve of its own from a PNG's
 *     gAMA / cHRM when libpng drops the iCCP (110 such files filled babl's
 *     tables past the cap), so a PNG is managed only when libpng keeps
 *     the iCCP and no such chunk is there (icc_png_applied_profile).
 *     The one way past the bound left is the file-swap window (the load
 *     section): a file replaced after these checks reaches GEGL, and so
 *     babl, unvetted -- its profile or gAMA may add a space per swap;
 *   - a space babl makes may be unusable by NAME, which is how babl and
 *     GEGL find its formats: too long (babl cuts format names at 255
 *     bytes and then confuses two formats) or another space's (babl
 *     names spaces only partly by content). _space_name_ok() declines
 *     those after babl has kept them, at the cost of their slot.
 * A profile babl would decline outright (icc_babl_kind: a class or PCS it
 * does not take, both CLUT directions, no curves or primaries) is never
 * handed to babl and costs nothing. Verdicts are kept per profile (SHA-256
 * of its bytes), so a file seen again costs a checksum and babl is asked
 * about a profile once: those that cost a slot for good (at most the cap
 * of them), slot-free ones up to GGAZE_ENHANCER_MAX_FREE_VERDICTS, the
 * oldest dropped first -- asking babl again about a dropped one is safe,
 * since it adds nothing. A profile babl is not asked about (declined by
 * kind, or a CMYK one LCMS cannot open) keeps no verdict: its checks are
 * header-deep (the LCMS open a few milliseconds) and run again.
 * Whoever asks first pays: the info card's enhancer_would_manage() goes
 * through the same table as the render, so a profile the card asked
 * about has its slot (or verdict) before the enhance ever runs, and the
 * enhance of that file then costs nothing more -- the cap counts distinct
 * profiles per process, not files, whichever path meets them.
 * GEGL's own loaders then make the same babl call on the same bytes, which
 * babl answers from its tables (the same profile gives the same space).
 * They make it four times per decode (the op's bounding box is queried
 * three times -- ours, the graph's prepare and prepare-request -- and the
 * decode reads the profile once more), which is what makes babl's grey
 * branch leak: it re-copies the profile onto the grey space it found each
 * time (docs/gegl.md, "Leaks we cannot fix"). */

#ifndef TYPE_CMYKA_DBL /* not in lcms2.h; babl defines it the same way */
#define TYPE_CMYKA_DBL                                                         \
   (FLOAT_SH(1) | COLORSPACE_SH(PT_CMYK) | EXTRA_SH(1) | CHANNELS_SH(4) |      \
    BYTES_SH(0))
#endif
#ifndef TYPE_RGBA_DBL
#define TYPE_RGBA_DBL                                                          \
   (FLOAT_SH(1) | COLORSPACE_SH(PT_RGB) | EXTRA_SH(1) | CHANNELS_SH(3) |       \
    BYTES_SH(0))
#endif

/* Whether LCMS builds the transform babl reads a CMYK image through
 * (babl-icc.c: CMYKA double -> the RGBA double of babl's scRGB profile,
 * relative colorimetric with black-point compensation). babl also builds
 * the reverse one, which only a conversion INTO the CMYK space uses --
 * never done here: the chain of a CMYK file runs in sRGB -- and which a
 * profile with no B2A tags (an input-only one, like cmyk-icc.jpg's)
 * legitimately cannot give; so it is not required. */
static gboolean
_cmyk_profile_opens(const char *c_data, gsize u_len) {
   int         i_rgb_len = 0;
   const char *c_rgb     = babl_space_get_icc(babl_space("scRGB"), &i_rgb_len);
   cmsHPROFILE p_cmyk = cmsOpenProfileFromMem(c_data, (cmsUInt32Number)u_len);
   cmsHPROFILE p_rgb = cmsOpenProfileFromMem(c_rgb, (cmsUInt32Number)i_rgb_len);
   gboolean    b_ok  = FALSE;
   if (p_cmyk != NULL && p_rgb != NULL) {
      cmsHTRANSFORM p_to = cmsCreateTransform(
         p_cmyk, TYPE_CMYKA_DBL, p_rgb, TYPE_RGBA_DBL,
         INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
      b_ok = p_to != NULL;
      g_clear_pointer(&p_to, cmsDeleteTransform);
   }
   g_clear_pointer(&p_cmyk, cmsCloseProfile);
   g_clear_pointer(&p_rgb, cmsCloseProfile);
   return (b_ok);
}

/* babl's space for a profile of kind e_kind (icc_babl_kind, not
 * ICC_BABL_NONE), or NULL; *pb_asked says whether babl was asked at all (a
 * CMYK profile LCMS cannot open never reaches it, and touches none of its
 * tables). */
static const Babl *
_babl_space_for(GBytes *p_icc, IccBablKind e_kind, gboolean *pb_asked) {
   gsize       u_len  = 0;
   const char *c_data = g_bytes_get_data(p_icc, &u_len);
   *pb_asked          = FALSE;
   if (e_kind == ICC_BABL_CMYK && !_cmyk_profile_opens(c_data, u_len)) {
      return (NULL);
   }
   const char *c_err = NULL;
   *pb_asked         = TRUE;
   /* Relative colorimetric, what gegl:png-load / gegl:jpg-load pass (spelt
    * out: babl 0.1.112, fedora:40's, has no BABL_ICC_INTENT_DEFAULT). */
   return (babl_space_from_icc(c_data, (int)u_len,
                               BABL_ICC_INTENT_RELATIVE_COLORIMETRIC, &c_err));
}

/* One kept verdict (section comment above). */
typedef struct {
   const Babl *p_space; /* babl's answer; NULL when it declined */
   gboolean    b_slot;  /* it cost a slot: kept for good */
} ProfileVerdict;

static GMutex      t_profiles_lock;
static GHashTable *p_verdicts  = NULL; /* SHA-256 hex -> ProfileVerdict */
static GQueue      t_free_keys = G_QUEUE_INIT; /* the slot-free verdicts'
                                                * keys, oldest first
                                                * (owned by the table) */
static guint u_profile_slots = 0;

/* Whether p_space is sRGB or a space a slot's profile already gave (a
 * slot-free verdict's space is one of those by construction). */
static gboolean
_space_known(const Babl *p_space) {
   if (p_space == babl_space("sRGB")) {
      return (TRUE);
   }
   GHashTableIter t_it;
   gpointer       p_val = NULL;
   g_hash_table_iter_init(&t_it, p_verdicts);
   while (g_hash_table_iter_next(&t_it, NULL, &p_val)) {
      const ProfileVerdict *p_v = p_val;
      if (p_v->b_slot && p_v->p_space == p_space) {
         return (TRUE);
      }
   }
   return (FALSE);
}

/* Whether babl's answer p_space for p_icc (kind e_kind) provably added
 * nothing to its tables: a space it already had, and no curve tag besides
 * the ones that space uses. A CMYK profile always adds a space (babl keeps
 * one per distinct profile), and a declined one may have added curves. */
static gboolean
_grew_nothing(const Babl *p_space, IccBablKind e_kind, GBytes *p_icc) {
   guint u_used = e_kind == ICC_BABL_GRAY ? 1 : 3;
   return (p_space != NULL && e_kind != ICC_BABL_CMYK &&
           _space_known(p_space) && icc_babl_curve_tags(p_icc) == u_used);
}

/* Keep the verdict for c_key (taken). A slot-free one joins the eviction
 * queue, and the oldest of those goes once there are more than
 * GGAZE_ENHANCER_MAX_FREE_VERDICTS. */
static void
_keep_verdict(char *c_key, const Babl *p_space, gboolean b_slot) {
   ProfileVerdict *p_v = g_new(ProfileVerdict, 1);
   p_v->p_space        = p_space;
   p_v->b_slot         = b_slot;
   g_hash_table_insert(p_verdicts, c_key, p_v);
   if (b_slot) {
      u_profile_slots++;
      return;
   }
   g_queue_push_tail(&t_free_keys, c_key);
   if (t_free_keys.length > GGAZE_ENHANCER_MAX_FREE_VERDICTS) {
      g_hash_table_remove(p_verdicts, g_queue_pop_head(&t_free_keys));
   }
}

/* Keep the longest format encoding (the name a format has in the default
 * space) in *(gsize *)p_data. */
static int
_longest_encoding(Babl *p_format, void *p_data) {
   const char *c_enc  = babl_format_get_encoding(p_format);
   gsize      *pu_max = p_data;
   if (c_enc != NULL) {
      *pu_max = MAX(*pu_max, strlen(c_enc));
   }
   return (0);
}

static guint u_max_space_name = 0; /* test seam; 0: babl's own limit */

/* babl's own limit (_space_name_limit), from its format table as it is
 * now. babl_format_class_for_each() walks that table without babl's own
 * lock, while a GEGL worker converting in a new space inserts formats
 * into it (a realloc under the walk): so it runs once, g_once, on the
 * thread that calls it first -- enhancer_babl_ready(), right after
 * gegl_init() on the main thread (app.c) and before any GEGL worker
 * exists. babl's and GEGL's own formats (and every GEGL plugin's) are
 * registered by then; formats a managed space adds later reuse their
 * encodings, so the limit holds for them, and no verdict depends on when
 * it was asked for. */
static gpointer
_babl_name_limit(gpointer p_unused) {
   (void)p_unused;
   gsize u_enc = 0;
   babl_format_class_for_each(_longest_encoding, &u_enc);
   guint u_max = u_enc + 1 < GGAZE_ENHANCER_FORMAT_NAME_MAX
                    ? (guint)(GGAZE_ENHANCER_FORMAT_NAME_MAX - 1 - u_enc)
                    : 0;
   return (GUINT_TO_POINTER(u_max + 1)); /* never NULL: g_once's "unset" */
}

static GOnce t_name_limit_once = G_ONCE_INIT;

void
enhancer_babl_ready(void) {
   (void)g_once(&t_name_limit_once, _babl_name_limit, NULL);
}

/* The longest space name a managed space may have: babl names each
 * format of a space "<encoding>-<space name>" in a 256-byte buffer, at
 * most GGAZE_ENHANCER_FORMAT_NAME_MAX characters (enhancer-gegl.h), so a
 * space name longer than that less the dash and the longest encoding
 * babl has registered would cut some format's name short: 229 with
 * babl's and GEGL's own formats ("CIE LCH(ab) alpha double", 24
 * characters). Computed once (_babl_name_limit), or the test seam's. */
static guint
_space_name_limit(void) {
   if (u_max_space_name > 0) {
      return (u_max_space_name);
   }
   gpointer p_max = g_once(&t_name_limit_once, _babl_name_limit, NULL);
   return (GPOINTER_TO_UINT(p_max) - 1);
}

guint
enhancer_max_space_name(void) {
   g_mutex_lock(&t_profiles_lock);
   guint u_max = _space_name_limit();
   g_mutex_unlock(&t_profiles_lock);
   return (u_max);
}

/* Whether babl's new space p_space can be managed by name: its name short
 * enough (_space_name_limit) and naming no other space. babl names spaces
 * it makes from a profile by its content only in part -- every grey
 * table-curve space is "space-gray-lut-trc", an RGB space's primaries go
 * to four decimals -- and babl_format_with_space() and GEGL find a space's
 * formats by that name: a second space under the first one's name would
 * decode and convert with the FIRST one's formats, silently in the wrong
 * colours. So a space babl_space() does not return by its own name is
 * declined. */
static gboolean
_space_name_ok(const Babl *p_space) {
   const char *c_name = babl_get_name(p_space);
   if (strlen(c_name) > _space_name_limit()) {
      g_debug("enhancer: not managed, babl's space name is %" G_GSIZE_FORMAT
              " characters long",
              strlen(c_name));
      return (FALSE);
   }
   if (babl_space(c_name) != p_space) {
      g_debug("enhancer: not managed, babl has another space named %s", c_name);
      return (FALSE);
   }
   return (TRUE);
}

/* The inputs _space_curves_ok() converts, and how far babl may be off
 * the profile's curve at them (xb2 review 8).
 *
 * Inputs: TRC_NDENSE points evenly over [0, 1] in the encoded domain, a
 * step of 1/63, plus TRC_KNEE_STEP either side of each channel's own knee
 * (icc_formula_curve_knee). Two curves babl < 0.1.114 confuses share
 * their type and gamma; where their linear segments or knees differ they
 * differ over a whole interval, which the even points find once it is
 * wider than a step and the knee points find down to TRC_KNEE_STEP (a
 * knee inside the other curve's power segment, or the reverse).
 *
 * Tolerance, in linear light: TRC_ABS_TOLERANCE plus TRC_REL_TOLERANCE of
 * the profile's value. Measured over 4097 inputs, identically on babl
 * 0.1.112 (fedora:40) and 0.1.128, for sRGB (type 3 and 4), Adobe RGB and
 * ProPhoto ('curv' gamma and type 0), ROMM, Rec. 709 / 2020, grey and
 * linear curves, gamma 1.02 to 3.0: babl's own polynomial approximation
 * of a formula curve is off by at most 3.1e-4, for a type 3 'para' of d 0
 * and gamma 1.1 to 1.2 at black alone, and by 7e-5 or less everywhere
 * else. The absolute term sits just above that worst case -- a relative
 * one cannot cover it, the profile's value there being 0 -- and near
 * black it is about one step of an 8-bit sRGB display (sRGB encodes
 * linear light 12.92 times steeper there), finer than that above. So a
 * curve babl swapped in that differs by more is caught: an offset of
 * 0.0019 (a Rec. 709 type 4 'para' with e = f = 0.0019 against the plain
 * type 3, ~6 sRGB steps at black), a knee at 0.025 against one at 0.095
 * (0.0047 apart at 0.095, ~16 steps against ~3). A swapped curve closer
 * than that at the probes passes: about one display step off at them, and
 * up to ~3 steps (review 9, a searched worst case) between black and the
 * first even probe, at input codes of about 1 to 5, where only the
 * profile's own knee is probed. A
 * curve babl approximates worse than the tolerance on its own -- a to-
 * linear gamma under 1 of d 0, 0.0053 off at black for 0.45 -- is
 * declined on any babl. The relative term keeps float rounding of values
 * near 1 from ever tipping a verdict. */
#define TRC_NDENSE 64u
#define TRC_KNEE_STEP (1.0 / 1024.0)
#define TRC_NMAX (TRC_NDENSE + 3u * 2u) /* three knees at most */
#define TRC_ABS_TOLERANCE 4e-4
#define TRC_REL_TOLERANCE 1e-3

/* The probe inputs for p_icc (grey: kTRC only, else rTRC gTRC bTRC). */
typedef struct {
   double f_x[TRC_NMAX];
   guint  u_n;
} TrcProbes;

static const char *const TRC_SIGS[] = {"rTRC", "gTRC", "bTRC"};

/* The tag of channel u_c (of 3, or kTRC alone for grey). */
static const char *
_trc_sig(gboolean b_gray, guint u_c) {
   return (b_gray ? "kTRC" : TRC_SIGS[u_c]);
}

/* TRC_NDENSE even inputs, then TRC_KNEE_STEP either side of each
 * channel's knee that leaves both inside [0, 1]. */
static void
_trc_probes(GBytes *p_icc, gboolean b_gray, TrcProbes *p_pr) {
   for (guint u = 0; u < TRC_NDENSE; u++) {
      p_pr->f_x[u] = u / (double)(TRC_NDENSE - 1);
   }
   p_pr->u_n = TRC_NDENSE;
   for (guint u_c = 0; u_c < (b_gray ? 1u : 3u); u_c++) {
      double f_d = 0;
      if (icc_formula_curve_knee(p_icc, _trc_sig(b_gray, u_c), &f_d) &&
          f_d - TRC_KNEE_STEP >= 0 && f_d + TRC_KNEE_STEP <= 1) {
         p_pr->f_x[p_pr->u_n++] = f_d - TRC_KNEE_STEP;
         p_pr->f_x[p_pr->u_n++] = f_d + TRC_KNEE_STEP;
      }
   }
}

/* babl's linear values for p_pr's inputs through p_space's curves, into
 * f_out (u_comps values per probe: 3, or 1 for a grey space):
 * "R'G'B' float" (grey: "Y' float") converted to its linear twin in the
 * same space, which is the curves and nothing else. */
static void
_space_curves_at(const Babl *p_space, gboolean b_gray, const TrcProbes *p_pr,
                 float *f_out) {
   guint u_comps = b_gray ? 1 : 3;
   float f_in[TRC_NMAX * 3];
   for (guint u = 0; u < p_pr->u_n * u_comps; u++) {
      f_in[u] = (float)p_pr->f_x[u / u_comps];
   }
   const Babl *p_from =
      babl_format_with_space(b_gray ? "Y' float" : "R'G'B' float", p_space);
   const Babl *p_to =
      babl_format_with_space(b_gray ? "Y float" : "RGB float", p_space);
   babl_process(babl_fish(p_from, p_to), f_in, f_out, p_pr->u_n);
}

/* Whether babl's values f_got (every u_comps-th, from channel u_c's) are
 * the profile's f_want at p_pr's inputs, within the tolerance above. */
static gboolean
_curve_matches(const float *f_got, guint u_comps, guint u_c,
               const double *f_want, const TrcProbes *p_pr) {
   for (guint u = 0; u < p_pr->u_n; u++) {
      double f_g   = f_got[u * u_comps + u_c];
      double f_tol = TRC_ABS_TOLERANCE + TRC_REL_TOLERANCE * fabs(f_want[u]);
      if (!(fabs(f_g - f_want[u]) <= f_tol)) {
         g_debug("enhancer: not managed, babl's curve %u gives %g at %g, "
                 "the profile's %g",
                 u_c, f_g, p_pr->f_x[u], f_want[u]);
         return (FALSE);
      }
   }
   return (TRUE);
}

/* Whether the space p_space babl answered with for p_icc (kind e_kind)
 * converts through the profile's own formula curves: babl < 0.1.114
 * keeps one formula curve per type and gamma, so a profile whose 'para'
 * shares its gamma with an earlier profile's but not its other parameters
 * gets the earlier one's curve -- and, with the same primaries, its very
 * space (icc.c, "the curve babl builds"; fedora:40 ships 0.1.112). Each
 * channel's curve is read back through babl (_space_curves_at) and
 * compared with icc_formula_curve_at(). The same check declines a curve
 * babl approximates too coarsely on any version (a type 3 'para' of
 * gamma 0.45 and d 0: 0.0053 at black). Table curves are not checked:
 * babl tells those apart byte for byte. A CMYK space has no curves of its
 * own (LCMS). */
static gboolean
_space_curves_ok(const Babl *p_space, IccBablKind e_kind, GBytes *p_icc) {
   gboolean  b_gray  = e_kind == ICC_BABL_GRAY;
   guint     u_comps = b_gray ? 1 : 3;
   TrcProbes t_pr;
   float     f_out[TRC_NMAX * 3];
   if (e_kind == ICC_BABL_CMYK) {
      return (TRUE);
   }
   _trc_probes(p_icc, b_gray, &t_pr);
   _space_curves_at(p_space, b_gray, &t_pr, f_out);
   for (guint u_c = 0; u_c < u_comps; u_c++) {
      double f_want[TRC_NMAX];
      if (!icc_formula_curve_at(p_icc, _trc_sig(b_gray, u_c), t_pr.f_x, f_want,
                                t_pr.u_n)) {
         continue; /* a table curve */
      }
      if (!_curve_matches(f_out, u_comps, u_c, f_want, &t_pr)) {
         return (FALSE);
      }
   }
   return (TRUE);
}

/* Whether babl's answer p_space (not NULL) for p_icc can be managed: by
 * name, and converting through the profile's own curves. babl's sRGB
 * needs neither check -- it is never managed (_space_of_profile), and a
 * table curve babl found close to sRGB's would fail the second for
 * nothing. */
static gboolean
_space_usable(const Babl *p_space, IccBablKind e_kind, GBytes *p_icc) {
   return (
      p_space == babl_space("sRGB") ||
      (_space_name_ok(p_space) && _space_curves_ok(p_space, e_kind, p_icc)));
}

/* A new verdict for p_icc (kind e_kind, key c_key taken), under the lock:
 * babl's answer while the cap allows, NULL past it. A space babl answered
 * with that _space_usable() refuses is declined AFTER babl has kept it:
 * the verdict is NULL and it costs its slot like any other growth --
 * whether or not this profile grew babl's tables, which the curve check
 * cannot tell (a space babl reused for it had the wrong curve; one babl
 * made may have added curves). */
static const Babl *
_ask_babl(GBytes *p_icc, IccBablKind e_kind, char *c_key) {
   if (u_profile_slots >= GGAZE_ENHANCER_MAX_PROFILES) {
      g_debug("enhancer: not managed, %u distinct profiles already in babl",
              u_profile_slots);
      g_free(c_key);
      return (NULL);
   }
   gboolean    b_asked = FALSE;
   const Babl *p_space = _babl_space_for(p_icc, e_kind, &b_asked);
   if (!b_asked) {
      g_free(c_key);
      return (NULL);
   }
   gboolean b_slot = !_grew_nothing(p_space, e_kind, p_icc);
   if (p_space != NULL && !_space_usable(p_space, e_kind, p_icc)) {
      p_space = NULL;
      b_slot  = TRUE;
   }
   _keep_verdict(c_key, p_space, b_slot);
   return (p_space);
}

/* p_icc's babl space through the verdict table (section comment above):
 * NULL for a profile babl would decline (never asked), the kept verdict
 * for one seen before, else a new one. */
static const Babl *
_profile_space(GBytes *p_icc) {
   IccBablKind e_kind = icc_babl_kind(p_icc); /* icc_profile_is_sane too */
   if (e_kind == ICC_BABL_NONE) {
      return (NULL);
   }
   char       *c_key   = g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, p_icc);
   const Babl *p_space = NULL;
   g_mutex_lock(&t_profiles_lock);
   if (p_verdicts == NULL) {
      p_verdicts =
         g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   const ProfileVerdict *p_v = g_hash_table_lookup(p_verdicts, c_key);
   if (p_v != NULL) {
      p_space = p_v->p_space;
      g_free(c_key);
   } else {
      p_space = _ask_babl(p_icc, e_kind, c_key);
   }
   g_mutex_unlock(&t_profiles_lock);
   return (p_space);
}

/* The space of a profile worth managing: one icc_babl_kind() (so
 * icc_profile_is_sane) lets through and babl parses (a matrix/TRC RGB, a
 * grey TRC, or -- through babl's LCMS -- a CMYK one) to a space other than
 * sRGB (babl hands back its own sRGB space for a profile equivalent to
 * it). NULL otherwise. */
static const Babl *
_space_of_profile(GBytes *p_icc) {
   const Babl *p_space = _profile_space(p_icc);
   return (p_space == babl_space("sRGB") ? NULL : p_space);
}

/* _space_of_profile() for the profile GEGL's loader will tag p_file's
 * decoded buffer with: a JPEG's embedded one, and for a PNG (e_fmt) the
 * iCCP libpng keeps -- no sRGB chunk beside it, any gAMA / cHRM one libpng
 * takes without dropping the iCCP (icc_png_applied_profile). Any other PNG
 * is declined, since GEGL would tag it with a space it builds from gAMA /
 * cHRM, outside the slot cap (xb2 review 5), or with none; a kept iCCP
 * wins over those chunks in gegl:png-load, so none is built then. */
static const Babl *
_managed_space(GFile *p_file, GgazeFormat e_fmt) {
   GBytes     *p_icc = e_fmt == GGAZE_FMT_PNG ? icc_png_applied_profile(p_file)
                                              : icc_read_embedded(p_file, NULL);
   const Babl *p_space = p_icc != NULL ? _space_of_profile(p_icc) : NULL;
   if (p_icc != NULL) {
      g_bytes_unref(p_icc);
   }
   return (p_space);
}

const Babl *
enhancer_test_profile_space(GBytes *p_icc) {
   g_return_val_if_fail(p_icc != NULL, NULL);
   return (_space_of_profile(p_icc));
}

gboolean
enhancer_test_profile_is_managed(GBytes *p_icc) {
   return (enhancer_test_profile_space(p_icc) != NULL);
}

guint
enhancer_test_profile_slots(void) {
   g_mutex_lock(&t_profiles_lock);
   guint u_slots = u_profile_slots;
   g_mutex_unlock(&t_profiles_lock);
   return (u_slots);
}

void
enhancer_test_set_max_space_name(guint u_max) {
   g_mutex_lock(&t_profiles_lock);
   u_max_space_name = u_max; /* 0: babl's own limit again */
   g_mutex_unlock(&t_profiles_lock);
}

guint
enhancer_test_profile_verdicts(void) {
   g_mutex_lock(&t_profiles_lock);
   guint u_n = p_verdicts != NULL ? g_hash_table_size(p_verdicts) : 0;
   g_mutex_unlock(&t_profiles_lock);
   return (u_n);
}

/* loader/intact.h vouches for p_file and its stored size is within the
 * shared caps: the only files GEGL's loaders may see (*p_size set). A
 * JPEG must also get through libjpeg once (intact_jpeg_decodes, EOF
 * fatal), after the caps: gegl:jpg-load exits the process where libjpeg
 * gives up, and on a file cut short. p_cancel (nullable) stops the whole-
 * file passes between blocks; a cancelled check declines like any other
 * (the caller's own cancellation check drops the result). */
static gboolean
_vouched(GFile *p_file, GgazeFormat e_fmt, GCancellable *p_cancel,
         IntactSize *p_size) {
   GError  *p_err = NULL;
   gboolean b_png = e_fmt == GGAZE_FMT_PNG;
   gboolean b_ok  = b_png ? intact_png(p_file, p_cancel, p_size, &p_err)
                          : intact_jpeg(p_file, p_cancel, p_size, &p_err);
   if (b_ok) {
      b_ok = detect_dims_within_bounds("enhancer", p_size->u_w, p_size->u_h,
                                       NULL, &p_err);
   }
   if (b_ok && !b_png) {
      b_ok = intact_jpeg_decodes(p_file, p_cancel, &p_err);
   }
   if (!b_ok) {
      g_debug("enhancer: not managed, the loader decodes it: %s",
              p_err->message);
      g_error_free(p_err);
   }
   return (b_ok);
}

/* Whether the profile space p_space describes an image of u_comps colour
 * components (IntactSize): a grey profile one, a CMYK profile four, an RGB
 * one three. libpng and libjpeg do not check this for GEGL's loaders --
 * an RGB JPEG carrying a grey profile decodes tagged with the grey space,
 * and the conversion then reads its RGB as something else -- so a profile
 * for another number of components is declined here: it cannot describe
 * these pixels, and the loader path shows them as sRGB, as before xb2. */
static gboolean
_space_fits(const Babl *p_space, guint u_comps) {
   guint u_want = babl_space_is_gray(p_space)   ? 1
                  : babl_space_is_cmyk(p_space) ? 4
                                                : 3;
   if (u_comps != u_want) {
      g_debug("enhancer: not managed, a %u-component profile on a "
              "%u-component image",
              u_want, u_comps);
      return (FALSE);
   }
   return (TRUE);
}

/* Whether a w x h extent is the header's stored size. */
static gboolean
_extent_is(gint i_w, gint i_h, const IntactSize *p_size) {
   return ((guint32)i_w == p_size->u_w && (guint32)i_h == p_size->u_h);
}

/* Run the loader op c_op on c_path into a new buffer, or NULL. GEGL's
 * loaders report a failed decode by yielding no buffer or an empty /
 * odd-sized one, never an error (a corrupt PNG's image data -- a black
 * header-sized buffer -- is intact_png's to catch beforehand), so the
 * extent is checked against the header's stored size twice: the op's
 * bounding box BEFORE processing (a header the decoder itself rejects --
 * libjpeg's "two SOF markers" -- gives an empty box, and processing that
 * would only earn a GEGL "0px rectangle" warning), and the produced buffer
 * after it. */
static GeglBuffer *
_load_via_gegl_op(const char *c_op, const char *c_path,
                  const IntactSize *p_size) {
   GeglBuffer *p_buf   = NULL;
   GeglNode   *p_graph = gegl_node_new();
   GeglNode   *p_load =
      gegl_node_new_child(p_graph, "operation", c_op, "path", c_path, NULL);
   GeglRectangle t_box = gegl_node_get_bounding_box(p_load);
   if (_extent_is(t_box.width, t_box.height, p_size)) {
      GeglNode *p_sink = gegl_node_new_child(
         p_graph, "operation", "gegl:buffer-sink", "buffer", &p_buf, NULL);
      gegl_node_link(p_load, p_sink);
      gegl_node_process(p_sink);
   }
   g_object_unref(p_graph);
   if (p_buf == NULL || !_extent_is(gegl_buffer_get_width(p_buf),
                                    gegl_buffer_get_height(p_buf), p_size)) {
      g_debug("enhancer: %s did not decode %s at its stored %ux%u; the "
              "loader decodes it",
              c_op, c_path, p_size->u_w, p_size->u_h);
      g_clear_object(&p_buf);
   }
   return (p_buf);
}

static void
_free_pixels(guchar *p_pixels, gpointer p_data) {
   (void)p_data;
   g_free(p_pixels);
}

/* The working space the chain runs in for a decoded buffer: the image's
 * own space when it is an RGB one (a matrix/TRC profile babl parsed), so
 * presets and export stay in the source's gamut; sRGB for a CMYK or grey
 * profile (a CMYK JPEG with its press profile), whose pixels have no
 * meaning in an "R'G'B'A" format of that space -- the gegl_buffer_get()
 * below then does the colorimetric CMYK/grey -> sRGB conversion. So an
 * sRGB-tagged buffer does NOT mean "not managed": _load reports that
 * separately (the hold-Space compare needs to know). */
static const Babl *
_working_space(GeglBuffer *p_buf) {
   const Babl *p_space = babl_format_get_space(gegl_buffer_get_format(p_buf));
   if (p_space == NULL || babl_space_is_cmyk(p_space) ||
       babl_space_is_gray(p_space)) {
      return (babl_space("sRGB"));
   }
   return (p_space);
}

/* p_buf as the RGBA8 layout the chain has always run on, in the working
 * space (above), with the EXIF Orientation i_orient (1-8, 0 = none)
 * applied. The permutation is pixbuf-util's (the one every loader backend
 * uses), fed through a GdkPixbuf wrapped around the pixels with the
 * orientation set as its option; the pixbuf borrows nothing after the copy
 * out. */
static GeglBuffer *
_rgba8_upright(GeglBuffer *p_buf, int i_orient) {
   const Babl *p_fmt =
      babl_format_with_space("R'G'B'A u8", _working_space(p_buf));
   const GeglRectangle *p_rect   = gegl_buffer_get_extent(p_buf);
   int                  i_stride = p_rect->width * 4;
   guint8 *p_px = g_malloc((gsize)i_stride * (gsize)p_rect->height);
   gegl_buffer_get(p_buf, p_rect, 1.0, p_fmt, p_px, i_stride, GEGL_ABYSS_NONE);
   GdkPixbuf *p_pix =
      gdk_pixbuf_new_from_data(p_px, GDK_COLORSPACE_RGB, TRUE, 8, p_rect->width,
                               p_rect->height, i_stride, _free_pixels, NULL);
   if (i_orient > 1) {
      char c_orient[4];
      g_snprintf(c_orient, sizeof(c_orient), "%d", i_orient);
      gdk_pixbuf_set_option(p_pix, "orientation", c_orient);
   }
   GdkPixbuf    *p_up  = pixbuf_util_upright(p_pix);
   GeglRectangle t_out = {0, 0, gdk_pixbuf_get_width(p_up),
                          gdk_pixbuf_get_height(p_up)};
   GeglBuffer   *p_out = gegl_buffer_new(&t_out, p_fmt);
   gegl_buffer_set(p_out, &t_out, 0, p_fmt, gdk_pixbuf_read_pixels(p_up),
                   gdk_pixbuf_get_rowstride(p_up));
   g_object_unref(p_up);
   g_object_unref(p_pix);
   return (p_out);
}

/* The managed path (section comment above): a buffer, or NULL when it
 * declines -- never an error of its own, the caller then decides (a
 * decline the cancellation caused included: GEGL's decode, which nothing
 * can stop, is not started once p_cancel has fired). */
static GeglBuffer *
_load_managed(GFile *p_file, const char *c_path, GCancellable *p_cancel) {
   if (p_load_hook != NULL) {
      p_load_hook(p_load_hook_data);
   }
   GgazeFormat e_fmt   = GGAZE_FMT_UNKNOWN;
   const char *c_op    = _gegl_loader_for(p_file, &e_fmt);
   const Babl *p_space = c_op != NULL ? _managed_space(p_file, e_fmt) : NULL;
   IntactSize  t_size;
   if (p_space == NULL || !_vouched(p_file, e_fmt, p_cancel, &t_size) ||
       !_space_fits(p_space, t_size.u_comps) ||
       g_cancellable_is_cancelled(p_cancel)) {
      return (NULL);
   }
   GeglBuffer *p_raw = _load_via_gegl_op(c_op, c_path, &t_size);
   if (p_raw == NULL) {
      return (NULL);
   }
   /* PNG has no EXIF orientation the loader would honour; JPEG does. */
   int i_orient = e_fmt == GGAZE_FMT_JPEG ? info_exif_orientation(c_path) : 0;
   GeglBuffer *p_out = _rgba8_upright(p_raw, i_orient);
   g_object_unref(p_raw);
   return (p_out);
}

/* _load_managed() for p_file when it is local, else NULL: the managed
 * decode, shared with the preview source (enhancer-private.h). */
GeglBuffer *
enhancer_priv_load_managed(GFile *p_file, GCancellable *p_cancel) {
   char       *c_path = g_file_get_path(p_file);
   GeglBuffer *p_buf =
      c_path != NULL ? _load_managed(p_file, c_path, p_cancel) : NULL;
   g_free(c_path);
   return (p_buf);
}

/* enhancer_load with the worker's GCancellable (nullable) for the managed
 * path's whole-file checks and the loader's decode, and *pb_managed
 * (nullable) told whether the managed path decoded the file -- its
 * embedded profile applied, whatever the working space (a CMYK or grey
 * file's buffer is sRGB, yet its pixels are the profile's, not the
 * loader's). A cancelled load returns G_IO_ERROR_CANCELLED WITHOUT
 * decoding: a check the cancellation cut short declines like a failed one,
 * and falling through to the loader would decode the whole file for a
 * result nobody takes. */
static GeglBuffer *
_load(GFile *p_file, GCancellable *p_cancel, gboolean *pb_managed,
      GError **p_err) {
   GeglBuffer *p_buf = enhancer_priv_load_managed(p_file, p_cancel);
   if (pb_managed != NULL) {
      *pb_managed = p_buf != NULL;
   }
   if (p_buf != NULL || g_cancellable_set_error_if_cancelled(p_cancel, p_err)) {
      return (p_buf);
   }
   return (enhancer_priv_load_via_loader(p_file, p_cancel, p_err));
}

/* The managed path's own gates, header-deep: _load_managed's choices up to
 * (not including) the completeness checks, with the size and component
 * count from the headers alone -- intact_png_header for a PNG (the caps
 * included), the (headers-only) intact_jpeg walk plus the same caps for a
 * JPEG -- and the JPEG's libjpeg requirement as a build fact, since the
 * libjpeg pass declines every JPEG without it. The whole-file checks stay
 * out: measured on ./sample-images (106 profiled files), the header gates
 * take ~0.02 ms a file, the PNG inflate / libjpeg 1/8 pass ~150 ms on
 * average and ~0.9 s at most, on every `i` press -- so the card says
 * "may be managed" instead of promising what only the enhance-time checks
 * can. */
gboolean
enhancer_would_manage(GFile *p_file) {
   g_return_val_if_fail(G_IS_FILE(p_file), FALSE);
   char       *c_path = g_file_get_path(p_file);
   GgazeFormat e_fmt  = GGAZE_FMT_UNKNOWN;
   const char *c_op  = c_path != NULL ? _gegl_loader_for(p_file, &e_fmt) : NULL;
   gboolean    b_png = e_fmt == GGAZE_FMT_PNG;
   const Babl *p_space = NULL;
   IntactSize  t_size  = {0, 0, 0};
   g_free(c_path);
   if (c_op != NULL && (b_png || GGAZE_HAVE_JPEG)) {
      p_space = _managed_space(p_file, e_fmt);
   }
   if (p_space == NULL) {
      return (FALSE);
   }
   gboolean b_hdr = b_png
                       ? intact_png_header(p_file, &t_size, NULL)
                       : intact_jpeg(p_file, NULL, &t_size, NULL) &&
                            detect_dims_within_bounds("enhancer", t_size.u_w,
                                                      t_size.u_h, NULL, NULL);
   return (b_hdr && _space_fits(p_space, t_size.u_comps));
}

GeglBuffer *
enhancer_load(GFile *p_file, GError **p_err) {
   g_return_val_if_fail(p_file != NULL, NULL);
   return (_load(p_file, NULL, NULL, p_err));
}

/* Asks babl for sRGB pixels ("R'G'B'A u8" without a space IS sRGB): for a
 * buffer tagged with another space this is the colorimetric conversion that
 * makes the preview's colours right on an sRGB display (decision #45); for
 * an sRGB buffer it is the plain copy it always was. */
GdkTexture *
enhancer_buffer_to_texture(GeglBuffer *p_buf, GError **p_err) {
   g_return_val_if_fail(p_buf != NULL, NULL);
   const GeglRectangle *p_rect = gegl_buffer_get_extent(p_buf);
   gint                 i_w    = p_rect->width;
   gint                 i_h    = p_rect->height;
   if (i_w <= 0 || i_h <= 0) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_FAILED,
                  "enhancer: empty buffer");
      return (NULL);
   }
   const Babl *p_fmt    = babl_format("R'G'B'A u8");
   gint        i_stride = i_w * 4;
   gsize       u_size   = (gsize)i_stride * (gsize)i_h;
   gpointer    p_data   = g_malloc(u_size);
   gegl_buffer_get(p_buf, p_rect, 1.0, p_fmt, p_data, i_stride,
                   GEGL_ABYSS_NONE);
   GBytes     *p_bytes = g_bytes_new_take(p_data, u_size);
   GdkTexture *p_tex =
      gdk_memory_texture_new(i_w, i_h, GDK_MEMORY_R8G8B8A8, p_bytes, i_stride);
   g_bytes_unref(p_bytes);
   return (p_tex);
}

/* --- async apply (tu0): off the caller's main thread ---------------------
 *
 * enhancer_load + enhancer_apply_chain + enhancer_buffer_to_texture are each
 * synchronous and CPU/IO-heavy; a GTK caller must not run them on the main
 * thread (AGENTS.md: "Decode runs in GTask threads"). This wraps all three
 * in a single GTask worker, mirroring loader.c's async wrapper. p_presets is
 * deep-copied into the task data before the worker starts so the caller's
 * Enhancer (whose preset array a concurrent Preferences apply could replace
 * via enhancer_set_presets) is never touched from the worker thread.
 */

typedef struct {
   GFile     *p_file;    /* owned */
   GPtrArray *p_presets; /* owned deep copy (thread-safe snapshot) */
   guint32    u_mask;
   Transform  t_xf; /* by value: a snapshot (see _ExportReq) */
} _AsyncApplyReq;

/* The worker's result: the texture plus the original's upright size, which
 * the controller records for the crop tool, and whether the decode was
 * colour-managed (see the finish doc). */
typedef struct {
   GdkTexture *p_tex; /* owned */
   gint        i_orig_w;
   gint        i_orig_h;
   gboolean    b_managed;
} _ApplyResult;

static void
_apply_result_free(_ApplyResult *p_res) {
   g_clear_object(&p_res->p_tex);
   g_free(p_res);
}

static void
_async_apply_req_free(_AsyncApplyReq *p_req) {
   if (p_req == NULL) {
      return;
   }
   g_clear_object(&p_req->p_file);
   g_clear_pointer(&p_req->p_presets, g_ptr_array_unref);
   g_free(p_req);
}

static void
_apply_chain_thread(GTask *p_task, gpointer p_src, gpointer p_task_data,
                    GCancellable *p_cancel) {
   (void)p_src;
   _AsyncApplyReq *p_req = (_AsyncApplyReq *)p_task_data;
   if (g_task_return_error_if_cancelled(p_task)) {
      return; /* superseded before the worker even started */
   }
   GError       *p_err = NULL;
   _ApplyResult *p_res = g_new0(_ApplyResult, 1);
   GeglBuffer   *p_buf =
      _load(p_req->p_file, p_cancel, &p_res->b_managed, &p_err);
   if (p_buf != NULL) {
      p_res->i_orig_w   = gegl_buffer_get_width(p_buf);
      p_res->i_orig_h   = gegl_buffer_get_height(p_buf);
      GeglBuffer *p_enh = enhancer_apply_chain(
         p_buf, p_req->p_presets, p_req->u_mask, &p_req->t_xf, &p_err);
      if (p_enh != NULL) {
         p_res->p_tex = enhancer_buffer_to_texture(p_enh, &p_err);
         g_object_unref(p_enh);
      }
      g_object_unref(p_buf);
   }
   if (p_res->p_tex == NULL) {
      _apply_result_free(p_res);
      g_task_return_error(p_task, p_err);
   } else {
      g_task_return_pointer(p_task, p_res, (GDestroyNotify)_apply_result_free);
   }
}

void
enhancer_apply_chain_async(GFile *p_file, const GPtrArray *p_presets,
                           guint32 u_mask, const Transform *p_xf,
                           GCancellable *p_cancel, GAsyncReadyCallback p_cb,
                           gpointer p_data) {
   g_return_if_fail(p_file != NULL);
   _AsyncApplyReq *p_req = g_new0(_AsyncApplyReq, 1);
   p_req->p_file         = (GFile *)g_object_ref(p_file);
   p_req->p_presets      = enhancer_priv_presets_copy(p_presets);
   p_req->u_mask         = u_mask;
   enhancer_priv_snapshot_transform(&p_req->t_xf, p_xf);
   GTask *p_task = g_task_new(p_file, p_cancel, p_cb, p_data);
   g_task_set_task_data(p_task, p_req, (GDestroyNotify)_async_apply_req_free);
   g_task_run_in_thread(p_task, _apply_chain_thread);
   g_object_unref(p_task);
}

GdkTexture *
enhancer_apply_chain_finish(GAsyncResult *p_res, gint *p_orig_w, gint *p_orig_h,
                            gboolean *pb_managed, GError **p_err) {
   g_return_val_if_fail(G_IS_TASK(p_res), NULL);
   _ApplyResult *p_out =
      (_ApplyResult *)g_task_propagate_pointer((GTask *)p_res, p_err);
   if (p_out == NULL) {
      return (NULL);
   }
   if (p_orig_w != NULL) {
      *p_orig_w = p_out->i_orig_w;
   }
   if (p_orig_h != NULL) {
      *p_orig_h = p_out->i_orig_h;
   }
   if (pb_managed != NULL) {
      *pb_managed = p_out->b_managed;
   }
   GdkTexture *p_tex = g_steal_pointer(&p_out->p_tex);
   _apply_result_free(p_out);
   return (p_tex);
}

/* --- the managed original (hold-Space on a colour-managed file) ---------
 *
 * Built only when asked for -- the first Space press on a render whose
 * decode was managed -- not with every render: it is a second full-size
 * texture (w x h x 4 bytes: ~100 MB at 24 MP, ~200 MB at 50 MP) outside
 * the texture cache's cap, which most enhance sessions never look at. The
 * worker decodes the file again through the same _load() as the render,
 * so the original and the render share one colour pipeline and the
 * compare shows only what the presets did. */

static void
_managed_original_thread(GTask *p_task, gpointer p_src, gpointer p_task_data,
                         GCancellable *p_cancel) {
   (void)p_task_data;
   if (g_task_return_error_if_cancelled(p_task)) {
      return;
   }
   /* The managed path alone: a decline (the file rewritten meanwhile, or
    * past the profile cap) is "no managed original", never a plain decode
    * -- the caller already shows that one. */
   GError     *p_err = NULL;
   GeglBuffer *p_buf = enhancer_priv_load_managed(G_FILE(p_src), p_cancel);
   GdkTexture *p_tex = NULL;
   if (p_buf != NULL) {
      p_tex = enhancer_buffer_to_texture(p_buf, &p_err);
   } else {
      g_cancellable_set_error_if_cancelled(p_cancel, &p_err);
   }
   g_clear_object(&p_buf);
   if (p_err != NULL) {
      g_task_return_error(p_task, p_err);
   } else {
      g_task_return_pointer(p_task, p_tex, g_object_unref);
   }
}

void
enhancer_managed_original_async(GFile *p_file, GCancellable *p_cancel,
                                GAsyncReadyCallback p_cb, gpointer p_data) {
   g_return_if_fail(G_IS_FILE(p_file));
   GTask *p_task = g_task_new(p_file, p_cancel, p_cb, p_data);
   g_task_run_in_thread(p_task, _managed_original_thread);
   g_object_unref(p_task);
}

GdkTexture *
enhancer_managed_original_finish(GAsyncResult *p_res, GError **p_err) {
   g_return_val_if_fail(G_IS_TASK(p_res), NULL);
   return (g_task_propagate_pointer(G_TASK(p_res), p_err));
}

#endif /* GGAZE_HAVE_GEGL */
