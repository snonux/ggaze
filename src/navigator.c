/*:*
 * ggaze — directory navigator
 *
 * GObject (no GtkWidget) holding the current folder listing: filter to
 * photos and local videos, sort (name/time/size), path-based marks,
 * GFileMonitor with debounce, nearest-fallback on current-file removal. Emits
 * "changed" with a GgazeNavChange mask saying what changed.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "navigator.h"

#include <gio/gio.h>
#include <glib-object.h>
#include <glib.h>
#include <string.h>

#include "ggaze-config.h"

/* Extensions (lowercase, no dot). */
static const char *IMAGE_EXTS[] = {"jpg",  "jpeg", "png", "gif", "webp",
                                   "tif",  "tiff", "ico", "jxl", "avif",
                                   "heif", "heic", "bmp", "svg", NULL};
static const char *RAW_EXTS[]   = {"raf", "cr2", "cr3", "nef", "arw",
                                   "dng", "orf", "rw2", "pef", "srw",
                                   "3fr", "x3f", NULL};

#define GGAZE_DEFAULT_DEBOUNCE_MS 250

typedef struct {
   GFile *p_file; /* owned ref */
   gchar *c_name; /* owned (basename, raw filesystem bytes) */
   gchar *c_key;  /* owned collation key for the name sort (see _relist) */
   gint64 i_mtime;
   gint64 i_size;
} Entry;

struct _Navigator {
   GObject    parent_instance;
   GFile     *p_dir;      /* owned */
   GPtrArray *p_files;    /* GFile* (owned refs), sorted/filtered */
   GPtrArray *p_subdirs;  /* GFile* (owned refs): the folder's visible
                           * sub-folders, sorted by name */
   gint        i_current; /* -1 if empty */
   GgazeSort   e_sort;
   gboolean    b_wrap;
   gboolean    b_hide_raw;
   gboolean    b_marked_only;
   GHashTable *p_marks;     /* GFile* -> TRUE for a temporary Shift mark */
   GHashTable *p_removed;   /* GFile* (owned refs): trashed/deleted, dimmed */
   GHashTable *p_pending;   /* GFile* (owned refs): being removed right now
                             * (navigator_set_removal_pending) */
   GHashTable *p_raw_twins; /* lower-case stem -> basename of the RAW the
                             * listing hides behind that JPEG (both owned) */
   GFile *p_last_mark; /* anchor for `V` range-mark (owned ref, NULL=none) */
   GFileMonitor *p_monitor;
   guint         u_debounce_ms;
   guint         u_debounce_id; /* 0 = none pending */
   GHashTable   *p_touched;     /* GFile* (owned refs): written since the last
                                 * monitor rescan, reported by the next one */
   GHashTable *p_modified;      /* GFile* (owned refs): what the CONTENT
                                 * emission in progress is about, else empty */
   char      *c_error;          /* last enumerate failure, NULL if readable */
   char      *c_name_filter;    /* owned query, NULL when unfiltered */
   GPtrArray *p_needles;        /* casefolded fragments (owned), or NULL */
   GArray    *p_shown;          /* guint indexes into p_files the filter
                                 * keeps, in order; NULL when unfiltered, so
                                 * the public listing is p_files itself */
};

G_DEFINE_TYPE(Navigator, navigator, G_TYPE_OBJECT)

static guint u_changed_signal = 0;

/* --- helpers -------------------------------------------------------------- */

static const char *
_ext_of(const char *c_name) {
   const char *c_dot = strrchr(c_name, '.');
   if (c_dot == NULL || c_dot == c_name) {
      return (NULL);
   }
   return (c_dot + 1);
}

static gboolean
_str_in_set(const char *c_s, const char **set) {
   if (c_s == NULL) {
      return (FALSE);
   }
   for (gsize u_i = 0; set[u_i] != NULL; u_i++) {
      if (g_ascii_strcasecmp(c_s, set[u_i]) == 0) {
         return (TRUE);
      }
   }
   return (FALSE);
}

static gboolean
_is_raw_ext(const char *c_ext) {
   return (_str_in_set(c_ext, RAW_EXTS));
}

gboolean
navigator_is_raw_name(const char *c_name) {
   g_return_val_if_fail(c_name != NULL, FALSE);
   return (_is_raw_ext(_ext_of(c_name)));
}

static gboolean
_is_video_name(const char *c_name) {
#if GGAZE_HAVE_VIDEO
   static const char *a_exts[] = {"mp4", "m4v", "mov", "webm",
                                  "mkv", "avi", NULL};
   return (c_name != NULL && _str_in_set(_ext_of(c_name), a_exts));
#else
   (void)c_name;
   return (FALSE);
#endif
}

gboolean
navigator_is_video_file(GFile *p_file) {
#if GGAZE_HAVE_VIDEO
   if (p_file == NULL) {
      return (FALSE);
   }
   char    *c_name  = g_file_get_basename(p_file);
   gboolean b_video = _is_video_name(c_name);
   g_free(c_name);
   return (b_video);
#else
   (void)p_file;
   return (FALSE);
#endif
}

gboolean
navigator_is_image_file(const char *c_name, const char *c_ct) {
   /* A content type under image/ wins even with no name: a sniff is
    * enough, and folderpreview asks with a name that may be missing. */
   if (c_ct != NULL && g_str_has_prefix(c_ct, "image/")) {
      return (TRUE);
   }
   if (c_name == NULL) {
      return (FALSE);
   }
   const char *c_ext = _ext_of(c_name);
   return (_str_in_set(c_ext, IMAGE_EXTS) || _str_in_set(c_ext, RAW_EXTS));
}

static gboolean
_is_jpeg_ext(const char *c_ext) {
   return (c_ext != NULL && (g_ascii_strcasecmp(c_ext, "jpg") == 0 ||
                             g_ascii_strcasecmp(c_ext, "jpeg") == 0));
}

gboolean
navigator_is_jpeg_name(const char *c_name) {
   g_return_val_if_fail(c_name != NULL, FALSE);
   return (_is_jpeg_ext(_ext_of(c_name)));
}

/* Owned stem (basename without extension, lowercased for compare). */
static char *
_stem_lower(const char *c_name) {
   const char *c_dot = strrchr(c_name, '.');
   gsize u_len  = (c_dot != NULL && c_dot != c_name) ? (gsize)(c_dot - c_name)
                                                     : strlen(c_name);
   char *c_stem = g_strndup(c_name, u_len);
   for (char *p = c_stem; *p != '\0'; p++) {
      *p = (char)g_ascii_tolower((gint)*p);
   }
   return (c_stem);
}

static void
_entry_free(gpointer p_void) {
   Entry *p_e = (Entry *)p_void;
   g_clear_object(&p_e->p_file);
   g_free(p_e->c_name);
   g_free(p_e->c_key);
   g_free(p_e);
}

/* Only the collation key depends solely on the raw basename. Keep a
 * bounded set per browsing thread across folder changes. The app sets
 * its locale at startup. Always enumerate afresh, including the metadata
 * for time and size sorts. No monitors, paths or GFiles live in the cache. */
static gchar *
_collate_key_for(const char *c_name) {
   static GPrivate _keys  = G_PRIVATE_INIT((GDestroyNotify)g_hash_table_unref);
   GHashTable     *p_keys = g_private_get(&_keys);
   if (p_keys == NULL) {
      p_keys = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
      g_private_set(&_keys, p_keys);
   }
   char *c_hit = g_hash_table_lookup(p_keys, c_name);
   if (c_hit != NULL) {
      return (g_strdup(c_hit));
   }
   /* A raw filename may be invalid UTF-8. Sort its display form, with
    * img2 before img10. Entries own copies so eviction is safe mid-sort. */
   char *c_display = g_filename_display_name(c_name);
   char *c_key     = g_utf8_collate_key_for_filename(c_display, -1);
   g_free(c_display);
   if (g_hash_table_size(p_keys) >= 16384) {
      g_hash_table_remove_all(p_keys);
   }
   g_hash_table_insert(p_keys, g_strdup(c_name), g_strdup(c_key));
   return (c_key);
}

static gint
_compare_entries(gconstpointer p_a, gconstpointer p_b, gpointer p_data) {
   const Entry *p_ea   = *(Entry *const *)p_a;
   const Entry *p_eb   = *(Entry *const *)p_b;
   GgazeSort    e_sort = (GgazeSort)GPOINTER_TO_INT(p_data);

   switch (e_sort) {
   case GGAZE_SORT_TIME:
      if (p_ea->i_mtime < p_eb->i_mtime) {
         return (-1);
      }
      if (p_ea->i_mtime > p_eb->i_mtime) {
         return (1);
      }
      break;
   case GGAZE_SORT_SIZE:
      if (p_ea->i_size < p_eb->i_size) {
         return (-1);
      }
      if (p_ea->i_size > p_eb->i_size) {
         return (1);
      }
      break;
   case GGAZE_SORT_NAME:
   default:
      break;
   }
   /* Tie-break (and the NAME case) by the precomputed collation key. */
   return (strcmp(p_ea->c_key, p_eb->c_key));
}

