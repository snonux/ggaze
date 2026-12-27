/*:*
 * ggaze — local ./Trash bin
 *
 * Implements the lazy .Trash folder, collision-suffixed binning, permanent
 * delete, and the restore: a bounded stack of batches, walked back one
 * batch per call. Plain-C.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "trash.h"

#include "pathutil.h"

struct Trash {
   GFile *p_dir; /* the shoot dir; .Trash = p_dir/.Trash */
   /* The undo stack: one GPtrArray (owned) per batch, the OLDEST at index 0
    * and the next one to restore last; at most GGAZE_TRASH_UNDO_MAX of
    * them. A batch is GFile* pairs (owned refs), the original path at 2n
    * and the .Trash path at 2n+1, in bin order: one pair for a plain
    * trash_bin, more when trash_bin_more added to it. It used to be ONE
    * batch that every trash_bin replaced, so of `d d d` only the last file
    * could be brought back, whatever each status line promised. */
   GPtrArray *p_batches;
   /* The newest batch is the one the last trash_bin started, and
    * trash_bin_more may add to it. FALSE once a restore or an Empty Trash
    * has changed the stack: the batch then on top is an OLDER `d`'s, and
    * must not grow. */
   gboolean b_open;
};

static GFile *
_trash_dir(Trash *p_t) {
   return (g_file_get_child(p_t->p_dir, ".Trash"));
}

Trash *
trash_new(GFile *p_shoot_dir) {
   g_return_val_if_fail(G_IS_FILE(p_shoot_dir), NULL);
   GDestroyNotify fn_free = (GDestroyNotify)g_ptr_array_unref; /* a batch */
   Trash         *p_t     = g_new0(Trash, 1);
   p_t->p_dir             = (GFile *)g_object_ref(p_shoot_dir);
   p_t->p_batches         = g_ptr_array_new_with_free_func(fn_free);
   return (p_t);
}

void
trash_delete(Trash *p_t) {
   if (p_t == NULL) {
      return;
   }
   g_clear_pointer(&p_t->p_batches, g_ptr_array_unref);
   g_clear_object(&p_t->p_dir);
   g_free(p_t);
}

/* Note that p_orig is now at p_binned (transfer full) in the undo stack: as
 * one more pair of the newest batch for b_more while that batch is still
 * open, else as a new batch on top. The stack is bounded, so a new batch
 * past the cap pushes the OLDEST one out: its files stay in .Trash, only
 * the undo no longer reaches them. */
static void
_record(Trash *p_t, GFile *p_orig, GFile *p_binned, gboolean b_more) {
   GPtrArray *p_all   = p_t->p_batches;
   GPtrArray *p_batch = NULL;
   if (b_more && p_t->b_open && p_all->len > 0) {
      p_batch = (GPtrArray *)g_ptr_array_index(p_all, p_all->len - 1);
   } else {
      if (p_all->len >= GGAZE_TRASH_UNDO_MAX) {
         g_ptr_array_remove_index(p_all, 0);
      }
      p_batch = g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
      g_ptr_array_add(p_all, p_batch);
      p_t->b_open = TRUE;
   }
   g_ptr_array_add(p_batch, g_object_ref(p_orig));
   g_ptr_array_add(p_batch, p_binned);
}

/* Move p_file into .Trash and add it to the undo stack: to the batch the
 * last trash_bin started for b_more, else as a new batch. A file that will
 * not move changes nothing about the stack. */
static gboolean
_bin(Trash *p_t, GFile *p_file, gboolean b_more, GError **p_err) {
   g_return_val_if_fail(p_t != NULL, FALSE);
   g_return_val_if_fail(G_IS_FILE(p_file), FALSE);
   GFile *p_td = _trash_dir(p_t);
   if (!pathutil_ensure_dir(p_td, p_err)) {
      g_object_unref(p_td);
      return (FALSE);
   }
   /* Collision-suffix on the stem ("a.jpg" -> "a-1.jpg"), the same rule the
    * mover and enhance-save use, so a binned file keeps its extension. */
   char       *c_base = g_file_get_basename(p_file);
   char       *c_stem = NULL;
   const char *c_ext  = NULL;
   pathutil_split_ext(c_base, &c_stem, &c_ext);
   GFile *p_dst = pathutil_unique_child(p_td, c_stem, c_ext, 1);
   g_free(c_stem);
   g_free(c_base);
   g_object_unref(p_td);
   if (p_dst == NULL) {
      g_set_error(p_err, G_IO_ERROR, G_IO_ERROR_EXISTS,
                  "could not find a non-colliding trash name");
      return (FALSE);
   }

   gboolean b_ok = g_file_move(p_file, p_dst, G_FILE_COPY_NOFOLLOW_SYMLINKS,
                               NULL, NULL, NULL, p_err);
   if (b_ok) {
      _record(p_t, p_file, p_dst, b_more); /* takes p_dst */
   } else {
      g_object_unref(p_dst);
   }
   return (b_ok);
}

gboolean
trash_bin(Trash *p_t, GFile *p_file, GError **p_err) {
   return (_bin(p_t, p_file, FALSE, p_err));
}

