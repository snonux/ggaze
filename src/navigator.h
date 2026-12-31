#ifndef GGAZE_NAVIGATOR_H
#define GGAZE_NAVIGATOR_H

/*:*
 * ggaze — directory navigator
 *
 * Navigator is a GObject (no GtkWidget) that owns the current directory
 * listing of photos and optional local videos. It sorts by name, time or
 * size, keeps a cursor and a path-based mark set, and can filter by
 * basenames (`/` in the window; folders are not narrowed). It watches the
 * directory with GFileMonitor (debounced) and emits "changed" on
 * structural changes and on files
 * rewritten in place (once their writer is done) so the views stay in sync. If
 * the current file disappears (external delete, or trash/move) it falls back to
 * the nearest. Owns no GTK state; unit-testable without a display. See
 * docs/architecture.md "Responsibilities / navigator".
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gio/gio.h>
#include <glib-object.h>
#include <glib.h>

#include "ggaze-enums.h"

G_BEGIN_DECLS

#define GGAZE_TYPE_NAVIGATOR (navigator_get_type())
G_DECLARE_FINAL_TYPE(Navigator, navigator, GGAZE, NAVIGATOR, GObject)

/* What a "changed" emission is about (bit flags, several may be set). The
 * signal used to carry nothing, so every consumer reconstructed the meaning
 * from counters -- and got it wrong for a same-count listing change.
 *
 * CURSOR is the "show navigator.current again" bit: set when current names
 * another file, and by every explicit relist (rescan, sort, hide-raw), which
 * cannot vouch that the file it kept is the picture it was. The folder
 * monitor's own rescans are exact instead -- LISTING only when the file set
 * or order really changed, CURSOR only when current names another file,
 * CONTENT for the files rewritten meanwhile, and no emission when none of
 * that happened -- because a folder being written to triggers them several
 * times a second and each blanket "everything changed" made the views
 * rebuild and blink. */
typedef enum {
   GGAZE_NAV_CURSOR  = 1 << 0, /* navigator.current moved, or may have */
   GGAZE_NAV_MARKS   = 1 << 1, /* the mark set / range anchor changed */
   GGAZE_NAV_LISTING = 1 << 2, /* the listing changed (rescan, sort,
                                * filter, monitor); cells may be new */
   GGAZE_NAV_REMOVED = 1 << 3, /* the removed/dimmed set changed */
   GGAZE_NAV_CONTENT = 1 << 4, /* listed files were rewritten on disk;
                                * navigator_was_modified() says which */
   GGAZE_NAV_ALL = 0x1f,
} GgazeNavChange;

/* Construct a navigator over p_dir (file or folder; a file's parent is used by
 * the caller). Refs p_dir. Lists immediately. e_sort is the initial sort;
 * b_wrap controls prev/next wrap; b_hide_raw hides RAW sidecars when a JPEG
 * with the same stem exists (decision #33). The current cursor is the first
 * file. */
Navigator *navigator_new(GFile *p_dir, GgazeSort e_sort, gboolean b_wrap,
                         gboolean b_hide_raw);

/* g_object_unref wrapper for the _new/_delete convention. */
void navigator_delete(Navigator *p_nav);

/* --- listing ------------------------------------------------------------- */
/* The count, the file at an index and the current index are the listing
 * the views walk. The name and marked-only filters narrow that listing.
 * The separate sub-folder list is hidden in marked-only mode. */
GFile *navigator_get_dir(Navigator *p_nav); /* (transfer none) */
guint  navigator_get_count(Navigator *p_nav);
/* navigator_get_file: (transfer none) */
GFile *navigator_get_file(Navigator *p_nav, guint u_index);
gint   navigator_get_current_index(Navigator *p_nav); /* -1 if empty */
GFile *navigator_get_current(Navigator *p_nav);       /* (transfer none) */
/* How many listed entries are live (not removed); never more than the count.
 */
guint    navigator_get_remaining(Navigator *p_nav);
gboolean navigator_set_current(Navigator *p_nav, guint u_index);
gboolean navigator_set_current_file(Navigator *p_nav,
                                    GFile     *p_file); /* by path */

/* The folder's sub-folders, sorted by name: dot-folders (.Trash) are left
 * out, a symlink to a folder counts. They are not part of the listing --
 * never current, never marked, not counted -- and exist for the grid's
 * folder cells; a change to them is reported as GGAZE_NAV_LISTING. */