static gint
_find_index_by_file(Navigator *p_nav, GFile *p_file) {
   if (p_file == NULL) {
      return (-1);
   }
   for (guint u_i = 0; u_i < p_nav->p_files->len; u_i++) {
      if (g_file_equal(p_file,
                       (GFile *)g_ptr_array_index(p_nav->p_files, u_i))) {
         return ((gint)u_i);
      }
   }
   return (-1);
}

/* TRUE iff the entry at u_index is live: present in the listing and not in
 * the removed/dimmed set. Removed entries stay listed (for grid dimming) but
 * are never a valid navigation target (last-write-wins). */
static gboolean
_is_live_index(Navigator *p_nav, guint u_index) {
   if (u_index >= p_nav->p_files->len) {
      return (FALSE);
   }
   GFile *p_file = (GFile *)g_ptr_array_index(p_nav->p_files, u_index);
   return (!g_hash_table_contains(p_nav->p_removed, p_file));
}

static gint
_compare_index(gconstpointer p_a, gconstpointer p_b) {
   guint u_a = *(const guint *)p_a;
   guint u_b = *(const guint *)p_b;
   return ((u_a > u_b) - (u_a < u_b));
}

/* Shown index of a p_files index, or -1 when either filter hides it.
 * _rebuild_shown appends indexes in ascending order. Binary search avoids
 * scanning every match for every hidden file a cursor step crosses. */
static gint
_shown_pos(Navigator *p_nav, gint i_file) {
   if (i_file < 0) {
      return (-1);
   }
   if (p_nav->p_shown == NULL) {
      return (i_file);
   }
   guint u_file = (guint)i_file;
   guint u_pos;
   if (g_array_binary_search(p_nav->p_shown, &u_file, _compare_index, &u_pos)) {
      return ((gint)u_pos);
   }
   return (-1);
}

/* TRUE when the active filters keep this p_files index. */
static gboolean
_is_shown_index(Navigator *p_nav, guint u_index) {
   if (p_nav->p_shown == NULL) {
      return (u_index < p_nav->p_files->len);
   }
   return (_shown_pos(p_nav, (gint)u_index) >= 0);
}

/* A file the cursor, prev/next and "n/total" may land on: still on disk
 * (not a removed placeholder) and not hidden by either filter. */
static gboolean
_is_pickable(Navigator *p_nav, guint u_index) {
   return (_is_live_index(p_nav, u_index) && _is_shown_index(p_nav, u_index));
}

/* Map a public listing index to a p_files index. With no filter the two
 * numberings are the same. */
static gboolean
_files_index(Navigator *p_nav, guint u_shown, guint *p_file) {
   if (p_nav->p_shown == NULL) {
      if (u_shown >= p_nav->p_files->len) {
         return (FALSE);
      }
      *p_file = u_shown;
      return (TRUE);
   }
   if (u_shown >= p_nav->p_shown->len) {
      return (FALSE);
   }
   *p_file = g_array_index(p_nav->p_shown, guint, u_shown);
   return (TRUE);
}

/* Avoid asking GIO to open every camera file for sniffing. Unknown
 * names still use the original MIME rule, including extensionless photos. */
static gboolean
_accept_file(GFile *p_file, const char *c_name, GFileInfo *p_entry) {
   if (_is_video_name(c_name)) {
      return (g_file_is_native(p_file));
   }
   if (!g_file_is_native(p_file)) {
      return (navigator_is_image_file(c_name,
                                      g_file_info_get_content_type(p_entry)));
   }
   if (navigator_is_image_file(c_name, NULL)) {
      return (TRUE);
   }
   GFileInfo *p_info =
      g_file_query_info(p_file, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE,
                        G_FILE_QUERY_INFO_NONE, NULL, NULL);
   if (p_info == NULL) {
      return (FALSE);
   }
   gboolean b_image =
      navigator_is_image_file(NULL, g_file_info_get_content_type(p_info));
   g_object_unref(p_info);
   return (b_image);
}