gboolean
trash_bin_more(Trash *p_t, GFile *p_file, GError **p_err) {
   return (_bin(p_t, p_file, TRUE, p_err));
}

gboolean
trash_permanently_delete(GFile *p_file, GError **p_err) {
   g_return_val_if_fail(G_IS_FILE(p_file), FALSE);
   return (g_file_delete(p_file, NULL, p_err));
}

/* Move the binned copy p_binned back to its original path p_orig. A failure
 * names the file ("c.jpg: Target file exists"): GIO's own text for a taken
 * name does not, and the caller reports one error for a whole batch. */
static gboolean
_move_back(GFile *p_binned, GFile *p_orig, GError **p_err) {
   if (g_file_move(p_binned, p_orig, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL,
                   NULL, p_err)) {
      return (TRUE);
   }
   char *c_name = pathutil_display_basename(p_orig);
   g_prefix_error(p_err, "%s: ", c_name);
   g_free(c_name);
   return (FALSE);
}

/* Move every file of p_batch back that will go: newest first, and EVERY
 * pair is tried -- returning at the first file that would not go back left
 * the ones binned before it in .Trash behind it, on every press of `u`,
 * until an Empty Trash deleted them. A pair that is back leaves the batch
 * and its original path is prepended to *p_back (so that list ends up in
 * bin order); the others stay in the batch, in bin order. Returns how many
 * stayed, with p_err set to the first failure. */
static guint
_restore_batch(GPtrArray *p_batch, GList **p_back, GError **p_err) {
   guint u_fail = 0;
   for (guint u_i = p_batch->len; u_i >= 2; u_i -= 2) {
      GFile *p_orig   = (GFile *)g_ptr_array_index(p_batch, u_i - 2);
      GFile *p_binned = (GFile *)g_ptr_array_index(p_batch, u_i - 1);
      if (_move_back(p_binned, p_orig, (u_fail == 0) ? p_err : NULL)) {
         *p_back = g_list_prepend(*p_back, g_object_ref(p_orig));
         g_ptr_array_remove_range(p_batch, u_i - 2, 2);
      } else {
         u_fail++;
      }
   }
   return (u_fail);
}

gboolean
trash_restore_last(Trash *p_t, GList **p_restored, guint *p_failed,
                   GError **p_err) {
   g_return_val_if_fail(p_t != NULL, FALSE);
   GPtrArray *p_all  = p_t->p_batches;
   GList     *p_back = NULL;
   guint      u_fail = 0;
   if (p_all->len > 0) {
      GPtrArray *p_batch = g_ptr_array_steal_index(p_all, p_all->len - 1);

      p_t->b_open = FALSE; /* whatever is on top now is an older `d`'s */
      u_fail      = _restore_batch(p_batch, &p_back, p_err);
      if (u_fail > 0) {
         /* What would not go back steps aside, to the BOTTOM of the stack:
          * left on top it was retried on every later call and the batches
          * under it were never reached. It is retried when they are done. */
         g_ptr_array_insert(p_all, 0, p_batch);
      } else {
         g_ptr_array_unref(p_batch);
      }
   }
   gboolean b_ok = (p_back != NULL && u_fail == 0);
   if (p_failed != NULL) {
      *p_failed = u_fail;
   }
   if (p_restored != NULL) {
      *p_restored = p_back;
   } else {
      g_list_free_full(p_back, (GDestroyNotify)g_object_unref);
   }
   return (b_ok);
}

/* The children of the .Trash directory p_td, for trash_count and
 * trash_empty. NULL without an error when there is no .Trash (a folder that
 * never binned anything: an empty Trash); NULL with p_err set when the path
 * is not a real directory or cannot be read.
 *
 * The pathutil_dir_is_safe check is the one _bin makes through
 * pathutil_ensure_dir, and it matters more here: enumerating follows a
 * symlink, so with .Trash a link to another folder the count was that
 * folder's and "Empty Trash" permanently deleted ITS files -- files the
 * prompt never named and ggaze never binned. */