guint navigator_get_subdir_count(Navigator *p_nav);
/* navigator_get_subdir: (transfer none), NULL past the end */
GFile *navigator_get_subdir(Navigator *p_nav, guint u_index);

/* --- navigation (honour wrap) -------------------------------------------
 * All four skip removed (dimmed) entries. prev/next from a removed entry
 * with nothing live in their direction (the listing edge, wrap off) fall
 * back to the nearest live entry on the other side; the cursor is parked
 * (-1, nothing current) only when no live entry is left at all. */
gboolean navigator_prev(Navigator *p_nav);
gboolean navigator_next(Navigator *p_nav);
gboolean navigator_first(Navigator *p_nav);
gboolean navigator_last(Navigator *p_nav);

/* --- sort/filter --------------------------------------------------------- */
GgazeSort navigator_get_sort(Navigator *p_nav);
void      navigator_set_sort(Navigator *p_nav, GgazeSort e_sort);
gboolean  navigator_get_wrap(Navigator *p_nav);
void      navigator_set_wrap(Navigator *p_nav, gboolean b_wrap);
gboolean  navigator_get_hide_raw(Navigator *p_nav);
void      navigator_set_hide_raw(Navigator *p_nav, gboolean b_hide_raw);
/* TRUE when c_basename should stay in a listing filtered by c_query.
 * A blank query keeps every name. Otherwise the query is whitespace-
 * separated fragments, and the basename matches when it contains any
 * fragment, ignoring case. NULL basename matches only a blank query. */
gboolean navigator_name_matches(const char *c_basename, const char *c_query);
/* The current name filter (borrowed), or NULL when no name filter is set. */
const char *navigator_get_name_filter(Navigator *p_nav);
/* Narrow the listing to images whose basename matches c_query (see
 * navigator_name_matches). NULL or a blank query clears the name filter.
 * Folders are untouched. The cursor stays on the current file when it
 * still matches, otherwise the nearest that does. Emits "changed"
 * (LISTING, plus CURSOR when the current file changed). Setting the same
 * query again emits nothing. */
void navigator_set_name_filter(Navigator *p_nav, const char *c_query);
/* Show only marked pictures matching the current name filter, hiding
 * folders too. Preserves all marks. The view tracks subsequent changes
 * to the mark set, even when it becomes empty. Signals as for a change
 * to the name filter. */
gboolean navigator_get_marked_only(Navigator *p_nav);
void     navigator_set_marked_only(Navigator *p_nav, gboolean b_marked_only);
/* Whether c_name (a basename) carries one of the RAW extensions the
 * hide-raw preference prunes when a JPEG twin exists. Pure: needs no
 * navigator, so window.c can tell "hidden RAW sidecar" from "not an image"
 * without owning a copy of the extension table. */
gboolean navigator_is_raw_name(const char *c_name);
/* TRUE iff this directory child is an image the listing would keep: a
 * content type under image/, or a known image or RAW extension. Either
 * argument may be NULL. Dot-names are the caller's to reject. Shared with
 * folderpreview so a folder cell never previews a file the grid would
 * not show. */
gboolean navigator_is_image_file(const char *c_name, const char *c_ct);

/* A supported video extension, case insensitive. FALSE for NULL and in
 * builds without video. The image predicate above stays photo-only. */
gboolean navigator_is_video_file(GFile *p_file);
/* TRUE iff c_name's extension is JPEG (.jpg / .jpeg), any case. */
gboolean navigator_is_jpeg_name(const char *c_name);
/* The basename of the RAW file the listing hides behind the JPEG p_file
 * (the hide-raw preference; borrowed, valid until the next relist), or
 * NULL: p_file has no RAW twin, or RAW files are listed. For telling the
 * user that an action on the JPEG leaves its twin where it is. */
const char *navigator_get_hidden_raw_twin(Navigator *p_nav, GFile *p_file);

/* --- marks (path-based; survive re-sort; cleared on remove) ------------- */
gboolean navigator_is_marked(Navigator *p_nav, GFile *p_file);
/* A single toggle normally emits nothing so its caller can update only
 * the affected cell. In marked-only mode it changes the listing and emits
 * synchronously with MARKS, LISTING and, when needed, CURSOR. */
void navigator_toggle_mark(Navigator *p_nav, GFile *p_file);
void navigator_mark_range(Navigator *p_nav, GFile *p_from, GFile *p_to);
/* A Shift+cursor selection stretching from p_anchor that ended on p_from
 * now ends on p_to: mark everything from p_anchor to p_to (inclusive) and
 * undo only marks added by this run when shrinking the selection.
 * Earlier explicit marks survive. Emits "changed" (marks). No-op when one of
 * the three is not listed. */