static void
_collect_entry(Navigator *p_nav, GFileInfo *p_info, GPtrArray *p_entries,
               GPtrArray *p_dirs, GHashTable *p_jpeg_stems) {
   const char *c_name = g_file_info_get_name(p_info);
   GFileType   e_type = g_file_info_get_file_type(p_info);
   if (c_name == NULL || c_name[0] == '.' ||
       (e_type != G_FILE_TYPE_REGULAR && e_type != G_FILE_TYPE_DIRECTORY)) {
      return;
   }
   GFile *p_child = g_file_get_child(p_nav->p_dir, c_name);
   if (e_type == G_FILE_TYPE_REGULAR &&
       !_accept_file(p_child, c_name, p_info)) {
      g_object_unref(p_child);
      return;
   }
   Entry *p_e  = g_new0(Entry, 1);
   p_e->p_file = p_child;
   p_e->c_key  = _collate_key_for(c_name);
   if (e_type == G_FILE_TYPE_DIRECTORY) {
      g_ptr_array_add(p_dirs, p_e);
   } else {
      p_e->c_name = g_strdup(c_name);
      if (p_nav->e_sort == GGAZE_SORT_TIME) {
         p_e->i_mtime = (gint64)g_file_info_get_attribute_uint64(
            p_info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
      } else if (p_nav->e_sort == GGAZE_SORT_SIZE) {
         p_e->i_size = (gint64)g_file_info_get_size(p_info);
      }
      if (p_nav->b_hide_raw && navigator_is_jpeg_name(c_name)) {
         g_hash_table_add(p_jpeg_stems, _stem_lower(c_name));
      }
      g_ptr_array_add(p_entries, p_e);
   }
}

/* Enumerate p_nav's folder into Entry structs (regular media files only,
 * dotfiles skipped) and collect the lowercase stems of the JPEGs seen, for
 * the RAW-sidecar pruning. The folder's sub-folders (dot-folders such as
 * .Trash skipped; a symlink to a folder counts) are listed into p_subdirs
 * on the way, for the grid's folder cells. Returns NULL (with c_error set
 * and no sub-folders) when the folder cannot be enumerated. */
static GPtrArray *
_enumerate_entries(Navigator *p_nav, GHashTable *p_jpeg_stems) {
   g_ptr_array_set_size(p_nav->p_subdirs, 0);
   GError     *p_err   = NULL;
   const char *c_attrs = "standard::name,standard::type";
   if (!g_file_is_native(p_nav->p_dir)) {
      /* Remote backends can fetch these in one round trip. */
      c_attrs = "standard::name,standard::type,standard::content-type,"
                "time::modified,standard::size";
   } else if (p_nav->e_sort == GGAZE_SORT_TIME) {
      c_attrs = "standard::name,standard::type,time::modified";
   } else if (p_nav->e_sort == GGAZE_SORT_SIZE) {
      c_attrs = "standard::name,standard::type,standard::size";
   }
   GFileEnumerator *p_enum = g_file_enumerate_children(
      p_nav->p_dir, c_attrs, G_FILE_QUERY_INFO_NONE, NULL, &p_err);
   if (p_enum == NULL) {
      g_free(p_nav->c_error);
      p_nav->c_error = g_strdup(p_err != NULL ? p_err->message : "?");
      g_clear_error(&p_err);
      return (NULL);
   }
   g_clear_pointer(&p_nav->c_error, g_free);
   GPtrArray *p_entries = g_ptr_array_new_with_free_func(_entry_free);
   GPtrArray *p_dirs    = g_ptr_array_new_with_free_func(_entry_free);
   GFileInfo *p_info    = NULL;
   while ((p_info = g_file_enumerator_next_file(p_enum, NULL, NULL)) != NULL) {
      _collect_entry(p_nav, p_info, p_entries, p_dirs, p_jpeg_stems);
      g_object_unref(p_info);
   }
   g_object_unref(p_enum);
   g_ptr_array_sort_with_data(p_dirs, _compare_entries,
                              GINT_TO_POINTER(GGAZE_SORT_NAME));
   for (guint u = 0; u < p_dirs->len; u++) {
      Entry *p_dir = g_ptr_array_index(p_dirs, u);
      g_ptr_array_add(p_nav->p_subdirs, g_steal_pointer(&p_dir->p_file));
   }
   g_ptr_array_unref(p_dirs);
   return (p_entries);
}

/* Drop RAW sidecars that have a JPEG twin (decision #33), noting each in
 * p_twins (stem -> the RAW's basename): the file is still in the folder,
 * and an action on its JPEG should be able to say so. */
static void
_drop_raw_sidecars(GPtrArray *p_entries, GHashTable *p_jpeg_stems,
                   GHashTable *p_twins) {
   for (gsize u_i = p_entries->len; u_i > 0; u_i--) {
      Entry *p_e = (Entry *)g_ptr_array_index(p_entries, u_i - 1);
      if (!_is_raw_ext(_ext_of(p_e->c_name))) {
         continue;
      }
      char *c_stem = _stem_lower(p_e->c_name);
      if (g_hash_table_contains(p_jpeg_stems, c_stem)) {
         g_hash_table_insert(p_twins, c_stem, g_strdup(p_e->c_name));
         g_ptr_array_remove_index(p_entries, u_i - 1);
      } else {
         g_free(c_stem);
      }
   }
}

/* Replace the listing with the sorted entries. The cursor is put back by
 * _restore_cursor once the removed entries are in place too. */
static void
_commit_entries(Navigator *p_nav, GPtrArray *p_entries) {
   g_ptr_array_set_size(p_nav->p_files, 0);
   for (gsize u_i = 0; u_i < p_entries->len; u_i++) {
      Entry *p_e = (Entry *)g_ptr_array_index(p_entries, u_i);
      g_ptr_array_add(p_nav->p_files, g_object_ref(p_e->p_file));
   }
}

/* The live (not removed) entry nearest to position i_from, looking forward
 * first, or -1 when nothing is live. */
static gint
_nearest_live_index(Navigator *p_nav, gint i_from) {
   gint i_n = (gint)p_nav->p_files->len;
   i_from   = CLAMP(i_from, 0, MAX(i_n - 1, 0));
   for (gint i = i_from; i < i_n; i++) {
      if (_is_pickable(p_nav, (guint)i)) {
         return (i);
      }
   }
   for (gint i = i_from - 1; i >= 0; i--) {
      if (_is_pickable(p_nav, (guint)i)) {
         return (i);
      }
   }
   return (-1);
}

/* Keep the cursor on the same file by path (p_keep, the file that was
 * current, or NULL), else on the live entry nearest to its old position
 * (i_old), else parked. A parked cursor (nothing was current) goes to the
 * first live entry: never onto a removed one, which stays listed only as a
 * placeholder. */
static void
_restore_cursor(Navigator *p_nav, GFile *p_keep, gint i_old) {
   gint i_found = _find_index_by_file(p_nav, p_keep);
   if (i_found >= 0) {
      p_nav->i_current = i_found;
   } else {
      p_nav->i_current =
         _nearest_live_index(p_nav, (p_keep != NULL) ? i_old : 0);
   }
}

/* Prune marks (and the `V` range anchor) whose file left the listing, so
 * mark-based ops never target paths that no longer exist. */
static void
_prune_marks(Navigator *p_nav, GHashTable *p_listed) {
   GHashTableIter iter;
   gpointer       p_key;
   g_hash_table_iter_init(&iter, p_nav->p_marks);
   while (g_hash_table_iter_next(&iter, &p_key, NULL)) {
      if (!g_hash_table_contains(p_listed, p_key)) {
         g_hash_table_iter_remove(&iter);
      }
   }
   if (p_nav->p_last_mark != NULL &&
       !g_hash_table_contains(p_listed, p_nav->p_last_mark)) {
      g_clear_object(&p_nav->p_last_mark);
   }
}

/* Un-remove the removed files that are listed again (restored by `u`,
 * re-created). */
static void
_unremove_reappeared(Navigator *p_nav, GHashTable *p_listed) {
   GHashTableIter iter;
   gpointer       p_key;
   g_hash_table_iter_init(&iter, p_nav->p_removed);
   while (g_hash_table_iter_next(&iter, &p_key, NULL)) {
      if (g_hash_table_contains(p_listed, p_key)) {
         g_hash_table_iter_remove(&iter);
      }
   }
}

/* For every removed file of the old listing p_old that is gone from the
 * new one: note it under the nearest old entry before it that IS listed
 * (key NULL: before the first), in old order. Returns GFile* (borrowed, or
 * NULL) -> GPtrArray of GFile* (borrowed). */
static GHashTable *
_removed_by_predecessor(Navigator *p_nav, GPtrArray *p_old,
                        GHashTable *p_listed) {
   GHashTable *p_after =
      g_hash_table_new_full((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal,
                            NULL, (GDestroyNotify)g_ptr_array_unref);
   GPtrArray *p_head = g_ptr_array_new(); /* kept under the listing's own
                                           * dir: never a listed file */
   g_hash_table_insert(p_after, p_nav->p_dir, p_head);
   GPtrArray *p_run = p_head;
   for (guint u_i = 0; u_i < p_old->len; u_i++) {
      GFile *p_o = (GFile *)g_ptr_array_index(p_old, u_i);
      if (g_hash_table_contains(p_listed, p_o)) {
         p_run = g_ptr_array_new();
         g_hash_table_insert(p_after, p_o, p_run);
      } else if (g_hash_table_contains(p_nav->p_removed, p_o)) {
         g_ptr_array_add(p_run, p_o);
      }
   }
   return (p_after);
}

/* Append the removed files noted under p_key to p_out, taking each out of
 * p_left (the removed files not placed yet). */
static void
_emit_removed_after(GHashTable *p_after, GFile *p_key, GPtrArray *p_out,
                    GHashTable *p_left) {
   GPtrArray *p_run = (GPtrArray *)g_hash_table_lookup(p_after, p_key);
   for (guint u_i = 0; p_run != NULL && u_i < p_run->len; u_i++) {
      GFile *p_r = (GFile *)g_ptr_array_index(p_run, u_i);
      if (g_hash_table_remove(p_left, p_r)) {
         g_ptr_array_add(p_out, g_object_ref(p_r));
      }
   }
}

/* A file whose removal is pending (navigator_set_removal_pending) and that
 * was in the old listing p_old but is not in the new one has left the disk
 * already: the worker removed it, the result just has not been applied yet.
 * It is counted as removed HERE, so _reconcile_removed keeps its cell where
 * it was. A rescan landing in that gap used to drop the cell (the grid
 * reflowed) and left the later navigator_mark_removed with a file that was
 * no longer listed. */
static void
_remove_vanished_pending(Navigator *p_nav, GPtrArray *p_old,
                         GHashTable *p_listed) {
   if (g_hash_table_size(p_nav->p_pending) == 0) {
      return;
   }
   for (guint u_i = 0; u_i < p_old->len; u_i++) {
      GFile *p_o = (GFile *)g_ptr_array_index(p_old, u_i);
      if (g_hash_table_contains(p_nav->p_pending, p_o) &&
          !g_hash_table_contains(p_listed, p_o) &&
          !g_hash_table_contains(p_nav->p_removed, p_o)) {
         g_hash_table_add(p_nav->p_removed, g_object_ref(p_o));
      }
   }
}

/* Keep removed (dimmed) items listed even though they left the disk
 * (trashed/deleted this session), each WHERE IT WAS: right after the old
 * neighbour before it that is still listed. They used to be appended to
 * the end of the listing, so the first rescan after a `d` (the folder
 * monitor's, moments later) moved the dimmed cell to the bottom of the grid
 * and shifted every cell behind it up by one. Removed files that are
 * listed again are un-removed. p_old is the listing being replaced,
 * p_listed the new one as a set (keys borrowed from p_nav->p_files, which
 * this replaces: the caller must not look anything up in it afterwards). */
static void
_reconcile_removed(Navigator *p_nav, GPtrArray *p_old, GHashTable *p_listed) {
   if (g_hash_table_size(p_nav->p_removed) == 0) {
      return;
   }
   _unremove_reappeared(p_nav, p_listed);
   GHashTable *p_after = _removed_by_predecessor(p_nav, p_old, p_listed);
   GHashTable *p_left =
      g_hash_table_new((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal);
   GHashTableIter iter;
   gpointer       p_key;
   g_hash_table_iter_init(&iter, p_nav->p_removed);
   while (g_hash_table_iter_next(&iter, &p_key, NULL)) {
      g_hash_table_add(p_left, p_key);
   }
   GPtrArray *p_out =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
   _emit_removed_after(p_after, p_nav->p_dir, p_out, p_left);
   for (guint u_i = 0; u_i < p_nav->p_files->len; u_i++) {
      GFile *p_f = (GFile *)g_ptr_array_index(p_nav->p_files, u_i);
      g_ptr_array_add(p_out, g_object_ref(p_f));
      _emit_removed_after(p_after, p_f, p_out, p_left);
   }
   /* Removed without ever having been listed here: at the end. */
   g_hash_table_iter_init(&iter, p_left);
   while (g_hash_table_iter_next(&iter, &p_key, NULL)) {
      g_ptr_array_add(p_out, g_object_ref(p_key));
   }
   g_hash_table_unref(p_left);
   g_hash_table_unref(p_after);
   g_ptr_array_unref(p_nav->p_files);
   p_nav->p_files = p_out;
}

/* Use one set of the files on disk for both marks and placeholders. A
 * linear search per mark would make each monitor refresh during a batch
 * export quadratic. Prune before adding placeholders back to the list. */
static void
_reconcile_listing(Navigator *p_nav, GPtrArray *p_old) {
   if (g_hash_table_size(p_nav->p_marks) == 0 &&
       g_hash_table_size(p_nav->p_removed) == 0 &&
       g_hash_table_size(p_nav->p_pending) == 0) {
      return;
   }
   GHashTable *p_listed =
      g_hash_table_new((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal);
   for (guint u_i = 0; u_i < p_nav->p_files->len; u_i++) {
      g_hash_table_add(p_listed, g_ptr_array_index(p_nav->p_files, u_i));
   }
   _prune_marks(p_nav, p_listed);
   _remove_vanished_pending(p_nav, p_old, p_listed);
   _reconcile_removed(p_nav, p_old, p_listed);
   g_hash_table_unref(p_listed);
}

/* Casefolded whitespace-separated fragments of c_query, or NULL when the
 * query is empty. A fragment matches as a substring of a basename. Several
 * fragments match a name that contains ANY of them: the prompt is where
 * the names to keep are typed. */
static GPtrArray *
_name_needles(const char *c_query) {
   if (c_query == NULL) {
      return (NULL);
   }
   char *c_fold = g_utf8_casefold(c_query, -1);
   if (c_fold == NULL) {
      char *c_valid = g_utf8_make_valid(c_query, -1);
      c_fold        = g_utf8_casefold(c_valid, -1);
      g_free(c_valid);
   }
   if (c_fold == NULL) {
      return (NULL);
   }
   GPtrArray *p_out = g_ptr_array_new_with_free_func(g_free);
   char     **pp    = g_strsplit_set(c_fold, " \t\r\n", 0);
   for (guint u_i = 0; pp[u_i] != NULL; u_i++) {
      if (pp[u_i][0] != '\0') {
         g_ptr_array_add(p_out, g_strdup(pp[u_i]));
      }
   }
   g_strfreev(pp);
   g_free(c_fold);
   if (p_out->len == 0) {
      g_ptr_array_unref(p_out);
      return (NULL);
   }
   return (p_out);
}

/* The basename as the grid prints it, casefolded, so a query matches what
 * the user sees. Caller frees. */
static char *
_fold_basename(const char *c_name) {
   char *c_disp = g_filename_display_name(c_name);
   char *c_fold = g_utf8_casefold(c_disp, -1);
   g_free(c_disp);
   return (c_fold);
}

static gboolean
_folded_has_needle(const char *c_fold, GPtrArray *p_needles) {
   if (c_fold == NULL) {
      return (FALSE);
   }
   for (guint u_i = 0; u_i < p_needles->len; u_i++) {
      const char *c_needle = (const char *)g_ptr_array_index(p_needles, u_i);
      if (strstr(c_fold, c_needle) != NULL) {
         return (TRUE);
      }
   }
   return (FALSE);
}

static gboolean
_file_name_matches(Navigator *p_nav, GFile *p_file) {
   if (p_nav->p_needles == NULL) {
      return (TRUE);
   }
   char    *c_base = g_file_get_basename(p_file);
   char    *c_fold = (c_base != NULL) ? _fold_basename(c_base) : NULL;
   gboolean b_ok   = _folded_has_needle(c_fold, p_nav->p_needles);
   g_free(c_fold);
   g_free(c_base);
   return (b_ok);
}

/* Rebuild p_shown from p_files. NULL when there is nothing to hide, so
 * the unfiltered listing keeps the numbering it always had. */
static void
_rebuild_shown(Navigator *p_nav) {
   g_clear_pointer(&p_nav->p_shown, g_array_unref);
   if (p_nav->p_needles == NULL && !p_nav->b_marked_only) {
      return;
   }
   p_nav->p_shown = g_array_new(FALSE, FALSE, sizeof(guint));
   for (guint u_i = 0; u_i < p_nav->p_files->len; u_i++) {
      GFile *p_file = (GFile *)g_ptr_array_index(p_nav->p_files, u_i);
      if ((!p_nav->b_marked_only || navigator_is_marked(p_nav, p_file)) &&
          _file_name_matches(p_nav, p_file)) {
         g_array_append_val(p_nav->p_shown, u_i);
      }
   }
}

/* The cursor names a file the filter hid, or it was parked because
 * nothing matched: move it to the nearest file the view can show.
 * With no filter, a cursor already on a file stays put -- a rescan may
 * have put it back on a removed placeholder, and that is not this
 * function's to undo. A clear that parked it (-1) lands on a file again. */
static void
_clamp_to_shown(Navigator *p_nav) {
   if (p_nav->p_shown == NULL && p_nav->i_current >= 0) {
      return;
   }
   if (p_nav->i_current >= 0 && _is_pickable(p_nav, (guint)p_nav->i_current)) {
      return;
   }
   gint i_from      = (p_nav->i_current < 0) ? 0 : p_nav->i_current;
   p_nav->i_current = _nearest_live_index(p_nav, i_from);
}

/* Re-read the directory, filter, hide-raw, sort, and commit; keep the current
 * file by path, falling back to the nearest by position if it is gone. On an
 * enumerate failure the listing is emptied (the folder is gone or
 * unreadable) and navigator_get_error() says why. The name filter is applied
 * again at the end, and the cursor leaves a file it hid. */
static void
_relist(Navigator *p_nav) {
   /* Drop the previous filter view first: its indexes name the listing
    * this replace throws away. The query stays; the view is rebuilt once
    * the new listing (removed placeholders included) is in place. */
   g_clear_pointer(&p_nav->p_shown, g_array_unref);
   GHashTable *p_jpeg_stems =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   GPtrArray *p_entries = _enumerate_entries(p_nav, p_jpeg_stems);
   if (p_entries == NULL) {
      p_entries = g_ptr_array_new_with_free_func(_entry_free);
   }
   g_hash_table_remove_all(p_nav->p_raw_twins); /* of the old listing */
   if (p_nav->b_hide_raw) {
      _drop_raw_sidecars(p_entries, p_jpeg_stems, p_nav->p_raw_twins);
   }
   g_hash_table_unref(p_jpeg_stems);
   g_ptr_array_sort_with_data(p_entries, _compare_entries,
                              GINT_TO_POINTER((gint)p_nav->e_sort));
   /* The listing being replaced: where the removed entries were, and which
    * file the cursor was on. */
   GPtrArray *p_old  = p_nav->p_files;
   gint       i_old  = p_nav->i_current;
   GFile     *p_keep = navigator_get_current(p_nav);
   if (p_keep != NULL) {
      g_object_ref(p_keep);
   }
   p_nav->p_files =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
   _commit_entries(p_nav, p_entries);
   _reconcile_listing(p_nav, p_old);
   _restore_cursor(p_nav, p_keep, i_old);
   _rebuild_shown(p_nav);
   _clamp_to_shown(p_nav);
   g_clear_object(&p_keep);
   g_ptr_array_unref(p_old);
   g_ptr_array_unref(p_entries);
}

static void
_emit_changed(Navigator *p_nav, guint u_flags) {
   g_signal_emit(p_nav, u_changed_signal, 0, u_flags);
}

/* The underlying file order is unchanged, so the two cursor indexes
 * identify the same file exactly when they are equal. */
static guint
_refilter(Navigator *p_nav) {
   gint i_before = p_nav->i_current;
   _rebuild_shown(p_nav);
   _clamp_to_shown(p_nav);
   return (GGAZE_NAV_LISTING |
           (i_before != p_nav->i_current ? GGAZE_NAV_CURSOR : 0));
}

/* Finish each mark operation once, after any range has been walked using
 * its original indexes. A marked-only view must already reflect the new
 * set when the first handler sees the signal. */
static void
_emit_mark_change(Navigator *p_nav, guint u_flags) {
   if (p_nav->b_marked_only && (u_flags & GGAZE_NAV_MARKS) != 0) {
      u_flags |= _refilter(p_nav);
   }
   _emit_changed(p_nav, u_flags);
}

/* --- monitor / debounce -------------------------------------------------- */

/* What a monitor rescan needs to remember of the listing it replaces, to
 * say afterwards what actually changed. */
typedef struct {
   GPtrArray *p_files;   /* GFile* (owned refs), the old order */
   GPtrArray *p_subdirs; /* GFile* (owned refs), the old sub-folders */
   GFile     *p_current; /* owned ref, NULL if nothing was current */
   guint      u_removed;
   gboolean   b_readable;
} ListingSnapshot;

static void
_snapshot_take(Navigator *p_nav, ListingSnapshot *p_snap) {
   p_snap->p_files =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
   for (guint u_i = 0; u_i < p_nav->p_files->len; u_i++) {
      g_ptr_array_add(p_snap->p_files,
                      g_object_ref(g_ptr_array_index(p_nav->p_files, u_i)));
   }
   p_snap->p_subdirs =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
   for (guint u_i = 0; u_i < p_nav->p_subdirs->len; u_i++) {
      g_ptr_array_add(p_snap->p_subdirs,
                      g_object_ref(g_ptr_array_index(p_nav->p_subdirs, u_i)));
   }
   GFile *p_cur       = navigator_get_current(p_nav);
   p_snap->p_current  = (p_cur != NULL) ? g_object_ref(p_cur) : NULL;
   p_snap->u_removed  = g_hash_table_size(p_nav->p_removed);
   p_snap->b_readable = (p_nav->c_error == NULL);
}

static void
_snapshot_clear(ListingSnapshot *p_snap) {
   g_clear_pointer(&p_snap->p_files, g_ptr_array_unref);
   g_clear_pointer(&p_snap->p_subdirs, g_ptr_array_unref);
   g_clear_object(&p_snap->p_current);
}

/* TRUE iff both arrays hold the same files in the same order. */
static gboolean
_same_files(GPtrArray *p_a, GPtrArray *p_b) {
   if (p_a->len != p_b->len) {
      return (FALSE);
   }
   for (guint u_i = 0; u_i < p_a->len; u_i++) {
      if (!g_file_equal(g_ptr_array_index(p_a, u_i),
                        g_ptr_array_index(p_b, u_i))) {
         return (FALSE);
      }
   }
   return (TRUE);
}

/* TRUE iff the listing differs from the snapshot in a way a view has to
 * follow: another file set or order, other sub-folders, a changed removed
 * set (a trashed file reappeared and was un-removed), or the folder became
 * (un)readable. */
static gboolean
_listing_differs(Navigator *p_nav, const ListingSnapshot *p_snap) {
   return (p_snap->u_removed != g_hash_table_size(p_nav->p_removed) ||
           p_snap->b_readable != (p_nav->c_error == NULL) ||
           !_same_files(p_snap->p_files, p_nav->p_files) ||
           !_same_files(p_snap->p_subdirs, p_nav->p_subdirs));
}

/* TRUE iff navigator.current names another file than in the snapshot. */
static gboolean
_current_differs(Navigator *p_nav, const ListingSnapshot *p_snap) {
   GFile *p_cur = navigator_get_current(p_nav);
   if (p_cur == NULL || p_snap->p_current == NULL) {
      return (p_cur != p_snap->p_current);
   }
   return (!g_file_equal(p_cur, p_snap->p_current));
}

/* Move the touched files that are (still) listed into p_modified -- the set
 * navigator_was_modified() answers from during the emission -- and forget
 * the rest. Returns TRUE iff any was listed. */
static gboolean
_collect_modified(Navigator *p_nav) {
   GHashTableIter iter;
   gpointer       p_key;
   g_hash_table_remove_all(p_nav->p_modified);
   g_hash_table_iter_init(&iter, p_nav->p_touched);
   while (g_hash_table_iter_next(&iter, &p_key, NULL)) {
      if (_find_index_by_file(p_nav, (GFile *)p_key) >= 0) {
         g_hash_table_add(p_nav->p_modified, g_object_ref(p_key));
      }
   }
   g_hash_table_remove_all(p_nav->p_touched);
   return (g_hash_table_size(p_nav->p_modified) > 0);
}

/* The monitor's rescan. Unlike an explicit navigator_rescan() it says only
 * what really changed, and nothing at all when nothing a view shows did (a
 * non-image file was written, a dotfile appeared). A busy folder -- a batch
 * job rewriting its pictures -- fires this several times a second, and a
 * blanket "the listing was rebuilt" made the grid recreate every cell and
 * the large view re-show its picture each time: the window blinked for as
 * long as the job ran. */
static gboolean
_debounce_fire(gpointer p_data) {
   Navigator *p_nav     = (Navigator *)p_data;
   p_nav->u_debounce_id = 0;
   ListingSnapshot st_snap;
   _snapshot_take(p_nav, &st_snap);
   _relist(p_nav);
   guint u_flags = 0;
   if (_listing_differs(p_nav, &st_snap)) {
      u_flags |= GGAZE_NAV_LISTING;
   }
   if (_current_differs(p_nav, &st_snap)) {
      u_flags |= GGAZE_NAV_CURSOR;
   }
   if (_collect_modified(p_nav)) {
      u_flags |= GGAZE_NAV_CONTENT;
   }
   _snapshot_clear(&st_snap);
   if (u_flags != 0) {
      /* A handler may drop the last outside reference. */
      g_object_ref(p_nav);
      _emit_changed(p_nav, u_flags);
      if (p_nav->p_modified != NULL) {
         g_hash_table_remove_all(p_nav->p_modified);
      }
      g_object_unref(p_nav);
   }
   return (G_SOURCE_REMOVE);
}

static void
_schedule_debounce(Navigator *p_nav) {
   if (p_nav->u_debounce_id != 0) {
      return; /* already pending; the single rescan picks up all changes */
   }
   p_nav->u_debounce_id =
      g_timeout_add(p_nav->u_debounce_ms, _debounce_fire, p_nav);
}

/* Remember p_file as written, for the next rescan to report (CONTENT). */
static void
_touch(Navigator *p_nav, GFile *p_file) {
   if (p_file != NULL) {
      g_hash_table_add(p_nav->p_touched, g_object_ref(p_file));
   }
}

static void
_monitor_changed_cb(GFileMonitor *p_mon, GFile *p_src, GFile *p_other,
                    GFileMonitorEvent e_ev, gpointer p_data) {
   (void)p_mon;
   Navigator *p_nav = (Navigator *)p_data;
   switch (e_ev) {
   /* A file rewritten in place (external editor, `!` script) must reach the
    * window: the rescan reports it (CONTENT), the large view reloads it and
    * the texture cache's stamp check drops the stale decode. Only once the
    * writer is done, though: CHANGES_DONE_HINT follows the close (GLib
    * synthesises it after two quiet seconds where the backend has none),
    * while CHANGED arrives over and over DURING a long write, and acting on
    * it decoded a half-written file -- an error or a torn picture, replaced
    * moments later -- for every burst. So CHANGED is deliberately not
    * handled. */
   case G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT:
   /* A file that appears may replace one that just left under the same
    * name (delete + create inside one debounce): the listing reads the
    * same, the content is new. */
   case G_FILE_MONITOR_EVENT_CREATED:
   case G_FILE_MONITOR_EVENT_MOVED_IN:
      _touch(p_nav, p_src);
      _schedule_debounce(p_nav);
      break;
   /* An atomic save (temp file renamed over the original) rewrites the
    * destination. */
   case G_FILE_MONITOR_EVENT_RENAMED:
      _touch(p_nav, p_other);
      _schedule_debounce(p_nav);
      break;
   case G_FILE_MONITOR_EVENT_DELETED:
   case G_FILE_MONITOR_EVENT_MOVED_OUT:
      _schedule_debounce(p_nav);
      break;
   default:
      break;
   }
}

/* --- GObject ------------------------------------------------------------- */

static void
navigator_dispose(GObject *p_obj) {
   Navigator *p_nav = (Navigator *)p_obj;
   if (p_nav->u_debounce_id != 0) {
      g_source_remove(p_nav->u_debounce_id);
      p_nav->u_debounce_id = 0;
   }
   if (p_nav->p_monitor != NULL) {
      g_file_monitor_cancel(p_nav->p_monitor);
      g_clear_object(&p_nav->p_monitor);
   }
   g_clear_pointer(&p_nav->p_marks, g_hash_table_unref);
   g_clear_pointer(&p_nav->p_removed, g_hash_table_unref);
   g_clear_pointer(&p_nav->p_raw_twins, g_hash_table_unref);
   g_clear_pointer(&p_nav->p_pending, g_hash_table_unref);
   g_clear_pointer(&p_nav->p_touched, g_hash_table_unref);
   g_clear_pointer(&p_nav->p_modified, g_hash_table_unref);
   g_clear_pointer(&p_nav->p_files, g_ptr_array_unref);
   g_clear_pointer(&p_nav->p_shown, g_array_unref);
   g_clear_pointer(&p_nav->p_needles, g_ptr_array_unref);
   g_clear_pointer(&p_nav->c_name_filter, g_free);
   g_clear_pointer(&p_nav->p_subdirs, g_ptr_array_unref);
   g_clear_object(&p_nav->p_dir);
   g_clear_object(&p_nav->p_last_mark);
   g_clear_pointer(&p_nav->c_error, g_free);
   G_OBJECT_CLASS(navigator_parent_class)->dispose(p_obj);
}

static void
navigator_class_init(NavigatorClass *p_klass) {
   GObjectClass *p_oc = G_OBJECT_CLASS(p_klass);
   p_oc->dispose      = navigator_dispose;
   u_changed_signal   = g_signal_new(
      "changed", G_TYPE_FROM_CLASS(p_klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
      g_cclosure_marshal_generic, G_TYPE_NONE, 1, G_TYPE_UINT);
}

static void
navigator_init(Navigator *p_nav) {
   p_nav->p_files =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
   p_nav->p_subdirs =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
   p_nav->p_marks =
      g_hash_table_new_full((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal,
                            (GDestroyNotify)g_object_unref, NULL);
   p_nav->p_removed =
      g_hash_table_new_full((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal,
                            (GDestroyNotify)g_object_unref, NULL);
   p_nav->p_pending =
      g_hash_table_new_full((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal,
                            (GDestroyNotify)g_object_unref, NULL);
   p_nav->p_raw_twins =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   p_nav->p_touched =
      g_hash_table_new_full((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal,
                            (GDestroyNotify)g_object_unref, NULL);
   p_nav->p_modified =
      g_hash_table_new_full((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal,
                            (GDestroyNotify)g_object_unref, NULL);
   p_nav->i_current     = -1;
   p_nav->e_sort        = GGAZE_SORT_NAME;
   p_nav->b_wrap        = TRUE;
   p_nav->b_hide_raw    = TRUE;
   p_nav->u_debounce_ms = GGAZE_DEFAULT_DEBOUNCE_MS;
   p_nav->p_last_mark   = NULL;
}

/* --- public API ---------------------------------------------------------- */

Navigator *
navigator_new(GFile *p_dir, GgazeSort e_sort, gboolean b_wrap,
              gboolean b_hide_raw) {
   g_return_val_if_fail(G_IS_FILE(p_dir), NULL);
   Navigator *p_nav  = (Navigator *)g_object_new(GGAZE_TYPE_NAVIGATOR, NULL);
   p_nav->p_dir      = (GFile *)g_object_ref(p_dir);
   p_nav->e_sort     = e_sort;
   p_nav->b_wrap     = b_wrap;
   p_nav->b_hide_raw = b_hide_raw;
   _relist(p_nav);
   if (p_nav->i_current < 0 && p_nav->p_files->len > 0) {
      p_nav->i_current = 0;
   }

   GError *p_err    = NULL;
   p_nav->p_monitor = g_file_monitor_directory(
      p_nav->p_dir, G_FILE_MONITOR_WATCH_MOVES, NULL, &p_err);
   if (p_nav->p_monitor != NULL) {
      g_signal_connect(p_nav->p_monitor, "changed",
                       G_CALLBACK(_monitor_changed_cb), p_nav);
   } else {
      if (p_err != NULL) {
         g_warning("navigator: monitor failed: %s", p_err->message);
         g_error_free(p_err);
      }
   }
   return (p_nav);
}

void
navigator_delete(Navigator *p_nav) {
   if (p_nav != NULL) {
      g_object_unref(p_nav);
   }
}

GFile *
navigator_get_dir(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   return (p_nav->p_dir);
}

guint
navigator_get_count(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), 0);
   if (p_nav->p_shown != NULL) {
      return (p_nav->p_shown->len);
   }
   return (p_nav->p_files->len);
}

GFile *
navigator_get_file(Navigator *p_nav, guint u_index) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   guint u_file = 0;
   g_return_val_if_fail(_files_index(p_nav, u_index, &u_file), NULL);
   return ((GFile *)g_ptr_array_index(p_nav->p_files, u_file));
}

gint
navigator_get_current_index(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), -1);
   if (p_nav->i_current < 0) {
      return (-1);
   }
   return (_shown_pos(p_nav, p_nav->i_current));
}

GFile *
navigator_get_current(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   if (p_nav->i_current < 0 || (guint)p_nav->i_current >= p_nav->p_files->len) {
      return (NULL);
   }
   return ((GFile *)g_ptr_array_index(p_nav->p_files, (guint)p_nav->i_current));
}

gboolean
navigator_is_readable(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (p_nav->c_error == NULL);
}

const char *
navigator_get_error(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   return (p_nav->c_error);
}

/* Both title counts are prefixes of the ordered view. Walk it directly:
 * asking whether each file is shown would search the view once per file. */
static guint
_count_live_through(Navigator *p_nav, guint u_last) {
   guint u_live = 0;
   guint u_file;
   for (guint i = 0; _files_index(p_nav, i, &u_file) && u_file <= u_last; i++) {
      if (_is_live_index(p_nav, u_file)) {
         u_live++;
      }
   }
   return (u_live);
}

guint
navigator_get_live_position(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), 0);
   if (p_nav->i_current < 0) {
      return (0);
   }
   if (g_hash_table_size(p_nav->p_removed) == 0) {
      return ((guint)navigator_get_current_index(p_nav) + 1);
   }
   return (_count_live_through(p_nav, (guint)p_nav->i_current));
}

/* Counted, not "count - removed": the removed set can hold a file that is
 * not listed (navigator_mark_removed takes any file), and the unsigned
 * difference then came out too low -- 4294967295 for an empty listing, so
 * "nothing left" never read as 0. */
guint
navigator_get_remaining(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), 0);
   if (g_hash_table_size(p_nav->p_removed) == 0) {
      return (navigator_get_count(p_nav));
   }
   return (_count_live_through(p_nav, G_MAXUINT));
}

gboolean
navigator_is_removed(Navigator *p_nav, GFile *p_file) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (g_hash_table_contains(p_nav->p_removed, p_file));
}