static GFileEnumerator *
_enumerate_trash(GFile *p_td, GError **p_err) {
   GError *p_local = NULL;
   if (!pathutil_dir_is_safe(p_td, &p_local)) {
      if (g_error_matches(p_local, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
         g_clear_error(&p_local);
      } else {
         g_propagate_error(p_err, p_local);
      }
      return (NULL);
   }
   return (g_file_enumerate_children(p_td, "standard::name",
                                     G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL,
                                     p_err));
}

/* 0 for a .Trash that is not a real directory, so the window never raises
 * the Empty Trash confirm for one (trash_empty refuses it all the same).
 *
 * A listing that FAILS part-way (an I/O error, a network mount going away)
 * ends the count where it got to -- a lower bound, which is logged: the
 * error used to be discarded, so the loop read it as "end of directory"
 * and the count was silently short. */
guint
trash_count(Trash *p_t) {
   g_return_val_if_fail(p_t != NULL, 0);
   GFile           *p_td  = _trash_dir(p_t);
   GFileEnumerator *p_e   = _enumerate_trash(p_td, NULL);
   GError          *p_err = NULL;
   guint            u_n   = 0;
   if (p_e != NULL) {
      GFileInfo *p_info = g_file_enumerator_next_file(p_e, NULL, &p_err);
      while (p_info != NULL) {
         u_n++;
         g_object_unref(p_info);
         p_info = g_file_enumerator_next_file(p_e, NULL, &p_err);
      }
      g_object_unref(p_e);
   }
   if (p_err != NULL) {
      g_message("ggaze: listing .Trash stopped after %u entries: %s", u_n,
                p_err->message);
      g_clear_error(&p_err);
   }
   g_object_unref(p_td);
   return (u_n);
}

/* Permanently delete the children of p_td that p_e lists, one by one,
 * counting them in *p_done. TRUE only when the listing ran to its END and
 * every delete worked. It stops at the first delete that fails -- and at a
 * listing that fails: g_file_enumerator_next_file returns NULL for "no more
 * files" and for an error alike, and with the error discarded an I/O
 * failure half-way read as a Trash that had been emptied. */
static gboolean
_delete_listed(GFile *p_td, GFileEnumerator *p_e, guint *p_done,
               GError **p_err) {
   GError    *p_local = NULL;
   GFileInfo *p_info  = NULL;
   while (p_local == NULL &&
          (p_info = g_file_enumerator_next_file(p_e, NULL, &p_local)) != NULL) {
      GFile *p_f = g_file_get_child(p_td, g_file_info_get_name(p_info));
      if (g_file_delete(p_f, NULL, &p_local)) {
         (*p_done)++;
      }
      g_object_unref(p_f);
      g_object_unref(p_info);
   }
   if (p_local != NULL) {
      g_propagate_error(p_err, p_local);
      return (FALSE);
   }
   return (TRUE);
}

/* TRUE iff p_binned is provably gone: asking for it answers "not found".
 * Any other outcome -- it is there, or it cannot be looked at (no search
 * permission on .Trash, a mount that stopped answering) -- is not proof,
 * and an Empty Trash that failed that way has most likely left the file.
 * (Not followed: a binned symlink is there whether or not its target is.) */
static gboolean
_binned_is_gone(GFile *p_binned) {
   GError    *p_err = NULL;
   GFileInfo *p_info =
      g_file_query_info(p_binned, G_FILE_ATTRIBUTE_STANDARD_NAME,
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &p_err);
   gboolean b_gone = (p_info == NULL &&
                      g_error_matches(p_err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND));
   g_clear_object(&p_info);
   g_clear_error(&p_err);
   return (b_gone);
}

/* Drop from the undo stack every pair whose binned copy is gone from
 * .Trash, and every batch that leaves empty: what an Empty Trash that did
 * not get through has deleted. Every other pair stays restorable -- one
 * whose copy cannot be looked at included ("cannot stat" used to count as
 * "deleted", and the files a failed empty had left lost their `u`). */
static void
_forget_deleted(Trash *p_t) {
   GPtrArray *p_all = p_t->p_batches;
   for (guint u_b = p_all->len; u_b >= 1; u_b--) {
      GPtrArray *p_batch = (GPtrArray *)g_ptr_array_index(p_all, u_b - 1);
      for (guint u_i = p_batch->len; u_i >= 2; u_i -= 2) {
         if (_binned_is_gone((GFile *)g_ptr_array_index(p_batch, u_i - 1))) {
            g_ptr_array_remove_range(p_batch, u_i - 2, 2);
         }
      }
      if (p_batch->len == 0) {
         g_ptr_array_remove_index(p_all, u_b - 1);
      }
   }
}

gboolean
trash_empty(Trash *p_t, guint *p_deleted, GError **p_err) {
   g_return_val_if_fail(p_t != NULL, FALSE);
   if (p_deleted != NULL) {
      *p_deleted = 0;
   }
   GError          *p_local = NULL;
   GFile           *p_td    = _trash_dir(p_t);
   GFileEnumerator *p_e     = _enumerate_trash(p_td, &p_local);
   if (p_local != NULL) {
      /* Refused (a symlink, a plain file, unreadable): nothing was deleted,
       * so nothing about the undo changed either. */
      g_propagate_error(p_err, p_local);
      g_object_unref(p_td);
      return (FALSE);
   }
   guint    u_done = 0;
   gboolean b_ok   = (p_e == NULL) || _delete_listed(p_td, p_e, &u_done, p_err);
   g_clear_object(&p_e);
   g_object_unref(p_td);
   if (b_ok) {
      /* Whatever was restorable is gone now: every batch of the stack. */
      g_ptr_array_set_size(p_t->p_batches, 0);
   } else {
      /* It did not get through: the files still in .Trash -- the one the
       * error is about among them -- stay restorable. Clearing the whole
       * stack here left them there with `u` saying "Nothing to undo". */
      _forget_deleted(p_t);
   }
   p_t->b_open = FALSE;
   if (p_deleted != NULL) {
      *p_deleted = u_done;
   }
   return (b_ok);
}

gboolean
trash_can_undo(Trash *p_t) {
   g_return_val_if_fail(p_t != NULL, FALSE);
   return (p_t->p_batches->len > 0);
}
