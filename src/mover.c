/*:*
 * ggaze — configurable move destinations (undoable)
 *
 * Holds the ordered destination list (SettingsPair: name + folder path)
 * read from GSettings, moves a target set into one of them with the shared
 * "<stem>-<n><ext>" collision rule (pathutil_unique_child), and remembers the
 * last move so `u` can move the set back. Plain-C, unit-testable.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "mover.h"

#include <gio/gio.h>
#include <glib.h>

#include "pathutil.h"

struct Mover {
   GPtrArray *p_dests;    /* SettingsPair* (owned) */
   GPtrArray *p_last_src; /* GFile* (owned, for undo) */
   GPtrArray *p_last_dst; /* GFile* (owned, for undo) */
   guint      u_moved;    /* files the most recent mover_move call moved */
};

Mover *
mover_new(void) {
   Mover *p_m      = g_new0(Mover, 1);
   p_m->p_dests    = settings_pair_array_new();
   p_m->p_last_src = g_ptr_array_new_with_free_func(g_object_unref);
   p_m->p_last_dst = g_ptr_array_new_with_free_func(g_object_unref);
   return (p_m);
}

void
mover_delete(Mover *p_m) {
   if (p_m == NULL) {
      return;
   }
   g_ptr_array_unref(p_m->p_dests);
   g_ptr_array_unref(p_m->p_last_src);
   g_ptr_array_unref(p_m->p_last_dst);
   g_free(p_m);
}

void
mover_set_dests(Mover *p_m, const GPtrArray *p_dests) {
   g_return_if_fail(p_m != NULL);
   g_ptr_array_unref(p_m->p_dests);
   p_m->p_dests = settings_pair_array_copy(p_dests);
}

const GPtrArray *
mover_get_dests(Mover *p_m) {
   g_return_val_if_fail(p_m != NULL, NULL);
   return (p_m->p_dests);
}

/* The non-colliding destination for p_src inside p_ddir: "a.jpg", then
 * "a-1.jpg", "a-2.jpg", ... (suffix on the stem, before the extension).
 * NULL when no free name was found. */
static GFile *
_dest_for(GFile *p_ddir, GFile *p_src) {
   char       *c_base = g_file_get_basename(p_src);
   char       *c_stem = NULL;
   const char *c_ext  = NULL;
   pathutil_split_ext(c_base, &c_stem, &c_ext);
   GFile *p_dst = pathutil_unique_child(p_ddir, c_stem, c_ext, 1);
   g_free(c_stem);
   g_free(c_base);
   return (p_dst);
}

/* Move p_src into p_ddir under a non-colliding name and add the pair to
 * p_srcs / p_dsts (the record of the move in progress). FALSE with p_err
 * set, and nothing added, when the file will not move. */
static gboolean
_move_one(GFile *p_ddir, GFile *p_src, GPtrArray *p_srcs, GPtrArray *p_dsts,
          GError **p_err) {
   GFile *p_dst = _dest_for(p_ddir, p_src);
   if (p_dst == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_EXISTS,
                  "could not find a non-colliding move destination");
      return (FALSE);
   }
   if (!g_file_move(p_src, p_dst, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL,
                    NULL, p_err)) {
      g_object_unref(p_dst);
      return (FALSE);
   }
   g_ptr_array_add(p_srcs, g_object_ref(p_src));
   g_ptr_array_add(p_dsts, p_dst); /* take ownership */
   return (TRUE);
}

/* Check each existing component before descending. A single mkdir -p on
 * the final path could follow an intermediate symlink out of the shoot. */
static GFile *
_subfolder(GFile *p_src, char **a_parts, GError **p_err) {
   GFile *p_dir = g_file_get_parent(p_src);
   if (p_dir == NULL) {
      g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                          "No source folder for relative destination");
      return (NULL);
   }
   for (guint u = 0; a_parts[u] != NULL; u++) {
      GFile *p_child = g_file_get_child(p_dir, a_parts[u]);
      g_object_unref(p_dir);
      if (!pathutil_ensure_dir(p_child, p_err)) {
         g_object_unref(p_child);
         return (NULL);
      }
      p_dir = p_child;
   }
   return (p_dir);
}