/* Put p_file into the removed set and take its mark away (decision Q:
 * marks clear on trash/delete, the range anchor with them, so mark-based
 * ops never target paths that no longer exist). Returns the GGAZE_NAV_*
 * flags of what changed -- 0 when it was removed and unmarked already --
 * for the caller to emit. */
static guint
_mark_removed_quietly(Navigator *p_nav, GFile *p_file) {
   gboolean b_mark_changed = g_hash_table_remove(p_nav->p_marks, p_file);
   if (p_nav->p_last_mark != NULL && g_file_equal(p_nav->p_last_mark, p_file)) {
      g_clear_object(&p_nav->p_last_mark);
      b_mark_changed = TRUE;
   }
   gboolean b_removed_added = !g_hash_table_contains(p_nav->p_removed, p_file);
   if (b_removed_added) {
      g_hash_table_add(p_nav->p_removed, g_object_ref(p_file));
   }
   return ((b_removed_added ? GGAZE_NAV_REMOVED : 0) |
           (b_mark_changed ? GGAZE_NAV_MARKS : 0));
}

void
navigator_mark_removed(Navigator *p_nav, GFile *p_file) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   g_return_if_fail(G_IS_FILE(p_file));
   /* Emit when the removed set or the marks actually changed, so grid badges
    * and the header never go stale (e.g. re-marking a file already in
    * p_removed, then removing it again). */
   guint u_flags = _mark_removed_quietly(p_nav, p_file);
   if (u_flags != 0) {
      _emit_mark_change(p_nav, u_flags);
   }
}

