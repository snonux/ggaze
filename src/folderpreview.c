/*:*
 * ggaze — which image a folder cell previews
 *
 * See folderpreview.h. One image directly in the folder wins; otherwise
 * sub-folders are searched depth-first. The rules of what counts as an
 * image are the navigator's, so the preview is a file the grid would list.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "folderpreview.h"

#include <gio/gio.h>
#include <glib.h>
#include <string.h>

#include "navigator.h"
#include "pathutil.h"

/* One image candidate collected while listing a single directory. */
typedef struct {
   GFile   *p_file; /* owned */
   char    *c_key;  /* owned collation key; the name-sort order */
   char    *c_stem; /* owned, lowercased, for RAW-sidecar hiding */
   gint64   i_mtime;
   gint64   i_size;
   gboolean b_raw;
   gboolean b_jpeg;
} Cand;

/* Everything one search carries down the walk. p_seen and p_cancel are
 * borrowed from folderpreview_find. */
typedef struct {
   GgazeSort     e_sort;
   gboolean      b_hide_raw;
   GCancellable *p_cancel;
   GHashTable   *p_seen; /* identity string -> present */
   guint         u_visited;
} Walk;

static void
_cand_free(gpointer p_void) {
   Cand *p_c = (Cand *)p_void;
   g_clear_object(&p_c->p_file);
   g_free(p_c->c_key);
   g_free(p_c->c_stem);
   g_free(p_c);
}

/* The navigator's name order: a filename collation key, so "img2" comes
 * before "img10" and a non-UTF-8 name does not crash g_utf8_collate. */
static char *
_collate_key(const char *c_name) {
   char *c_display = g_filename_display_name(c_name);
   char *c_key     = g_utf8_collate_key_for_filename(c_display, -1);
   g_free(c_display);
   return (c_key);
}

static char *
_stem_lower(const char *c_name) {
   char       *c_stem = NULL;
   const char *c_ext  = NULL;
   pathutil_split_ext(c_name, &c_stem, &c_ext);
   (void)c_ext;
   for (char *p_ch = c_stem; *p_ch != '\0'; p_ch++) {
      *p_ch = (char)g_ascii_tolower((gint)*p_ch);
   }
   return (c_stem);
}

static gint
_compare_cands(gconstpointer p_a, gconstpointer p_b, gpointer p_data) {
   const Cand *p_ca   = *(Cand *const *)p_a;
   const Cand *p_cb   = *(Cand *const *)p_b;
   GgazeSort   e_sort = (GgazeSort)GPOINTER_TO_INT(p_data);
   if (e_sort == GGAZE_SORT_TIME && p_ca->i_mtime != p_cb->i_mtime) {
      return ((p_ca->i_mtime < p_cb->i_mtime) ? -1 : 1);
   }
   if (e_sort == GGAZE_SORT_SIZE && p_ca->i_size != p_cb->i_size) {
      return ((p_ca->i_size < p_cb->i_size) ? -1 : 1);
   }
   return (strcmp(p_ca->c_key, p_cb->c_key));
}

/* Sub-folders, by the same filename collation as the navigator's. */
static gint
_compare_dirs(gconstpointer p_a, gconstpointer p_b) {
   char *c_a   = g_file_get_basename(*(GFile *const *)p_a);
   char *c_b   = g_file_get_basename(*(GFile *const *)p_b);
   char *c_ka  = _collate_key(c_a);
   char *c_kb  = _collate_key(c_b);
   gint  i_cmp = strcmp(c_ka, c_kb);
   g_free(c_kb);
   g_free(c_ka);
   g_free(c_b);
   g_free(c_a);
   return (i_cmp);
}

static gint64
_info_i64(GFileInfo *p_info, const char *c_attr) {
   return ((gint64)g_file_info_get_attribute_uint64(p_info, c_attr));
}

static void
_add_image(GFile *p_dir, GFileInfo *p_info, const char *c_name,
           GPtrArray *p_images) {
   Cand *p_c    = g_new0(Cand, 1);
   p_c->p_file  = g_file_get_child(p_dir, c_name);
   p_c->c_key   = _collate_key(c_name);
   p_c->c_stem  = _stem_lower(c_name);
   p_c->b_raw   = navigator_is_raw_name(c_name);
   p_c->b_jpeg  = navigator_is_jpeg_name(c_name);
   p_c->i_mtime = _info_i64(p_info, G_FILE_ATTRIBUTE_TIME_MODIFIED);
   p_c->i_size  = g_file_info_get_size(p_info);
   g_ptr_array_add(p_images, p_c);
}