gboolean
mover_move(Mover *p_m, GList *p_files, const SettingsPair *p_dest,
           GError **p_err) {
   g_return_val_if_fail(p_m != NULL, FALSE);
   g_return_val_if_fail(p_dest != NULL, FALSE);
   /* Per call, and reset before anything can fail: a move that moves
    * nothing keeps the PREVIOUS move's undo record (below), which must not
    * be read as this call's count. */
   p_m->u_moved   = 0;
   GFile *p_ddir  = NULL;
   char **a_parts = NULL;
   if (g_path_is_absolute(p_dest->c_value)) {
      p_ddir = g_file_new_for_path(p_dest->c_value);
      if (!pathutil_ensure_dir(p_ddir, p_err)) {
         g_object_unref(p_ddir);
         return (FALSE);
      }
   } else {
      a_parts = pathutil_split_subfolder(p_dest->c_value);
      if (a_parts == NULL) {
         g_set_error_literal(p_err, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                             "Invalid relative move destination");
         return (FALSE);
      }
   }
   /* This call's pairs are collected apart and replace the undo record
    * only once a file has really moved. The record used to be cleared
    * right here, so a move that then moved nothing (a read-only
    * destination, a file that was gone) threw away the undo of the move
    * before it: `u` said "Nothing to undo" with that move's files still
    * in their destination. */
   GPtrArray *p_srcs = g_ptr_array_new_with_free_func(g_object_unref);
   GPtrArray *p_dsts = g_ptr_array_new_with_free_func(g_object_unref);
   gboolean   b_ok   = TRUE;
   for (GList *p_it = p_files; b_ok && p_it != NULL; p_it = p_it->next) {
      GFile *p_src = G_FILE(p_it->data);
      if (a_parts != NULL) {
         g_clear_object(&p_ddir);
         p_ddir = _subfolder(p_src, a_parts, p_err);
      }
      b_ok = p_ddir != NULL && _move_one(p_ddir, p_src, p_srcs, p_dsts, p_err);
   }
   g_clear_object(&p_ddir);
   g_strfreev(a_parts);
   p_m->u_moved = p_srcs->len;
   if (p_m->u_moved > 0) {
      g_ptr_array_unref(p_m->p_last_src);
      g_ptr_array_unref(p_m->p_last_dst);
      p_m->p_last_src = g_steal_pointer(&p_srcs);
      p_m->p_last_dst = g_steal_pointer(&p_dsts);
   }
   g_clear_pointer(&p_srcs, g_ptr_array_unref);
   g_clear_pointer(&p_dsts, g_ptr_array_unref);
   return (b_ok);
}

guint
mover_get_moved_count(Mover *p_m) {
   g_return_val_if_fail(p_m != NULL, 0);
   return (p_m->u_moved);
}

/* Move p_dst back to its original path p_src. A failure names the file
 * ("c.jpg: Target file exists"): GIO's own text for a taken name does not,
 * and the caller reports one error for the whole set. */
static gboolean
_move_back(GFile *p_dst, GFile *p_src, GError **p_err) {
   if (g_file_move(p_dst, p_src, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL,
                   NULL, p_err)) {
      return (TRUE);
   }
   char *c_name = pathutil_display_basename(p_src);
   g_prefix_error(p_err, "%s: ", c_name);
   g_free(c_name);
   return (FALSE);
}

gboolean
mover_undo_last(Mover *p_m, guint *p_undone, guint *p_failed, GError **p_err) {
   g_return_val_if_fail(p_m != NULL, FALSE);
   guint u_back = 0;
   guint u_fail = 0;
   /* From the end, and EVERY pair is tried: returning at the first file
    * that would not go back left the ones moved before it in the
    * destination on every press of `u`. A pair is dropped as soon as it is
    * back, so only the still-moved files stay recorded and the next undo
    * retries exactly those, never a file that was already restored. */
   for (guint u_i = p_m->p_last_dst->len; u_i >= 1; u_i--) {
      GFile *p_dst = g_ptr_array_index(p_m->p_last_dst, u_i - 1);
      GFile *p_src = g_ptr_array_index(p_m->p_last_src, u_i - 1);
      if (_move_back(p_dst, p_src, (u_fail == 0) ? p_err : NULL)) {
         g_ptr_array_remove_index(p_m->p_last_dst, u_i - 1);
         g_ptr_array_remove_index(p_m->p_last_src, u_i - 1);
         u_back++;
      } else {
         u_fail++;
      }
   }
   if (p_undone != NULL) {
      *p_undone = u_back;
   }
   if (p_failed != NULL) {
      *p_failed = u_fail;
   }
   return (u_back > 0 && u_fail == 0);
}

gboolean
mover_can_undo(Mover *p_m) {
   g_return_val_if_fail(p_m != NULL, FALSE);
   return (p_m->p_last_dst->len > 0);
}

void
mover_clear_last(Mover *p_m) {
   g_return_if_fail(p_m != NULL);
   g_ptr_array_set_size(p_m->p_last_src, 0);
   g_ptr_array_set_size(p_m->p_last_dst, 0);
}