void
navigator_mark_removed_list(Navigator *p_nav, GList *p_files) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   /* The listing as a set, built once: asking "is it listed" per file is
    * a scan of the listing each time. */
   GHashTable *p_listed =
      g_hash_table_new((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal);
   for (guint u = 0; u < p_nav->p_files->len; u++) {
      g_hash_table_add(p_listed, g_ptr_array_index(p_nav->p_files, u));
   }
   guint u_flags = 0;
   for (GList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      if (g_hash_table_contains(p_listed, p_it->data)) {
         u_flags |= _mark_removed_quietly(p_nav, G_FILE(p_it->data));
      }
   }
   g_hash_table_unref(p_listed);
   if (u_flags != 0) {
      _emit_mark_change(p_nav, u_flags); /* once, for the whole selection */
   }
}

guint
navigator_get_removed_count(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), 0);
   return (g_hash_table_size(p_nav->p_removed));
}

/* Emits nothing: by itself this changes no listing, cursor or dimming --
 * only what the next re-read makes of the file if it is gone by then
 * (_remove_vanished_pending). */
void
navigator_set_removal_pending(Navigator *p_nav, GFile *p_file,
                              gboolean b_pending) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   g_return_if_fail(G_IS_FILE(p_file));
   if (b_pending) {
      g_hash_table_add(p_nav->p_pending, g_object_ref(p_file));
   } else {
      g_hash_table_remove(p_nav->p_pending, p_file);
   }
}