void navigator_extend_marks(Navigator *p_nav, GFile *p_anchor, GFile *p_from,
                            GFile *p_to);
/* Keep the current Shift marks permanently, or remove just those marks.
 * Emits "changed" only if marks were removed. */
void navigator_finish_selection(Navigator *p_nav, gboolean b_keep);
/* Unmark everything from p_from to p_to (inclusive). Emits "changed"
 * (marks). No-op when one of the two is not listed. */
void  navigator_unmark_range(Navigator *p_nav, GFile *p_from, GFile *p_to);
void  navigator_mark_all(Navigator *p_nav);
void  navigator_clear_marks(Navigator *p_nav);
guint navigator_get_mark_count(Navigator *p_nav);
/* In folder sort order, including marks hidden by the filename filter.
 * (transfer full) GFile* refs. */
GList *navigator_get_marks(Navigator *p_nav);

/* Borrowed pointer to the last file marked via a `v` toggle-on - the anchor
 * for `V` range-mark (NULL if none / cleared). Survives re-sort (path-based).
 */
GFile *navigator_get_last_mark(Navigator *p_nav); /* (transfer none) */

/* --- mutations ---------------------------------------------------------- */
/* Re-read the directory; if the current file is gone, fall back to nearest;
 * emit "changed". */
void navigator_rescan(Navigator *p_nav);

/* The same, forgetting the removed/dimmed entries first: the listing is
 * what is on disk and the grid's placeholders for trashed / deleted files
 * are gone (the "refresh" key). */
void navigator_refresh(Navigator *p_nav);

/* FALSE iff the last (re)listing could not enumerate the folder (vanished,
 * unreadable); navigator_get_error() then holds the reason. */
gboolean    navigator_is_readable(Navigator *p_nav);
const char *navigator_get_error(Navigator *p_nav); /* (transfer none) */

/* 1-based position of the current file among the LIVE (not removed) entries,
 * for the "n/total" title; 0 when nothing is current. */
guint navigator_get_live_position(Navigator *p_nav);
/* Remove p_file from the listing (used by trash/move); clear its mark; if it
 * was current, fall back to nearest; emit "changed". Returns TRUE if removed.
 */
gboolean navigator_remove(Navigator *p_nav, GFile *p_file);

/* TRUE iff p_file is one of the files the "changed" emission in progress
 * reports as rewritten (GGAZE_NAV_CONTENT). Only meaningful inside a handler
 * of such an emission: the set is empty at any other time. */
gboolean navigator_was_modified(Navigator *p_nav, GFile *p_file);

/* GFileMonitor debounce in ms (default 250; decision #28). Tests may lower it.
 */
void navigator_set_debounce_ms(Navigator *p_nav, guint u_ms);

/* --- removed/dimmed set (M7: trashed/deleted items stay listed but dimmed) --
 */
gboolean navigator_is_removed(Navigator *p_nav, GFile *p_file);
void     navigator_mark_removed(Navigator *p_nav, GFile *p_file);
/* navigator_mark_removed for every LISTED file of p_files (GFile*,
 * borrowed), with ONE "changed" emission for the lot; files that are not
 * listed are ignored. For a whole selection that went away at once. */
void  navigator_mark_removed_list(Navigator *p_nav, GList *p_files);
guint navigator_get_removed_count(Navigator *p_nav);

/* Announce (TRUE) that p_file is being removed right now -- handed to a
 * worker that will rename or unlink it -- and take that back (FALSE) once
 * the outcome was applied, whichever way it went. Between the two the file
 * can be off the disk before navigator_mark_removed dims it; a re-read in
 * that gap (the folder monitor's) then keeps the file listed, as a removed
 * placeholder where it was, instead of dropping its cell. A pending file
 * that is still on disk is listed like any other. Emits nothing. */
void navigator_set_removal_pending(Navigator *p_nav, GFile *p_file,
                                   gboolean b_pending);

/* "changed" signal: void changed(Navigator *, guint u_flags, gpointer), where
 * u_flags is a GgazeNavChange mask saying what changed. Emitted on every
 * cursor move, mark change, listing change, removed-set change and
 * rewritten file. Test
 * seam: emit it with GGAZE_NAV_ALL. */
void navigator_emit_changed(Navigator *p_nav);

G_END_DECLS

#endif /* GGAZE_NAVIGATOR_H */