/* One child: a visible sub-folder, a visible image, or neither. Dot-names
 * are skipped here, which is what keeps .Trash out of the walk. */
static void
_take_child(GFile *p_dir, GFileInfo *p_info, GPtrArray *p_images,
            GPtrArray *p_dirs) {
   const char *c_name = g_file_info_get_name(p_info);
   if (c_name == NULL || c_name[0] == '.') {
      return;
   }
   GFileType e_type = g_file_info_get_file_type(p_info);
   if (e_type == G_FILE_TYPE_DIRECTORY) {
      g_ptr_array_add(p_dirs, g_file_get_child(p_dir, c_name));
      return;
   }
   if (e_type != G_FILE_TYPE_REGULAR) {
      return;
   }
   if (!navigator_is_image_file(c_name, g_file_info_get_content_type(p_info))) {
      return;
   }
   _add_image(p_dir, p_info, c_name, p_images);
}

static void
_list_dir(GFile *p_dir, Walk *p_w, GPtrArray *p_images, GPtrArray *p_dirs) {
   GFileEnumerator *p_enum = g_file_enumerate_children(
      p_dir,
      "standard::name,standard::type,standard::content-type,"
      "time::modified,standard::size",
      G_FILE_QUERY_INFO_NONE, p_w->p_cancel, NULL);
   if (p_enum == NULL) {
      return;
   }
   GFileInfo *p_info = NULL;
   while ((p_info = g_file_enumerator_next_file(p_enum, p_w->p_cancel, NULL)) !=
          NULL) {
      if (p_w->p_cancel != NULL && g_cancellable_is_cancelled(p_w->p_cancel)) {
         g_object_unref(p_info);
         break;
      }
      _take_child(p_dir, p_info, p_images, p_dirs);
      g_object_unref(p_info);
   }
   g_object_unref(p_enum);
}

/* Drop a RAW whose JPEG twin is in this same directory. A RAW with no
 * twin stays: the grid would list it. */
static void
_drop_raw_twins(GPtrArray *p_images) {
   GHashTable *p_jpegs =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   for (guint u_i = 0; u_i < p_images->len; u_i++) {
      Cand *p_c = (Cand *)g_ptr_array_index(p_images, u_i);
      if (p_c->b_jpeg) {
         g_hash_table_add(p_jpegs, g_strdup(p_c->c_stem));
      }
   }
   for (guint u_i = p_images->len; u_i > 0; u_i--) {
      Cand *p_c = (Cand *)g_ptr_array_index(p_images, u_i - 1);
      if (p_c->b_raw && g_hash_table_contains(p_jpegs, p_c->c_stem)) {
         g_ptr_array_remove_index(p_images, u_i - 1);
      }
   }
   g_hash_table_unref(p_jpegs);
}

/* The image this directory itself contributes (transfer full), or NULL.
 * Images here win over anything deeper: the caller does not descend when
 * this returns one. */
static GFile *
_first_image(GPtrArray *p_images, const Walk *p_w) {
   if (p_w->b_hide_raw) {
      _drop_raw_twins(p_images);
   }
   if (p_images->len == 0) {
      return (NULL);
   }
   g_ptr_array_sort_with_data(p_images, _compare_cands,
                              GINT_TO_POINTER((int)p_w->e_sort));
   Cand *p_c = (Cand *)g_ptr_array_index(p_images, 0);
   return (g_object_ref(p_c->p_file));
}

/* device:inode when the platform has them, else the path. NULL when the
 * directory has neither (a non-local file): the caller then does not
 * enter it, which also refuses to walk it twice by accident. */
static guint32
_info_u32(GFileInfo *p_info, const char *c_attr) {
   return (g_file_info_get_attribute_uint32(p_info, c_attr));
}

static guint64
_info_u64(GFileInfo *p_info, const char *c_attr) {
   return (g_file_info_get_attribute_uint64(p_info, c_attr));
}