/* u_file is a p_files index. Refuses a removed entry and one the name
 * filter hides: current is what every per-image action acts on. */
static gboolean
_set_file_current(Navigator *p_nav, guint u_file) {
   if (!_is_pickable(p_nav, u_file)) {
      return (FALSE);
   }
   if (p_nav->i_current == (gint)u_file) {
      return (FALSE);
   }
   p_nav->i_current = (gint)u_file;
   _emit_changed(p_nav, GGAZE_NAV_CURSOR);
   return (TRUE);
}

gboolean
navigator_set_current(Navigator *p_nav, guint u_index) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   /* u_index is a public listing index (the filtered view). */
   guint u_file = 0;
   if (!_files_index(p_nav, u_index, &u_file)) {
      return (FALSE);
   }
   return (_set_file_current(p_nav, u_file));
}

gboolean
navigator_set_current_file(Navigator *p_nav, GFile *p_file) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   gint i = _find_index_by_file(p_nav, p_file);
   if (i < 0 || !_is_pickable(p_nav, (guint)i)) {
      return (FALSE); /* not listed, removed, or hidden by the filter */
   }
   if (p_nav->i_current == i) {
      return (FALSE);
   }
   p_nav->i_current = i;
   _emit_changed(p_nav, GGAZE_NAV_CURSOR);
   return (TRUE);
}

/* _advance found no live entry in its direction. A cursor on a live entry
 * (or already parked) stays: FALSE. One on a REMOVED entry must not stay --
 * current is never a removed path (last-write-wins) -- so it goes to the
 * nearest live entry on EITHER side, and parks at -1, clearing the viewer,
 * only when nothing is live at all. Without wrap "nothing in this
 * direction" is not "nothing": next from a removed last entry (what `m` on
 * the last image does) used to park here with live images in front of it. */
static gboolean
_leave_removed_cursor(Navigator *p_nav) {
   if (p_nav->i_current < 0 || _is_pickable(p_nav, (guint)p_nav->i_current)) {
      return (FALSE);
   }
   p_nav->i_current = _nearest_live_index(p_nav, p_nav->i_current);
   _emit_changed(p_nav, GGAZE_NAV_CURSOR);
   return (TRUE);
}

/* Advance the cursor by i_delta (+1 next / -1 prev), skipping removed
 * (dimmed) entries so the cursor always lands on a live file when one
 * exists. Wraps when b_wrap is set. With no live entry other than the
 * current, the cursor stays put; from a removed entry with nothing live in
 * the step direction it falls back to the nearest live one, and parks at
 * -1 only with no live entry at all (_leave_removed_cursor). */
static gboolean
_advance(Navigator *p_nav, gint i_delta) {
   if (p_nav->p_files->len == 0) {
      return (FALSE);
   }
   gint i_n    = (gint)p_nav->p_files->len;
   gint i_step = (i_delta >= 0) ? 1 : -1;
   /* Scan from the neighbour of the current cursor in the step direction,
    * wrapping when enabled, until a live entry is found. A cursor with no
    * current (-1) scans from the first/last position. */
   gint i_start = p_nav->i_current;
   if (i_start < 0) {
      i_start = (i_step > 0) ? -1 : i_n;
   }
   for (gint i = 1; i <= i_n; i++) {
      gint i_cand = i_start + i_step * i;
      if (i_cand < 0 || i_cand >= i_n) {
         if (!p_nav->b_wrap) {
            break; /* no wrap: stop at the listing edge */
         }
         i_cand = (i_cand < 0) ? i_cand + i_n : i_cand - i_n;
      }
      if (_is_pickable(p_nav, (guint)i_cand)) {
         if (i_cand == p_nav->i_current) {
            return (FALSE); /* the only live entry is the current one */
         }
         p_nav->i_current = i_cand;
         _emit_changed(p_nav, GGAZE_NAV_CURSOR);
         return (TRUE);
      }
   }
   return (_leave_removed_cursor(p_nav));
}

gboolean
navigator_prev(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (_advance(p_nav, -1));
}

gboolean
navigator_next(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (_advance(p_nav, 1));
}

/* Move the cursor to the first (b_first) or last live entry, skipping
 * removed/dimmed ones. Parks at -1 if no live entry exists, so the viewer
 * clears instead of showing a nonexistent file. */
static gboolean
_goto_edge(Navigator *p_nav, gboolean b_first) {
   if (p_nav->p_files->len == 0) {
      return (FALSE);
   }
   gint i_n = (gint)p_nav->p_files->len;
   for (gint i = 0; i < i_n; i++) {
      guint u_idx = (guint)(b_first ? i : i_n - 1 - i);
      if (_is_pickable(p_nav, u_idx)) {
         return (_set_file_current(p_nav, u_idx));
      }
   }
   /* No live entry: park at -1 if the cursor is on a removed one. */
   if (p_nav->i_current >= 0) {
      p_nav->i_current = -1;
      _emit_changed(p_nav, GGAZE_NAV_CURSOR);
      return (TRUE);
   }
   return (FALSE);
}

gboolean
navigator_first(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (_goto_edge(p_nav, TRUE));
}

gboolean
navigator_last(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (_goto_edge(p_nav, FALSE));
}

GgazeSort
navigator_get_sort(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), GGAZE_SORT_NAME);
   return (p_nav->e_sort);
}

void
navigator_set_sort(Navigator *p_nav, GgazeSort e_sort) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   if (p_nav->e_sort == e_sort) {
      return;
   }
   p_nav->e_sort = e_sort;
   _relist(p_nav);
   _emit_changed(p_nav, GGAZE_NAV_LISTING | GGAZE_NAV_CURSOR);
}

gboolean
navigator_get_wrap(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (p_nav->b_wrap);
}

void
navigator_set_wrap(Navigator *p_nav, gboolean b_wrap) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   p_nav->b_wrap = b_wrap;
}

const char *
navigator_get_hidden_raw_twin(Navigator *p_nav, GFile *p_file) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   g_return_val_if_fail(G_IS_FILE(p_file), NULL);
   char       *c_name = g_file_get_basename(p_file);
   const char *c_twin = NULL;
   if (c_name != NULL && _is_jpeg_ext(_ext_of(c_name))) {
      char *c_stem = _stem_lower(c_name);
      c_twin = (const char *)g_hash_table_lookup(p_nav->p_raw_twins, c_stem);
      g_free(c_stem);
   }
   g_free(c_name);
   return (c_twin);
}

gboolean
navigator_get_hide_raw(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (p_nav->b_hide_raw);
}

void
navigator_set_hide_raw(Navigator *p_nav, gboolean b_hide_raw) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   if (p_nav->b_hide_raw == b_hide_raw) {
      return;
   }
   p_nav->b_hide_raw = b_hide_raw;
   _relist(p_nav);
   _emit_changed(p_nav, GGAZE_NAV_LISTING | GGAZE_NAV_CURSOR);
}

gboolean
navigator_name_matches(const char *c_basename, const char *c_query) {
   GPtrArray *p_needles = _name_needles(c_query);
   if (p_needles == NULL) {
      return (TRUE); /* a blank query keeps every name */
   }
   if (c_basename == NULL) {
      g_ptr_array_unref(p_needles);
      return (FALSE);
   }
   char    *c_fold = _fold_basename(c_basename);
   gboolean b_ok   = _folded_has_needle(c_fold, p_needles);
   g_free(c_fold);
   g_ptr_array_unref(p_needles);
   return (b_ok);
}

const char *
navigator_get_name_filter(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   return (p_nav->c_name_filter);
}

gboolean
navigator_get_marked_only(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (p_nav->b_marked_only);
}

void
navigator_set_marked_only(Navigator *p_nav, gboolean b_marked_only) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   if (p_nav->b_marked_only == b_marked_only) {
      return;
   }
   p_nav->b_marked_only = b_marked_only;
   _emit_changed(p_nav, _refilter(p_nav));
}

void
navigator_set_name_filter(Navigator *p_nav, const char *c_query) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   GPtrArray *p_needles = _name_needles(c_query);
   char      *c_store   = NULL;
   if (p_needles != NULL && c_query != NULL) {
      c_store = g_strdup(c_query);
      g_strstrip(c_store);
   }
   if (g_strcmp0(p_nav->c_name_filter, c_store) == 0) {
      g_free(c_store);
      g_clear_pointer(&p_needles, g_ptr_array_unref);
      return;
   }
   g_free(p_nav->c_name_filter);
   p_nav->c_name_filter = c_store;
   g_clear_pointer(&p_nav->p_needles, g_ptr_array_unref);
   p_nav->p_needles = p_needles;
   _emit_changed(p_nav, _refilter(p_nav));
}

/* --- marks --------------------------------------------------------------- */

gboolean
navigator_is_marked(Navigator *p_nav, GFile *p_file) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (g_hash_table_contains(p_nav->p_marks, p_file));
}

void
navigator_toggle_mark(Navigator *p_nav, GFile *p_file) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   g_return_if_fail(G_IS_FILE(p_file));
   if (g_hash_table_contains(p_nav->p_removed, p_file)) {
      return; /* a placeholder: nothing an action could act on */
   }
   if (g_hash_table_contains(p_nav->p_marks, p_file)) {
      g_hash_table_remove(p_nav->p_marks, p_file);
      /* If the unmarked file was the range anchor, drop it: a subsequent `V`
       * has no meaningful anchor once the anchor itself is unmarked. */
      if (p_nav->p_last_mark != NULL &&
          g_file_equal(p_nav->p_last_mark, p_file)) {
         g_clear_object(&p_nav->p_last_mark);
      }
   } else {
      g_hash_table_insert(p_nav->p_marks, g_object_ref(p_file), NULL);
      /* Remember this as the anchor for a later `V` range-mark. */
      g_set_object(&p_nav->p_last_mark, p_file);
   }
   if (p_nav->b_marked_only) {
      _emit_mark_change(p_nav, GGAZE_NAV_MARKS);
   }
}

typedef enum {
   MARK_SET,
   MARK_CLEAR,
   MARK_EXTEND,
   MARK_SHRINK
} MarkOp;