static char *
_identity(GFileInfo *p_info, GFile *p_dir) {
   /* unix::device is a uint32. Reading it as a uint64 is a critical
    * (and, with fatal criticals, aborts the walk). */
   guint32 u_dev = _info_u32(p_info, G_FILE_ATTRIBUTE_UNIX_DEVICE);
   guint64 u_ino = _info_u64(p_info, G_FILE_ATTRIBUTE_UNIX_INODE);
   if (u_dev != 0 || u_ino != 0) {
      return (g_strdup_printf("%" G_GUINT64_FORMAT ":%" G_GUINT64_FORMAT,
                              (guint64)u_dev, u_ino));
   }
   return (g_file_get_path(p_dir));
}

/* TRUE the first time p_dir, a real directory, is entered. A symlink to a
 * directory counts (the query follows it) but a second path to the same
 * inode does not, so a cycle is not a descent. */
static gboolean
_mark_seen(GFile *p_dir, Walk *p_w) {
   GFileInfo *p_info =
      g_file_query_info(p_dir, "standard::type,unix::device,unix::inode",
                        G_FILE_QUERY_INFO_NONE, p_w->p_cancel, NULL);
   if (p_info == NULL) {
      return (FALSE);
   }
   gboolean b_dir = g_file_info_get_file_type(p_info) == G_FILE_TYPE_DIRECTORY;
   char    *c_key = b_dir ? _identity(p_info, p_dir) : NULL;
   g_object_unref(p_info);
   if (!b_dir || c_key == NULL) {
      g_free(c_key);
      return (FALSE);
   }
   if (g_hash_table_contains(p_w->p_seen, c_key)) {
      g_free(c_key);
      return (FALSE);
   }
   g_hash_table_add(p_w->p_seen, c_key);
   return (TRUE);
}

static gboolean
_enter(GFile *p_dir, Walk *p_w, int i_depth) {
   if (p_w->p_cancel != NULL && g_cancellable_is_cancelled(p_w->p_cancel)) {
      return (FALSE);
   }
   if (i_depth > GGAZE_FOLDERPREVIEW_MAX_DEPTH ||
       p_w->u_visited >= GGAZE_FOLDERPREVIEW_MAX_DIRS) {
      return (FALSE);
   }
   return (_mark_seen(p_dir, p_w));
}

static GFile *_walk(GFile *p_dir, Walk *p_w, int i_depth);

static GFile *
_search_dirs(GPtrArray *p_dirs, Walk *p_w, int i_depth) {
   g_ptr_array_sort(p_dirs, _compare_dirs);
   for (guint u_i = 0; u_i < p_dirs->len; u_i++) {
      GFile *p_found =
         _walk((GFile *)g_ptr_array_index(p_dirs, u_i), p_w, i_depth + 1);
      if (p_found != NULL) {
         return (p_found);
      }
   }
   return (NULL);
}

static GFile *
_walk(GFile *p_dir, Walk *p_w, int i_depth) {
   if (!_enter(p_dir, p_w, i_depth)) {
      return (NULL);
   }
   p_w->u_visited++;
   GPtrArray *p_images = g_ptr_array_new_with_free_func(_cand_free);
   GPtrArray *p_dirs =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_object_unref);
   _list_dir(p_dir, p_w, p_images, p_dirs);
   GFile *p_found = _first_image(p_images, p_w);
   if (p_found == NULL) {
      p_found = _search_dirs(p_dirs, p_w, i_depth);
   }
   g_ptr_array_unref(p_images);
   g_ptr_array_unref(p_dirs);
   return (p_found);
}

GFile *
folderpreview_find(GFile *p_dir, GgazeSort e_sort, gboolean b_hide_raw,
                   GCancellable *p_cancel) {
   g_return_val_if_fail(G_IS_FILE(p_dir), NULL);
   Walk st_w;
   st_w.e_sort     = e_sort;
   st_w.b_hide_raw = b_hide_raw;
   st_w.p_cancel   = p_cancel;
   st_w.u_visited  = 0;
   st_w.p_seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   GFile *p_found = _walk(p_dir, &st_w, 0);
   g_hash_table_unref(st_w.p_seen);
   return (p_found);
}