/* Keep one path set for all consumers. Only a new Shift mark is temporary.
 * An explicit mark (v, V or mark-all) always wins over a temporary one. */
static void
_mark_index(Navigator *p_nav, guint u_index, MarkOp e_op) {
   GFile      *p_file  = g_ptr_array_index(p_nav->p_files, u_index);
   GHashTable *p_marks = p_nav->p_marks;
   if (e_op == MARK_CLEAR || e_op == MARK_SHRINK) {
      if (e_op == MARK_CLEAR || g_hash_table_lookup(p_marks, p_file) != NULL) {
         g_hash_table_remove(p_marks, p_file);
      }
      return;
   }
   if (g_hash_table_contains(p_nav->p_removed, p_file)) {
      return; /* a placeholder cannot be a target */
   }
   if (e_op == MARK_SET || !g_hash_table_contains(p_marks, p_file)) {
      g_hash_table_insert(p_marks, g_object_ref(p_file),
                          GINT_TO_POINTER(e_op == MARK_EXTEND));
   }
}

/* Endpoints are p_files indexes and can themselves be hidden. Visit only
 * shown entries, in order, leaving every hidden mark alone. */
static void
_set_range_marks(Navigator *p_nav, guint u_lo, guint u_hi, MarkOp e_op) {
   guint u_start = (p_nav->p_shown == NULL) ? u_lo : 0;
   guint u_file;
   for (guint i = u_start; _files_index(p_nav, i, &u_file) && u_file <= u_hi;
        i++) {
      if (u_file < u_lo) {
         continue;
      }
      _mark_index(p_nav, u_file, e_op);
   }
}

void
navigator_mark_range(Navigator *p_nav, GFile *p_from, GFile *p_to) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   gint i_a = _find_index_by_file(p_nav, p_from);
   gint i_b = _find_index_by_file(p_nav, p_to);
   if (i_a < 0 || i_b < 0) {
      return;
   }
   _set_range_marks(p_nav, (guint)MIN(i_a, i_b), (guint)MAX(i_a, i_b),
                    MARK_SET);
   _emit_changed(p_nav, GGAZE_NAV_MARKS);
}

void
navigator_extend_marks(Navigator *p_nav, GFile *p_anchor, GFile *p_from,
                       GFile *p_to) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   gint i_a   = _find_index_by_file(p_nav, p_anchor);
   gint i_old = _find_index_by_file(p_nav, p_from);
   gint i_new = _find_index_by_file(p_nav, p_to);
   if (i_a < 0 || i_old < 0 || i_new < 0) {
      return;
   }
   gint i_lo = MIN(i_a, i_new);
   gint i_hi = MAX(i_a, i_new);
   /* Both stretches include the anchor, so only the old end can stick out. */
   if (i_old < i_lo) {
      _set_range_marks(p_nav, (guint)i_old, (guint)i_lo - 1, MARK_SHRINK);
   } else if (i_old > i_hi) {
      _set_range_marks(p_nav, (guint)i_hi + 1, (guint)i_old, MARK_SHRINK);
   }
   _set_range_marks(p_nav, (guint)i_lo, (guint)i_hi, MARK_EXTEND);
   _emit_mark_change(p_nav, GGAZE_NAV_MARKS);
}

/* Follow the paths the run actually marked, even after a re-sort. */
void
navigator_finish_selection(Navigator *p_nav, gboolean b_keep) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   GHashTableIter iter;
   gpointer       p_temporary;
   gboolean       b_changed = FALSE;
   g_hash_table_iter_init(&iter, p_nav->p_marks);
   while (g_hash_table_iter_next(&iter, NULL, &p_temporary)) {
      if (p_temporary == NULL) {
         continue;
      }
      if (b_keep) {
         g_hash_table_iter_replace(&iter, NULL);
      } else {
         g_hash_table_iter_remove(&iter);
         b_changed = TRUE;
      }
   }
   if (b_changed) {
      _emit_mark_change(p_nav, GGAZE_NAV_MARKS);
   }
}

void
navigator_unmark_range(Navigator *p_nav, GFile *p_from, GFile *p_to) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   gint i_a = _find_index_by_file(p_nav, p_from);
   gint i_b = _find_index_by_file(p_nav, p_to);
   if (i_a < 0 || i_b < 0) {
      return;
   }
   _set_range_marks(p_nav, (guint)MIN(i_a, i_b), (guint)MAX(i_a, i_b),
                    MARK_CLEAR);
   if (p_nav->p_last_mark != NULL &&
       !g_hash_table_contains(p_nav->p_marks, p_nav->p_last_mark)) {
      g_clear_object(&p_nav->p_last_mark); /* the `V` anchor went with it */
   }
   _emit_mark_change(p_nav, GGAZE_NAV_MARKS);
}

void
navigator_mark_all(Navigator *p_nav) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   _set_range_marks(p_nav, 0, G_MAXUINT, MARK_SET);
   _emit_changed(p_nav, GGAZE_NAV_MARKS);
}

void
navigator_clear_marks(Navigator *p_nav) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   g_hash_table_remove_all(p_nav->p_marks);
   g_clear_object(&p_nav->p_last_mark);
   _emit_mark_change(p_nav, GGAZE_NAV_MARKS);
}

guint
navigator_get_mark_count(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), 0);
   return (g_hash_table_size(p_nav->p_marks));
}

GList *
navigator_get_marks(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   /* Snapshot in folder sort order so a stopped batch has a predictable
    * last file. The filename filter does not clear earlier marks. */
   GList *p_out  = NULL;
   guint  u_left = g_hash_table_size(p_nav->p_marks);
   for (guint i = 0; u_left > 0 && i < p_nav->p_files->len; i++) {
      GFile *p_file = g_ptr_array_index(p_nav->p_files, i);
      if (navigator_is_marked(p_nav, p_file)) {
         p_out = g_list_prepend(p_out, g_object_ref(p_file));
         u_left--;
      }
   }
   return (g_list_reverse(p_out));
}

/* The anchor set by the last `v` toggle-on, used by `V` range-mark. Borrowed
 * (owned by the navigator); NULL if no mark has been toggled on yet, or if the
 * anchor was unmarked / removed / cleared. Survives re-sort (path-based). */
GFile *
navigator_get_last_mark(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   return (p_nav->p_last_mark);
}

/* --- mutations ----------------------------------------------------------- */

void
navigator_rescan(Navigator *p_nav) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   _relist(p_nav);
   _emit_changed(p_nav, GGAZE_NAV_LISTING | GGAZE_NAV_CURSOR);
}

void
navigator_refresh(Navigator *p_nav) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   g_hash_table_remove_all(p_nav->p_removed);
   _relist(p_nav);
   _emit_changed(p_nav,
                 GGAZE_NAV_LISTING | GGAZE_NAV_CURSOR | GGAZE_NAV_REMOVED);
}

gboolean
navigator_remove(Navigator *p_nav, GFile *p_file) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   g_return_val_if_fail(G_IS_FILE(p_file), FALSE);
   gint i = _find_index_by_file(p_nav, p_file);
   if (i < 0) {
      return (FALSE);
   }
   /* Clear its mark first (decision Q) while the file ref is still valid. */
   g_hash_table_remove(p_nav->p_marks, p_file);
   if (p_nav->p_last_mark != NULL && g_file_equal(p_nav->p_last_mark, p_file)) {
      g_clear_object(&p_nav->p_last_mark);
   }
   g_ptr_array_remove_index(p_nav->p_files, (guint)i);
   /* Even a hidden file shifts the indexes of later matches. Keep the
    * cursor on its file or search from the removed file's old slot. */
   _rebuild_shown(p_nav);
   if (p_nav->i_current > i) {
      p_nav->i_current--;
   }
   p_nav->i_current = _nearest_live_index(p_nav, p_nav->i_current);
   _emit_changed(p_nav, GGAZE_NAV_LISTING | GGAZE_NAV_CURSOR);
   return (TRUE);
}

guint
navigator_get_subdir_count(Navigator *p_nav) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), 0);
   return (p_nav->b_marked_only ? 0 : p_nav->p_subdirs->len);
}

GFile *
navigator_get_subdir(Navigator *p_nav, guint u_index) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   if (u_index >= navigator_get_subdir_count(p_nav)) {
      return (NULL);
   }
   return ((GFile *)g_ptr_array_index(p_nav->p_subdirs, u_index));
}

gboolean
navigator_was_modified(Navigator *p_nav, GFile *p_file) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), FALSE);
   return (p_file != NULL && p_nav->p_modified != NULL &&
           g_hash_table_contains(p_nav->p_modified, p_file));
}

void
navigator_set_debounce_ms(Navigator *p_nav, guint u_ms) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   p_nav->u_debounce_ms = u_ms;
}

void
navigator_emit_changed(Navigator *p_nav) {
   g_return_if_fail(GGAZE_IS_NAVIGATOR(p_nav));
   _emit_changed(p_nav, GGAZE_NAV_ALL);
}
