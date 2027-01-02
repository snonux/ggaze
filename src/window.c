/*:*
 * ggaze — main window
 *
 * GgazeWindow : GtkApplicationWindow owns the layout (header bar with
 * navigation buttons + main menu; a GtkStack with the grid, the large
 * GgazeViewer and an empty-state page; the info overlay) and routes every
 * win.* action to the helper that owns the logic: viewload (large-view
 * loading), info-overlay (status/EXIF card), save-gate and delete-confirm
 * (modal prompts), enhance-ctrl (GEGL), and the plain-C engines (navigator,
 * trash, mover, opener, runner, undo). The header title carries
 * "filename · n/total" over the live images. See docs/architecture.md.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "window.h"

#include <adwaita.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <gtk/gtk.h>

#include "ggaze-config.h"
#include "clipboard.h"
#include "gridview.h"
#include "delete-confirm.h"
#include "fileops.h"
#include "info-overlay.h"
#include "loader/loader.h"
#include "logical-size.h"
#include "mover.h"
#include "navigator.h"
#include "opener.h"
#include "pathutil.h"
#include "popup_list.h"
#include "prefs.h"
#include "runner.h"
#include "save-gate.h"
#include "settings.h"
#include "shortcuts.h"
#include "hints.h"
#include "search-list.h"
#include "thumbnail.h"
#include "trash.h"
#include "undo.h"
#include "viewer.h"
#include "viewload.h"
#if GGAZE_HAVE_VIDEO
#include "video-view.h"
#endif
#include "enhance-ctrl.h"
#if GGAZE_HAVE_GEGL
#include "edit-mode.h"
#include "enhance-ui.h"
#include "enhancer.h"
#include "enhancer-gegl.h"
#include "batch-export.h"
#include "tool-ctrl.h"
#include "transform.h"
#endif

/* The two views the stack can show, plus the empty-state page. Owning the
 * stack child names here (and only here) keeps the "which view am I in"
 * question out of the action handlers. */
typedef enum {
   GGAZE_VIEW_GRID,
   GGAZE_VIEW_LARGE,
   GGAZE_VIEW_EMPTY, /* no folder open / no images to show */
} GgazeViewMode;

static const char *VIEW_NAMES[] = {"grid", "large", "empty"};

struct _GgazeWindow {
   GtkApplicationWindow parent_instance;
   Navigator           *p_nav; /* current folder listing (NULL until open) */
   Settings            *p_settings; /* GSettings wrapper (owned) */
   Mover               *p_mover;    /* configured move destinations */
   Opener              *p_opener;   /* configured external editors */
   Runner              *p_runner;   /* configured shell scripts */
   ViewLoad            *p_viewload; /* large-view load pipeline: texture LRU,
                                     * one-active-load cancel, prefetch,
                                     * last-write-wins (viewload.h) */
   Thumbnail *p_thumb;              /* TMS thumbnail cache */
   Trash     *p_trash;              /* ./Trash bin for the current folder */
   GtkWidget *p_stack;              /* GtkStack: grid / large (viewer) */
   PopupList *p_open_ext_pop;   /* `e` open-external popover (NULL when none) */
   PopupList *p_run_script_pop; /* `!` run-script popover (NULL when none) */
   PopupList *p_move_pop;       /* `m` move-to-destination popover (NULL when
                                 * none) */
   Undo    *p_undo;             /* unified-undo coordinator (Trash vs Mover) */
   FileOps *p_fileops;          /* trash/delete/move/undo policy (fileops.h) */
#if GGAZE_HAVE_VIDEO
   VideoView *p_video;
   gboolean   b_clip_selected;
#endif
   GtkWidget *p_viewer; /* GgazeViewer — the large view */
   GgazeGrid *p_grid;   /* the thumbnail grid (the "grid" stack child) */
   gboolean   b_compact_grid;
   int        i_grid_size;    /* current thumbnail size (64-512, decision T) */
   GtkWidget *p_help_overlay; /* fullscreen shortcut help, owned by p_overlay */
   GtkWidget *p_overlay;   /* GtkOverlay wrapping the stack (for info label) */
   GtkWidget *p_side_slot; /* GtkBox beside the overlay that the enhance
                            * side panel is appended to while open; shown
                            * only in the large view (_set_view) */
   GtkWidget *p_busy;      /* the "Rendering…" pill over the view (GEGL
                            * builds, _init_busy_indicator; NULL without):
                            * a preview render taking a while (8l2) */
   InfoOverlay *p_info;    /* info card + status line over the stack */
   guint        u_slideshow;   /* slideshow timeout id (0=off) */
   GtkWidget   *p_loading;     /* the "Loading…" pill over the view */
   guint        u_loading;     /* its show-after-a-moment timeout id (0=none) */
   GtkWidget   *p_status_page; /* AdwStatusPage: the "empty" stack child */
   GFile       *p_browse_root; /* the folder the last open from outside (CLI,
                                * `o`/`O`, a drop) landed in (owned, NULL
                                * before any): the grid's ".." leads back up
                                * to it from its sub-folders, never above */
   GtkLabel  *p_prev_key;      /* header badges follow the active key mode */
   GtkLabel  *p_next_key;
   GtkWidget *p_menu_btn;      /* header-bar main menu (F10) */
   GtkWidget *p_full_controls; /* fullscreen toggle and menu over the view */
   GtkWidget *p_menu_slot;     /* home of the button outside fullscreen */
   GtkWidget *p_menu_moves;    /* configured direct moves in F10 (borrowed) */
   GtkWidget *p_header;        /* the header bar; its title widget is the
                                * name-filter entry while that prompt is open */
   GtkWidget *p_filter_entry;  /* GtkSearchEntry (owned ref); `/` focuses it */
   GtkEventController *p_shortcuts; /* the global key table's controller,
                                     * borrowed from the window, owned while
                                     * b_keys_paused (taken off the window
                                     * so typing in the filter is text) */
   gboolean b_keys_paused;          /* p_shortcuts is not on the window */
   gboolean b_filter_setting;     /* the entry's text is being set from here */
   gboolean b_filter_closing;     /* _filter_close is on the stack */
   gboolean b_filter_pending;     /* one query waiting on Save/Discard */
   gboolean b_disposed;           /* set in dispose; async callbacks check it */
   guint    u_empty_trash_asking; /* Empty Trash questions on screen
                                   * (normally 0 or 1) */
   gboolean b_soft_noted;         /* the viewer shows a scaled-down preview
                                   * magnified and the status line has said so
                                   * (_on_viewer_zoom_changed): said once per
                                   * crossing into magnification, not per step */
   GFile *p_view_file;  /* file whose zoom and pan the viewer currently holds */
   guint  u_load_count; /* _load_current runs with a navigator so
                         * far (a test seam: an open is one load) */
   GtkWindow     *p_batch;          /* weak, modal batch export dialog */
   DeleteConfirm *p_delete_confirm; /* bulk-delete confirm flow
                                     * (captured targets + outstanding
                                     * dialog + folder-identity re-check). */
   SaveGate *p_save_gate;           /* Save/Discard/Cancel prompt gate: every
                                     * discard/overwrite continuation funnels through
                                     * save_gate_maybe_save_then(). Owns the prompt
                                     * state machine (cancellable, outstanding-flag,
                                     * parked-request slot); the dirty/save/discard
                                     * decisions stay here and reach it through the
                                     * host ops. Exists in every build (a no-op when
                                     * GEGL is not built in: is_dirty is always FALSE). */
   EnhanceCtrl
      *p_enhance_ctrl; /* GEGL enhance feature controller (SRP): owns the
                        * preset mask, the in-flight apply/preview
                        * cancellables + generation counters, the cached
                        * enhanced texture, the hold-Space flag, the saved
                        * flag, the side panel + its cards/pictures, and the
                        * Enhancer engine. window.c forwards only the
                        * a/s/digit/Space/0/Esc actions and a few choke-point
                        * queries (is_dirty, override_texture,
                        * nav_changed). NULL when GEGL is not built in. */
#if GGAZE_HAVE_GEGL
   ToolCtrl *p_tool_ctrl; /* the c / r interactive tools (tool-ctrl.h): the
                           * overlay session over the viewer that edits
                           * p_enhance_ctrl's transform. Created after the
                           * viewer exists (_init_tool_state). */
   EditMode *p_edit_mode; /* the edit-key router (tool first, then the open
                           * panel) + the key-hint bar under the large
                           * view (edit-mode.h). Created with the tools. */
#endif
};

G_DEFINE_TYPE(GgazeWindow, ggaze_window, GTK_TYPE_APPLICATION_WINDOW)

/* --- forward decls ------------------------------------------------------- */
static void          _load_current(GgazeWindow *p_win);
static void          _show_texture(GgazeWindow *p_win, GdkTexture *p_tex,
                                   gboolean b_decoded);
static void          _update_header(GgazeWindow *p_win);
static void          _on_grid_activate(GgazeGrid *p_grid, gpointer p_data);
static void          _show_info(GgazeWindow *p_win);
static void          _dismiss_info_for_nav(GgazeWindow *p_win);
static void          _show_status(GgazeWindow *p_win, const char *c_msg);
static void          _sync_info_plot(GgazeWindow *p_win);
static gboolean      _slideshow_tick(gpointer p_data);
static void          _apply_viewer_prefs(GgazeWindow *p_win);
static void          _load_engine_lists(GgazeWindow *p_win, const char *c_key);
static void          _refresh_move_menu(GgazeWindow *p_win);
static void          _set_grid_size(GgazeWindow *p_win, int i_size);
static void          _update_empty_state(GgazeWindow *p_win);
static GgazeViewMode _get_view(GgazeWindow *p_win);
static void          _browse_to(GgazeWindow *p_win, GFile *p_folder);
static GFile        *_browse_parent(GgazeWindow *p_win);
static void _open_gated(GgazeWindow *p_win, GFile *p_arg, gboolean b_grid,
                        gboolean b_browse);
static void _action_enter_large(GSimpleAction *p_a, GVariant *p_v,
                                gpointer p_data);
static void _action_menu(GSimpleAction *p_a, GVariant *p_v, gpointer p_data);
static void _action_parent_folder(GSimpleAction *p_a, GVariant *p_v,
                                  gpointer p_data);
static void _action_refresh(GSimpleAction *p_a, GVariant *p_v, gpointer p_data);
static void _action_empty_trash(GSimpleAction *p_a, GVariant *p_v,
                                gpointer p_data);
static void _on_viewer_navigate(GgazeViewer *p_v, gint i_dir, gpointer p_data);
static void _on_viewer_toggle_info(GgazeViewer *p_v, gpointer p_data);

/* POPOVER KEYBOARD FOCUS -- who focuses the first row (dw0).
 *
 * Nothing here does. All four builders below hand the finished popover to
 * gtk_popover_popup(), and GtkPopover focuses the first focusable child
 * itself: gtk_popover_show() ends with
 *
 *    if (priv->autohide)
 *      if (!gtk_widget_get_focus_child (widget))
 *        gtk_widget_child_focus (widget, GTK_DIR_TAB_FORWARD);
 *
 * (gtk/gtkpopover.c:1164-1168, gtk 4.22.4). autohide defaults to TRUE
 * (gtkpopover.c:1019) and ggaze never unsets it, so that arm always applies.
 * The first focusable child is the first row button -- the "Open in:" /
 * "Run script:" / "Move N images to:" title label above it is a GtkLabel and
 * takes no focus.
 *
 * Each builder used to call gtk_widget_grab_focus() on its i == 0 row with
 * the comment "ensure the popover gets keys". That call was a guaranteed
 * no-op in all four: it ran inside the row loop, i.e. BEFORE
 * gtk_widget_set_parent(p_pop, p_win->p_stack), so the button had no GtkRoot
 * yet and gtk_widget_grab_focus() returned FALSE at its
 * `widget->priv->root == NULL` guard (gtk/gtkwidget.c:5158-5161).
 *
 * Measured on gtk 4.22.4 with a probe replicating this exact build order,
 * comparing the grab where it was ("asis"), moved after set_parent
 * ("moved"), and removed ("none"), reading gtk_root_get_focus() after popup:
 *
 *   X11 (Xvfb), toplevel presented or not : all three -> first row button.
 *   Wayland, toplevel presented           : all three -> first row button.
 *   Wayland, toplevel NEVER presented     : asis/none -> no focus, and the
 *                                           popup surface never maps either;
 *                                           moved -> first row button focused
 *                                           inside an UNMAPPED popover.
 *
 * So the grab was observationally identical to having no grab in every
 * condition, and moving it after set_parent would have been strictly worse
 * in the one condition where they differ: it would put keyboard focus into a
 * popover the compositor never showed (gdk_popup_present() refuses a popup
 * whose parent surface has no xdg_surface, so gtk_popover_show() returns at
 * its `if (!present_popup (popover)) return;`, gtkpopover.c:1159-1160, before
 * both the map and the focus arm). The grabs were therefore deleted rather
 * than moved. Do not reintroduce one: if a popover ever does need a specific
 * row focused, grab it after set_parent AND only once the popup has mapped. */
#if GGAZE_HAVE_GEGL
static gboolean _space_pressed_cb(GtkEventControllerKey *p_c, guint u_keyval,
                                  guint u_kc, GdkModifierType e_state,
                                  gpointer p_data);
static void     _space_released_cb(GtkEventControllerKey *p_c, guint u_keyval,
                                   guint u_kc, GdkModifierType e_state,
                                   gpointer p_data);
static void     _init_enhance_state(GgazeWindow *p_win);
static void     _init_tool_state(GgazeWindow *p_win);
#endif
static gboolean _filter_entry_focused(GgazeWindow *p_win);
static void     _pause_shortcuts(GgazeWindow *p_win, gboolean b_pause);
static void     _focus_current_view(GgazeWindow *p_win);
static void     _filter_drop(GgazeWindow *p_win);
static gboolean _filter_clear_applied(GgazeWindow *p_win);

/* Navigation continuations handed to save_gate_maybe_save_then and run once
 * the (GEGL) save/discard dialog resolves. They are trivial wrappers over the
 * public navigation API and do not depend on GEGL, so they are always compiled
 * (the _action_prev/next/first/last handlers reference them regardless of the
 * GEGL build configuration). Their data is the GgazeWindow itself (not owned
 * by the continuation -- the SaveGate's _SaveCtx holds its own ref for the
 * dialog's lifetime), so they are registered with a NULL fn_free_data. */
static gboolean
_proceed_prev(gpointer d) {
   ggaze_window_prev(GGAZE_WINDOW(d));
   return (G_SOURCE_REMOVE);
}
static gboolean
_proceed_next(gpointer d) {
   ggaze_window_next(GGAZE_WINDOW(d));
   return (G_SOURCE_REMOVE);
}
static gboolean
_proceed_first(gpointer d) {
   ggaze_window_first(GGAZE_WINDOW(d));
   return (G_SOURCE_REMOVE);
}
static gboolean
_proceed_last(gpointer d) {
   ggaze_window_last(GGAZE_WINDOW(d));
   return (G_SOURCE_REMOVE);
}
/* The quit continuation shared by win.quit and the native "close-request"
 * handler. It lives up here with its navigation siblings because the SaveGate
 * has to recognise it by identity: a prompt whose own continuation closes the
 * window may not retry a queued request afterwards (round 4, finding r -- see
 * save-gate.c _save_prompt_show/_save_prompt_flush). The gate receives this
 * function as SaveGateHostOps.quit_continuation, so it is compiled either way
 * and compared by pointer in every build. */
static gboolean
_proceed_quit(gpointer p_data) {
   gtk_window_close(GTK_WINDOW(p_data));
   return (G_SOURCE_REMOVE);
}

/* --- capture-at-request-time contexts ------------------------------------
 *
 * A window + a target file and (for Shift) the file the step began on.
 * The rule it exists to enforce is the one _DeleteCtx (further down)
 * already documents for the bulk-delete confirm dialog: a callback that runs
 * after an async dialog must act on the target the prompt was RAISED FOR, and
 * must never re-read navigator.current at answer time.
 *
 * That matters because GTK4 modality is INPUT-only. The slideshow timer is a
 * plain g_timeout_add and the folder's GFileMonitor is a plain GSource, so
 * both keep firing behind a modal prompt and can move navigator.current out
 * from under it. Re-reading the navigator in the continuation then acted on a
 * file the user never selected -- for `d`/`D` that meant trashing/deleting the
 * wrong image (tu0 review round 3, finding h).
 *
 * The ctx is freed by _maybe_save_then via _file_ctx_free, never by the
 * continuation itself, so the paths that never reach the continuation
 * (Cancel/dismiss/failed Save/a dropped parked request) release it too. */
typedef struct {
   GgazeWindow *p_win;         /* owned ref */
   GFile       *p_file;        /* owned ref */
   GFile       *p_extend_from; /* owned ref, NULL for an ordinary move */
} _FileCtx;

static _FileCtx *
_file_ctx_new(GgazeWindow *p_win, GFile *p_file, GFile *p_extend_from) {
   _FileCtx *p_ctx = g_new(_FileCtx, 1);
   p_ctx->p_win    = (GgazeWindow *)g_object_ref(p_win);
   p_ctx->p_file   = g_object_ref(p_file);

   p_ctx->p_extend_from =
      p_extend_from != NULL ? g_object_ref(p_extend_from) : NULL;
   return (p_ctx);
}

static void
_file_ctx_free(gpointer p_data) {
   _FileCtx *p_ctx = (_FileCtx *)p_data;
   g_object_unref(p_ctx->p_win);
   g_clear_object(&p_ctx->p_file);
   g_clear_object(&p_ctx->p_extend_from);
   g_free(p_ctx);
}

/* Continuation for _grid_select_gate (below): applies the deferred
 * navigator.current change once Save/Discard/Cancel resolves. */
static gboolean
_proceed_grid_select(gpointer p_data) {
   _FileCtx *p_ctx = (_FileCtx *)p_data;
   if (p_ctx->p_win->p_nav != NULL && p_ctx->p_win->p_grid != NULL) {
      ggaze_grid_apply_selection(p_ctx->p_win->p_grid, p_ctx->p_file,
                                 p_ctx->p_extend_from);
   }
   return (G_SOURCE_REMOVE);
}

/* TRUE iff the grid is showing and its highlight rests on a folder cell.
 * navigator.current is then NOT what the user is looking at (a folder is
 * never current), so an action on "the current image" would hit a picture
 * that is not highlighted -- `d`, `D` and `m` must not. */
static gboolean
_folder_cell_selected(GgazeWindow *p_win) {
   return (p_win->p_grid != NULL && _get_view(p_win) == GGAZE_VIEW_GRID &&
           ggaze_grid_get_selected_folder(p_win->p_grid) != NULL);
}

/* The files a marks-or-current action (`D` delete, `m` move) acts on,
 * captured ONCE at key-press time -- see fileops_capture_targets for why the
 * decision itself is perishable. Transfer full. */
static GList *
_capture_targets(GgazeWindow *p_win) {
   if (p_win->p_nav != NULL && navigator_get_mark_count(p_win->p_nav) == 0 &&
       _folder_cell_selected(p_win)) {
      return (NULL); /* no marks, and the highlight is not on an image */
   }
   return (fileops_capture_targets(p_win->p_fileops));
}

/* A window + a captured target set, the multi-file counterpart of _FileCtx.
 * Embedded rather than allocated by the contexts that need extra fields of
 * their own (_MoveIdxCtx), so both share one init/clear pair. */
typedef struct {
   GgazeWindow *p_win;   /* owned ref */
   GList       *p_files; /* captured targets (owned, transfer full) */
} _FilesCtx;

/* Takes ownership of p_files (which may legitimately be NULL: `D` on an empty
 * listing captures nothing, and the continuation then does nothing). */
static void
_files_ctx_init(_FilesCtx *p_ctx, GgazeWindow *p_win, GList *p_files) {
   p_ctx->p_win   = (GgazeWindow *)g_object_ref(p_win);
   p_ctx->p_files = p_files;
}

static void
_files_ctx_clear(_FilesCtx *p_ctx) {
   g_list_free_full(p_ctx->p_files, (GDestroyNotify)g_object_unref);
   p_ctx->p_files = NULL;
   g_clear_object(&p_ctx->p_win);
}

static _FilesCtx *
_files_ctx_new(GgazeWindow *p_win, GList *p_files) {
   _FilesCtx *p_ctx = g_new(_FilesCtx, 1);
   _files_ctx_init(p_ctx, p_win, p_files);
   return (p_ctx);
}

/* _maybe_save_then owns the ctx and frees it through this on EVERY exit path
 * (including Cancel/dismiss/failed Save/a dropped parked request), so the
 * window ref it holds is never leaked. */
static void
_files_ctx_free(gpointer p_data) {
   _FilesCtx *p_ctx = (_FilesCtx *)p_data;
   _files_ctx_clear(p_ctx);
   g_free(p_ctx);
}

/* TRUE while the `D` >1-target delete-confirm dialog is outstanding.
 *
 * The cancellable slot IS the state -- there is no separate flag to drift out
 * of step with it. It is set in _delete_confirm_ask immediately before
 * gtk_alert_dialog_choose(), and cleared in _delete_confirm_cb, which that
 * choose() always reaches: a button press, a dismissal and a cancel all
 * complete the dialog's GTask, and nothing else can leave it unfinished (see
 * _delete_confirm_ask). So "non-NULL" means "a dialog really is on screen and
 * really is answerable", which is what _on_close_request needs it to mean --
 * a slot that could stick non-NULL with no dialog up would be a window the
 * user cannot close. */
static gboolean
_delete_confirm_outstanding(GgazeWindow *p_win) {
   return (delete_confirm_outstanding(p_win->p_delete_confirm));
}

/* TRUE while ANY modal dialog this window owns is outstanding.
 *
 * Task 2w0 gated _on_close_request on the Save-prompt flag -- a GEGL-only
 * field, which is half of why reaching for it from here was wrong -- and that
 * answers a narrower question anyway ("is the Save/Discard/Cancel prompt
 * up?"), so it left the delete confirm, raised AFTER that prompt has
 * resolved, unguarded (task aw0). This is the question the close gate actually
 * wants, so it is asked once, here, through the two accessors that exist in
 * EVERY build, and every future modal dialog belongs in it rather than in a
 * third flag. */
static gboolean
_modal_dialog_outstanding(GgazeWindow *p_win) {
   return (
      p_win->p_batch != NULL || save_gate_outstanding(p_win->p_save_gate) ||
      _delete_confirm_outstanding(p_win) || p_win->u_empty_trash_asking > 0);
}

/* Select gate installed on every grid (ggaze_grid_set_select_func, wired in
 * _open_rebuild_grid): gridview.c calls this instead of
 * navigator_set_current_file() directly for every grid/thumbnail selection
 * path (double-click/Enter, middle-click mark, j/k cursor move, toggle-to-
 * large sync), so an active unsaved GEGL enhance preview gets the same
 * Save/Discard/Cancel prompt as h/l/g/G/scroll/quit/d/D/m instead of being
 * silently discarded by _nav_changed_cb before the window ever sees the click
 * (tu0 review round 2, issue 1). Mirrors navigator_set_current_file's own
 * contract (TRUE iff current changed synchronously); returns FALSE both for
 * a true no-op and when the change is deferred behind the dialog -- it
 * still applies once the user resolves it (Save or Discard), exactly like
 * _move_go/ggaze_window_open's own deferred continuations. Written without
 * any #if GGAZE_HAVE_GEGL guard: ggaze_window_enhance_is_dirty and
 * _maybe_save_then are both defined (as no-ops) in the GEGL-disabled build
 * too, so this gate works unmodified in either configuration. */
static gboolean
_grid_select_gate(GgazeGrid *p_grid, GFile *p_file, GFile *p_extend_from,
                  gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_nav == NULL || p_file == NULL) {
      return (FALSE);
   }
   if (!ggaze_window_enhance_is_dirty(p_win)) {
      return (ggaze_grid_apply_selection(p_grid, p_file, p_extend_from));
   }
   GFile *p_cur = navigator_get_current(p_win->p_nav);
   if (p_cur != NULL && g_file_equal(p_cur, p_file)) {
      return (FALSE); /* already current: nothing to gate */
   }
   _FileCtx *p_ctx = _file_ctx_new(p_win, p_file, p_extend_from);
   save_gate_maybe_save_then(p_win->p_save_gate, _proceed_grid_select, p_ctx,
                             _file_ctx_free);
   return (FALSE);
}

/* --- view mode ----------------------------------------------------------- */

static gboolean
_showing_video(GgazeWindow *p_win) {
#if GGAZE_HAVE_VIDEO
   return (p_win->p_video != NULL &&
           gtk_stack_get_visible_child(GTK_STACK(p_win->p_stack)) ==
              video_view_widget(p_win->p_video));
#else
   (void)p_win;
   return (FALSE);
#endif
}

static GgazeViewMode
_get_view(GgazeWindow *p_win) {
   if (_showing_video(p_win)) {
      return (GGAZE_VIEW_LARGE);
   }
   const char *c_cur =
      gtk_stack_get_visible_child_name(GTK_STACK(p_win->p_stack));
   for (gsize u = 0; u < G_N_ELEMENTS(VIEW_NAMES); u++) {
      if (g_strcmp0(c_cur, VIEW_NAMES[u]) == 0) {
         return ((GgazeViewMode)u);
      }
   }
   return (GGAZE_VIEW_EMPTY);
}

#if GGAZE_HAVE_GEGL
static void
_navigation_key(GtkLabel *p_key, const char *c_arrow, const char *c_letter,
                GgazeKeyMode e_mode) {
   GtkWidget *p_btn =
      gtk_widget_get_ancestor(GTK_WIDGET(p_key), GTK_TYPE_BUTTON);
   const char *c_action = gtk_actionable_get_action_name(GTK_ACTIONABLE(p_btn));
   char       *c_keys   = shortcuts_live_keys(c_action, e_mode);
   char       *c_tip =
      g_strdup_printf("%s (%s)", shortcuts_title_for_action(c_action), c_keys);
   hints_bind_text(p_btn, "tooltip-text", c_tip,
                   shortcuts_title_for_action(c_action));
   gtk_label_set_text(p_key,
                      e_mode == GGAZE_KEY_MODE_NONE ? c_letter : c_arrow);
   g_free(c_tip);
   g_free(c_keys);
}
#endif

/* Bring the key-hint bar in line with the key mode (a tool, the open edit
 * panel, neither) and the view: it is about the large view's picture, so
 * it shows only there, like the panel. Called on every view switch and
 * whenever a controller says its mode changed. Nothing during the
 * window's dispose (the controllers end their sessions from there) or
 * before the router exists (construction); nothing at all without GEGL,
 * which has no edit modes. */
static void
_sync_edit_mode(GgazeWindow *p_win) {
#if GGAZE_HAVE_GEGL
   if (p_win->p_edit_mode != NULL && !p_win->b_disposed) {
      edit_mode_sync(p_win->p_edit_mode, _get_view(p_win) == GGAZE_VIEW_LARGE);
      GgazeKeyMode e_mode = edit_mode_get_mode(p_win->p_edit_mode);
      _navigation_key(p_win->p_prev_key, "←", "h", e_mode);
      _navigation_key(p_win->p_next_key, "→", "l", e_mode);
   }
#else
   (void)p_win;
#endif
}

#if GGAZE_HAVE_VIDEO
/* Keep image operations out of the video path, even if triggered from
 * the menu or a global accelerator. Only rescan actions on a transition. */
static gboolean
_photo_action(const char *c_name) {
   return (g_str_has_prefix(c_name, "enhance") ||
           g_str_has_prefix(c_name, "edit-") ||
           g_str_has_prefix(c_name, "rotate-") ||
           g_str_has_prefix(c_name, "loupe") ||
           g_str_equal(c_name, "repeat-enhance") ||
           g_str_equal(c_name, "crop") || g_str_equal(c_name, "straighten") ||
           g_str_equal(c_name, "info"));
}

static void
_sync_media_actions(GgazeWindow *p_win, gboolean b_clip, gboolean b_playback) {
   GActionGroup *p_group = G_ACTION_GROUP(p_win);
   if (p_win->b_clip_selected == b_clip &&
       g_action_group_get_action_enabled(p_group, "video-play") == b_playback) {
      return;
   }
   p_win->b_clip_selected = b_clip;
   char **a_names         = g_action_group_list_actions(p_group);
   for (guint u = 0; a_names[u] != NULL; u++) {
      const char *c_name  = a_names[u];
      gboolean    b_video = g_str_has_prefix(c_name, "video-");
      gboolean    b_zoom  = g_str_has_prefix(c_name, "zoom-");
      if (b_video || b_zoom || _photo_action(c_name)) {
         GAction *p_action =
            g_action_map_lookup_action(G_ACTION_MAP(p_win), c_name);
         gboolean b_enabled =
            b_video ? b_playback : !(b_zoom ? b_playback : b_clip);
         g_simple_action_set_enabled(G_SIMPLE_ACTION(p_action), b_enabled);
      }
   }
   g_strfreev(a_names);
}

static void
_leave_video(GgazeWindow *p_win) {
   if (_showing_video(p_win)) {
      video_view_close(p_win->p_video);
      _sync_media_actions(p_win, p_win->b_clip_selected, FALSE);
   }
}
#endif

static void
_set_view(GgazeWindow *p_win, GgazeViewMode e_view) {
   if (e_view != GGAZE_VIEW_LARGE && p_win->p_viewer != NULL) {
      ggaze_viewer_set_loupe(GGAZE_VIEWER(p_win->p_viewer), FALSE);
   }
#if GGAZE_HAVE_GEGL
   /* A crop / straighten session lives on the large view's canvas: leaving
    * that page (grid, empty) ends it without applying anything -- like Esc,
    * so a nudged straighten goes back to the angle it started from. That
    * restore commits through enhance_ctrl_set_transform, which brings the
    * large view up: a no-op while it still is, which is why the tool is
    * abandoned BEFORE the stack switches (after it, the restore would yank
    * the grid away again). NULL during construction, before
    * _init_tool_state ran. */
   if (e_view != GGAZE_VIEW_LARGE && p_win->p_tool_ctrl != NULL) {
      tool_ctrl_abandon(p_win->p_tool_ctrl);
   }
#endif
#if GGAZE_HAVE_VIDEO
   _leave_video(p_win);
#endif
   gtk_stack_set_visible_child_name(GTK_STACK(p_win->p_stack),
                                    VIEW_NAMES[e_view]);
   /* The enhance side panel is about the image on screen: it is shown only
    * beside the large view and hidden (not closed -- its state survives a
    * `t` round trip) with the grid or the empty page. */
   gtk_widget_set_visible(p_win->p_side_slot, e_view == GGAZE_VIEW_LARGE);
   _sync_edit_mode(p_win); /* the hint bar follows the panel */
   /* The info card may be up across the switch (`i`, then `t`), and its
    * plot is about the large view's picture: leaving it for the grid or the
    * empty page must take the plot down for the rest of the card's time
    * (the grid card has no plot -- there is no picture on screen to judge),
    * and coming back must fill it in again. Both fall out of one sync:
    * _info_texture_for() says NULL outside the large view. Safe at init:
    * the overlay always exists by now (_init_info_overlay runs before the
    * first _set_view, in _init_stack_and_viewer), but the navigator is
    * still NULL until a folder opens -- the sync passes NULL through in
    * that case, which is exactly "nothing to plot". */
   _sync_info_plot(p_win);
}

/* TRUE iff a folder is open; otherwise says so (the keys that need a folder
 * used to no-op silently, which read as "the key does nothing"). */
static gboolean
_require_folder(GgazeWindow *p_win) {
   if (p_win->p_nav != NULL) {
      return (TRUE);
   }
   _show_status(p_win,
                !hints_enabled()
                   ? "Nothing open"
                   : "Nothing open \u2014 press o to open a file or Shift+o a "
                     "folder");
   return (FALSE);
}

/* Stop the slideshow if it runs, with a status line (any manual navigation,
 * Esc, leaving the large view or replacing the folder stops it). */
static void
_slideshow_stop(GgazeWindow *p_win, const char *c_why) {
   if (p_win->u_slideshow == 0) {
      return;
   }
   g_source_remove(p_win->u_slideshow);
   p_win->u_slideshow = 0;
   if (c_why != NULL) {
      _show_status(p_win, c_why);
   }
}

/* TRUE iff `u` has a trash or a move to undo in this folder. */
static gboolean
_can_undo_file_op(GgazeWindow *p_win) {
   return ((p_win->p_trash != NULL && trash_can_undo(p_win->p_trash)) ||
           (p_win->p_mover != NULL && mover_can_undo(p_win->p_mover)));
}

/* Why the "Cannot read <folder>" page shows, as its description. That is
 * Pango markup to AdwStatusPage and the error text carries the folder's
 * path: a '&' or '<' in it made the page drop the whole description. With
 * a folder to go back to, the way back is named (the page has no ".."
 * cell). Caller frees. */
static char *
_unreadable_description(GgazeWindow *p_win) {
   const char *c_error = navigator_get_error(p_win->p_nav);
   char  *c_why  = g_markup_escape_text((c_error != NULL) ? c_error : "", -1);
   GFile *p_up   = _browse_parent(p_win);
   char  *c_desc = g_strdup_printf(
      "%s%s", c_why,
      (p_up != NULL && hints_enabled()) ? "\nPress Backspace to go back" : "");
   g_clear_object(&p_up);
   g_free(c_why);
   return (c_desc);
}

static void
_describe_start_page(GgazeWindow *p_win) {
   adw_status_page_set_description(
      ADW_STATUS_PAGE(p_win->p_status_page),
      hints_enabled()
         ? "Press o to open a file, Shift+o a folder, or drop one here. "
           "Press ? for the keyboard shortcuts."
         : "");
}

/* Fill the page that stands in for a folder with no image to show: it
 * cannot be read, every listed image is a placeholder now, or it holds
 * none. */
static void
_describe_empty_folder(GgazeWindow *p_win) {
   char *c_folder = pathutil_display_basename(navigator_get_dir(p_win->p_nav));
   char *c_title  = NULL;
   char *c_desc   = NULL;
   if (!navigator_is_readable(p_win->p_nav)) {
      c_title = g_strdup_printf("Cannot read %s", c_folder);
      c_desc  = _unreadable_description(p_win);
   } else if (navigator_get_marked_only(p_win->p_nav) &&
              navigator_get_mark_count(p_win->p_nav) == 0) {
      c_title = g_strdup("No marked images");
      c_desc  = g_strdup("Press Ctrl+m to show all images again");
   } else if (navigator_get_name_filter(p_win->p_nav) != NULL &&
              navigator_get_count(p_win->p_nav) == 0) {
      c_title = g_strdup_printf("Nothing matches in %s", c_folder);
      c_desc  = g_strdup("Press Esc to clear the filter, or / to edit it");
   } else if (navigator_get_count(p_win->p_nav) > 0) {
      /* Trashed, deleted or moved. The page used to say "All N images
       * trashed -- Press u to restore the last one" in each case, and
       * after a permanent delete `u` answered "Nothing to undo". */
      /* (The hint is picked in an `if` of its own: a multi-line statement
       * inside the aligned assignments below is laid out differently by
       * clang-format 18 and 22 -- AGENTS.md.) */
      const char *c_hint = "Press Ctrl+r to refresh, or o to open "
                           "something else";
      if (_can_undo_file_op(p_win)) {
         c_hint = "Press u to undo the last trash or move, Ctrl+r to "
                  "refresh, or o to open something else";
      }

      c_title = g_strdup_printf("No images left in %s", c_folder);
      c_desc  = g_strdup(c_hint);
   } else {
      const char *c_hint = "Press o to open a file, Shift+o a folder, "
                           "or drop one here";

      c_title = g_strdup_printf("No images in %s", c_folder);
      c_desc  = g_strdup(c_hint);
   }
   adw_status_page_set_title(ADW_STATUS_PAGE(p_win->p_status_page), c_title);
   adw_status_page_set_description(
      ADW_STATUS_PAGE(p_win->p_status_page),
      !hints_enabled() && navigator_is_readable(p_win->p_nav) ? "" : c_desc);
   g_free(c_title);
   g_free(c_desc);
   g_free(c_folder);
}

/* Show the empty-state page when the folder has nothing live to show (no
 * images, all trashed, unreadable), else bring the grid back if the empty
 * page is up. The title keeps "<folder> · 0/N" through _update_header. */
static void
_update_empty_state(GgazeWindow *p_win) {
   if (p_win->p_nav == NULL) {
      return;
   }
   if (navigator_get_remaining(p_win->p_nav) > 0) {
      if (_get_view(p_win) == GGAZE_VIEW_EMPTY) {
         _set_view(p_win, GGAZE_VIEW_GRID);
      }
      return;
   }
   /* No image, but folders to go to (sub-folders, or ".." back up): the
    * grid with its folder cells is the page to show, not "No images". */
   if (p_win->p_grid != NULL && navigator_is_readable(p_win->p_nav) &&
       ggaze_grid_get_folder_count(p_win->p_grid) > 0) {
      if (_get_view(p_win) != GGAZE_VIEW_GRID) {
         _set_view(p_win, GGAZE_VIEW_GRID);
      }
      return;
   }
   _describe_empty_folder(p_win);
   _set_view(p_win, GGAZE_VIEW_EMPTY);
}

/* --- actions ------------------------------------------------------------- */

/* TRUE iff there is an image to put on the large view. Otherwise say so:
 * the slideshow key on an empty folder, and `t` or a tool key in a grid of
 * folder cells only, used to switch to a blank large view -- and the page
 * that explained the folder did not come back. */
static gboolean
_has_image_to_show(GgazeWindow *p_win) {
   if (p_win->p_nav != NULL && navigator_get_remaining(p_win->p_nav) > 0) {
      return (TRUE);
   }
   if (p_win->p_nav != NULL &&
       navigator_get_name_filter(p_win->p_nav) != NULL) {
      _show_status(p_win, "Nothing matches the filter");
   } else {
      _show_status(p_win, "No image to show");
   }
   return (FALSE);
}

/* Manual navigation stops a running slideshow before the gate runs. */
static void
_stop_slideshow_for_nav(GgazeWindow *p_win) {
   _slideshow_stop(p_win, "Slideshow stopped");
}

/* h/l (and Left/Right) in the grid while a folder cell is involved: the
 * highlight steps over the folder cells itself, since they are not in the
 * navigator. TRUE iff the grid took the step; an image-to-image step is the
 * navigator's as before. */
static gboolean
_step_over_folder_cells(GgazeWindow *p_win, int i_dir) {
   return (p_win->p_grid != NULL && _get_view(p_win) == GGAZE_VIEW_GRID &&
           ggaze_grid_step_folder(p_win->p_grid, i_dir));
}

static void
_action_prev(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   if (_step_over_folder_cells(GGAZE_WINDOW(p_data), -1)) {
      return;
   }
   _stop_slideshow_for_nav(GGAZE_WINDOW(p_data));
   save_gate_maybe_save_then(GGAZE_WINDOW(p_data)->p_save_gate, _proceed_prev,
                             p_data, NULL);
}

static void
_action_next(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   if (_step_over_folder_cells(GGAZE_WINDOW(p_data), 1)) {
      return;
   }
   _stop_slideshow_for_nav(GGAZE_WINDOW(p_data));
   save_gate_maybe_save_then(GGAZE_WINDOW(p_data)->p_save_gate, _proceed_next,
                             p_data, NULL);
}

static void
_action_cursor_vertical(GgazeWindow *p_win, int i_direction) {
   if (_get_view(p_win) == GGAZE_VIEW_GRID && p_win->p_grid != NULL) {
      ggaze_grid_move_cursor(p_win->p_grid, i_direction);
   } else {
      ggaze_viewer_pan(GGAZE_VIEWER(p_win->p_viewer), 0.0,
                       i_direction * GGAZE_VIEWER_PAN_STEP);
   }
}

/* Shift + a cursor key. In the grid it extends the marks from where the
 * run of such moves began (the multi-selection of a file manager); TRUE iff
 * the grid took it. In the large view there is nothing to select and the
 * caller pans (Shift+H / Shift+L / Shift+Left / Shift+Right horizontally).
 */
static gboolean
_extend_marks(GgazeWindow *p_win, int i_dx, int i_dy) {
   if (_get_view(p_win) != GGAZE_VIEW_GRID || p_win->p_grid == NULL) {
      return (FALSE);
   }
   ggaze_grid_extend_selection(p_win->p_grid, i_dx, i_dy);
   return (TRUE);
}

static void
_action_pan_left(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   if (!_extend_marks(GGAZE_WINDOW(p_data), -1, 0)) {
      ggaze_viewer_pan(GGAZE_VIEWER(GGAZE_WINDOW(p_data)->p_viewer),
                       -GGAZE_VIEWER_PAN_STEP, 0.0);
   }
}

static void
_action_pan_right(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   if (!_extend_marks(GGAZE_WINDOW(p_data), 1, 0)) {
      ggaze_viewer_pan(GGAZE_VIEWER(GGAZE_WINDOW(p_data)->p_viewer),
                       GGAZE_VIEWER_PAN_STEP, 0.0);
   }
}

static void _action_cursor_vertical(GgazeWindow *p_win, int i_direction);

/* Shift+Up / Shift+Down: extend the marks in the grid; in the large view
 * the same as the unshifted key (a vertical pan), as before these rows
 * existed. */
static void
_action_extend_up(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   if (!_extend_marks(GGAZE_WINDOW(p_data), 0, -1)) {
      _action_cursor_vertical(GGAZE_WINDOW(p_data), -1);
   }
}

static void
_action_extend_down(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   if (!_extend_marks(GGAZE_WINDOW(p_data), 0, 1)) {
      _action_cursor_vertical(GGAZE_WINDOW(p_data), 1);
   }
}

static void
_action_cursor_down(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _action_cursor_vertical(GGAZE_WINDOW(p_data), 1);
}

static void
_action_cursor_up(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _action_cursor_vertical(GGAZE_WINDOW(p_data), -1);
}

/* Page Up / Page Down: a page of rows in the grid; in the large view, where
 * there are no rows, the previous / next image as before. */
static void
_action_page(GgazeWindow *p_win, int i_dir) {
   if (_get_view(p_win) == GGAZE_VIEW_GRID && p_win->p_grid != NULL) {
      ggaze_grid_move_page(p_win->p_grid, i_dir);
      return;
   }
   gtk_widget_activate_action(GTK_WIDGET(p_win),
                              (i_dir < 0) ? "win.prev" : "win.next", NULL);
}

static void
_action_page_down(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _action_page(GGAZE_WINDOW(p_data), 1);
}

static void
_action_page_up(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _action_page(GGAZE_WINDOW(p_data), -1);
}

static void
_action_first(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _stop_slideshow_for_nav(GGAZE_WINDOW(p_data));
   save_gate_maybe_save_then(GGAZE_WINDOW(p_data)->p_save_gate, _proceed_first,
                             p_data, NULL);
}

static void
_action_last(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _stop_slideshow_for_nav(GGAZE_WINDOW(p_data));
   save_gate_maybe_save_then(GGAZE_WINDOW(p_data)->p_save_gate, _proceed_last,
                             p_data, NULL);
}

/* `q`: quit. If an unsaved (GEGL) enhance preview is active, prompts
 * Save/Discard/Cancel first (docs/gegl.md, IMPLEMENTATION.md M9 "navigate/
 * d/D/m/quit with dirty"); quits immediately if nothing is dirty. */
static void
_action_quit(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   save_gate_maybe_save_then(GGAZE_WINDOW(p_data)->p_save_gate, _proceed_quit,
                             p_data, NULL);
}

/* Come up at the size the window was closed with (maximized if it was):
 * the `window-geometry` key had promised "restored on launch" since the
 * first schema and nothing read or wrote it, so every launch was 800x600. */
static void
_restore_window_geometry(GgazeWindow *p_win) {
   if (p_win->p_settings == NULL) {
      return;
   }
   gint     i_width     = 0;
   gint     i_height    = 0;
   gboolean b_maximized = FALSE;
   settings_get_window_geometry(p_win->p_settings, &i_width, &i_height,
                                &b_maximized);
   gtk_window_set_default_size(GTK_WINDOW(p_win), i_width, i_height);
   if (b_maximized) {
      gtk_window_maximize(GTK_WINDOW(p_win));
   }
}

/* Remember the window's size for the next launch. The default size is what
 * GTK keeps as the un-maximized, un-fullscreen size, so a maximized window
 * stores the size to go back to plus the flag. */
static void
_store_window_geometry(GgazeWindow *p_win) {
   if (p_win->p_settings == NULL) {
      return;
   }
   gint i_width  = 0;
   gint i_height = 0;
   gtk_window_get_default_size(GTK_WINDOW(p_win), &i_width, &i_height);
   if (i_width > 0 && i_height > 0) {
      settings_set_window_geometry(p_win->p_settings, i_width, i_height,
                                   gtk_window_is_maximized(GTK_WINDOW(p_win)));
   }
}

/* Native window close (WM "X" button, Alt+F4, etc.) -- GTK4 never routes
 * this through win.quit/_action_quit, so without this handler it bypassed
 * the dirty-preview gate entirely (tu0 review round 2, issue 2). Reuses
 * _action_quit's own continuation (_proceed_quit just calls
 * gtk_window_close again): if nothing is dirty, propagate so the default
 * close-request handling proceeds immediately; if dirty, stop this close and
 * let _maybe_save_then's Save/Discard/Cancel prompt decide -- once it
 * resolves (Save or Discard clears the mask first), _proceed_quit's
 * gtk_window_close() re-emits "close-request", which this handler now sees
 * as clean and lets through.
 *
 * Repeated closes while the prompt is up (Alt+F4 three times: not input
 * events, so the modal grab does not swallow them) keep returning STOP but
 * do NOT open further dialogs -- _maybe_save_then queues a request while one
 * is outstanding (round 2, finding d).
 *
 * The outstanding-dialog check comes FIRST, ahead of the dirty test, for the
 * same reason _maybe_save_then orders its own two guards that way (round 3,
 * finding j): the mask can go clear UNDER a live dialog -- the slideshow tick
 * discards a dirty preview outright and a GFileMonitor rescan moves
 * navigator.current, and neither is an input event the modal grab can stop.
 * Testing only the mask therefore let the very next Alt+F4 propagate into
 * gtk_window_destroy() with a dialog still up; that destroy cannot dispose
 * the window (it drops one ref, the toplevel list's, and the dialog's own ctx
 * holds an owned window ref of its own -- see _save_prompt_show), so nothing
 * ever cancels the dialog and it is orphaned on screen with every ctx it
 * carries abandoned (2w0 review, finding A).
 *
 * It asks _modal_dialog_outstanding(), not "is the Save prompt up?": the `D`
 * delete confirm is raised AFTER that prompt has resolved, so b_save_prompt is
 * FALSE and the mask is clear while it is on screen, and a native close walked
 * straight past both -- orphaning the confirm, its _DeleteCtx and the
 * deep-copied target list, with an answer that would then run
 * ggaze_window_delete_captured against a destroyed window (task aw0).
 *
 * The delete confirm is refused WITHOUT going through _maybe_save_then, unlike
 * the Save prompt. That is not a stylistic difference: _maybe_save_then queues
 * only behind the SAVE prompt (b_save_prompt), which is FALSE while just the
 * confirm is up, so neither branch it could take here is the one we want.
 *
 *   - Clean mask: it runs the continuation straight away, and _proceed_quit's
 *     gtk_window_close() does nothing at all when called from inside a
 *     close-request handler -- gtk_window_close() returns early on
 *     priv->in_emit_close_request, which gtk_window_emit_close_request() sets
 *     around the g_signal_emit (gtk 4.22.4 gtkwindow.c:1475 and :3876,
 *     commented there as "avoid re-entrancy issues when calling
 *     gtk_window_close from a close-request handler"). So the leg would be a
 *     SILENT NO-OP: nothing queued, nothing prompted, nothing closed, while
 *     looking like it had acted.
 *   - Dirty mask: it goes to _save_prompt_show and stacks a SECOND modal
 *     dialog on top of the confirm -- precisely what the one-prompt-at-a-time
 *     guard above exists to prevent.
 *
 * Refusing outright is also all the user needs: the confirm is modal and on
 * screen, so answering it (either way) clears the slot and the next Alt+F4
 * goes through.
 *
 * Refusing a close under the Save prompt does not strand the user either: the
 * request is queued behind the prompt, so answering it in favour of proceeding
 * flushes that quit through the gate and closes the window, and answering
 * Cancel means "stay here", which is exactly what a refused close leaves. A
 * prompt whose OWN continuation is the quit still gets through, because
 * _save_dialog_cb clears b_save_prompt before running it.
 *
 * Every Save-prompt name used above -- _save_prompt_show, _save_dialog_cb and
 * the b_save_prompt flag itself -- exists ONLY in a GEGL build. This handler
 * does not: it reaches all of it through _modal_dialog_outstanding (i.e.
 * _save_prompt_outstanding), ggaze_window_enhance_is_dirty and
 * _maybe_save_then, each of which has a non-GEGL stub. So in a minimal build
 * the first two answer FALSE always, the Save-prompt half of this comment is
 * simply never live, and the delete-confirm leg is the only one that can
 * refuse a close. */
static gboolean
_on_close_request(GtkWindow *p_gtk_win, gpointer p_data) {
   (void)p_gtk_win;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   _store_window_geometry(p_win); /* every close goes through here (q too) */
   if (!_modal_dialog_outstanding(p_win) &&
       !ggaze_window_enhance_is_dirty(p_win)) {
      return (GDK_EVENT_PROPAGATE); /* nothing to protect: allow the close */
   }
   if (p_win->p_batch != NULL || _delete_confirm_outstanding(p_win) ||
       p_win->u_empty_trash_asking > 0) {
      /* Answer the confirm first (no queue here). The Empty Trash question
       * counts too: the window used to close under it and leave a dialog
       * about a window that was gone. */
      return (GDK_EVENT_STOP);
   }
   save_gate_maybe_save_then(p_win->p_save_gate, _proceed_quit, p_win, NULL);
   return (GDK_EVENT_STOP); /* block until the prompt resolves */
}

static void
_open_dialog_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   GtkFileDialog *p_dlg  = GTK_FILE_DIALOG(p_src);
   GError        *p_err  = NULL;
   GFile         *p_file = gtk_file_dialog_open_finish(p_dlg, p_res, &p_err);
   if (p_file != NULL) {
      ggaze_window_open(GGAZE_WINDOW(p_data), p_file);
      g_object_unref(p_file);
   } else if (p_err != NULL) {
      if (!g_error_matches(p_err, GTK_DIALOG_ERROR,
                           GTK_DIALOG_ERROR_DISMISSED)) {
         g_warning("ggaze: open dialog failed: %s", p_err->message);
      }
      g_error_free(p_err);
   }
   g_object_unref(p_data);
}

/* `o`: pick an image (filtered to image MIME types; "All files" stays
 * available). */
static void
_action_open(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow   *p_win = GGAZE_WINDOW(p_data);
   GtkFileDialog *p_dlg = gtk_file_dialog_new();
   gtk_file_dialog_set_title(
      p_dlg, hints_enabled() ? "Open file (Esc to cancel)" : "Open file");
   gtk_file_dialog_set_accept_label(p_dlg,
                                    !hints_enabled() ? "Open" : "Open (Enter)");
   GtkFileFilter *p_images = gtk_file_filter_new();
#if GGAZE_HAVE_VIDEO
   gtk_file_filter_set_name(p_images, "Images and videos");
   const char *a_video[] = {"mp4", "m4v", "mov", "webm", "mkv", "avi"};
   for (guint u = 0; u < G_N_ELEMENTS(a_video); u++) {
      gtk_file_filter_add_suffix(p_images, a_video[u]);
   }
#else
   gtk_file_filter_set_name(p_images, "Images");
#endif
   gtk_file_filter_add_mime_type(p_images, "image/*");
#if GGAZE_HAVE_RAW
   gtk_file_filter_add_suffix(p_images, "dng");
   gtk_file_filter_add_suffix(p_images, "raf");
#endif
   GtkFileFilter *p_all = gtk_file_filter_new();
   gtk_file_filter_set_name(p_all, "All files");
   gtk_file_filter_add_pattern(p_all, "*");
   GListStore *p_filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
   g_list_store_append(p_filters, p_images);
   g_list_store_append(p_filters, p_all);
   gtk_file_dialog_set_filters(p_dlg, G_LIST_MODEL(p_filters));
   gtk_file_dialog_set_default_filter(p_dlg, p_images);
   g_object_unref(p_filters);
   g_object_unref(p_images);
   g_object_unref(p_all);
   gtk_file_dialog_open(p_dlg, GTK_WINDOW(p_win), NULL, _open_dialog_cb,
                        g_object_ref(p_win));
   g_object_unref(p_dlg);
}

static void
_open_folder_dialog_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   GtkFileDialog *p_dlg = GTK_FILE_DIALOG(p_src);
   GError        *p_err = NULL;
   GFile *p_dir = gtk_file_dialog_select_folder_finish(p_dlg, p_res, &p_err);
   if (p_dir != NULL) {
      ggaze_window_open(GGAZE_WINDOW(p_data), p_dir);
      g_object_unref(p_dir);
   } else if (p_err != NULL) {
      if (!g_error_matches(p_err, GTK_DIALOG_ERROR,
                           GTK_DIALOG_ERROR_DISMISSED)) {
         g_warning("ggaze: open-folder dialog failed: %s", p_err->message);
      }
      g_error_free(p_err);
   }
   g_object_unref(p_data);
}

/* `O`: pick a folder (opens in the grid). */
static void
_action_open_folder(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow   *p_win = GGAZE_WINDOW(p_data);
   GtkFileDialog *p_dlg = gtk_file_dialog_new();
   gtk_file_dialog_set_title(
      p_dlg, hints_enabled() ? "Open folder (Esc to cancel)" : "Open folder");
   gtk_file_dialog_set_accept_label(
      p_dlg, !hints_enabled() ? "Open folder" : "Open folder (Enter)");
   gtk_file_dialog_select_folder(p_dlg, GTK_WINDOW(p_win), NULL,
                                 _open_folder_dialog_cb, g_object_ref(p_win));
   g_object_unref(p_dlg);
}

/* --- M7: trash / delete / undo / view toggle / resize ------------------- */

static gboolean
_proceed_trash(gpointer p_data) {
   _FilesCtx *p_ctx = (_FilesCtx *)p_data;
   /* The policy (still-in-folder guard, advance only past a file that was
    * current, one undo batch, wording) is fileops'; the disk work runs on
    * its worker. */
   fileops_trash_async(p_ctx->p_win->p_fileops, p_ctx->p_files);
   return (G_SOURCE_REMOVE);
}

/* `d`: move the marked set (else the current file) to ./Trash, then advance
 * -- the same targets as `D` and `m`, so a multi-selection goes to the bin
 * as a whole and every one of its cells turns into a grey box (it used to
 * bin only the file under the cursor, whatever was marked). If an unsaved
 * (GEGL) enhance preview is active, prompts Save/Discard/Cancel first;
 * trashing proceeds only after that resolves (immediately if nothing is
 * dirty). The targets are captured HERE, at key-press time, so answering
 * the prompt can never bin whatever happens to be current or marked by then
 * (round 3, finding h; see _capture_targets). */
static void
_action_trash(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   GList *p_targets = _capture_targets(p_win);
   if (p_targets == NULL) {
      if (_folder_cell_selected(p_win)) {
         _show_status(p_win, "Select an image to trash");
      }
      return;
   }
   save_gate_maybe_save_then(p_win->p_save_gate, _proceed_trash,
                             _files_ctx_new(p_win, p_targets), _files_ctx_free);
}

/* TRUE iff p_win still navigates p_dir (the folder the captured delete targets
 * came from is still open), so a pending confirm dialog may safely delete
 * them. FALSE if the folder was replaced (single-instance open / drop) while
 * the dialog was pending. See window.h. */
gboolean
ggaze_window_delete_targets_still_current(GgazeWindow *p_win, GFile *p_dir) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (
      p_win->p_delete_confirm != NULL
         ? delete_confirm_targets_still_current(p_win->p_delete_confirm, p_dir)
         : FALSE);
}

/* Permanently delete each file in p_files (the captured target set); the
 * cursor advances only when one of them really was current, and every
 * outcome is reported -- fileops owns that policy. */
static void
_do_delete_files(GgazeWindow *p_win, GList *p_files) {
   fileops_delete_files_async(p_win->p_fileops, p_files);
}

/* Process a confirmed bulk-delete against the captured targets p_files
 * (borrowed; not freed here). Deletes EXACTLY those files iff p_win still
 * navigates p_dir; otherwise the folder was replaced while the confirm dialog
 * was pending and the delete is refused (no files touched). Returns TRUE iff
 * the delete proceeded. See window.h. */
gboolean
ggaze_window_delete_captured(GgazeWindow *p_win, GFile *p_dir, GList *p_files) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (p_win->p_delete_confirm != NULL
              ? delete_confirm_captured(p_win->p_delete_confirm, p_dir, p_files)
              : FALSE);
}

/* Permanently delete the target set p_files (borrowed), captured when `D` was
 * pressed -- see _capture_targets. Nothing here re-reads the navigator's
 * marks: the marks-vs-current DECISION, not just its outcome, is part of what
 * the user asked for, and it is as perishable as navigator.current.
 *
 * Round 4, finding (p): this used to re-read navigator_get_mark_count() and
 * navigator_get_marks() at answer time, on the (wrong) assumption that only
 * user input can change the mark set. navigator.c's _relist() prunes marks
 * whose file left the listing, and the folder GFileMonitor driving it keeps
 * firing behind the input-only modal grab -- so "mark one file, press `D`,
 * something else removes that file" collapsed the count to 0 and the unmarked
 * leg then PERMANENTLY deleted the current image (no trash, no undo), which
 * was neither marked nor chosen, and was the very file the prompt existed to
 * protect. A 3-marks-to-1 pruning likewise slipped past the >1-mark confirm.
 *
 * More than one captured target, or a single one that is not the image on
 * screen, opens the confirm dialog; the image on screen alone is checked
 * against fileops_target_still_in_folder first, so a target that vanished
 * behind the prompt is refused out loud rather than failing silently.
 */
static void
_do_delete_now(GgazeWindow *p_win, GList *p_files) {
   if (p_win->p_nav == NULL || p_win->p_trash == NULL || p_files == NULL) {
      return;
   }
   /* Ask unless the one target is the image on screen: several marked
    * images, and also a single marked image that is NOT the one on screen
    * -- `D` used to delete that one for good without a word, and in the
    * large view nothing shows where the mark is. */
   gboolean b_current =
      fileops_files_include_current(p_win->p_fileops, p_files);
   /* A single target that left the folder behind a prompt (the captured
    * mark was pruned, the folder replaced): nothing to delete and nothing
    * to ask about. Checked BEFORE the confirm -- asking "Delete x.jpg?"
    * for a file that is gone was the fo4 confirm's own regression. */
   if (p_files->next == NULL && !fileops_target_still_in_folder(
                                   p_win->p_fileops, G_FILE(p_files->data))) {
      _show_status(p_win, "Nothing deleted \u2014 the file is gone");
      return;
   }
   if (p_files->next != NULL || !b_current) {
      delete_confirm_ask(p_win->p_delete_confirm, p_files, !b_current);
      return;
   }
   _do_delete_files(p_win, p_files);
}

static gboolean
_proceed_delete(gpointer p_data) {
   _FilesCtx *p_ctx = (_FilesCtx *)p_data;
   _do_delete_now(p_ctx->p_win, p_ctx->p_files);
   return (G_SOURCE_REMOVE);
}

/* `D`: permanently delete the marked set (else the current file), then
 * advance -- see _do_delete_now for the >1-mark confirm dialog. If an unsaved
 * (GEGL) enhance preview is active, prompts Save/Discard/Cancel first;
 * deletion proceeds only after that resolves.
 *
 * The WHOLE target set -- including the marks-vs-current decision itself --
 * is captured HERE, at key-press time (round 4, finding p). Capturing only
 * the current file, as round 3 did, left that decision to be re-derived once
 * the prompt was answered, against a mark set the folder monitor can prune in
 * the meantime. */
static void
_action_delete(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   GList *p_targets = _capture_targets(p_win);
   if (p_targets == NULL) {
      /* Like `d` there: a folder cell is no image, and says so. */
      if (_folder_cell_selected(p_win)) {
         _show_status(p_win, "Select an image to delete");
      }
      return;
   }
   save_gate_maybe_save_then(p_win->p_save_gate, _proceed_delete,
                             _files_ctx_new(p_win, p_targets), _files_ctx_free);
}

/* `u`: undo the last destructive action that can still be undone
 * (decision P: one unified undo). Which one that is -- the trash batches
 * binned since the last move, then that move, then the older trash batches
 * -- is the Undo coordinator's and the engines' business (undo.c, trash.c,
 * mover.c; fileops_undo asks them): repeated `u` walks back through the
 * trash batches, the move is one level deep. Reopening a folder resets
 * both engines' undo state and the coordinator's record together
 * (ggaze_window_open clears p_trash and calls mover_clear_last +
 * undo_reset), so nothing from a folder the user is no longer looking at
 * is ever undone. */
static void
_action_undo(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   fileops_undo(p_win->p_fileops);
}

/* Leave the grid for the large view on the highlighted cell (what `t` and,
 * since wb2, the c / r / [ / ] keys do from the grid): sync navigator.current
 * to the highlighted cell first so the large view opens the selected image.
 * Since tu0 that sync goes through _grid_select_gate, and its return value is
 * meaningful (round 2, finding c): TRUE means current really moved, in which
 * case _nav_changed_cb has ALREADY run _load_current and repeating it here
 * would only be a redundant second paint. FALSE means either a no-op (the
 * highlighted cell is already current) or that a dirty enhance preview
 * deferred the change behind the Save/Discard/Cancel prompt -- then nothing
 * loaded it, so load it here; _show_texture keeps an unanswered preview on
 * screen. */
static void
_enter_large_from_grid(GgazeWindow *p_win) {
   gboolean b_moved =
      p_win->p_grid != NULL && ggaze_grid_sync_current(p_win->p_grid);
   _set_view(p_win, GGAZE_VIEW_LARGE);
   if (!b_moved ||
       navigator_is_video_file(navigator_get_current(p_win->p_nav))) {
      _load_current(p_win);
   }
}

static void
_action_toggle_view(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   if (_get_view(p_win) == GGAZE_VIEW_LARGE) {
      _slideshow_stop(p_win, "Slideshow stopped");
      _set_view(p_win, GGAZE_VIEW_GRID);
      return;
   }
   if (_get_view(p_win) == GGAZE_VIEW_EMPTY || !_has_image_to_show(p_win)) {
      return; /* nothing to show large */
   }
   _enter_large_from_grid(p_win);
}

static void
_set_compact_grid(GgazeWindow *p_win, gboolean b_compact) {
   p_win->b_compact_grid = b_compact;
   if (p_win->p_grid != NULL) {
      ggaze_grid_set_compact(p_win->p_grid, b_compact);
   }
}

static void
_action_compact_grid(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_get_view(p_win) == GGAZE_VIEW_LARGE) {
      _action_toggle_view(p_a, p_v, p_data);
   }
   _set_compact_grid(p_win, !p_win->b_compact_grid);
   if (p_win->p_settings != NULL) {
      settings_set_compact_grid(p_win->p_settings, p_win->b_compact_grid);
   }
}

/* Both v and V target the highlighted image. A folder cell has no file,
 * but falling back to navigator.current there would mark another image. */
static GFile *
_mark_target(GgazeWindow *p_win) {
   if (_folder_cell_selected(p_win)) {
      return (NULL);
   }
   if (_get_view(p_win) == GGAZE_VIEW_GRID && p_win->p_grid != NULL) {
      GFile *p_file = ggaze_grid_get_selected_file(p_win->p_grid);
      if (p_file != NULL) {
         return (p_file);
      }
   }
   return (navigator_get_current(p_win->p_nav));
}

/* Say what `v` just did, where the grid's badge is not there to show it:
 * in the large view the only sign was a count in the title, and in
 * fullscreen (no header) there was none at all. */
static void
_say_mark_toggled(GgazeWindow *p_win, GFile *p_file) {
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      return;
   }
   char *c_name = pathutil_display_basename(p_file);
   char *c_msg  = g_strdup_printf(
      "%s %s \u2014 %u marked",
      navigator_is_marked(p_win->p_nav, p_file) ? "Marked" : "Unmarked", c_name,
      navigator_get_mark_count(p_win->p_nav));
   _show_status(p_win, c_msg);
   g_free(c_msg);
   g_free(c_name);
}

/* In marked-only mode unmarking can navigate away. Keep the chosen file
 * through the save dialog and the synchronous removal of its grid cell. */
static gboolean
_proceed_unmark(gpointer p_data) {
   _FileCtx  *p_ctx = p_data;
   Navigator *p_nav = p_ctx->p_win->p_nav;
   if (p_nav != NULL && navigator_is_marked(p_nav, p_ctx->p_file)) {
      navigator_toggle_mark(p_nav, p_ctx->p_file);
      _say_mark_toggled(p_ctx->p_win, p_ctx->p_file);
   }
   return (G_SOURCE_REMOVE);
}

static void
_action_mark(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_nav == NULL) {
      return;
   }
   GFile *p_target = _mark_target(p_win);
   if (p_target == NULL) {
      return;
   }
   if (_get_view(p_win) == GGAZE_VIEW_GRID && p_win->p_grid != NULL &&
       ggaze_grid_keep_selection(p_win->p_grid)) {
      _show_status(p_win, "Selection kept");
      return;
   }
   if (navigator_get_marked_only(p_win->p_nav)) {
      _FileCtx *p_ctx = _file_ctx_new(p_win, p_target, NULL);
      GFile    *p_cur = navigator_get_current(p_win->p_nav);
      if (p_cur != NULL && g_file_equal(p_cur, p_target)) {
         save_gate_maybe_save_then(p_win->p_save_gate, _proceed_unmark, p_ctx,
                                   _file_ctx_free);
      } else {
         _proceed_unmark(p_ctx);
         _file_ctx_free(p_ctx);
      }
      return;
   }
   navigator_toggle_mark(p_win->p_nav, p_target);
   if (p_win->p_grid != NULL) {
      ggaze_grid_update_mark_badge(p_win->p_grid, p_target);
   }
   _update_header(p_win);
   _say_mark_toggled(p_win, p_target);
}

static gboolean
_show_marked_only(gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   navigator_set_marked_only(p_win->p_nav, TRUE);
   _show_status(p_win, hints_enabled() ? "Marked only — Ctrl+m to show all"
                                       : "Marked only");
   return (G_SOURCE_REMOVE);
}

static void
_action_marked_only(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win) || _modal_dialog_outstanding(p_win)) {
      return;
   }
   _stop_slideshow_for_nav(p_win);
   Navigator *p_nav = p_win->p_nav;
   GFile     *p_cur = navigator_get_current(p_nav);
   if (navigator_get_marked_only(p_nav)) {
      navigator_set_marked_only(p_nav, FALSE);
      _show_status(p_win, "Marked-only filter cleared");
   } else if (navigator_get_mark_count(p_nav) == 0) {
      _show_status(p_win, !hints_enabled() ? "Mark images first"
                                           : "Mark images with v first");
   } else if (p_cur != NULL && !navigator_is_marked(p_nav, p_cur)) {
      save_gate_maybe_save_then(p_win->p_save_gate, _show_marked_only, p_win,
                                NULL);
   } else {
      _show_marked_only(p_win);
   }
}

static void
_action_clear_marks(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win) || _modal_dialog_outstanding(p_win)) {
      return;
   }
   Navigator *p_nav = p_win->p_nav;
   /* Expand the listing before dropping the marks. Otherwise the current
    * image (and a possible unsaved preview) would leave the listing. */
   if (navigator_get_marked_only(p_nav)) {
      navigator_set_marked_only(p_nav, FALSE);
   }
   guint u_count = navigator_get_mark_count(p_nav);
   char *c_msg   = g_strdup_printf(
      "Cleared %u mark%s%s", u_count, u_count == 1 ? "" : "s",
      hints_enabled() ? " (Backspace goes back and keeps marks)" : "");
   navigator_clear_marks(p_nav);
   _show_status(p_win, c_msg);
   g_free(c_msg);
}

static void
_action_mark_all(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_nav == NULL) {
      return;
   }
   navigator_mark_all(p_win->p_nav); /* emits "changed" -> grid refresh */
   _update_header(p_win);
}

/* `V` range-mark: mark every file from the last `v`-toggled mark (the anchor)
 * to the highlighted grid cell / current large-view image, inclusive. No-op
 * if no mark has been toggled on yet (no anchor). Emits "changed" so grid
 * badges and the header mark count refresh. */
static void
_action_mark_range(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_nav == NULL) {
      return;
   }
   GFile *p_anchor = navigator_get_last_mark(p_win->p_nav);
   if (p_anchor == NULL) {
      /* A range needs a start; saying nothing read as a dead key. */
      _show_status(p_win, !hints_enabled() ? "Mark a starting image first"
                                           : "Mark a start with v first");
      return;
   }
   GFile *p_target = _mark_target(p_win);
   if (p_target == NULL) {
      return;
   }
   navigator_mark_range(p_win->p_nav, p_anchor, p_target);
   _update_header(p_win);
}

/* The resolution of a scaled-down texture on screen, in percent of the
 * image it stands for (logical-size.h), or 0 for a full-resolution one. */
static gint
_preview_percent(GdkTexture *p_tex) {
   gint i_lw = 0;
   if (p_tex == NULL) {
      return (0);
   }
   logical_size_get(p_tex, &i_lw, NULL);
   gint i_pw = gdk_texture_get_width(p_tex);
   if (i_pw >= i_lw || i_lw <= 0) {
      return (0);
   }
   return (CLAMP((gint)(100.0 * i_pw / i_lw + 0.5), 1, 99));
}

/* What win.copy says it copied from the view (no marks): the texture on
 * screen as it is. The live enhance preview is scaled down (8l2), so its
 * pixels -- or, under hold-Space, the original at the preview's size --
 * are what lands on the clipboard; the status line says so, with the size,
 * so a user expecting the full-resolution edit is never misled silently. */
static char *
_copied_text(GgazeWindow *p_win, GdkTexture *p_tex) {
   if (_preview_percent(p_tex) == 0) {
      return (g_strdup("Copied image"));
   }
   gint     i_w    = gdk_texture_get_width(p_tex);
   gint     i_h    = gdk_texture_get_height(p_tex);
   gboolean b_hold = FALSE;
#if GGAZE_HAVE_GEGL
   b_hold = enhance_ctrl_is_hold_original(p_win->p_enhance_ctrl);
#else
   (void)p_win;
#endif
   if (b_hold) {
      return (
         g_strdup_printf("Copied original preview (%d\u00d7%d)", i_w, i_h));
   }
   return (g_strdup_printf("Copied edited preview (%d×%d)%s", i_w, i_h,
                           hints_enabled() ? " — s saves full size" : ""));
}

/* win.copy (Ctrl+c): put the current picture on the clipboard. With marks,
 * copy the marked files as text/uri-list (+ text/plain) so file managers and
 * file-aware apps can paste them. With no marks, copy the DISPLAYED image
 * pixels as image/png — the viewer's current texture, which is the enhanced
 * preview when an enhance preset is active, else the original (docs/ui-and-
 * interactions.md "Copy to clipboard"). The texture is already decoded, so the
 * PNG encode (gdk_texture_save_to_png_bytes) runs synchronously and is fast
 * enough not to block the UI on a re-decode. The preview is the scaled-down
 * one the view shows (8l2), and the status line says so with its size
 * (_copied_text); `s` is what writes the edit at full size. The viewer only
 * ever holds the texture for navigator.current (last-write-wins
 * invariant), so copying it is tied to the current load by construction.
 * The decision is factored into ggaze_window_get_copy_provider so it can
 * be tested without driving the (display-backend-dependent) system
 * clipboard. */
static void
_action_copy(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow        *p_win  = GGAZE_WINDOW(p_data);
   GdkContentProvider *p_prov = ggaze_window_get_copy_provider(p_win);
   if (p_prov == NULL) {
      _show_status(p_win, "Nothing to copy");
      return;
   }
   GdkClipboard *p_clip = gtk_widget_get_clipboard(GTK_WIDGET(p_win));
   gdk_clipboard_set_content(p_clip, p_prov);
   g_object_unref(p_prov);
   guint u_marks =
      (p_win->p_nav != NULL) ? navigator_get_mark_count(p_win->p_nav) : 0;
   if (u_marks > 0) {
      char *c_msg =
         g_strdup_printf("Copied %u image%s", u_marks, u_marks == 1 ? "" : "s");
      _show_status(p_win, c_msg);
      g_free(c_msg);
   } else if (navigator_is_video_file(navigator_get_current(p_win->p_nav))) {
      _show_status(p_win, "Copied video file");
   } else {
      char *c_msg = _copied_text(
         p_win, ggaze_viewer_get_texture(GGAZE_VIEWER(p_win->p_viewer)));
      _show_status(p_win, c_msg);
      g_free(c_msg);
   }
}

static void
_close_help(GgazeWindow *p_win) {
   GtkWidget *p_help = g_steal_pointer(&p_win->p_help_overlay);
   gtk_overlay_remove_overlay(GTK_OVERLAY(p_win->p_overlay), p_help);
   _pause_shortcuts(p_win, FALSE);
   _focus_current_view(p_win);
}

static void
_action_toggle_hints(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   hints_toggle();
   _show_status(GGAZE_WINDOW(p_data),
                hints_enabled() ? "Keyboard hints on" : "Keyboard hints off");
}

static void
_action_shortcuts(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_help_overlay != NULL) {
      _close_help(p_win);
      return;
   }
   if (gtk_window_is_fullscreen(GTK_WINDOW(p_win))) {
      /* A second toplevel can switch desktops or drop fullscreen.
       * Keep the photo in place behind the searchable shortcuts. */
      _slideshow_stop(p_win, NULL);
      _pause_shortcuts(p_win, TRUE);
      p_win->p_help_overlay = shortcuts_build_help_overlay();
      gtk_overlay_add_overlay(GTK_OVERLAY(p_win->p_overlay),
                              p_win->p_help_overlay);
      return;
   }
   GtkWindow *p_w = shortcuts_build_help(GTK_WINDOW(p_win));
   gtk_window_present(p_w);
}

/* About (F2): name, version, what it is, where it lives.
 * The strings repeat data/org.buetow.ggaze.metainfo.xml, which is what a
 * software centre shows. */
static void
_action_about(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   AdwDialog *p_about =
      adw_alert_dialog_new("ggaze " GGAZE_VERSION,
                           "Fast native image viewer for culling camera shoots"
                           "\nGNU GPL version 3 or later");
   GtkWidget *p_links = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
   gtk_widget_set_halign(p_links, GTK_ALIGN_CENTER);
   GtkWidget *p_site = gtk_link_button_new_with_label(
      "https://codeberg.org/snonux/ggaze",
      hints_enabled() ? "_Website (Alt+w)" : "_Website");
   GtkWidget *p_license = gtk_link_button_new_with_label(
      "https://www.gnu.org/licenses/gpl-3.0.html",
      hints_enabled() ? "_License (Alt+l)" : "_License");
   gtk_button_set_use_underline(GTK_BUTTON(p_site), TRUE);
   gtk_button_set_use_underline(GTK_BUTTON(p_license), TRUE);
   gtk_box_append(GTK_BOX(p_links), p_site);
   gtk_box_append(GTK_BOX(p_links), p_license);
   AdwAlertDialog *p_alert = ADW_ALERT_DIALOG(p_about);
   adw_alert_dialog_set_extra_child(p_alert, p_links);
   adw_alert_dialog_add_response(p_alert, "close",
                                 hints_enabled() ? "Close (Esc)" : "Close");
   adw_alert_dialog_set_default_response(p_alert, "close");
   adw_alert_dialog_set_close_response(p_alert, "close");
   adw_dialog_present(p_about, GTK_WIDGET(p_data));
}

/* TRUE iff p_items has something to choose from. Otherwise say so on the
 * status line -- c_what is "external programs", "scripts", "destinations"
 * -- and where to add some. No chooser comes up for an empty list: it used
 * to show just this hint and then swallowed `,`, the key the hint names. */
static gboolean
_have_choices(GgazeWindow *p_win, const GPtrArray *p_items,
              const char *c_what) {
   if (p_items != NULL && p_items->len > 0) {
      return (TRUE);
   }
   char *c_msg = g_strdup_printf(
      "No %s configured%s", c_what,
      hints_enabled() ? " — press , to add some in Preferences" : "");
   _show_status(p_win, c_msg);
   g_free(c_msg);
   return (FALSE);
}

/* Tell the grid what a removed image's placeholder says: the key comes
 * from the key table, like every other key the UI prints (the grid knows
 * no binding). */
static void
_set_grid_removed_hint(GgazeWindow *p_win) {
   char *c_keys = shortcuts_keys_for_action("win.refresh");
   char *c_hint = g_strdup_printf("Press %s\nto refresh",
                                  (c_keys != NULL) ? c_keys : "Ctrl+r");
   ggaze_grid_set_removed_hint(p_win->p_grid,
                               hints_enabled() ? c_hint : "Removed");
   g_free(c_hint);
   g_free(c_keys);
}

/* Apply a thumbnail size (clamped to 64-512) to the grid and persist it, so
 * +/- in the grid survive a restart as the schema promises. The
 * changed::thumbnail-size handler compares against i_grid_size, so writing
 * the value we already applied does not bounce. */
static void
_set_grid_size(GgazeWindow *p_win, int i_size) {
   int i_sz =
      CLAMP(i_size, SETTINGS_THUMBNAIL_SIZE_MIN, SETTINGS_THUMBNAIL_SIZE_MAX);

   p_win->i_grid_size = i_sz;
   if (p_win->p_grid != NULL) {
      ggaze_grid_set_thumbnail_size(p_win->p_grid, i_sz);
   }
   if (p_win->p_settings != NULL &&
       settings_get_thumbnail_size(p_win->p_settings) != i_sz) {
      settings_set_thumbnail_size(p_win->p_settings, i_sz);
   }
}

static void
_action_loupe(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
#if GGAZE_HAVE_GEGL
   if (tool_ctrl_get_tool(p_win->p_tool_ctrl) != GGAZE_TOOL_NONE) {
      _show_status(p_win, "Finish the tool before using the loupe");
      return;
   }
#endif
   if (_get_view(p_win) == GGAZE_VIEW_GRID && p_win->p_grid != NULL &&
       ggaze_grid_get_selected_folder(p_win->p_grid) == NULL) {
      _action_enter_large(p_a, p_v, p_data);
   }
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      _show_status(p_win, "Select a photo to magnify");
      return;
   }
   GgazeViewer *p_viewer = GGAZE_VIEWER(p_win->p_viewer);
   const char  *c_name   = g_action_get_name(G_ACTION(p_a));
   if (!ggaze_viewer_loupe_position(p_viewer, NULL, NULL)) {
      ggaze_viewer_set_loupe(p_viewer, TRUE);
#if GGAZE_HAVE_GEGL
      enhance_ctrl_refine_preview(p_win->p_enhance_ctrl);
#endif
      if (hints_enabled()) {
         _show_status(p_win, "Loupe · drag to move · +/− zoom · "
                             "Alt+[ / Alt+] resize · z closes");
      }
   } else if (g_str_equal(c_name, "loupe")) {
      ggaze_viewer_set_loupe(p_viewer, FALSE);
      return;
   }
   int i_size = g_str_equal(c_name, "loupe-larger") -
                g_str_equal(c_name, "loupe-smaller");
   if (i_size != 0) {
      ggaze_viewer_adjust_loupe(p_viewer, 0, i_size);
      return;
   }
   int i_x =
      g_str_equal(c_name, "loupe-right") - g_str_equal(c_name, "loupe-left");
   int i_y =
      g_str_equal(c_name, "loupe-down") - g_str_equal(c_name, "loupe-up");
   ggaze_viewer_move_loupe(p_viewer, 12 * i_x, 12 * i_y);
}

static void
_action_zoom(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win    = GGAZE_WINDOW(p_data);
   GgazeViewer *p_viewer = GGAZE_VIEWER(p_win->p_viewer);
   int          i_step =
      g_str_equal(g_action_get_name(G_ACTION(p_a)), "zoom-in") ? 1 : -1;
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      _set_grid_size(p_win, p_win->i_grid_size + i_step * 32);
   } else if (ggaze_viewer_loupe_position(p_viewer, NULL, NULL)) {
      ggaze_viewer_adjust_loupe(p_viewer, i_step, 0);
   } else if (i_step > 0) {
      ggaze_viewer_zoom_in(p_viewer);
   } else {
      ggaze_viewer_zoom_out(p_viewer);
   }
}

/* `0`: toggle fit / 100% in the large view; reset the thumbnail size to the
 * default in the grid. That is ALL it does: it used to also drop the whole
 * edit while the panel was open (and be the crop tool's free-aspect key),
 * so one key meant zoom, "throw my work away" and a crop setting depending
 * on what was on screen (6i2). Reverting is x now. */
static void
_action_zoom_reset(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_get_view(p_win) == GGAZE_VIEW_LARGE) {
      ggaze_viewer_toggle_fit_100(GGAZE_VIEWER(p_win->p_viewer));
   } else {
      _set_grid_size(p_win, 128);
   }
}

/* --- M4: fullscreen / slideshow / info / back --------------------------- */

static void
_action_fullscreen(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   /* Ask the window, not a private flag: a compositor-side toggle would
    * otherwise desync the two. */
   if (gtk_window_is_fullscreen(GTK_WINDOW(p_win))) {
      gtk_window_unfullscreen(GTK_WINDOW(p_win));
   } else {
      gtk_window_fullscreen(GTK_WINDOW(p_win));
   }
}

/* Start the slideshow: the continuation of _action_slideshow, run once an
 * unsaved edit has been dealt with. */
static gboolean
_proceed_slideshow_start(gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->u_slideshow != 0 || !_has_image_to_show(p_win)) {
      return (G_SOURCE_REMOVE);
   }
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      /* A slideshow is a large-view thing: enter it on the current image
       * instead of making the grid highlight jump every few seconds. */
      if (p_win->p_grid != NULL) {
         ggaze_grid_sync_current(p_win->p_grid);
      }
      _set_view(p_win, GGAZE_VIEW_LARGE);
      _load_current(p_win);
   }
   /* Within SETTINGS_SLIDESHOW_DELAY_MIN..MAX by the schema's <range>
    * (an hour at most), so the millisecond count below fits a guint. Only
    * the low end used to be checked, here, and a huge stored delay
    * overflowed the cast. */
   gdouble d_delay = 3.0;
   if (p_win->p_settings != NULL) {
      d_delay = settings_get_slideshow_delay(p_win->p_settings);
   }
   p_win->u_slideshow =
      g_timeout_add((guint)(d_delay * 1000.0), _slideshow_tick, p_win);
   /* %g: a 2.5 s delay is "2.5 s", which %.0f printed as "2s". */
   char *c_msg =
      g_strdup_printf("Slideshow started (%g s)%s", d_delay,
                      hints_enabled() ? " — Shift+s or Esc to stop" : "");
   _show_status(p_win, c_msg);
   g_free(c_msg);
   return (G_SOURCE_REMOVE);
}

/* `S` / F5 / the header button. Stopping is immediate. STARTING goes
 * through the save gate: over an unsaved edit it asks Save / Discard /
 * Cancel like every other way of leaving the image. It used to start at
 * once, and the first tick threw the edit and its undo history away --
 * Shift+s is one slip from `s`, "save". (The auto-advance of a
 * RUNNING slideshow still discards silently: nobody is there to answer.) */
static void
_action_slideshow(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->u_slideshow != 0) {
      _slideshow_stop(p_win, "Slideshow stopped");
      return;
   }
   if (!_require_folder(p_win) || !_has_image_to_show(p_win)) {
      return;
   }
   save_gate_maybe_save_then(p_win->p_save_gate, _proceed_slideshow_start,
                             p_win, NULL);
}

static void
_action_info(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _show_info(GGAZE_WINDOW(p_data));
}

/* Esc takes one step back, stopping at the folder opened.
 * Esc NEVER discards an edit (6i2). It used to, one press after closing
 * the panel, with no prompt -- the most common "back out" key silently
 * threw work away. Now the edit survives every Esc: dropping it is x
 * (explicit, in large view), and moving away or quitting still goes
 * through the Save/Discard/Cancel gate. */
#if GGAZE_HAVE_GEGL
/* The edit-side steps of Esc, in order: cancel a tool, close the panel.
 * TRUE iff one of them was the step taken. Split out of _action_back to
 * keep both under the 50-line limit. */
static gboolean
_back_enhance_step(GgazeWindow *p_win) {
   /* A tool overlay is the most transient thing on screen, so Esc leaves it
    * first (a real key press never gets here -- the tool answers Esc
    * through the edit-key router -- but the action path covers tests and
    * the menu). */
   if (tool_ctrl_get_tool(p_win->p_tool_ctrl) != GGAZE_TOOL_NONE) {
      tool_ctrl_cancel(p_win->p_tool_ctrl);
      return (TRUE);
   }
   /* With the edit panel open, Esc closes it and keeps the edit -- and
    * says so when there is one, since the next Esc now goes on to the grid
    * rather than dropping it. Only while the panel is on screen: beside the
    * grid it is hidden (not closed, `t` brings it back), and closing an
    * invisible panel would read as an Esc that did nothing -- there Esc
    * goes straight on to the marks / parent-folder steps. */
   if (_get_view(p_win) == GGAZE_VIEW_LARGE &&
       enhance_ctrl_close(p_win->p_enhance_ctrl)) {
      if (enhance_ctrl_is_active(p_win->p_enhance_ctrl)) {
         _show_status(
            p_win,
            !hints_enabled()
               ? "Edit kept"
               : "Edit panel closed — the edit is kept "
                 "(s saves, Ctrl+Alt+s saves a copy, a reopens the panel)");
      }
      return (TRUE);
   }
   return (FALSE);
}
#endif

/* The transient view steps shared by Esc and large-view Backspace. Neither
 * path discards edits; only Esc goes on to clear marks. */
static gboolean
_back_view_step(GgazeWindow *p_win) {
   GgazeViewer *p_viewer = GGAZE_VIEWER(p_win->p_viewer);
   if (ggaze_viewer_loupe_position(p_viewer, NULL, NULL)) {
      ggaze_viewer_set_loupe(p_viewer, FALSE);
      return (TRUE);
   }
   if (p_win->u_slideshow != 0) {
      _slideshow_stop(p_win, "Slideshow stopped");
      return (TRUE);
   }
#if GGAZE_HAVE_GEGL
   if (_back_enhance_step(p_win)) {
      return (TRUE);
   }
#endif
   return (FALSE);
}

static void
_action_back(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_back_view_step(p_win)) {
      return;
   }
   /* A name filter still on, its prompt already closed: clear it before
    * marks. (While the prompt is open, Esc is the entry's own
    * stop-search and never reaches this action.) */
   if (_filter_clear_applied(p_win)) {
      return;
   }
   if (p_win->p_nav != NULL && navigator_get_marked_only(p_win->p_nav)) {
      _action_marked_only(NULL, NULL, p_win);
      return;
   }
   if (p_win->p_nav != NULL && navigator_get_mark_count(p_win->p_nav) > 0) {
      /* Not silently: a whole selection is gone with one key. Backspace is
       * the way back that keeps it, so say that too. */
      _action_clear_marks(NULL, NULL, p_win);
      return;
   }
   if (_get_view(p_win) == GGAZE_VIEW_LARGE) {
      _set_view(p_win, GGAZE_VIEW_GRID);
      return;
   }
   _action_parent_folder(p_a, p_v, p_data);
}

/* The edit panel's selection / strength actions (8i2), one row each: j / k
 * move the selection (i_select), h / l tune the selected preset (i_steps;
 * Shift five steps), Enter toggles it (both 0). Their keys are the panel
 * rows of shortcuts.c's table. */
static const struct {
   const char *c_name;
   gint        i_select;
   gint        i_steps;
} _PANEL_OPS[] = {
   {"edit-select-next", 1, 0},     {"edit-select-prev", -1, 0},
   {"edit-toggle-selected", 0, 0}, {"edit-strength-down", 0, -1},
   {"edit-strength-up", 0, 1},     {"edit-strength-down-5", 0, -5},
   {"edit-strength-up-5", 0, 5},
};

/* --- Enhance controller host ops + action routing ----------------------- *
 * The GgazeWindow forwards only the a/s/digit/Space actions and a few
 * choke-point queries to the EnhanceCtrl (see enhance-ctrl.h); these ops are
 * the controller's view back into the window -- the texture/view display,
 * the status line, the current-file/texturecache getters, the side-panel
 * slot, and the navigator flag. The GEGL build wires them into _ENHANCE_OPS
 * and creates the controller in _init_enhance_state; the non-GEGL build has
 * no controller (p_enhance_ctrl stays NULL) and the actions/public API below
 * are stubs. */
#if GGAZE_HAVE_GEGL
/* The controller's own textures (its render, the original it re-shows
 * under Space) teach it nothing about the original: never "decoded". */
static void
_ec_show_texture(gpointer p_host, GdkTexture *p_tex) {
   _show_texture(GGAZE_WINDOW(p_host), p_tex, FALSE);
}

static void
_ec_update_header(gpointer p_host) {
   _update_header(GGAZE_WINDOW(p_host));
}

static void
_ec_show_status(gpointer p_host, const char *c_msg) {
   _show_status(GGAZE_WINDOW(p_host), c_msg);
}

static void
_ec_load_current(gpointer p_host) {
   _load_current(GGAZE_WINDOW(p_host));
}

static GFile *
_ec_current_file(gpointer p_host) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   return (p_win->p_nav != NULL ? navigator_get_current(p_win->p_nav) : NULL);
}

static GdkTexture *
_ec_cached_texture(gpointer p_host, GFile *p_file) {
   return (viewload_get_cached(GGAZE_WINDOW(p_host)->p_viewload, p_file));
}

static void
_ec_ensure_large_view(gpointer p_host) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      _set_view(p_win, GGAZE_VIEW_LARGE);
   }
}

static GtkWidget *
_ec_panel_slot(gpointer p_host) {
   return (GGAZE_WINDOW(p_host)->p_side_slot);
}

static gboolean
_ec_has_navigator(gpointer p_host) {
   return (GGAZE_WINDOW(p_host)->p_nav != NULL);
}

/* The tool controller is created after the enhance controller
 * (_init_tool_state needs the viewer) and freed before it, so it may be
 * NULL at either end of the window's life. */
static void
_ec_abandon_tool(gpointer p_host) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (p_win->p_tool_ctrl != NULL) {
      tool_ctrl_discarded(p_win->p_tool_ctrl);
   }
}

static void
_ec_original_changed(gpointer p_host) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (p_win->p_tool_ctrl != NULL) {
      tool_ctrl_original_changed(p_win->p_tool_ctrl);
   }
}

/* The panel opened or closed, or a tool started or ended (both
 * controllers' mode_changed op): the hint bar follows. */
static void
_ec_mode_changed(gpointer p_host) {
   _sync_edit_mode(GGAZE_WINDOW(p_host));
}

static void
_on_loupe_zoom_changed(GgazeViewer *p_viewer, gpointer p_data) {
   (void)p_viewer;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!p_win->b_disposed) {
      enhance_ctrl_refine_preview(p_win->p_enhance_ctrl);
   }
}

/* The large view's size and device scale: what the preview source is
 * scaled for (8l2). 0 x 0 while the viewer has no allocation yet (the
 * controller assumes a default view then). */
static void
_ec_get_view(gpointer p_host, gint *p_w, gint *p_h, gint *p_scale) {
   GtkWidget *p_viewer = GGAZE_WINDOW(p_host)->p_viewer;
   *p_w                = gtk_widget_get_width(p_viewer);
   *p_h                = gtk_widget_get_height(p_viewer);
   *p_scale            = gtk_widget_get_scale_factor(p_viewer);
   if (ggaze_viewer_loupe_position(GGAZE_VIEWER(p_viewer), NULL, NULL)) {
      *p_scale *= ggaze_viewer_get_loupe_zoom(GGAZE_VIEWER(p_viewer));
   }
}

/* A preview render has been pending for a while: the pill over the view
 * says so (and goes when it lands, fails or is superseded). */
static void
_ec_show_busy(gpointer p_host, gboolean b_busy) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (p_win->p_busy != NULL) {
      gtk_widget_set_visible(p_win->p_busy, b_busy);
   }
}

static const EnhanceUIHostOps _ENHANCE_OPS = {
   .show_texture       = _ec_show_texture,
   .update_header      = _ec_update_header,
   .show_status        = _ec_show_status,
   .load_current       = _ec_load_current,
   .ensure_large_view  = _ec_ensure_large_view,
   .get_current_file   = _ec_current_file,
   .get_cached_texture = _ec_cached_texture,
   .panel_slot         = _ec_panel_slot,
   .has_navigator      = _ec_has_navigator,
   .abandon_tool       = _ec_abandon_tool,
   .original_changed   = _ec_original_changed,
   .mode_changed       = _ec_mode_changed,
   .get_view           = _ec_get_view,
   .show_busy          = _ec_show_busy,
};

/* win.enhance (key 'a', the panel's close button, the menu): open the side
 * panel beside the large view (with a preview thumbnail per preset card, or
 * label-only cards when Preferences turns thumbnails off), or close it.
 * Card clicks and hotkeys keep it open so several layered presets can be
 * compared. The widget orchestration lives in the EnhanceCtrl; this just
 * routes the action -- and never lets a tool outlive the panel: closing it
 * under the crop / straighten tool cancels the tool first (as Esc would),
 * or the tool's keys stayed live with no panel, Save or Revert on screen.
 * A real `a` press under a tool never gets here (the tool answers it:
 * aspect / auto-crop); the close button and the menu do. */
static void
_action_enhance(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   if (enhance_ctrl_is_open(p_win->p_enhance_ctrl) &&
       _get_view(p_win) != GGAZE_VIEW_LARGE) {
      /* The panel is only hidden with the grid. `a` means "the edit
       * panel", so show it (as `t` would) rather than close it unseen. */
      _enter_large_from_grid(p_win);
      return;
   }
   if (enhance_ctrl_is_open(p_win->p_enhance_ctrl) &&
       tool_ctrl_get_tool(p_win->p_tool_ctrl) != GGAZE_TOOL_NONE) {
      tool_ctrl_cancel(p_win->p_tool_ctrl);
   }
   gboolean b_thumbnails =
      p_win->p_settings != NULL &&
      settings_get_enhance_preview_thumbnails(p_win->p_settings);
   enhance_ctrl_toggle_open(p_win->p_enhance_ctrl, b_thumbnails);
}

/* Open the edit panel if it is closed (c / r / [ / ] do, before they act:
 * every edit happens with the panel -- its keys, its Save and its Revert --
 * in view, 6i2). Never closes it. */
static void
_ensure_panel_open(GgazeWindow *p_win) {
   if (!enhance_ctrl_is_open(p_win->p_enhance_ctrl)) {
      _action_enhance(NULL, NULL, p_win);
   }
}

/* x targets the visible photo even when its edit panel is closed.
 * Never discard an edit hidden behind the grid. */
static void
_action_edit_revert(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      _show_status(p_win, !hints_enabled()
                             ? "Open the image to revert edits"
                             : "x reverts edits in the large view — open the "
                               "image first (Enter or t)");
      return;
   }
   if (!enhance_ctrl_is_active(p_win->p_enhance_ctrl)) {
      if (enhance_ctrl_restore_reverted(p_win->p_enhance_ctrl)) {
         _show_status(p_win, hints_enabled() ? "Restored edits (x to revert)"
                                             : "Restored edits");
      } else {
         _show_status(p_win, "Nothing to revert — this is the original");
      }
      return;
   }
   /* Ends a tool first. Offer restore only when the revert was recorded: a
    * straighten tool's live, unapplied angle goes without a step. */
   if (enhance_ctrl_revert_all(p_win->p_enhance_ctrl)) {
      _show_status(p_win, hints_enabled()
                             ? "Reverted to original (x to restore)"
                             : "Reverted to original");
   } else {
      _show_status(p_win, "Reverted — the original is back");
   }
}

/* Where win.edit-undo / win.edit-redo may act, else a status line saying
 * why not. Edit history keys require the open panel in the large view
 * (a real u / Ctrl+z reaches these only there, edit-mode.c; the menu can
 * fire them anywhere). A tool is REFUSED rather than cancelled: the
 * natural reading of u under the crop / straighten tool is "take back my
 * last nudge", which the history does not hold -- cancelling the tool
 * instead would silently throw the laid-out rectangle or the levelled
 * angle away. Enter or Esc first, as for the quarter turns. */
static gboolean
_edit_history_ready(GgazeWindow *p_win) {
   if (!_require_folder(p_win)) {
      return (FALSE);
   }
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      _show_status(p_win, !hints_enabled()
                             ? "Open the image to undo edits"
                             : "u undoes edits in the large view — open the "
                               "image first (Enter or t)");
      return (FALSE);
   }
   if (!enhance_ctrl_is_open(p_win->p_enhance_ctrl)) {
      _show_status(p_win, !hints_enabled()
                             ? "Open the edit panel to undo edits"
                             : "u undoes edits in the edit panel — press a "
                               "to open it (outside it u undoes a trash or "
                               "move)");
      return (FALSE);
   }
   if (tool_ctrl_get_tool(p_win->p_tool_ctrl) != GGAZE_TOOL_NONE) {
      _show_status(p_win, !hints_enabled()
                             ? "Finish the current tool first"
                             : "Finish the current tool first (Enter applies, "
                               "Esc cancels)");
      return (FALSE);
   }
   return (TRUE);
}

/* win.edit-undo (`u` / Ctrl+z with the panel open, its Undo button, the
 * menu): put the state before the last edit step back. */
static void
_action_edit_undo(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_edit_history_ready(p_win)) {
      enhance_ctrl_undo(p_win->p_enhance_ctrl);
   }
}

/* win.edit-redo (`U` / Ctrl+Shift+Z with the panel open, its Redo button,
 * the menu): do the step undone last again. */
static void
_action_edit_redo(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_edit_history_ready(p_win)) {
      enhance_ctrl_redo(p_win->p_enhance_ctrl);
   }
}

/* win.enhance-N: toggle preset N on/off (layered), then re-apply
 * asynchronously. Its keys (1-8) are live only while the panel is open --
 * they are rows scoped to the panel's key mode, routed by edit-mode.c, not
 * global bindings -- so a digit with the panel closed does nothing; the
 * cards are its GUI. The preset index rides on the action as data
 * (_add_enhance_actions); nothing parses the action name. */
static void
_action_enhance_n(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   gint         i_idx =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(p_a), "ggaze-preset-idx"));
   if (!_require_folder(p_win)) {
      return;
   }
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      /* A stray digit in the grid used to yank the user into the large view
       * with a preset applied and a now-dirty preview. */
      _show_status(p_win, !hints_enabled()
                             ? "Open the highlighted image to edit it"
                             : "Edits apply in the large view \u2014 "
                               "press Enter on the highlighted image first");
      return;
   }
   enhance_ctrl_toggle_preset(p_win->p_enhance_ctrl, i_idx);
}

/* The edit panel's selection / strength actions (8i2): j / k move the
 * selected card, Enter toggles it, h / l lower / raise its strength one
 * step (Shift: five), turning it on -- the vi keys alone; the arrows stay
 * navigation and pan. Their keys are rows scoped to the panel's key mode
 * (edit-mode.c routes them only while it is open and on screen, and not
 * under a crop / straighten tool); fired any other way -- a script, a
 * future menu entry -- they only say where they work. */
static void
_action_panel_op(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   gsize        u_op =
      GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(p_a), "ggaze-panel-op"));
   if (!_require_folder(p_win)) {
      return;
   }
   if (_get_view(p_win) != GGAZE_VIEW_LARGE ||
       !enhance_ctrl_is_open(p_win->p_enhance_ctrl)) {
      _show_status(p_win, !hints_enabled()
                             ? "Open the edit panel to adjust presets"
                             : "Presets are picked and tuned in the edit panel "
                               "\u2014 press a in the large view");
      return;
   }
   if (_PANEL_OPS[u_op].i_select != 0) {
      enhance_ctrl_select_step(p_win->p_enhance_ctrl,
                               _PANEL_OPS[u_op].i_select);
   } else if (_PANEL_OPS[u_op].i_steps != 0) {
      enhance_ctrl_nudge_strength(p_win->p_enhance_ctrl,
                                  _PANEL_OPS[u_op].i_steps);
   } else {
      enhance_ctrl_toggle_selected(p_win->p_enhance_ctrl);
   }
}

/* Save As captures the photo, not just the window. A monitor can move
 * the cursor while the chooser is open, including over a pending gate. */
typedef struct {
   GgazeWindow      *p_win;
   GFile            *p_src;
   EnhanceSaveDoneFn fn_done;
   gpointer          p_data;
} SaveAsRequest;

static void
_save_as_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   SaveAsRequest *p_req = p_data;
   GgazeWindow   *p_win = p_req->p_win;
   GError        *p_err = NULL;
   GFile         *p_out =
      gtk_file_dialog_save_finish(GTK_FILE_DIALOG(p_src), p_res, &p_err);
   GFile *p_cur = p_win->b_disposed ? NULL : _ec_current_file(p_win);
   if (p_out != NULL && p_cur != NULL && g_file_equal(p_cur, p_req->p_src)) {
      enhance_ctrl_save_async(p_win->p_enhance_ctrl, p_out, p_req->fn_done,
                              p_req->p_data);
   } else {
      if (!p_win->b_disposed && p_out != NULL) {
         _show_status(p_win, "Photo changed — Save As cancelled");
      } else if (!p_win->b_disposed && p_err != NULL &&
                 !g_error_matches(p_err, GTK_DIALOG_ERROR,
                                  GTK_DIALOG_ERROR_DISMISSED)) {
         _show_status(p_win, p_err->message);
      }
      if (p_req->fn_done != NULL) {
         p_req->fn_done(FALSE, p_req->p_data);
      }
   }
   g_clear_error(&p_err);
   g_clear_object(&p_out);
   g_object_unref(p_req->p_src);
   g_object_unref(p_win);
   g_free(p_req);
}

static void
_save_photo(GgazeWindow *p_win, gboolean b_as, EnhanceSaveDoneFn fn_done,
            gpointer p_data) {
   EnhanceCtrl *p_ctrl = p_win->p_enhance_ctrl;
   GFile       *p_cur  = _ec_current_file(p_win);
   if (!enhance_ctrl_can_save(p_ctrl) || p_cur == NULL ||
       (!b_as && enhancer_can_replace(p_cur))) {
      enhance_ctrl_save_async(p_ctrl, NULL, fn_done, p_data);
      return;
   }
   SaveAsRequest *p_req = g_new0(SaveAsRequest, 1);
   p_req->p_win         = g_object_ref(p_win);
   p_req->p_src         = g_object_ref(p_cur);
   p_req->fn_done       = fn_done;
   p_req->p_data        = p_data;
   GtkFileDialog *p_dlg = gtk_file_dialog_new();
   gtk_file_dialog_set_title(p_dlg, "Save As — new JPEG, PNG or WebP");
   gtk_file_dialog_set_accept_label(p_dlg, "Save As");
   GFile *p_name = enhance_ctrl_save_suggestion(p_ctrl);
   if (p_name != NULL) {
      gtk_file_dialog_set_initial_file(p_dlg, p_name);
      g_object_unref(p_name);
   }
   gtk_file_dialog_save(p_dlg, GTK_WINDOW(p_win), NULL, _save_as_cb, p_req);
   g_object_unref(p_dlg);
}

static void
_action_enhance_save(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win) || _modal_dialog_outstanding(p_win)) {
      return;
   }
   gboolean b_as =
      g_str_equal(g_action_get_name(G_ACTION(p_a)), "enhance-save-as");
   _save_photo(p_win, b_as, NULL, NULL);
}

/* A batch can take the name shown under Save. Refresh once when the
 * user returns to the editor, including after stopping a partial batch. */
static void
_batch_unmapped(GtkWidget *p_dialog, gpointer p_data) {
   (void)p_dialog;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!p_win->b_disposed) {
      enhance_ctrl_refresh_save_target(p_win->p_enhance_ctrl);
   }
}

static void
_action_batch_export(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win) || _modal_dialog_outstanding(p_win)) {
      return;
   }
   gboolean b_raw = g_str_equal(g_action_get_name(G_ACTION(p_a)), "raw-export");
   if (!b_raw && enhance_ctrl_get_mask(p_win->p_enhance_ctrl) == 0) {
      _show_status(p_win, hints_enabled()
                             ? "Enable a preset in the edit panel (a) first"
                             : "Enable a preset in the edit panel first");
      return;
   }
   GList *p_files = _capture_targets(p_win);
   p_win->p_batch = batch_export_new(GTK_WINDOW(p_win), p_files,
                                     p_win->p_enhance_ctrl, b_raw);
   g_list_free_full(p_files, g_object_unref);
   if (p_win->p_batch == NULL) {
      _show_status(p_win, b_raw ? "Select a DNG or RAF to export as JPEG"
                                : "Select JPEG photos to enhance");
      return;
   }
   _stop_slideshow_for_nav(p_win);
   g_object_add_weak_pointer(G_OBJECT(p_win->p_batch),
                             (gpointer *)&p_win->p_batch);
   g_signal_connect_object(p_win->p_batch, "unmap", G_CALLBACK(_batch_unmapped),
                           p_win, 0);
   gtk_window_present(p_win->p_batch);
}

/* --- Tool controller host ops + the c / r / [ / ] actions ---------------- *
 * The crop and straighten tools (tool-ctrl.h) reach the window for the
 * viewer they draw on, the status line, the large view and the current
 * file; three of those are the enhance controller's ops verbatim. */
static GgazeViewer *
_tc_get_viewer(gpointer p_host) {
   return (GGAZE_VIEWER(GGAZE_WINDOW(p_host)->p_viewer));
}

static const ToolCtrlHostOps _TOOL_OPS = {
   .get_viewer        = _tc_get_viewer,
   .show_status       = _ec_show_status,
   .ensure_large_view = _ec_ensure_large_view,
   .get_current_file  = _ec_current_file,
   .mode_changed      = _ec_mode_changed,
};

/* The c / r / [ / ] keys work on the image on screen; in the grid that is
 * the highlighted cell, so first open it large the way `t` does -- and
 * then open the edit panel if it is closed, so the tool, its Save and its
 * Revert are on screen together. FALSE (the action stops) when no folder
 * is open or the large view could not be reached (an empty folder). */
static gboolean
_ready_for_tool(GgazeWindow *p_win) {
   if (!_require_folder(p_win) || !_has_image_to_show(p_win)) {
      return (FALSE);
   }
   if (_get_view(p_win) == GGAZE_VIEW_GRID) {
      _enter_large_from_grid(p_win);
   }
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      return (FALSE);
   }
   _ensure_panel_open(p_win);
   return (TRUE);
}

static void
_action_repeat_enhance(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_folder_cell_selected(p_win)) {
      _show_status(p_win, "Select a photo to repeat the last saved presets");
      return;
   }
   /* Synchronising the grid highlight can itself open a Save prompt. */
   if (_modal_dialog_outstanding(p_win) || !_ready_for_tool(p_win) ||
       _modal_dialog_outstanding(p_win) || !_edit_history_ready(p_win)) {
      return;
   }
   enhance_ctrl_repeat(p_win->p_enhance_ctrl);
}

/* win.crop (`c`): start the crop tool, or cancel it when it is active. */
static void
_action_crop(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_ready_for_tool(p_win)) {
      tool_ctrl_toggle_crop(p_win->p_tool_ctrl);
   }
}

/* win.straighten (`r`): start the straighten tool, or cancel it. */
static void
_action_straighten(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_ready_for_tool(p_win)) {
      tool_ctrl_toggle_straighten(p_win->p_tool_ctrl);
   }
}

/* `]` / `[`: one quarter turn, one-shot, on the live preview (repeat for
 * 180 / 270; the fourth is the original again). Refused while a tool is
 * laid out over the image, since the turn would move its rectangle. */
static void
_rotate_quarter(GgazeWindow *p_win, gint i_dir) {
   if (!_ready_for_tool(p_win)) {
      return;
   }
   if (tool_ctrl_get_tool(p_win->p_tool_ctrl) != GGAZE_TOOL_NONE) {
      _show_status(p_win, !hints_enabled()
                             ? "Finish the current tool first"
                             : "Finish the current tool first (Enter applies, "
                               "Esc cancels)");
      return;
   }
   enhance_ctrl_rotate_quarter(p_win->p_enhance_ctrl, i_dir);
}

static void
_action_rotate_cw(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _rotate_quarter(GGAZE_WINDOW(p_data), 1);
}

static void
_action_rotate_ccw(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _rotate_quarter(GGAZE_WINDOW(p_data), -1);
}

GgazeTool
ggaze_window_get_tool(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), GGAZE_TOOL_NONE);
   return (tool_ctrl_get_tool(p_win->p_tool_ctrl));
}

gboolean
ggaze_window_tool_key(GgazeWindow *p_win, guint u_keyval,
                      GdkModifierType e_state) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (tool_ctrl_key(p_win->p_tool_ctrl, u_keyval, e_state));
}

void
ggaze_window_tool_drag(GgazeWindow *p_win, GgazeViewerDragPhase e_phase,
                       gdouble d_x, gdouble d_y) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   tool_ctrl_drag(p_win->p_tool_ctrl, e_phase, d_x, d_y);
}

struct EnhanceCtrl *
ggaze_window_get_enhance_ctrl(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), NULL);
   return (p_win->p_enhance_ctrl);
}

gboolean
ggaze_window_enhance_is_settled(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), TRUE);
   return (enhance_ctrl_is_settled(p_win->p_enhance_ctrl));
}

gboolean
ggaze_window_enhance_busy_shown(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   gboolean b_ctrl = enhance_ctrl_is_busy_shown(p_win->p_enhance_ctrl);
   gboolean b_pill =
      p_win->p_busy != NULL && gtk_widget_get_visible(p_win->p_busy);
   return (b_ctrl && b_pill);
}

gboolean
ggaze_window_tool_crop_rect(GgazeWindow *p_win, CropRect *p_rect,
                            gint *p_base_w, gint *p_base_h) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (
      tool_ctrl_get_crop_rect(p_win->p_tool_ctrl, p_rect, p_base_w, p_base_h));
}

gboolean
ggaze_window_edit_key(GgazeWindow *p_win, guint u_keyval,
                      GdkModifierType e_state) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (p_win->p_edit_mode != NULL &&
           edit_mode_key(p_win->p_edit_mode, u_keyval, e_state));
}

GgazeKeyMode
ggaze_window_get_key_mode(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), GGAZE_KEY_MODE_NONE);
   if (_showing_video(p_win)) {
      return (GGAZE_KEY_MODE_VIDEO);
   }
   return (p_win->p_edit_mode != NULL ? edit_mode_get_mode(p_win->p_edit_mode)
                                      : GGAZE_KEY_MODE_NONE);
}

char *
ggaze_window_get_hint_text(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), NULL);
   return (p_win->p_edit_mode != NULL
              ? edit_mode_get_hint_text(p_win->p_edit_mode)
              : NULL);
}

/* Hold-Space compare (see window.h): TRUE shows the cached original; FALSE
 * restores the cached modified texture. Delegates to the controller. */
void
ggaze_window_set_hold_original(GgazeWindow *p_win, gboolean b_hold) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   enhance_ctrl_set_hold_original(p_win->p_enhance_ctrl, b_hold);
}

gboolean
ggaze_window_enhance_is_dirty(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (enhance_ctrl_is_dirty(p_win->p_enhance_ctrl));
}

/* Space key controller (window-level, see _init_enhance_state): press shows
 * the original while held and release restores the modified preview.
 * Propagate so the video router and focused widgets can handle Space
 * outside the editor. */
static gboolean
_space_pressed_cb(GtkEventControllerKey *p_c, guint u_keyval, guint u_kc,
                  GdkModifierType e_state, gpointer p_data) {
   (void)p_c;
   (void)u_kc;
   (void)e_state;
   /* Spaces in a search field belong to the query. */
   if (u_keyval == GDK_KEY_space && !GGAZE_WINDOW(p_data)->b_keys_paused) {
      ggaze_window_set_hold_original(GGAZE_WINDOW(p_data), TRUE);
   }
   return (GDK_EVENT_PROPAGATE);
}

/* A dialog or an application switch can take the Space release away. */
static void
_window_activity_changed(GgazeWindow *p_win, GParamSpec *p_pspec,
                         gpointer p_data) {
   (void)p_pspec;
   (void)p_data;
   if (!p_win->b_disposed && !gtk_window_is_active(GTK_WINDOW(p_win))) {
      ggaze_window_set_hold_original(p_win, FALSE);
   }
}

static void
_space_released_cb(GtkEventControllerKey *p_c, guint u_keyval, guint u_kc,
                   GdkModifierType e_state, gpointer p_data) {
   (void)p_c;
   (void)u_kc;
   (void)e_state;
   if (u_keyval == GDK_KEY_space) {
      ggaze_window_set_hold_original(GGAZE_WINDOW(p_data), FALSE);
   }
}
#else /* !GGAZE_HAVE_GEGL */
/* What every edit key answers in a build without GEGL. In the user's
 * terms: "GEGL not built in" named a library, not what is missing. */
#define _NO_GEGL_MSG                                                           \
   "Editing is not available in this build (compiled without GEGL)"

/* The one handler behind every edit action in this build: a (the panel),
 * x (revert), the menu's edit undo / redo, c / r / [ / ] (the tools are
 * GEGL operations too) and s (save the edit). The actions exist in
 * every build so the key table's rows resolve; here each of them can only
 * say why nothing happens. They were nine functions with this one body
 * (1p4). */
static void
_action_no_gegl(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   _show_status(GGAZE_WINDOW(p_data), _NO_GEGL_MSG);
}
#define _action_enhance _action_no_gegl
#define _action_edit_revert _action_no_gegl
#define _action_edit_undo _action_no_gegl
#define _action_edit_redo _action_no_gegl
#define _action_crop _action_no_gegl
#define _action_straighten _action_no_gegl
#define _action_rotate_cw _action_no_gegl
#define _action_rotate_ccw _action_no_gegl
#define _action_enhance_save _action_no_gegl

GgazeTool
ggaze_window_get_tool(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), GGAZE_TOOL_NONE);
   return (GGAZE_TOOL_NONE);
}

gboolean
ggaze_window_tool_key(GgazeWindow *p_win, guint u_keyval,
                      GdkModifierType e_state) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   (void)u_keyval;
   (void)e_state;
   return (FALSE); /* no tool can be active without GEGL */
}

void
ggaze_window_tool_drag(GgazeWindow *p_win, GgazeViewerDragPhase e_phase,
                       gdouble d_x, gdouble d_y) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   (void)e_phase;
   (void)d_x;
   (void)d_y;
}

struct EnhanceCtrl *
ggaze_window_get_enhance_ctrl(GgazeWindow *p_win) {
   (void)p_win;
   return (NULL); /* no edit controller without GEGL */
}

gboolean
ggaze_window_enhance_is_settled(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), TRUE);
   return (TRUE);
}

gboolean
ggaze_window_enhance_busy_shown(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (FALSE);
}

gboolean
ggaze_window_tool_crop_rect(GgazeWindow *p_win, CropRect *p_rect,
                            gint *p_base_w, gint *p_base_h) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   (void)p_rect;
   (void)p_base_w;
   (void)p_base_h;
   return (FALSE); /* no tool, no rectangle */
}
static void
_action_enhance_n(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   /* Silent no-op: no key reaches it (1-8 are the open panel's keys, and
    * there is no panel without GEGL -- `a` reports _NO_GEGL_MSG),
    * but the actions exist in every build so the table's rows resolve. */
   (void)p_a;
   (void)p_v;
   (void)p_data;
}
/* The panel's selection / strength actions: silent for the same reason
 * (their keys are the open panel's, and there is no panel). */
static void
_action_panel_op(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   (void)p_data;
}

gboolean
ggaze_window_edit_key(GgazeWindow *p_win, guint u_keyval,
                      GdkModifierType e_state) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   (void)u_keyval;
   (void)e_state;
   return (FALSE); /* no panel, no tool: every key is the global table's */
}

GgazeKeyMode
ggaze_window_get_key_mode(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), GGAZE_KEY_MODE_NONE);
   if (_showing_video(p_win)) {
      return (GGAZE_KEY_MODE_VIDEO);
   }
   return (GGAZE_KEY_MODE_NONE);
}

char *
ggaze_window_get_hint_text(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), NULL);
   return (NULL); /* no edit modes, no hint bar */
}

void
ggaze_window_set_hold_original(GgazeWindow *p_win, gboolean b_hold) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   (void)b_hold; /* nothing dirty is ever possible without GEGL */
}

gboolean
ggaze_window_enhance_is_dirty(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   return (FALSE);
}
#endif /* GGAZE_HAVE_GEGL */

static gboolean
_slideshow_tick(gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_nav != NULL) {
#if GGAZE_HAVE_GEGL
      /* Slideshow auto-advances unattended; a blocking Save/Discard/Cancel
       * dialog would pause it indefinitely with no one to answer it, so a
       * dirty preview is discarded outright here instead of prompted --
       * a deliberate deviation from the interactive nav paths, which do
       * prompt (h/l/g/G/scroll/quit/d/D/m). */
      if (enhance_ctrl_is_dirty(p_win->p_enhance_ctrl)) {
         enhance_ctrl_discard(p_win->p_enhance_ctrl);
      }
#endif
      /* A flick in progress was aimed at the picture being replaced: when
       * it lands it must not turn the page again from the next one, which
       * would skip an image (viewer.h ggaze_viewer_spoil_swipe). The
       * slideshow keeps running; a swipe that starts after this tick
       * navigates -- and stops it -- as ever. */
      ggaze_viewer_spoil_swipe(GGAZE_VIEWER(p_win->p_viewer));
      navigator_next(p_win->p_nav);
   }
   return (G_SOURCE_CONTINUE);
}

/* The texture the card may plot for p_cur: the one on screen, but only when
 * it provably belongs to p_cur. The viewer alone cannot say whose pixels it
 * shows -- on a texturecache miss viewload keeps the PREVIOUS picture up
 * until the new decode lands (viewload_load_current), so during that window
 * `i` would pair the new file's EXIF with the old file's histogram. The
 * mapping lives in viewload's cache (the entry for p_cur is p_cur's decoded
 * texture, or NULL while still decoding) and in the enhance override, which
 * swaps in the preview of that same file. The displayed texture must be one
 * of those two to be plotted; anything else means "still decoding" -> no
 * plot, and _sync_info_plot() fills the plot in once the decode lands. The
 * grid never plots: there is no displayed texture to judge there.
 *
 * One consequence, accepted: while an enhance preview is up the cache
 * entry for p_cur is the ORIGINAL the override maps to the preview, and the
 * cache is a bounded LRU (texturecache.h, cap 4) that prefetch can evict
 * from. Once the original is evicted, get_cached says NULL, the check fails
 * and the card simply has no plot -- never a wrong one, which is the
 * invariant that matters; a missing plot is a visible, harmless gap the
 * next texture change (or `i` again after the original is re-cached) fills
 * in, whereas plotting the preview on trust would reopen the mispairing
 * this function exists to close. */
static GdkTexture *
_info_texture_for(GgazeWindow *p_win, GFile *p_cur) {
   if (_get_view(p_win) != GGAZE_VIEW_LARGE) {
      return (NULL);
   }
   GdkTexture *p_shown =
      ggaze_viewer_get_texture(GGAZE_VIEWER(p_win->p_viewer));
   GdkTexture *p_owned = viewload_get_cached(p_win->p_viewload, p_cur);
   if (p_shown == NULL || p_owned == NULL) {
      return (NULL);
   }
#if GGAZE_HAVE_GEGL
   p_owned = enhance_ctrl_override_texture(p_win->p_enhance_ctrl, p_owned);
#endif
   return (p_shown == p_owned ? p_shown : NULL);
}

/* `i`: toggle the EXIF/dimensions card for the current file (gathered
 * asynchronously by the InfoOverlay), with a histogram of the texture on
 * screen when _info_texture_for() can vouch that it is the current file's
 * (including an active enhance preview, which is the exposure the user is
 * actually judging); otherwise the card comes up without a plot. */
static void
_show_info(GgazeWindow *p_win) {
   if (!_require_folder(p_win)) {
      return;
   }
   GFile *p_cur = navigator_get_current(p_win->p_nav);
   if (p_cur == NULL) {
      return;
   }
   info_overlay_toggle_for_file(p_win->p_info, p_cur,
                                _info_texture_for(p_win, p_cur));
}

/* The picture changed (every path funnels through _show_texture) or the
 * view did (_set_view): tell the info overlay which texture it may plot now
 * -- the displayed one when _info_texture_for() vouches for it as the
 * current file's, else NULL -- so a card that is up follows hold-Space, a
 * landing preset, a decode landing under a card opened while it was in
 * flight, and a `t` to the grid and back. The overlay ignores the call
 * unless a file card is up or being gathered, so this costs nothing on the
 * plain load path. */
static void
_sync_info_plot(GgazeWindow *p_win) {
   if (p_win->p_info == NULL) {
      return; /* mid-teardown or still constructing: no card to keep in step */
   }
   GFile *p_cur =
      p_win->p_nav != NULL ? navigator_get_current(p_win->p_nav) : NULL;
   info_overlay_texture_changed(
      p_win->p_info, p_cur != NULL ? _info_texture_for(p_win, p_cur) : NULL);
}

/* Hide the info overlay because another folder is being opened (reached
 * from _open_leave_previous: an open does not reliably emit "changed", see
 * _open_build_navigator). The card must never keep showing a PREVIOUS
 * file's data over the new one; a status line shown right after re-shows
 * the label with its own fresh timer. */
static void
_dismiss_info_for_nav(GgazeWindow *p_win) {
   info_overlay_dismiss(p_win->p_info);
}

/* The current file changed (_nav_changed_cb, the choke point of every
 * navigation): the card of the previous file goes down at once -- it must
 * never show that file's data over the new picture -- and, if it was up
 * (or on its way), comes up again for the file navigated TO, so `i` once
 * and then h / l compares a burst. It used to stay down, and `i` had to be
 * pressed on every image. The new card has no plot until the picture has
 * landed (_sync_info_plot fills it in); a status line shown after this
 * still wins (info_overlay_show_status replaces a card on its way). */
static void
_info_follows_nav(GgazeWindow *p_win) {
   gboolean b_card = info_overlay_card_is_wanted(p_win->p_info);
   info_overlay_dismiss(p_win->p_info);
   GFile *p_cur =
      p_win->p_nav != NULL ? navigator_get_current(p_win->p_nav) : NULL;
   if (b_card && p_cur != NULL && !navigator_is_video_file(p_cur)) {
      info_overlay_show_for_file(p_win->p_info, p_cur,
                                 _info_texture_for(p_win, p_cur));
   }
}

/* Transient status line (the project's toast): visible in both views. */
static void
_show_status(GgazeWindow *p_win, const char *c_msg) {
   info_overlay_show_status(p_win->p_info, c_msg);
}

/* Apply the scalar viewer preferences (background, scroll behavior) from the
 * settings wrapper to the large-view widget. Called at init and after the
 * Preferences dialog commits a change. */
static void
_apply_viewer_prefs(GgazeWindow *p_win) {
   g_return_if_fail(p_win != NULL);
   if (p_win->p_settings == NULL || p_win->p_viewer == NULL) {
      return;
   }
   ggaze_viewer_set_background(GGAZE_VIEWER(p_win->p_viewer),
                               settings_get_background(p_win->p_settings));
   ggaze_viewer_set_scroll_behavior(
      GGAZE_VIEWER(p_win->p_viewer),
      settings_get_scroll_behavior(p_win->p_settings));
}

/* Feed the configured a(ss) lists into the mover/opener/runner engines (and,
 * when GEGL is built in, the user enhance presets into the enhancer). A NULL
 * key loads the initial lists. Later changes update only their owner. */
static void
_load_engine_lists(GgazeWindow *p_win, const char *c_key) {
   g_return_if_fail(p_win != NULL);
   if (p_win->p_settings == NULL) {
      return;
   }
   if (p_win->p_mover != NULL &&
       (c_key == NULL || g_str_equal(c_key, "destinations"))) {
      GPtrArray *p = settings_get_destinations(p_win->p_settings);
      mover_set_dests(p_win->p_mover, p);
      g_ptr_array_unref(p);
   }
   if (p_win->p_opener != NULL &&
       (c_key == NULL || g_str_equal(c_key, "editors"))) {
      GPtrArray *p = settings_get_editors(p_win->p_settings);
      opener_set_progs(p_win->p_opener, p); /* copies SettingsPair internally */
      g_ptr_array_unref(p);
   }
   if (p_win->p_runner != NULL &&
       (c_key == NULL || g_str_equal(c_key, "scripts"))) {
      GPtrArray *p = settings_get_scripts(p_win->p_settings);
      runner_set_scripts(p_win->p_runner,
                         p); /* copies SettingsPair internally */
      g_ptr_array_unref(p);
   }
#if GGAZE_HAVE_GEGL
   if (p_win->p_enhance_ctrl != NULL &&
       (c_key == NULL || g_str_equal(c_key, "enhance-presets"))) {
      /* The engine merges built-ins + these user presets itself. */
      GPtrArray *p_user = settings_get_enhance_presets(p_win->p_settings);
      enhance_ctrl_set_user_presets(p_win->p_enhance_ctrl, p_user);
      g_ptr_array_unref(p_user);
      _sync_edit_mode(p_win); /* the hint bar lists the digits that exist */
   }
#endif
}

/* A popup row points into an ordered list. Dismiss old choices before
 * assigning their keys to different folders, programs or scripts. */
static void
_on_pref_changed(GSettings *p_gs, const char *c_key, gpointer p_data) {
   (void)p_gs;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (g_str_equal(c_key, "show-hints")) {
      fileops_set_hints(p_win->p_fileops, hints_enabled());
      if (p_win->p_grid != NULL) {
         _set_grid_removed_hint(p_win);
      }
      if (p_win->p_nav == NULL) {
         _describe_start_page(p_win);
      } else if (_get_view(p_win) == GGAZE_VIEW_EMPTY) {
         _describe_empty_folder(p_win);
      }
      return;
   }
   if (g_str_equal(c_key, "background") ||
       g_str_equal(c_key, "scroll-behavior")) {
      _apply_viewer_prefs(p_win);
      return;
   }
   if (g_str_equal(c_key, "destinations")) {
      popup_list_delete(&p_win->p_move_pop);
      gtk_menu_button_popdown(GTK_MENU_BUTTON(p_win->p_menu_btn));
   } else if (g_str_equal(c_key, "editors")) {
      popup_list_delete(&p_win->p_open_ext_pop);
   } else if (g_str_equal(c_key, "scripts")) {
      popup_list_delete(&p_win->p_run_script_pop);
   }
   _load_engine_lists(p_win, c_key);
   if (g_str_equal(c_key, "destinations")) {
      _refresh_move_menu(p_win);
   }
}

/* A listing change that hides this name would navigate away from an
 * unsaved edit. Caller frees. */
static char *
_dirty_basename(GgazeWindow *p_win) {
   if (!ggaze_window_enhance_is_dirty(p_win)) {
      return (NULL);
   }
   GFile *p_cur = navigator_get_current(p_win->p_nav);
   return (p_cur != NULL ? g_file_get_basename(p_cur) : NULL);
}

/* Keep the same per-folder override as a direct RAW open. The preference
 * still takes effect on the next open, without a modal prompt over
 * Preferences or a write back to the shared setting. */
static void
_apply_hide_raw(GgazeWindow *p_win) {
   gboolean b_hide = settings_get_hide_raw(p_win->p_settings);
   char    *c_name = _dirty_basename(p_win);
   gboolean b_keep = b_hide && c_name != NULL && navigator_is_raw_name(c_name);
   g_free(c_name);
   if (b_keep) {
      _show_status(p_win, "Keeping RAW files visible for the unsaved edit");
      return;
   }
   navigator_set_hide_raw(p_win->p_nav, b_hide);
}

/* The folder-shaped preferences (sort, wrap, RAW sidecars, hide trashed,
 * thumbnail size) apply to the OPEN folder too, not only the next one: a
 * user who changes "Sort order" in Preferences expects the grid to re-sort
 * now. The navigator/grid setters are no-ops when the value is unchanged,
 * so a Preferences write that matches the live state costs nothing. */
static void
_on_folder_pref_changed(GSettings *p_gs, const char *c_key, gpointer p_data) {
   (void)p_gs;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_settings == NULL) {
      return;
   }
   if (g_strcmp0(c_key, "compact-grid") == 0) {
      _set_compact_grid(p_win, settings_get_compact_grid(p_win->p_settings));
      return;
   }
   if (g_strcmp0(c_key, "thumbnail-size") == 0) {
      int i_sz = settings_get_thumbnail_size(p_win->p_settings);
      if (i_sz != p_win->i_grid_size) {
         _set_grid_size(p_win, i_sz);
      }
      return;
   }
   if (p_win->p_nav == NULL) {
      return;
   }
   if (g_strcmp0(c_key, "sort") == 0) {
      navigator_set_sort(p_win->p_nav, settings_get_sort(p_win->p_settings));
   } else if (g_strcmp0(c_key, "wrap") == 0) {
      navigator_set_wrap(p_win->p_nav, settings_get_wrap(p_win->p_settings));
   } else if (g_strcmp0(c_key, "hide-raw-sidecars") == 0) {
      _apply_hide_raw(p_win);
   } else if (g_strcmp0(c_key, "hide-trashed") == 0 && p_win->p_grid != NULL) {
      ggaze_grid_set_hide_trashed(p_win->p_grid,
                                  settings_get_hide_trashed(p_win->p_settings));
   }
}

/* Scroll-wheel navigate (GGAZE_SCROLL_NAVIGATE) and a touch swipe (zb2):
 * exactly what l / h do (_action_next/prev) -- stop a running slideshow,
 * then advance the navigator, prompting Save/Discard/Cancel first if an
 * unsaved (GEGL) enhance preview is active. The slideshow stop is new with
 * zb2 for the wheel too: a wheel notch in navigate mode used to turn the
 * page under a running slideshow and leave it running. The viewer already
 * refuses a swipe while a crop / straighten tool is up (viewer.h
 * ggaze_viewer_swipe). */
static void
_on_viewer_navigate(GgazeViewer *p_v, gint i_dir, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_nav == NULL) {
      return;
   }
   _stop_slideshow_for_nav(p_win);
   if (i_dir >= 0) {
      save_gate_maybe_save_then(p_win->p_save_gate, _proceed_next, p_win, NULL);
   } else {
      save_gate_maybe_save_then(p_win->p_save_gate, _proceed_prev, p_win, NULL);
   }
}

/* A two-finger tap on the viewer (zb2): exactly what `i` does, through the
 * same action, so the touch path cannot drift from the key's. */
static void
_on_viewer_toggle_info(GgazeViewer *p_v, gpointer p_data) {
   (void)p_v;
   g_action_group_activate_action(G_ACTION_GROUP(p_data), "info", NULL);
}

/* A middle click on the viewer (qo4): what `f` does, through the same
 * action -- the way out of fullscreen for a hand that is on the mouse. */
static void
_on_viewer_toggle_fullscreen(GgazeViewer *p_v, gpointer p_data) {
   (void)p_v;
   g_action_group_activate_action(G_ACTION_GROUP(p_data), "fullscreen", NULL);
}

/* The zoom changed (8l2 review). The live enhance preview is rendered at
 * about the view's resolution (decision #53), so zoomed in past that it is
 * shown magnified -- soft where the export will be sharp, which a user
 * judging Sharpen or Denoise at 100 % would take for the result. Say so
 * on the status line when the view crosses into that, once per crossing
 * (not on every further zoom step): "Preview at N % resolution". Only for
 * an explicit zoom -- at fit the source is built to cover the view -- and
 * only for a scaled texture, so an ordinary picture zoomed past 100 %
 * never gets it. */
static void
_on_viewer_zoom_changed(GgazeViewer *p_v, gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->b_disposed) {
      return;
   }
   gint     i_pct  = _preview_percent(ggaze_viewer_get_texture(p_v));
   gboolean b_soft = i_pct > 0 && !ggaze_viewer_is_fit(p_v) &&
                     ggaze_viewer_get_texel_scale(p_v) > 1.0 + 1e-6;
   if (b_soft && !p_win->b_soft_noted) {
      char *c_msg =
         g_strdup_printf("Preview at %d %% resolution%s", i_pct,
                         hints_enabled() ? " — s saves full size" : "");
      _show_status(p_win, c_msg);
      g_free(c_msg);
   }
   p_win->b_soft_noted = b_soft;
}

static void
_action_preferences(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_settings == NULL) {
      return;
   }
   prefs_show(p_win->p_settings, GTK_WIDGET(p_win));
}

/* --- M8: open in external program (`e`) --------------------------------
 *
 * `e` pops up a GtkPopover listing the configured editors, each with an
 * auto-assigned hotkey in list order: 1..9, then 0, then a..z (cap 36,
 * decision O). A hotkey or a row click launches opener_launch on the
 * ORIGINAL current file (navigator_get_current, not an enhanced preview);
 * Esc or an outside click cancels. The popover is its own GtkNative /
 * GtkShortcutManager, so while it is open the parent window's GLOBAL-scope
 * shortcuts (enhance-1..8, `a`, `s`, navigation, ...) do NOT fire for key
 * events on the popover's surface — the popover's own key controller sees
 * them exclusively (see gtkshortcutmanager.c: GtkPopover implements
 * GtkShortcutManager and global/managed scopes are limited to the same
 * native). opener_launch is detached (GSubprocess), so ggaze stays
 * responsive. Parse/launch failures are g_warning'd (the project has no
 * toast infra yet; see docs/ui-and-interactions.md "Opening in an external
 * program").
 */

/* Row click / hotkey: launch that editor on the original current file, then
 * close the popover. */
static void
_open_ext_activate(gpointer p_data, guint u_idx) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   ggaze_window_open_external_index(p_win, u_idx);
   popup_list_delete(&p_win->p_open_ext_pop);
}

/* Build and pop up the open-external popover listing the configured editors
 * (`e`). Toggles closed on a second press. If none are configured, a
 * status line points at Preferences (`,`) instead (_have_choices). */
static void
_action_open_external(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   /* Toggle: a second `e` while the popover is up just closes it. */
   if (p_win->p_open_ext_pop != NULL) {
      popup_list_delete(&p_win->p_open_ext_pop);
      return;
   }
   const GPtrArray *p_progs =
      p_win->p_opener != NULL ? opener_get_progs(p_win->p_opener) : NULL;
   if (!_have_choices(p_win, p_progs, "external programs")) {
      return;
   }
   char *c_title = NULL;
   {
      GFile *p_cur = navigator_get_current(p_win->p_nav);
      if (p_cur != NULL) {
         char *c_name = pathutil_display_basename(p_cur);
         c_title      = g_strdup_printf("Open %s in:", c_name);
         g_free(c_name);
      }
   }
   popup_list_new(p_win->p_stack, &p_win->p_open_ext_pop,
                  c_title != NULL ? c_title : "Open in:", p_progs,
                  popup_list_settings_pair_name, _open_ext_activate, p_win);
   popup_list_set_toggle_key(p_win->p_open_ext_pop, GDK_KEY_e);
   g_free(c_title);
   /* Focuses the first editor row itself -- see "POPOVER KEYBOARD FOCUS"
    * near the top of this file. */
   popup_list_popup(p_win->p_open_ext_pop);
}

/* Launch editor u_idx on the ORIGINAL current file. See window.h. */
gboolean
ggaze_window_open_external_index(GgazeWindow *p_win, guint u_idx) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   if (p_win->p_nav == NULL || p_win->p_opener == NULL) {
      return (FALSE);
   }
   const GPtrArray *p_progs = opener_get_progs(p_win->p_opener);
   if (p_progs == NULL || u_idx >= p_progs->len) {
      return (FALSE);
   }
   GFile *p_cur = navigator_get_current(p_win->p_nav);
   if (p_cur == NULL) {
      return (FALSE);
   }
   const SettingsPair *p_prog = g_ptr_array_index((GPtrArray *)p_progs, u_idx);
   GError             *p_err  = NULL;
   gboolean            b_ok   = opener_launch(p_cur, p_prog, &p_err);
   if (!b_ok) {
      char *c_msg =
         g_strdup_printf("Could not open in %s: %s",
                         p_prog->c_name != NULL ? p_prog->c_name : "(unnamed)",
                         p_err != NULL ? p_err->message : "(no detail)");
      g_warning("ggaze: %s", c_msg);
      _show_status(p_win, c_msg);
      g_free(c_msg);
      g_clear_error(&p_err);
   } else {
      /* The launch is detached, and a heavy editor takes seconds to show
       * a window: say that the key did something. */
      char *c_file = pathutil_display_basename(p_cur);
      char *c_msg =
         g_strdup_printf("Opening %s in %s\u2026", c_file,
                         p_prog->c_name != NULL ? p_prog->c_name : "(unnamed)");
      _show_status(p_win, c_msg);
      g_free(c_msg);
      g_free(c_file);
   }
   return (b_ok);
}

/* --- M8: run a configured shell script (`!`) ----------------------------
 *
 * `!` pops up a GtkPopover listing the configured scripts (settings `scripts`
 * a(ss)), each with an auto-assigned hotkey in list order: 1..9, then 0, then
 * a..z (cap 36, decision O). A hotkey or a row click runs runner_run on the
 * ORIGINAL current file (%f = navigator_get_current) and the current folder
 * (%d = navigator_get_dir) via /bin/sh -c, asynchronously (GSubprocess) so the
 * UI stays responsive. Esc or an outside click cancels. The popover is its own
 * GtkNative / GtkShortcutManager, so the parent window's GLOBAL-scope shortcuts
 * do not fire for key events on the popover's surface (same property the
 * open-external popover relies on). Empty-scripts case: a message row points
 * at Preferences (`,`), like the empty-editors handling.
 *
 * On completion the navigator is rescanned (scripts may add/remove files) and
 * a status line reports success or the exit status / error. The rescan is the
 * key correctness concern: the script ran against a SPECIFIC folder, captured
 * at launch time. While it ran, a single-instance open / drop can replace
 * p_nav with a different folder. The async completion callback must NOT rescan
 * the new folder (the script never touched it). It validates, eu0-style, that
 * p_win still navigates the captured folder before rescanning; otherwise it
 * only shows the completion status. The callback also holds an owned ref to
 * the window and checks b_disposed, because the window may have been closed
 * while the script ran (dispose destroys the child widgets, so the status
 * label would dangle without that guard).
 */

/* Captured at launch time for the async completion callback. Owns its refs so
 * it outlives the script even if the window's folder is replaced or the window
 * is closed. Freed in every path of _run_done_cb. */
typedef struct {
   GgazeWindow *p_win;  /* owned ref; outlives the script */
   GFile       *p_dir;  /* owned: folder the script ran against */
   char        *c_name; /* owned: script name, for the status message */
} _RunCtx;

static void
_run_ctx_free(_RunCtx *p_ctx) {
   if (p_ctx == NULL) {
      return;
   }
   g_clear_object(&p_ctx->p_win);
   g_clear_object(&p_ctx->p_dir);
   g_clear_pointer(&p_ctx->c_name, g_free);
   g_free(p_ctx);
}

/* Async completion: finish the subprocess, rescan ONLY if the window still
 * navigates the captured folder, and report success / exit status / error.
 * Safe if the folder was replaced (no rescan of the new folder) or the window
 * was closed (b_disposed: no widget touch). */
/* Say how the script c_name went: i_code is its exit code (-1: it could
 * not be launched or waited for, p_err says why), c_said the first line it
 * wrote to stderr (NULL for none). A failure quotes that line -- "failed
 * (exit 1)" alone left the user to run the script by hand to learn why. */
static void
_report_script_result(GgazeWindow *p_win, const char *c_name, int i_code,
                      const char *c_said, const GError *p_err) {
   char *c_msg = NULL;
   if (i_code == 0) {
      c_msg = g_strdup_printf("Script '%s' done", c_name);
   } else if (i_code > 0 && c_said != NULL) {
      c_msg = g_strdup_printf("Script '%s' failed (exit %d): %s", c_name,
                              i_code, c_said);
   } else if (i_code > 0) {
      c_msg = g_strdup_printf("Script '%s' failed (exit %d)", c_name, i_code);
   } else { /* -1: launch / wait error */
      c_msg = g_strdup_printf("Script '%s' failed: %s", c_name,
                              p_err != NULL ? p_err->message : "(no detail)");
   }
   _show_status(p_win, c_msg);
   g_free(c_msg);
}

static void
_run_done_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   _RunCtx     *p_ctx  = (_RunCtx *)p_data;
   GgazeWindow *p_win  = p_ctx->p_win;
   GError      *p_err  = NULL;
   char        *c_said = NULL;
   int          i_code = runner_run_finish(p_res, &c_said, &p_err);

   /* Rescan only the folder the script ran against, and only if the window
    * is still alive and still navigates it. If the folder was replaced
    * (single-instance open / drop) the script's changes belong to the OLD
    * folder, not the new one, so do not rescan the new listing. */
   if (!p_win->b_disposed && p_win->p_nav != NULL) {
      GFile *p_now = navigator_get_dir(p_win->p_nav);
      if (p_now != NULL && g_file_equal(p_now, p_ctx->p_dir)) {
         navigator_rescan(p_win->p_nav); /* emits "changed" -> grid + reload */
      }
   }

   /* Feedback. Skip the status label if the window was closed (its child
    * widgets were destroyed in dispose). */
   if (!p_win->b_disposed) {
      _report_script_result(p_win, p_ctx->c_name, i_code, c_said, p_err);
   }
   g_free(c_said);
   g_clear_error(&p_err);
   _run_ctx_free(p_ctx);
}

/* Row click / hotkey: run that script on the original current file + folder,
 * then close the popover. */
static void
_run_script_activate(gpointer p_data, guint u_idx) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   ggaze_window_run_script_index(p_win, u_idx);
   popup_list_delete(&p_win->p_run_script_pop);
}

/* Build and pop up the run-script popover listing the configured scripts
 * (`!`). Toggles closed on a second press. If none are configured, a
 * status line points at Preferences (`,`) instead (_have_choices). */
static void
_action_run_script(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   /* Toggle: a second `!` while the popover is up just closes it. */
   if (p_win->p_run_script_pop != NULL) {
      popup_list_delete(&p_win->p_run_script_pop);
      return;
   }
   const GPtrArray *p_scripts =
      p_win->p_runner != NULL ? runner_get_scripts(p_win->p_runner) : NULL;
   if (!_have_choices(p_win, p_scripts, "scripts")) {
      return;
   }
   popup_list_new(p_win->p_stack, &p_win->p_run_script_pop,
                  "Run script:", p_scripts, popup_list_settings_pair_name,
                  _run_script_activate, p_win);
   popup_list_set_toggle_key(p_win->p_run_script_pop, GDK_KEY_exclam);
   /* Focuses the first script row itself -- see "POPOVER KEYBOARD FOCUS"
    * near the top of this file. */
   popup_list_popup(p_win->p_run_script_pop);
}

/* Run script u_idx (0-based, in the configured scripts list order) on the
 * ORIGINAL current file (%f) and the current folder (%d), asynchronously. The
 * completion callback (_run_done_cb) rescans the captured folder and reports
 * status. Returns TRUE iff the script was started; FALSE (with a g_warning +
 * status) on a launch error, an out-of-range index, or when nothing is open /
 * no scripts are configured. This is the testable run path the `!` popup (and
 * its hotkeys) invoke. See window.h. */
/* The script could not be started: say why. */
static void
_report_script_not_started(GgazeWindow *p_win, const char *c_name,
                           const GError *p_err) {
   const char *c_why = (p_err != NULL) ? p_err->message : "(no detail)";
   g_warning("ggaze: run-script '%s' failed to start: %s", c_name, c_why);
   char *c_msg =
      g_strdup_printf("Script '%s' failed to start: %s", c_name, c_why);
   if (!p_win->b_disposed) {
      _show_status(p_win, c_msg);
   }
   g_free(c_msg);
}

/* TRUE iff p_sc can run now. A script that names the image (%f) needs
 * one: with no current image %f used to expand to nothing, and with a
 * folder cell highlighted it meant navigator.current -- an image the user
 * is not looking at (d / D / m / v refuse there for the same reason). A
 * script that only uses the folder (%d) runs either way. */
static gboolean
_script_has_its_image(GgazeWindow *p_win, const SettingsPair *p_sc) {
   if (!runner_command_uses_file(p_sc->c_value) ||
       (navigator_get_current(p_win->p_nav) != NULL &&
        !_folder_cell_selected(p_win))) {
      return (TRUE);
   }
   char *c_msg = g_strdup_printf("Select an image to run '%s' on",
                                 p_sc->c_name != NULL ? p_sc->c_name : "");
   _show_status(p_win, c_msg);
   g_free(c_msg);
   return (FALSE);
}

gboolean
ggaze_window_run_script_index(GgazeWindow *p_win, guint u_idx) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   if (p_win->p_nav == NULL || p_win->p_runner == NULL) {
      return (FALSE);
   }
   const GPtrArray *p_scripts = runner_get_scripts(p_win->p_runner);
   GFile           *p_dir     = navigator_get_dir(p_win->p_nav);
   if (p_scripts == NULL || u_idx >= p_scripts->len || p_dir == NULL) {
      return (FALSE);
   }
   const SettingsPair *p_sc = g_ptr_array_index((GPtrArray *)p_scripts, u_idx);
   if (!_script_has_its_image(p_win, p_sc)) {
      return (FALSE);
   }
   _RunCtx *p_ctx = g_new(_RunCtx, 1);
   p_ctx->p_win   = (GgazeWindow *)g_object_ref(p_win);
   p_ctx->p_dir   = (GFile *)g_object_ref(p_dir);
   p_ctx->c_name  = g_strdup(p_sc->c_name != NULL ? p_sc->c_name : "(unnamed)");
   GError *p_err  = NULL;
   if (!runner_run(p_win->p_runner, navigator_get_current(p_win->p_nav), p_dir,
                   p_sc, _run_done_cb, p_ctx, &p_err)) {
      _report_script_not_started(p_win, p_ctx->c_name, p_err);
      g_clear_error(&p_err);
      _run_ctx_free(p_ctx);
      return (FALSE);
   }
   char *c_msg = g_strdup_printf("Running '%s'\u2026", p_ctx->c_name);
   if (!p_win->b_disposed) {
      _show_status(p_win, c_msg);
   }
   g_free(c_msg);
   return (TRUE);
}

/* --- M8: move-to-destination (marks-or-current, collision-aware, undoable)
 * -------------------------------------------------------------------------
 */

/* The marks-or-current target set a move acts on is the same one `D` uses --
 * see _capture_targets, which is where that rule (and why it must be resolved
 * at key-press time) now lives for both. */

/* Move the target set p_files (borrowed; the caller frees) to destination
 * u_idx. Split out of ggaze_window_move_index so the `m` popup can CAPTURE
 * its targets when the row is clicked and still move exactly those once the
 * Save/Discard/Cancel prompt resolves. The policy is fileops'. */
static gboolean
_move_captured(GgazeWindow *p_win, guint u_idx, GList *p_files) {
   return (fileops_move(p_win->p_fileops, u_idx, p_files));
}

/* Move u_idx (0-based, in the configured destinations list order) — see
 * window.h. Derives its targets right now (marks, else the current file),
 * which is exactly right for a direct, synchronous call. */
gboolean
ggaze_window_move_index(GgazeWindow *p_win, guint u_idx) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), FALSE);
   if (p_win->p_nav == NULL || p_win->p_mover == NULL) {
      return (FALSE);
   }
   GList *p_files = _capture_targets(p_win);
   if (p_files == NULL) {
      return (FALSE);
   }
   gboolean b_ok = _move_captured(p_win, u_idx, p_files);
   g_list_free_full(p_files, (GDestroyNotify)g_object_unref);
   return (b_ok);
}

/* Captures the destination index AND the target set for the Save/Discard/
 * Cancel prompt's continuation (ggaze_window_move_index itself stays a plain,
 * synchronous, directly-testable function -- see window.h -- so the
 * dirty-preview gate lives here, at the two real UI entry points (row click /
 * hotkey), rather than inside it. */
typedef struct {
   _FilesCtx t_base; /* window + captured target set (see _FilesCtx) */
   guint     u_idx;  /* destination index */
   char     *c_path; /* refuse a changed assignment behind a Save prompt */
} _MoveIdxCtx;

static const char *
_move_path(GgazeWindow *p_win, guint u_idx) {
   const GPtrArray *p_dests = mover_get_dests(p_win->p_mover);
   if (p_dests == NULL || u_idx >= p_dests->len) {
      return (NULL);
   }
   const SettingsPair *p_pair = g_ptr_array_index(p_dests, u_idx);
   return (p_pair->c_value);
}

static gboolean
_proceed_move_idx(gpointer p_data) {
   _MoveIdxCtx *p_ctx = (_MoveIdxCtx *)p_data;
   GgazeWindow *p_win = p_ctx->t_base.p_win;
   if (g_strcmp0(p_ctx->c_path, _move_path(p_win, p_ctx->u_idx)) != 0) {
      _show_status(p_win, "Move cancelled — destination changed");
   } else {
      _move_captured(p_win, p_ctx->u_idx, p_ctx->t_base.p_files);
   }
   return (G_SOURCE_REMOVE);
}

/* _maybe_save_then owns the ctx and frees it through this on every exit path,
 * so Cancel/dismiss/failed-Save no longer leak the window ref it holds
 * (round 2, finding b). */
static void
_move_idx_ctx_free(gpointer p_data) {
   _MoveIdxCtx *p_ctx = (_MoveIdxCtx *)p_data;
   _files_ctx_clear(&p_ctx->t_base);
   g_free(p_ctx->c_path);
   g_free(p_ctx);
}

/* Close the popover and move to destination u_idx, prompting Save/Discard/
 * Cancel first if an unsaved (GEGL) enhance preview is active on the current
 * file (docs/gegl.md, IMPLEMENTATION.md M9 "navigate/d/D/m/quit with
 * dirty"). Shared by the row click and hotkey paths below. The targets are
 * captured here, when the row is clicked, not re-derived when the prompt is
 * answered (round 3, finding h; round 4, finding p for why the marks-vs-
 * current decision has to be captured with them). */
static void
_move_go(GgazeWindow *p_win, guint u_idx) {
   popup_list_delete(&p_win->p_move_pop);
   const char *c_path = _move_path(p_win, u_idx);
   if (c_path == NULL) {
      _show_status(p_win, "Set this destination in Preferences → Commands");
      return;
   }
   GList *p_files = _capture_targets(p_win);
   if (p_files == NULL) {
      _show_status(p_win, "Nothing to move");
      return;
   }
   _MoveIdxCtx *p_ctx = g_new(_MoveIdxCtx, 1);
   _files_ctx_init(&p_ctx->t_base, p_win, p_files);
   p_ctx->u_idx  = u_idx;
   p_ctx->c_path = g_strdup(c_path);
   save_gate_maybe_save_then(p_win->p_save_gate, _proceed_move_idx, p_ctx,
                             _move_idx_ctx_free);
}

/* Row click / hotkey: close the popover, then move to that destination,
 * prompting Save/Discard/Cancel first if an unsaved enhance preview is
 * active. The close runs BEFORE the prompt (see _move_go) so the popover is
 * gone while the prompt is up. */
static void
_move_activate(gpointer p_data, guint u_idx) {
   _move_go(GGAZE_WINDOW(p_data), u_idx);
}

static void
_action_direct_move(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win) || _modal_dialog_outstanding(p_win)) {
      return;
   }
   guint u_idx =
      GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(p_a), "move-index"));
   _move_go(p_win, u_idx);
}

/* Build and pop up the move popover listing the configured destinations
 * (`m`). Toggles closed on a second press, same as `e`/`!`. */
static void
_action_move(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win) || p_win->p_mover == NULL) {
      return;
   }
   if (p_win->p_move_pop != NULL) {
      popup_list_delete(&p_win->p_move_pop);
      return;
   }
   GList *p_targets = _capture_targets(p_win);
   guint  u_count   = g_list_length(p_targets);
   g_list_free_full(p_targets, (GDestroyNotify)g_object_unref);
   if (u_count == 0) {
      _show_status(p_win, "Nothing to move");
      return;
   }
   const GPtrArray *p_dests = mover_get_dests(p_win->p_mover);
   if (!_have_choices(p_win, p_dests, "destinations")) {
      return;
   }
   char *c_title =
      g_strdup_printf("Move %u image%s to:", u_count, u_count == 1 ? "" : "s");
   popup_list_new(p_win->p_stack, &p_win->p_move_pop, c_title, p_dests,
                  popup_list_settings_pair_name, _move_activate, p_win);
   popup_list_set_toggle_key(p_win->p_move_pop, GDK_KEY_m);
   g_free(c_title);
   /* Focuses the first destination row itself -- see "POPOVER KEYBOARD
    * FOCUS" near the top of this file. */
   popup_list_popup(p_win->p_move_pop);
}

/* --- name filter (`/`) --------------------------------------------------- */

/* TRUE while the keyboard focus is in the filter prompt. The entry's
 * text child is what actually holds it. */
static gboolean
_filter_entry_focused(GgazeWindow *p_win) {
   if (p_win->p_filter_entry == NULL) {
      return (FALSE);
   }
   GtkWidget *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
   if (p_focus == NULL) {
      return (FALSE);
   }
   return (p_focus == p_win->p_filter_entry ||
           gtk_widget_is_ancestor(p_focus, p_win->p_filter_entry));
}

/* The action a shortcut runs, when it is a named one. */
static const char *
_shortcut_action_name(GtkShortcut *p_shortcut) {
   GtkShortcutAction *p_action = gtk_shortcut_get_action(p_shortcut);
   if (p_action == NULL ||
       !G_TYPE_CHECK_INSTANCE_TYPE(p_action, GTK_TYPE_NAMED_ACTION)) {
      return (NULL);
   }
   return (gtk_named_action_get_action_name(GTK_NAMED_ACTION(p_action)));
}

/* Ours, not the shortcut controller a GtkWindow adds for its own keys
 * (mnemonics). Identified by a binding only the table installs. */
static gboolean
_is_ggaze_shortcuts(GtkEventController *p_ctrl) {
   if (!GTK_IS_SHORTCUT_CONTROLLER(p_ctrl)) {
      return (FALSE);
   }
   GListModel *p_model = G_LIST_MODEL(p_ctrl);
   guint       u_n     = g_list_model_get_n_items(p_model);
   for (guint u_i = 0; u_i < u_n; u_i++) {
      GtkShortcut *p_s = g_list_model_get_item(p_model, u_i);
      if (g_strcmp0(_shortcut_action_name(p_s), "win.toggle-view") == 0) {
         g_object_unref(p_s);
         return (TRUE);
      }
      g_object_unref(p_s);
   }
   return (FALSE);
}

/* The shortcut controller, borrowed: it stays valid while the window
 * holds it. The extra ref from get_item is dropped. */
static GtkEventController *
_borrow_shortcut_controller(GtkWidget *p_widget) {
   GListModel         *p_model = gtk_widget_observe_controllers(p_widget);
   GtkEventController *p_found = NULL;
   guint               u_n     = g_list_model_get_n_items(p_model);
   for (guint u_i = 0; u_i < u_n && p_found == NULL; u_i++) {
      gpointer p_item = g_list_model_get_item(p_model, u_i);
      if (_is_ggaze_shortcuts(GTK_EVENT_CONTROLLER(p_item))) {
         p_found = GTK_EVENT_CONTROLLER(p_item);
      }
      g_object_unref(p_item);
   }
   g_object_unref(p_model);
   return (p_found);
}

/* Take the global shortcuts off the window while the prompt has the
 * keyboard, and put them back when it does not. GLOBAL scope runs for
 * every key of this window; a letter would be `l` (next) instead of text.
 *
 * remove drops the window's ref (and says the controller should not be
 * used again; re-adding is what set_widget is written to allow, and it
 * keeps the shortcut list). The ref taken first is the one add consumes
 * on the way back: add is transfer-full and does not ref again, so an
 * unref here would free the controller while the window still points at
 * it. The second prompt then died in gtk_widget_add_controller. */
static void
_pause_shortcuts(GgazeWindow *p_win, gboolean b_pause) {
   if (!b_pause && p_win->p_help_overlay != NULL) {
      return;
   }
   /* Dropping the name filter (for example on a new open) must not
    * reactivate file shortcuts under a menu query. */
   if (!b_pause && !p_win->b_disposed && p_win->p_menu_btn != NULL &&
       gtk_widget_get_mapped(GTK_WIDGET(
          gtk_menu_button_get_popover(GTK_MENU_BUTTON(p_win->p_menu_btn))))) {
      return;
   }
   if (p_win->b_disposed || p_win->p_shortcuts == NULL ||
       p_win->b_keys_paused == b_pause) {
      return;
   }
   p_win->b_keys_paused = b_pause;
   if (b_pause) {
      /* A search field or popover can consume the Space release. */
      ggaze_window_set_hold_original(p_win, FALSE);
      g_object_ref(p_win->p_shortcuts);
      gtk_widget_remove_controller(GTK_WIDGET(p_win), p_win->p_shortcuts);
      return;
   }
   gtk_widget_add_controller(GTK_WIDGET(p_win), p_win->p_shortcuts);
}

static void
_focus_current_view(GgazeWindow *p_win) {
   GtkWidget *p_target = NULL;
   if (_get_view(p_win) == GGAZE_VIEW_LARGE) {
      p_target = gtk_stack_get_visible_child(GTK_STACK(p_win->p_stack));
   } else if (p_win->p_grid != NULL) {
      p_target = GTK_WIDGET(p_win->p_grid);
   }
   if (p_target != NULL) {
      gtk_widget_grab_focus(p_target);
   }
}

static void
_filter_set_text(GgazeWindow *p_win, const char *c_text) {
   if (p_win->p_filter_entry == NULL) {
      return;
   }
   p_win->b_filter_setting = TRUE;
   gtk_editable_set_text(GTK_EDITABLE(p_win->p_filter_entry),
                         c_text != NULL ? c_text : "");
   p_win->b_filter_setting = FALSE;
}

/* Use the latest text: the user can keep typing while Save exports.
 * A folder change clears the entry in _filter_drop. */
static gboolean
_proceed_filter(gpointer p_data) {
   GgazeWindow *p_win   = GGAZE_WINDOW(p_data);
   GtkEditable *p_entry = GTK_EDITABLE(p_win->p_filter_entry);
   navigator_set_name_filter(p_win->p_nav, gtk_editable_get_text(p_entry));
   p_win->b_filter_pending = FALSE;
   return (G_SOURCE_REMOVE);
}

/* Cancel, dismissal or a failed Save: restore the applied query. */
static void
_filter_request_done(gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->b_filter_pending && !p_win->b_disposed) {
      p_win->b_filter_pending = FALSE;
      _filter_set_text(p_win, navigator_get_name_filter(p_win->p_nav));
   }
}

static void
_filter_changed(GtkEditable *p_editable, gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->b_filter_setting || p_win->b_filter_pending ||
       p_win->b_disposed || p_win->p_nav == NULL) {
      return;
   }
   const char *c_query = gtk_editable_get_text(p_editable);
   char       *c_name  = _dirty_basename(p_win);

   gboolean b_leaves =
      c_name != NULL && !navigator_name_matches(c_name, c_query);
   g_free(c_name);
   if (b_leaves) {
      p_win->b_filter_pending = TRUE;
      save_gate_maybe_save_then(p_win->p_save_gate, _proceed_filter, p_win,
                                _filter_request_done);
      return;
   }
   navigator_set_name_filter(p_win->p_nav, c_query);
}

static void
_detach_filter(GgazeWindow *p_win) {
   GtkWidget *p_entry = p_win->p_filter_entry;
   if (p_win->p_overlay != NULL &&
       gtk_widget_get_parent(p_entry) == p_win->p_overlay) {
      gtk_overlay_remove_overlay(GTK_OVERLAY(p_win->p_overlay), p_entry);
   } else if (p_win->p_header != NULL) {
      adw_header_bar_set_title_widget(ADW_HEADER_BAR(p_win->p_header), NULL);
   }
}

/* b_clear drops the filter. Either way the prompt leaves the header and
 * the view takes the keyboard back. */
static void
_filter_close(GgazeWindow *p_win, gboolean b_clear) {
   if (p_win->b_filter_closing || p_win->p_filter_entry == NULL) {
      return;
   }
   p_win->b_filter_closing = TRUE;
   if (b_clear) {
      if (p_win->p_nav != NULL) {
         navigator_set_name_filter(p_win->p_nav, NULL);
      }
      _filter_set_text(p_win, "");
   }
   _detach_filter(p_win);
   _focus_current_view(p_win);
   _pause_shortcuts(p_win, FALSE);
   p_win->b_filter_closing = FALSE;
}

/* Folder change: the new navigator has no filter. Close the prompt
 * without writing that onto a navigator that is going away. */
static void
_filter_drop(GgazeWindow *p_win) {
   if (p_win->p_filter_entry == NULL) {
      return;
   }
   p_win->b_filter_closing = TRUE;
   _filter_set_text(p_win, "");
   _detach_filter(p_win);
   _pause_shortcuts(p_win, FALSE);
   p_win->b_filter_closing = FALSE;
}

/* Esc once the prompt is closed: clear a filter that is still applied.
 * TRUE when it did. */
static gboolean
_filter_clear_applied(GgazeWindow *p_win) {
   if (p_win->p_nav == NULL ||
       navigator_get_name_filter(p_win->p_nav) == NULL) {
      return (FALSE);
   }
   navigator_set_name_filter(p_win->p_nav, NULL);
   _filter_set_text(p_win, "");
   _show_status(p_win, "Filter cleared");
   return (TRUE);
}

static void
_filter_open(GgazeWindow *p_win) {
   if (p_win->p_filter_entry == NULL || p_win->p_header == NULL) {
      return;
   }
   _slideshow_stop(p_win, NULL);
   const char *c_query = NULL;
   if (p_win->p_nav != NULL) {
      c_query = navigator_get_name_filter(p_win->p_nav);
   }
   _filter_set_text(p_win, c_query);
   if (gtk_widget_get_parent(p_win->p_filter_entry) == NULL) {
      if (gtk_window_is_fullscreen(GTK_WINDOW(p_win))) {
         gtk_widget_set_halign(p_win->p_filter_entry, GTK_ALIGN_CENTER);
         gtk_widget_set_valign(p_win->p_filter_entry, GTK_ALIGN_START);
         gtk_overlay_add_overlay(GTK_OVERLAY(p_win->p_overlay),
                                 p_win->p_filter_entry);
      } else {
         gtk_widget_set_valign(p_win->p_filter_entry, GTK_ALIGN_CENTER);
         adw_header_bar_set_title_widget(ADW_HEADER_BAR(p_win->p_header),
                                         p_win->p_filter_entry);
      }
   }
   gtk_widget_grab_focus(p_win->p_filter_entry);
   gtk_editable_select_region(GTK_EDITABLE(p_win->p_filter_entry), 0, -1);
   _pause_shortcuts(p_win, TRUE);
}

static void
_filter_activate(GtkSearchEntry *p_entry, gpointer p_data) {
   (void)p_entry;
   _filter_close(GGAZE_WINDOW(p_data), FALSE); /* Enter keeps the filter */
}

static void
_filter_stop(GtkSearchEntry *p_entry, gpointer p_data) {
   (void)p_entry;
   _filter_close(GGAZE_WINDOW(p_data), TRUE); /* Esc clears it */
}

static void
_filter_focus_leave(GtkEventControllerFocus *p_focus, gpointer p_data) {
   (void)p_focus;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->b_disposed || p_win->b_filter_closing) {
      return;
   }
   _filter_close(p_win, FALSE); /* clicked away: keep the filter */
}

static void
_action_filter(GSimpleAction *p_action, GVariant *p_param, gpointer p_data) {
   (void)p_action;
   (void)p_param;
   _filter_open(GGAZE_WINDOW(p_data));
}

static void
_init_filter_entry(GgazeWindow *p_win, GtkWidget *p_header) {
   p_win->p_header = p_header;
   /* Floating at birth: sink a ref we keep until dispose. The header bar
    * holds another while the prompt is its title widget. */
   p_win->p_filter_entry =
      GTK_WIDGET(g_object_ref_sink(gtk_search_entry_new()));
   gtk_widget_set_size_request(p_win->p_filter_entry, 280, -1);
   gtk_search_entry_set_placeholder_text(
      GTK_SEARCH_ENTRY(p_win->p_filter_entry), "Image names");
   g_signal_connect(p_win->p_filter_entry, "changed",
                    G_CALLBACK(_filter_changed), p_win);
   g_signal_connect(p_win->p_filter_entry, "activate",
                    G_CALLBACK(_filter_activate), p_win);
   g_signal_connect(p_win->p_filter_entry, "stop-search",
                    G_CALLBACK(_filter_stop), p_win);
   GtkEventController *p_focus = gtk_event_controller_focus_new();
   g_signal_connect(p_focus, "leave", G_CALLBACK(_filter_focus_leave), p_win);
   gtk_widget_add_controller(p_win->p_filter_entry, p_focus);
}

static const GActionEntry ACTIONS[] = {
   {.name = "prev", .activate = _action_prev},
   {.name = "next", .activate = _action_next},
   {.name = "cursor-down", .activate = _action_cursor_down},
   {.name = "cursor-up", .activate = _action_cursor_up},
   {.name = "page-down", .activate = _action_page_down},
   {.name = "page-up", .activate = _action_page_up},
   {.name = "first", .activate = _action_first},
   {.name = "last", .activate = _action_last},
   {.name = "open", .activate = _action_open},
   {.name = "open-folder", .activate = _action_open_folder},
   {.name = "open-external", .activate = _action_open_external},
   {.name = "run-script", .activate = _action_run_script},
   {.name = "move", .activate = _action_move},
   {.name = "quit", .activate = _action_quit},
   {.name = "trash", .activate = _action_trash},
   {.name = "delete", .activate = _action_delete},
   {.name = "undo", .activate = _action_undo},
   {.name = "compact-grid", .activate = _action_compact_grid},
   {.name = "toggle-view", .activate = _action_toggle_view},
   {.name = "mark", .activate = _action_mark},
   {.name = "mark-all", .activate = _action_mark_all},
   {.name = "clear-marks", .activate = _action_clear_marks},
   {.name = "marked-only", .activate = _action_marked_only},
   {.name = "mark-range", .activate = _action_mark_range},
   {.name = "copy", .activate = _action_copy},
   {.name = "toggle-hints", .activate = _action_toggle_hints},
   {.name = "shortcuts", .activate = _action_shortcuts},
   {.name = "loupe", .activate = _action_loupe},
   {.name = "loupe-smaller", .activate = _action_loupe},
   {.name = "loupe-larger", .activate = _action_loupe},
   {.name = "loupe-left", .activate = _action_loupe},
   {.name = "loupe-right", .activate = _action_loupe},
   {.name = "loupe-up", .activate = _action_loupe},
   {.name = "loupe-down", .activate = _action_loupe},
   {.name = "zoom-in", .activate = _action_zoom},
   {.name = "zoom-out", .activate = _action_zoom},
   {.name = "zoom-reset", .activate = _action_zoom_reset},
   {.name = "pan-left", .activate = _action_pan_left},
   {.name = "pan-right", .activate = _action_pan_right},
   {.name = "extend-up", .activate = _action_extend_up},
   {.name = "extend-down", .activate = _action_extend_down},
   {.name = "enter-large", .activate = _action_enter_large},
   {.name = "menu", .activate = _action_menu},
   {.name = "empty-trash", .activate = _action_empty_trash},
   {.name = "refresh", .activate = _action_refresh},
   {.name = "fullscreen", .activate = _action_fullscreen},
   {.name = "slideshow", .activate = _action_slideshow},
   {.name = "info", .activate = _action_info},
   {.name = "filter", .activate = _action_filter},
   {.name = "back", .activate = _action_back},
   {.name = "parent-folder", .activate = _action_parent_folder},
   {.name = "about", .activate = _action_about},
   {.name = "preferences", .activate = _action_preferences},
   {.name = "enhance", .activate = _action_enhance},
#if GGAZE_HAVE_GEGL
   {.name = "jpeg-export", .activate = _action_batch_export},
   {.name = "repeat-enhance", .activate = _action_repeat_enhance},
#endif
#if GGAZE_HAVE_RAW && GGAZE_HAVE_GEGL
   {.name = "raw-export", .activate = _action_batch_export},
#endif
   {.name = "enhance-save", .activate = _action_enhance_save},
   {.name = "enhance-save-as", .activate = _action_enhance_save},
   {.name = "edit-revert", .activate = _action_edit_revert},
   {.name = "edit-undo", .activate = _action_edit_undo},
   {.name = "edit-redo", .activate = _action_edit_redo},
   {.name = "crop", .activate = _action_crop},
   {.name = "straighten", .activate = _action_straighten},
   {.name = "rotate-cw", .activate = _action_rotate_cw},
   {.name = "rotate-ccw", .activate = _action_rotate_ccw},
};

/* --- drop target --------------------------------------------------------- */

static gboolean
_drop_cb(GtkDropTarget *p_t, const GValue *p_val, gdouble d_x, gdouble d_y,
         gpointer p_data) {
   (void)p_t;
   (void)d_x;
   (void)d_y;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!G_VALUE_HOLDS(p_val, GDK_TYPE_FILE_LIST)) {
      return (FALSE);
   }
   GdkFileList *p_fl    = (GdkFileList *)g_value_get_boxed(p_val);
   GSList      *p_files = gdk_file_list_get_files(p_fl);
   guint        u_n     = g_slist_length(p_files);
   if (u_n == 0) {
      return (FALSE);
   }
   /* Decision Z: many files -> first file's folder in the grid. */
   GFile **pp = g_new(GFile *, u_n);
   guint   u  = 0;
   for (GSList *p_it = p_files; p_it != NULL; p_it = p_it->next) {
      pp[u++] = G_FILE(p_it->data);
   }
   ggaze_window_open_files(p_win, pp, (gint)u_n);
   g_free(pp);
   return (TRUE);
}

/* Drop highlight: a frame around the window content while a file list hovers
 * over it, cleared when it leaves or drops. */
static GdkDragAction
_drop_enter_cb(GtkDropTarget *p_t, gdouble d_x, gdouble d_y, gpointer p_data) {
   (void)p_t;
   (void)d_x;
   (void)d_y;
   gtk_widget_add_css_class(GGAZE_WINDOW(p_data)->p_overlay, "ggaze-drop");
   return (GDK_ACTION_COPY);
}

static void
_drop_leave_cb(GtkDropTarget *p_t, gpointer p_data) {
   (void)p_t;
   gtk_widget_remove_css_class(GGAZE_WINDOW(p_data)->p_overlay, "ggaze-drop");
}

/* --- navigator changed -> reload ----------------------------------------- */

#if GGAZE_HAVE_GEGL
/* The tools' and the enhance controller's "the current file may be another
 * one now" choke point, shared by every path that replaces what
 * navigator.current names: the navigator's "changed" (_nav_changed_cb) and
 * an open (_open_rebuild), which rebuilds the navigator without that signal
 * ever firing for the new file. Both controllers are told on every call
 * and decide for themselves. "changed" fires for every navigator rescan,
 * not only an actual move to a different current file -- notably,
 * Save As can write the "-enhanced" copy into the SAME live-monitored
 * folder, whose GFileMonitor then schedules a debounced rescan that
 * re-emits "changed" a few hundred ms later even though navigator.current
 * never moved. The enhance controller's nav_changed resets only on an
 * actual identity change, so that incidental rescan does not silently
 * discard the still-active preview (tests/test_enhance_flow.c
 * save-twice-in-a-row); the tool controller leaves only when the file is
 * not the one it started on. The tool goes first: the controller's reset
 * drops the transform and a crop tool's override together. */
static void
_edit_state_nav_changed(GgazeWindow *p_win) {
   tool_ctrl_nav_changed(p_win->p_tool_ctrl); /* another file: no tool */
   if (navigator_is_video_file(navigator_get_current(p_win->p_nav))) {
      enhance_ctrl_close(p_win->p_enhance_ctrl);
   }
   enhance_ctrl_nav_changed(p_win->p_enhance_ctrl);
}
#endif

/* TRUE iff a "changed" emission says the picture of navigator.current may
 * be another one now: current moved (or an explicit relist could not vouch
 * for it -- both CURSOR), or the current file itself was rewritten. A
 * listing change around an untouched current file is not: the folder
 * monitor reports one for every file a batch job adds next to it, and
 * re-showing the picture each time reset the zoom, restarted an animation
 * and dismissed the info card for as long as the job ran. */
static gboolean
_nav_change_hits_current(GgazeWindow *p_win, guint u_flags) {
   if ((u_flags & GGAZE_NAV_CURSOR) != 0) {
      return (TRUE);
   }
   return ((u_flags & GGAZE_NAV_CONTENT) != 0 &&
           navigator_was_modified(p_win->p_nav,
                                  navigator_get_current(p_win->p_nav)));
}

static void
_nav_changed_cb(Navigator *p_nav, guint u_flags, gpointer p_data) {
   (void)p_nav;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_nav_change_hits_current(p_win, u_flags)) {
      /* Marks, the removed set, the listing around the current file or
       * other files' contents changed: only the title (mark count,
       * position, remaining count) and the empty state are affected. */
      _update_header(p_win);
      if ((u_flags & GGAZE_NAV_LISTING) != 0) {
         _update_empty_state(p_win);
      }
      return;
   }
#if GGAZE_HAVE_GEGL
   _edit_state_nav_changed(p_win);
#endif
   /* This signal is the single choke point every navigation path funnels
    * through (prev/next/first/last, slideshow auto-advance, grid selection,
    * trash/delete/move advancing past a target, rescan after undo, ...):
    * the info card (`i`) of the PREVIOUS file is taken down here, and a
    * card that was up follows to the new file (_info_follows_nav). Any
    * status message a caller shows right after this (e.g. move / undo)
    * still wins. */
   _info_follows_nav(p_win);
   _load_current(p_win);
   _update_empty_state(p_win);
}

/* Enter/double-click on a cell: switch to large view and show whatever
 * navigator.current now is. The cell's own selection was already routed
 * through _grid_select_gate before this runs, so current may deliberately
 * NOT have moved (a dirty enhance preview put the change behind the
 * Save/Discard/Cancel prompt) -- keeping the still-active preview on screen
 * in that case is _show_texture's job, not this one's (see there). */
static void
_on_grid_activate(GgazeGrid *p_grid, gpointer p_data) {
   (void)p_grid;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_has_image_to_show(p_win)) {
      return; /* Enter with nothing but placeholders and folders */
   }
   _set_view(p_win, GGAZE_VIEW_LARGE);
   _load_current(p_win);
}

/* --- folder browsing (the grid's folder cells) --------------------------- */

typedef struct {
   GgazeWindow *p_win;    /* owned ref */
   GFile       *p_folder; /* owned ref */
} _BrowseCtx;

static void
_browse_ctx_free(gpointer p_data) {
   _BrowseCtx *p_ctx = (_BrowseCtx *)p_data;
   g_object_unref(p_ctx->p_win);
   g_object_unref(p_ctx->p_folder);
   g_free(p_ctx);
}

static gboolean
_browse_idle_cb(gpointer p_data) {
   _BrowseCtx *p_ctx = (_BrowseCtx *)p_data;
   if (!p_ctx->p_win->b_disposed) {
      _open_gated(p_ctx->p_win, p_ctx->p_folder, TRUE, TRUE);
   }
   return (G_SOURCE_REMOVE);
}

/* Open p_folder in the grid as a move within the place being browsed (a
 * folder cell, "..", Backspace): through the same Save/Discard/Cancel gate
 * as any open, keeping the browse root. From an idle, because the request
 * comes out of the grid's own key or activation handler and the open
 * replaces that grid. */
static void
_browse_to(GgazeWindow *p_win, GFile *p_folder) {
   _BrowseCtx *p_ctx = g_new(_BrowseCtx, 1);
   p_ctx->p_win      = (GgazeWindow *)g_object_ref(p_win);
   p_ctx->p_folder   = (GFile *)g_object_ref(p_folder);
   g_idle_add_full(G_PRIORITY_DEFAULT, _browse_idle_cb, p_ctx,
                   _browse_ctx_free);
}

/* Backspace: one view step in large view, retaining marks and edits; in the
 * grid, up as its ".." cell does, bounded by the folder the user opened. */
static void
_action_parent_folder(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_get_view(p_win) == GGAZE_VIEW_LARGE) {
      if (!_back_view_step(p_win)) {
         _set_view(p_win, GGAZE_VIEW_GRID);
      }
      return;
   }
   /* The grid, and the page that stands in for it: a sub-folder that
    * cannot be read (or holds nothing) shows that page, which has no ".."
    * cell -- the key was a no-op there and the folder a dead end. */
   if (p_win->p_nav == NULL) {
      return;
   }
   GFile *p_up = _browse_parent(p_win);
   if (p_up == NULL) {
      _show_status(p_win, "Already in the folder that was opened");
      return;
   }
   _browse_to(p_win, p_up);
   g_object_unref(p_up);
}

/* Enter (global): in the grid, open the highlighted image large -- the same
 * thing the flowbox's own Enter does, but through the shortcuts table so
 * the `?` help lists it and it works when focus wandered off the grid. */
static void
_action_enter_large(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
#if GGAZE_HAVE_GEGL
   if (tool_ctrl_get_tool(p_win->p_tool_ctrl) != GGAZE_TOOL_NONE) {
      tool_ctrl_apply(p_win->p_tool_ctrl); /* Enter commits the tool */
      return;
   }
#endif
   if (p_win->p_nav == NULL || _get_view(p_win) != GGAZE_VIEW_GRID ||
       p_win->p_grid == NULL) {
      return;
   }
   GFile *p_folder = ggaze_grid_get_selected_folder(p_win->p_grid);
   if (p_folder != NULL) {
      _browse_to(p_win, p_folder);
      return;
   }
   ggaze_grid_sync_current(p_win->p_grid);
   _on_grid_activate(p_win->p_grid, p_win);
}

/* F10 / the header-bar button: pop the main menu. */
static void
_action_menu(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (p_win->p_menu_btn != NULL) {
      gtk_menu_button_popup(GTK_MENU_BUTTON(p_win->p_menu_btn));
   }
}

/* What an Empty Trash confirm was raised about, captured when `E` was
 * pressed: the answer arrives asynchronously, and by then the window may
 * show another folder (see _empty_trash_cb). */
typedef struct {
   GgazeWindow *p_win; /* owned ref: outlives the async dialog */
   GFile       *p_dir; /* owned: the folder whose .Trash the prompt counted */
} _EmptyTrashCtx;

static void
_empty_trash_ctx_free(_EmptyTrashCtx *p_ctx) {
   g_clear_object(&p_ctx->p_dir);
   g_object_unref(p_ctx->p_win);
   g_free(p_ctx);
}

/* TRUE iff the window still shows p_dir, the folder an Empty Trash confirm
 * asked about -- the same question delete_confirm_targets_still_current
 * answers for `D`. p_win->p_trash is always the OPEN folder's bin, so
 * without this an open / drop behind the prompt had "Empty Trash" delete
 * the new folder's binned files, which the prompt never counted. */
static gboolean
_empty_trash_still_current(GgazeWindow *p_win, GFile *p_dir) {
   return (p_win->p_nav != NULL && p_win->p_trash != NULL &&
           g_file_equal(navigator_get_dir(p_win->p_nav), p_dir));
}

/* Empty the open folder's .Trash and say how it went. */
static void
_empty_trash_now(GgazeWindow *p_win) {
   GError *p_err  = NULL;
   guint   u_done = 0;
   char   *c_msg  = NULL;
   fileops_flush(p_win->p_fileops); /* the worker borrows the Trash */
   if (trash_empty(p_win->p_trash, &u_done, &p_err)) {
      c_msg = g_strdup_printf("Emptied Trash (%u file%s)", u_done,
                              u_done == 1 ? "" : "s");
      /* Nothing in the Trash is restorable any more. Only then: after a
       * FAILED empty the engine keeps the batches still in .Trash, and
       * resetting the record lost their order relative to a move. */
      undo_reset(p_win->p_undo);
   } else {
      c_msg = g_strdup_printf("Empty Trash failed after %u: %s", u_done,
                              p_err != NULL ? p_err->message : "?");
      g_clear_error(&p_err);
   }
   _show_status(p_win, c_msg);
   g_free(c_msg);
}

/* Empty Trash confirm answered. p_data is the _EmptyTrashCtx (owned here).
 * Only the "Empty Trash" button itself is a yes -- a dismissal or a cancel
 * comes back as an error or another index -- and only for the folder the
 * prompt was about: with another one open by now, nothing is deleted
 * anywhere and the status line says why. */
static void
_empty_trash_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   _EmptyTrashCtx *p_ctx = (_EmptyTrashCtx *)p_data;
   GgazeWindow    *p_win = p_ctx->p_win;
   GError         *p_err = NULL;
   int             i_btn =
      gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(p_src), p_res, &p_err);
   gboolean b_yes = (p_err == NULL && i_btn == 1);
   g_clear_error(&p_err);
   if (p_win->u_empty_trash_asking > 0) {
      p_win->u_empty_trash_asking--; /* answered: the window may close */
   }
   if (b_yes && !p_win->b_disposed) {
      if (_empty_trash_still_current(p_win, p_ctx->p_dir)) {
         _empty_trash_now(p_win);
      } else {
         _show_status(p_win, "Trash not emptied — the folder changed "
                             "while the prompt was open");
      }
   }
   _empty_trash_ctx_free(p_ctx);
}

/* Ctrl+r: re-read the folder and forget the removed entries, so the grid's
 * grey placeholders for trashed / deleted images go and the cells close up.
 * Deliberately a key of its own: a trash or delete leaves every other cell
 * where it was, so the eye (and the cursor) keep their place while culling;
 * the grid is only re-packed when the user asks for it. `u` still restores
 * the last trashed file afterwards. */
static void
_action_refresh(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win)) {
      return;
   }
   fileops_flush(p_win->p_fileops); /* what is being removed is removed */
   navigator_refresh(p_win->p_nav); /* "changed" -> grid + reload */
   _show_status(p_win, "Folder refreshed");
}

/* `E` / main menu "Empty Trash": permanently delete the folder's .Trash
 * contents after a confirm (no undo past this point). The folder the prompt
 * counts is captured here and re-checked when the answer comes
 * (_empty_trash_cb): the dialog is not an application window, so a
 * single-instance open can replace the folder behind it. */
static void
_action_empty_trash(GSimpleAction *p_a, GVariant *p_v, gpointer p_data) {
   (void)p_a;
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (!_require_folder(p_win) || p_win->p_trash == NULL) {
      return;
   }
   fileops_flush(p_win->p_fileops); /* a `d` still on its way counts */
   guint u_n = trash_count(p_win->p_trash);
   if (u_n == 0) {
      _show_status(p_win, "Trash is already empty");
      return;
   }
   GtkAlertDialog *p_dlg = gtk_alert_dialog_new(
      "Permanently delete %u file%s in this folder's Trash?", u_n,
      u_n == 1 ? "" : "s");
   gtk_alert_dialog_set_detail(p_dlg, "This cannot be undone.");
   gtk_alert_dialog_set_buttons(
      p_dlg, (const char *[]){hints_enabled() ? "_Cancel (Alt+c)" : "_Cancel",
                              hints_enabled() ? "_Empty Trash (Alt+e)"
                                              : "_Empty Trash",
                              NULL});
   gtk_alert_dialog_set_cancel_button(p_dlg, 0);
   _EmptyTrashCtx *p_ctx = g_new0(_EmptyTrashCtx, 1);
   p_ctx->p_win          = g_object_ref(p_win);
   p_ctx->p_dir          = g_object_ref(navigator_get_dir(p_win->p_nav));
   p_win->u_empty_trash_asking++; /* holds the window open, see the close
                                   * request */
   gtk_alert_dialog_choose(p_dlg, GTK_WINDOW(p_win), NULL, _empty_trash_cb,
                           p_ctx);
   g_object_unref(p_dlg);
}

/* --- load current into the viewer ---------------------------------------- */

/* b_decoded says p_tex is the current file's own decode (a cache hit, a
 * finished load): the one kind of texture the enhance controller learns
 * the original from. A progressive loader's low-res partial and the
 * controller's own textures pass FALSE. */
static void
_show_texture(GgazeWindow *p_win, GdkTexture *p_tex, gboolean b_decoded) {
   /* Only update the viewer's texture here; do NOT force the stack to "large".
    * The stack is owned by the caller: file-open / toggle / grid-activate set
    * "large" themselves before loading, and directory-open sets "grid".
    * Forcing large here would yank a just-opened folder back out of the grid
    * view the moment its first image finishes loading.
    *
    * Every path that puts an image on screen funnels through here -- cache
    * hit, progressive partial, full async result, hold-Space, the finished
    * enhance itself -- which is why the enhance-preview override lives here
    * rather than at any single call site (tu0 review round 2, findings c/e).
    * Point-patching _on_grid_activate was not enough: the pipeline only
    * paints synchronously on a texturecache HIT, so on a miss the async
    * finish landed after the restore and the plain original won the race;
    * and the view toggle (`t`, `t`) never had the patch at all.
    *
    * The same funnel is where the controller learns the current file's
    * original: every decode the viewer is handed goes past it here, so the
    * identity it remembers is exactly the object on screen -- also after a
    * same-file reload that decoded a new one (the file touched, a preset
    * discarded), which an identity looked up once from the cache missed. */
   GgazeViewer *p_viewer = GGAZE_VIEWER(p_win->p_viewer);
   GFile       *p_file   = p_tex != NULL && p_win->p_nav != NULL
                              ? navigator_get_current(p_win->p_nav)
                              : NULL;
   /* The last preset going off reloads the original through viewload.
    * Even on a cache miss it belongs to the same view. A new file
    * starts fitted, whichever of its partial, original or edit wins. */
   gboolean b_same = p_file != NULL && p_win->p_view_file != NULL &&
                     g_file_equal(p_file, p_win->p_view_file);
   g_set_object(&p_win->p_view_file, p_file);
   GdkTexture *p_shown = p_tex;
   gboolean    b_hold  = FALSE;
#if GGAZE_HAVE_GEGL
   EnhanceCtrl *p_ctrl = p_win->p_enhance_ctrl;
   if (b_decoded) {
      enhance_ctrl_texture_shown(p_ctrl, p_tex);
   }
   p_shown             = enhance_ctrl_override_texture(p_ctrl, p_tex);
   b_hold              = enhance_ctrl_is_hold_original(p_ctrl);
   GdkTexture *p_right = enhance_ctrl_split_preview(p_ctrl);
   if (b_same && p_right != NULL && p_shown != p_right) {
      ggaze_viewer_set_comparison(p_viewer, p_shown, p_right);
      _sync_info_plot(p_win);
      return;
   }
#else
   (void)b_decoded;
#endif
   if (b_same) {
      ggaze_viewer_set_preview(p_viewer, p_shown, b_hold);
   } else {
      ggaze_viewer_set_texture(p_viewer, p_shown);
   }
   /* After the override, so the card plots what is actually on screen. */
   _sync_info_plot(p_win);
}

#if GGAZE_HAVE_VIDEO
/* Grid selection must never start audio or keep an old movie running.
 * Allocate the controls lazily on the first clip shown large. */
static gboolean
_route_video(GgazeWindow *p_win) {
   GFile   *p_cur      = navigator_get_current(p_win->p_nav);
   gboolean b_clip     = navigator_is_video_file(p_cur);
   gboolean b_playback = b_clip && _get_view(p_win) == GGAZE_VIEW_LARGE;
   if (!b_clip) {
      if (_showing_video(p_win)) {
         _set_view(p_win, GGAZE_VIEW_LARGE);
      }
      _sync_media_actions(p_win, FALSE, FALSE);
      viewload_set_navigator(p_win->p_viewload, p_win->p_nav);
      return (FALSE);
   }
   viewload_set_navigator(p_win->p_viewload, NULL);
   _show_texture(p_win, NULL, TRUE);
   info_overlay_clear_standing(p_win->p_info);
   _sync_media_actions(p_win, TRUE, b_playback);
   if (b_playback) {
      if (p_win->p_video == NULL) {
         GSettings *p_gs = p_win->p_settings != NULL
                              ? settings_get_gsettings(p_win->p_settings)
                              : NULL;
         p_win->p_video  = video_view_new(p_gs);
         gtk_stack_add_named(GTK_STACK(p_win->p_stack),
                             video_view_widget(p_win->p_video), "video");
      }
      gtk_stack_set_visible_child_name(GTK_STACK(p_win->p_stack), "video");
      gtk_widget_set_visible(p_win->p_side_slot, FALSE);
      video_view_open(p_win->p_video, p_cur);
   }
   _update_header(p_win);
   return (TRUE);
}
#endif

/* Show navigator.current through the ViewLoad pipeline (texture LRU, one
 * active load, prefetch, last-write-wins -- see viewload.h). Counted for
 * the ggaze_window_load_count seam: a cache hit is a load too, since the
 * count pins how often a path ASKED for the current file, not how often
 * the decoder ran. */
static void
_load_current(GgazeWindow *p_win) {
   if (p_win->p_nav == NULL) {
      return;
   }
   p_win->u_load_count++;
#if GGAZE_HAVE_VIDEO
   if (_route_video(p_win)) {
      return;
   }
#endif
   viewload_load_current(p_win->p_viewload);
}

/* --- ViewLoad host ops (the pipeline's view back into the window) ------- */

static void
_vl_show_texture(gpointer p_host, GdkTexture *p_tex) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (p_tex != NULL && p_win->p_info != NULL) {
      /* The picture is here: a "Cannot show ..." left by an earlier
       * attempt at this file (rewritten since, or refreshed) is over. */
      info_overlay_clear_standing(p_win->p_info);
   }
   _show_texture(p_win, p_tex, TRUE);
}

/* A low-res stand-in for the file still decoding: shown like any texture
 * (an active preview still wins over it), but it is not the original and
 * nothing may remember it as such -- the full decode replaces it. */
static void
_vl_show_partial(gpointer p_host, GdkTexture *p_tex) {
   _show_texture(GGAZE_WINDOW(p_host), p_tex, FALSE);
}

static void
_vl_update_header(gpointer p_host) {
   _update_header(GGAZE_WINDOW(p_host));
}

/* The current file cannot be shown and the canvas is blank: the reason
 * stays on screen until the user navigates on. It used to be a status
 * line -- gone after a few seconds, leaving a black view and no word. */
static void
_vl_show_failure(gpointer p_host, const char *c_msg) {
   info_overlay_show_standing(GGAZE_WINDOW(p_host)->p_info, c_msg);
}

/* How long a load may take before the view says "Loading…": shorter ones
 * (nearly all, with the prefetch) would only make the pill flicker. */
#define GGAZE_LOADING_NOTICE_MS 300

static gboolean
_loading_notice_cb(gpointer p_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   p_win->u_loading   = 0;
   gtk_widget_set_visible(p_win->p_loading, TRUE);
   return (G_SOURCE_REMOVE);
}

/* A visible load started or ended (viewload). While one is in flight the
 * picture on screen is still the PREVIOUS file's, under the new file's
 * title: after a moment the view says so, so nobody judges -- or trashes
 * -- an image by a picture that is not its own. */
static void
_vl_set_loading(gpointer p_host, gboolean b_loading) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (p_win->u_loading != 0) {
      g_source_remove(p_win->u_loading);
      p_win->u_loading = 0;
   }
   if (b_loading) {
      p_win->u_loading =
         g_timeout_add(GGAZE_LOADING_NOTICE_MS, _loading_notice_cb, p_win);
   } else if (p_win->p_loading != NULL) {
      gtk_widget_set_visible(p_win->p_loading, FALSE);
   }
}

/* A rapid step can reuse the grid without scheduling another decode.
 * Only the final load may teach the editor the original dimensions. */
static void
_vl_show_cached_preview(gpointer p_host, GFile *p_file) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (p_win->p_grid != NULL && _get_view(p_win) == GGAZE_VIEW_LARGE) {
      GdkTexture *p_tex = ggaze_grid_get_preview(p_win->p_grid, p_file);
      if (p_tex != NULL) {
         _vl_show_partial(p_win, p_tex);
      }
   }
}

static const ViewLoadHostOps _VIEWLOAD_OPS = {
   .show_cached_preview = _vl_show_cached_preview,
   .show_texture        = _vl_show_texture,
   .show_partial        = _vl_show_partial,
   .update_header       = _vl_update_header,
   .show_failure        = _vl_show_failure,
   .set_loading         = _vl_set_loading,
};

#if GGAZE_HAVE_GEGL
/* The title's preview suffix: "Auto-fix, Brightness +0.6  \u00b7  90\u00b0
 * CW, crop" -- the enabled presets (a strength that is not the preset's
 * default named with it, 8i2) and the transform, each only when present,
 * NULL when neither. Caller frees. */
static char *
_enhance_suffix(GgazeWindow *p_win) {
   if (p_win->p_enhance_ctrl == NULL) {
      return (NULL);
   }
   char *c_presets = enhancer_describe_state(
      enhance_ctrl_get_presets(p_win->p_enhance_ctrl),
      enhance_ctrl_get_mask(p_win->p_enhance_ctrl),
      enhance_ctrl_get_strengths(p_win->p_enhance_ctrl));
   /* The original's size (0x0 while unknown) lets the suffix tell a crop
    * the chain applies from one lying outside the straightened view. */
   gint i_ow = 0;
   gint i_oh = 0;
   if (!enhance_ctrl_get_orig_size(p_win->p_enhance_ctrl, &i_ow, &i_oh)) {
      i_ow = 0;
      i_oh = 0;
   }
   char *c_xf = transform_describe(
      enhance_ctrl_get_transform(p_win->p_enhance_ctrl), i_ow, i_oh);
   char *c_out = NULL;
   if (c_presets != NULL && c_xf != NULL) {
      c_out = g_strdup_printf("%s  \u00b7  %s", c_presets, c_xf);
   } else if (c_presets != NULL) {
      c_out = g_strdup(c_presets);
   } else if (c_xf != NULL) {
      c_out = g_strdup(c_xf);
   }
   g_free(c_presets);
   g_free(c_xf);
   return (c_out);
}
#endif

static char *_title_with_filter(char *c_title, Navigator *p_nav);

/* "<file> · n/total" (live images on both sides), or "<folder> · 0/N" when
 * nothing is current, plus " · N marked" when marks exist, plus " · /query"
 * while a name filter is on. NULL without a folder. Caller frees. */
static gchar *
_title_for_nav(Navigator *p_nav) {
   gchar *c_title = NULL;
   {
      GFile *p_cur       = navigator_get_current(p_nav);
      guint  u_remaining = navigator_get_remaining(p_nav);
      guint  u_total     = navigator_get_count(p_nav);
      if (p_cur != NULL) {
         /* "n/total" over LIVE entries on both sides: the position among
          * the not-yet-trashed images over how many of those remain. The
          * old listing-index numerator overtook the denominator ("6/5")
          * as soon as anything was trashed. */
         char *c_name = pathutil_display_basename(p_cur);
         guint u_pos  = navigator_get_live_position(p_nav);
         c_title =
            g_strdup_printf("%s  \u00b7  %u/%u", c_name, u_pos, u_remaining);
         g_free(c_name);
      } else {
         /* Nothing current: keep the folder name and the count on screen
          * instead of a bare "ggaze". */
         char *c_folder = pathutil_display_basename(navigator_get_dir(p_nav));
         c_title = g_strdup_printf("%s  \u00b7  0/%u", c_folder, u_total);
         g_free(c_folder);
      }
      /* Append the marked count so multi-selection is visible in the
       * title, with a check mark when the image on screen is one of them
       * (in the large view nothing else tells). */
      guint u_marks = navigator_get_mark_count(p_nav);
      if (u_marks > 0 && c_title != NULL) {
         GFile   *p_at  = navigator_get_current(p_nav);
         gboolean b_cur = (p_at != NULL && navigator_is_marked(p_nav, p_at));

         char *c_tmp = g_strdup_printf("%s  \u00b7  %s%u marked", c_title,
                                       b_cur ? "\u2713 " : "", u_marks);
         g_free(c_title);
         c_title = c_tmp;
      }
      c_title = _title_with_filter(c_title, p_nav);
   }
   return (c_title);
}

/* Append "· /query" while a name filter is on, so a closed prompt still
 * shows what the listing is narrowed to. A long query is cut. Caller
 * passes ownership of c_title and gets it back. */
static char *
_title_with_filter(char *c_title, Navigator *p_nav) {
   if (c_title != NULL && navigator_get_marked_only(p_nav)) {
      char *c_new = g_strconcat(c_title, "  ·  Marked only", NULL);
      g_free(c_title);
      c_title = c_new;
   }
   const char *c_query = navigator_get_name_filter(p_nav);
   if (c_title == NULL || c_query == NULL || c_query[0] == '\0') {
      return (c_title);
   }
   glong i_len  = g_utf8_strlen(c_query, -1);
   char *c_show = g_utf8_substring(c_query, 0, MIN(i_len, 40));
   /* The printf stays out of the assignment run above: clang-format 18
    * and 22 wrap a multi-line call inside AlignConsecutive differently. */
   char *c_out = g_strdup_printf("%s  \u00b7  /%s%s", c_title, c_show,
                                 (i_len > 40) ? "\u2026" : "");
   g_free(c_show);
   g_free(c_title);
   return (c_out);
}

static void
_update_header(GgazeWindow *p_win) {
   gchar *c_title = p_win->p_nav != NULL ? _title_for_nav(p_win->p_nav) : NULL;
#if GGAZE_HAVE_GEGL
   /* Append what the preview does to the image: the enabled preset names
    * (comma-joined) and the transform ("90° CW, crop"), when any. */
   char *c_suffix = c_title != NULL ? _enhance_suffix(p_win) : NULL;
   if (c_suffix != NULL) {
      char *c_tmp = g_strdup_printf("%s  \u00b7  %s", c_title, c_suffix);
      g_free(c_title);
      c_title = c_tmp;
      g_free(c_suffix);
   }
#endif
   if (c_title == NULL) {
      c_title = g_strdup("ggaze");
   }
   gtk_window_set_title(GTK_WINDOW(p_win), c_title);
   g_free(c_title);
}

/* --- GObject ------------------------------------------------------------- */

/* Cancel the `D` delete-confirm dialog, for the same reason save_gate_dispose
 * cancels the Save prompt: nothing but the dialog itself can finish its GTask,
 * so without this the _DeleteCtx -- and the deep copy of the captured target
 * list it carries -- was simply abandoned when the window went away.
 *
 * The cancel resolves the dialog as "not confirmed", which is the only honest
 * answer here and the safe one twice over: _delete_confirm_answered_yes sees
 * the cancel's error and refuses, and dispose has already cleared p_nav, so
 * ggaze_window_delete_captured would refuse as well.
 *
 * Not under GGAZE_HAVE_GEGL, unlike the enhance dispose above: this dialog
 * exists in every build. Cancelling a NULL cancellable is a no-op, so no
 * guard is needed for the (usual) case where no confirm is up. */
static void
_delete_confirm_dispose(GgazeWindow *p_win) {
   delete_confirm_dispose(p_win->p_delete_confirm);
}

static void
ggaze_window_dispose(GObject *p_obj) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_obj);
   p_win->b_disposed = TRUE; /* async callbacks check this before touching UI */
#if GGAZE_HAVE_VIDEO
   g_clear_pointer(&p_win->p_video, video_view_delete);
#endif
   g_clear_object(&p_win->p_view_file);
   viewload_dispose(p_win->p_viewload); /* cancels loads; before the nav */
   if (p_win->p_nav != NULL) {
      g_signal_handlers_disconnect_by_data(p_win->p_nav, p_win);
      if (p_win->p_grid != NULL) {
         ggaze_grid_detach(p_win->p_grid); /* before the nav is freed */
      }
      g_clear_object(&p_win->p_nav);
   }
   g_clear_object(&p_win->p_browse_root);
   popup_list_delete(&p_win->p_open_ext_pop);
   popup_list_delete(&p_win->p_run_script_pop);
   popup_list_delete(&p_win->p_move_pop);
   if (p_win->p_batch != NULL) {
      g_object_remove_weak_pointer(G_OBJECT(p_win->p_batch),
                                   (gpointer *)&p_win->p_batch);
      gtk_window_destroy(p_win->p_batch);
      p_win->p_batch = NULL;
   }
   _delete_confirm_dispose(p_win);
   save_gate_dispose(p_win->p_save_gate);
#if GGAZE_HAVE_GEGL
   tool_ctrl_dispose(p_win->p_tool_ctrl); /* drops the viewer overlay */
   enhance_ctrl_dispose(p_win->p_enhance_ctrl);
#endif
   if (p_win->u_slideshow != 0) {
      g_source_remove(p_win->u_slideshow);
      p_win->u_slideshow = 0;
   }
   if (p_win->u_loading != 0) {
      g_source_remove(p_win->u_loading);
      p_win->u_loading = 0;
   }
   info_overlay_dispose(p_win->p_info); /* timer + in-flight decode; no
                                         * widget touch after this */
   fileops_set_folder(p_win->p_fileops, NULL, NULL);
   g_clear_pointer(&p_win->p_trash, trash_delete);
   g_clear_pointer(&p_win->p_thumb, thumbnail_delete);
   g_clear_pointer(&p_win->p_runner, runner_delete);
   g_clear_pointer(&p_win->p_opener, opener_delete);
   g_clear_pointer(&p_win->p_mover, mover_delete);
   g_clear_pointer(&p_win->p_fileops, fileops_delete);
   g_clear_pointer(&p_win->p_undo, undo_delete);
   g_clear_pointer(&p_win->p_settings, settings_delete);
   /* The prompt's entry is ours (ref_sink). While b_keys_paused the
    * shortcut controller is ours too; otherwise the window still holds it. */
   if (p_win->b_keys_paused) {
      g_clear_object(&p_win->p_shortcuts);
      p_win->b_keys_paused = FALSE;
   }
   g_clear_object(&p_win->p_filter_entry);
   /* p_stack/p_viewer/p_grid are GtkWidgets parented to the window; GTK
    * releases them. */
   G_OBJECT_CLASS(ggaze_window_parent_class)->dispose(p_obj);
}

static void ggaze_window_finalize(GObject *p_obj);

static void
ggaze_window_class_init(GgazeWindowClass *p_klass) {
   GObjectClass *p_obj_class = G_OBJECT_CLASS(p_klass);
   p_obj_class->dispose      = ggaze_window_dispose;
   p_obj_class->finalize     = ggaze_window_finalize;
}

/* p_delete_confirm, p_save_gate, p_viewload, p_info and p_enhance_ctrl are
 * freed here (not in dispose): a pending dialog's ctx (and the enhance
 * controller's in-flight async ctx) holds an owned ref to the WINDOW, so the
 * window object -- and thus these helpers -- outlive the dialog. Dispose only
 * cancels them (delete_confirm_dispose / save_gate_dispose /
 * enhance_ctrl_dispose); finalize frees the helpers once the last ctx has
 * dropped its window ref. */
static void
ggaze_window_finalize(GObject *p_obj) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_obj);
   g_clear_pointer(&p_win->p_delete_confirm, delete_confirm_delete);
   g_clear_pointer(&p_win->p_save_gate, save_gate_delete);
   g_clear_pointer(&p_win->p_viewload, viewload_delete);
   g_clear_pointer(&p_win->p_info, info_overlay_delete);
#if GGAZE_HAVE_GEGL
   g_clear_pointer(&p_win->p_edit_mode, edit_mode_delete); /* routes to both
                                                            * below */
   g_clear_pointer(&p_win->p_tool_ctrl, tool_ctrl_delete);
   g_clear_pointer(&p_win->p_enhance_ctrl, enhance_ctrl_delete);
#endif
   G_OBJECT_CLASS(ggaze_window_parent_class)->finalize(p_obj);
}

/* The small ggaze stylesheet: mark badges (the navigator's mark API has no
 * visual representation without it), the status line, the drop target,
 * the edit panel's preset rows and key badges, and the key-hint bar. */
static const char _GGAZE_CSS[] =
   "button.ggaze-header-key, menubutton.ggaze-header-key > button {"
   " padding-left: 5px; padding-right: 5px; }"
   "/* marked-thumbnail badge (multi-selection). */\n"
   /* A trashed / deleted image's cell: a grey box where the picture was,
    * holding its place in the grid until a refresh (Ctrl+r). Its caption
    * (the box's own label) is dimmed; the notice inside the box says what
    * to do and has to stay readable, in the light style too. */
   ".ggaze-removed {\n"
   "  background-color: alpha(currentColor, 0.14);\n"
   "  border-radius: 6px;\n"
   "}\n"
   ".ggaze-removed > label {\n"
   "  opacity: 0.45;\n"
   "}\n"
   ".ggaze-removed-hint {\n"
   "  opacity: 0.8;\n"
   "}\n"
   /* Every grid cell carries the border a mark colours, transparent until
    * then. The border used to exist on marked cells only, which made a
    * marked cell 4px larger -- and, the grid being homogeneous, EVERY cell:
    * the first mark of a selection grew all rows and shifted the whole
    * view, and deleting the selection shrank it back. */
   ".ggaze-cell {\n"
   "  border: 2px solid transparent;\n"
   "  border-radius: 4px;\n"
   "}\n"
   /* A folder cell's preview is an image; the badge keeps it readable as
    * a folder. Symbolic icon, so `color` is the glyph. */
   ".ggaze-video-badge { background: rgba(0,0,0,0.75); color: white; "
   "border-radius: 4px; padding: 1px 4px; }\n"
   ".ggaze-folder-badge {\n"
   "  background-color: rgba(0, 0, 0, 0.55);\n"
   "  color: #ffffff;\n"
   "  border-radius: 4px;\n"
   "  padding: 2px;\n"
   "}\n"
   "/* @accent_bg_color / @accent_fg_color: libadwaita's named colours\n"
   " * (1.0 on), so the marks, the drop frame and an enabled preset follow\n"
   " * the user's accent colour and high-contrast mode instead of one\n"
   " * hard-coded GNOME blue. */\n"
   ".ggaze-marked {\n"
   "  border: 2px solid @accent_bg_color;\n"
   "  border-radius: 4px;\n"
   "  background-color: alpha(@accent_bg_color, 0.15);\n"
   "}\n"
   ".ggaze-compact, .ggaze-compact > flowboxchild, "
   ".ggaze-compact .ggaze-cell { margin: 0; padding: 0; "
   "border: none; border-radius: 0; }\n"
   ".ggaze-compact > flowboxchild:selected { outline: 2px solid white; "
   "outline-offset: -2px; }\n"
   ".ggaze-compact .ggaze-marked { color: @accent_bg_color; "
   "outline: 4px solid @accent_bg_color; outline-offset: -4px; }\n"
   "/* status line / EXIF card over the picture. */\n"
   ".ggaze-info {\n"
   "  background-color: rgba(0, 0, 0, 0.7);\n"
   "  color: #ffffff;\n"
   "  padding: 6px 10px;\n"
   "  border-radius: 6px;\n"
   "}\n"
   "/* file list hovering over the window (drop target). */\n"
   ".ggaze-drop {\n"
   "  box-shadow: inset 0 0 0 3px @accent_bg_color;\n"
   "}\n"
   "/* edit panel preset row: compact; an enabled one is\n"
   " * highlighted AND checked (enhance-ui.c). */\n"
   ".ggaze-enhance-card {\n"
   "  padding: 3px 6px;\n"
   "  font-weight: normal;\n"
   "}\n"
   ".ggaze-enhance-on {\n"
   "  background-color: @accent_bg_color;\n"
   "  color: @accent_fg_color;\n"
   "  font-weight: bold;\n"
   "}\n"
   ".ggaze-enhance-check {\n"
   "  opacity: 0;\n"
   "}\n"
   ".ggaze-enhance-on .ggaze-enhance-check {\n"
   "  opacity: 1;\n"
   "}\n"
   "/* the selected card (j / k, 8i2): a ring in the text colour, so it\n"
   " * reads on an off card and on an on card's fill alike. */\n"
   ".ggaze-enhance-selected {\n"
   "  outline: 2px solid currentColor;\n"
   "  outline-offset: -2px;\n"
   "}\n"
   "/* a tunable card's strength and slider: compact. */\n"
   ".ggaze-enhance-value {\n"
   "  opacity: 0.8;\n"
   "}\n"
   ".ggaze-enhance-scale {\n"
   "  margin: 0 6px;\n"
   "  padding: 0;\n"
   "}\n"
   "/* the key a panel button fires (a dim badge). */\n"
   ".ggaze-key {\n"
   "  font-weight: bold;\n"
   "}\n"
   "/* the key-hint bar under the large view (edit-mode.c). */\n"
   ".ggaze-hint-bar {\n"
   "  background-color: rgba(0, 0, 0, 0.85);\n"
   "  color: #ffffff;\n"
   "  padding: 6px 12px;\n"
   "}\n"
   ".ggaze-hint-bar button { padding: 3px 8px; }\n"
   ".ggaze-full-menu:not(:hover):not(:focus-within) > button, "
   ".ggaze-full-menu:not(:hover):not(:focus-within) > menubutton > button "
   "{ opacity: 0; }\n";

/* A pill over the view: a spinner and c_text, centred horizontally, hidden
 * until someone shows it. It takes no clicks, so it never steals a drag or
 * a tool's gesture. */
static GtkWidget *
_new_pill(GtkOverlay *p_overlay, const char *c_text, GtkAlign e_valign) {
   GtkWidget *p_box  = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   GtkWidget *p_spin = gtk_spinner_new();
   gtk_spinner_start(GTK_SPINNER(p_spin));
   gtk_box_append(GTK_BOX(p_box), p_spin);
   gtk_box_append(GTK_BOX(p_box), gtk_label_new(c_text));
   gtk_widget_add_css_class(p_box, "ggaze-info");
   gtk_widget_set_halign(p_box, GTK_ALIGN_CENTER);
   gtk_widget_set_valign(p_box, e_valign);
   gtk_widget_set_margin_top(p_box, 12);
   gtk_widget_set_can_target(p_box, FALSE);
   gtk_widget_set_visible(p_box, FALSE);
   gtk_overlay_add_overlay(p_overlay, p_box);
   return (p_box);
}

/* Load _GGAZE_CSS once for the display. */
static void
_ensure_css(void) {
   static gboolean b_done = FALSE;
   if (b_done) {
      return;
   }
   b_done                = TRUE;
   GtkCssProvider *p_css = gtk_css_provider_new();
   gtk_css_provider_load_from_string(p_css, _GGAZE_CSS);
   GdkDisplay *p_disp = gdk_display_get_default();
   if (p_disp != NULL) {
      gtk_style_context_add_provider_for_display(
         p_disp, GTK_STYLE_PROVIDER(p_css),
         GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   }
   g_object_unref(p_css);
}

#if GGAZE_HAVE_GEGL
/* Create the GEGL enhance controller and install the hold-Space compare
 * key controller, extracted out of ggaze_window_init to keep it under
 * CLAUDE.md's 50-line hard limit. Hold-Space (docs/ui-and-interactions.md
 * "Compare original vs modified") needs press AND release, which
 * shortcuts.c's GtkShortcutController (action triggers fire on press only)
 * cannot express, so this is a dedicated key controller straight on the
 * window, capture phase like the popovers' own controllers. The edit
 * controller ignores comparison when there are no edits, including
 * during video playback. */
static void
_init_enhance_state(GgazeWindow *p_win) {
   p_win->p_enhance_ctrl = enhance_ctrl_new(&_ENHANCE_OPS, p_win);

   g_signal_connect(p_win, "notify::is-active",
                    G_CALLBACK(_window_activity_changed), NULL);
   GtkEventController *p_space_kc = gtk_event_controller_key_new();
   gtk_event_controller_set_propagation_phase(p_space_kc, GTK_PHASE_CAPTURE);
   g_signal_connect(p_space_kc, "key-pressed", G_CALLBACK(_space_pressed_cb),
                    p_win);
   g_signal_connect(p_space_kc, "key-released", G_CALLBACK(_space_released_cb),
                    p_win);
   gtk_widget_add_controller(GTK_WIDGET(p_win), p_space_kc);
}

/* Create the crop / straighten tool controller (it needs the viewer, so this
 * runs after _init_stack_and_viewer, unlike _init_enhance_state), the
 * edit-key router over it and the panel -- see _key_router_cb for why the
 * modes' keys must be claimed before the global shortcut table sees them.
 * The router's key-hint bar goes under the large view, in the column
 * _init_info_overlay built around the overlay. */
/* The "Rendering…" pill at the top of the view, over the picture, hidden
 * until a preview render has been pending for a while (_ec_show_busy,
 * 8l2). */
static void
_init_busy_indicator(GgazeWindow *p_win) {
   p_win->p_busy = _new_pill(GTK_OVERLAY(p_win->p_overlay), "Rendering\u2026",
                             GTK_ALIGN_START);
}

static void
_init_tool_state(GgazeWindow *p_win) {
   p_win->p_tool_ctrl = tool_ctrl_new(p_win->p_enhance_ctrl, &_TOOL_OPS, p_win);
   p_win->p_edit_mode = edit_mode_new(GTK_WIDGET(p_win), p_win->p_enhance_ctrl,
                                      p_win->p_tool_ctrl);
   GtkWidget *p_column = gtk_widget_get_parent(p_win->p_overlay);
   gtk_box_append(GTK_BOX(p_column),
                  edit_mode_get_hint_bar(p_win->p_edit_mode));
   _init_busy_indicator(p_win);
}
#endif

/* --- key router ----------------------------------------------------------- */

/* TRUE iff u_keyval + e_state is a key that a widget below the window
 * answers with a binding of its own in e_view, before the shortcut table
 * (consulted in the bubble phase at the root) gets to see it:
 *   - the four arrows: GtkWindow moves the keyboard focus with them, so in
 *     the large view only the vi keys and the Page keys changed the image;
 *   - in the grid, GtkFlowBox moves its own cursor with the arrows and the
 *     Page keys, Home and End (ignoring folders and gaps), activates
 *     on Return / keypad Enter and takes Ctrl+a and Ctrl+Shift+a for
 *     select/unselect all, even in SINGLE selection mode. */
static gboolean
_widget_bound_key(GgazeViewMode e_view, guint u_keyval,
                  GdkModifierType e_state) {
   gboolean b_grid = (e_view == GGAZE_VIEW_GRID);
   switch (u_keyval) {
   case GDK_KEY_Left:
   case GDK_KEY_Right:
   case GDK_KEY_Up:
   case GDK_KEY_Down:
      return (b_grid || e_view == GGAZE_VIEW_LARGE);
   case GDK_KEY_Home:
   case GDK_KEY_End:
   case GDK_KEY_Page_Up:
   case GDK_KEY_Page_Down:
   case GDK_KEY_Return:
   case GDK_KEY_KP_Enter:
      return (b_grid);
   case GDK_KEY_a:
   case GDK_KEY_A:
      return (b_grid && (e_state & GDK_CONTROL_MASK) != 0);
   default:
      return (FALSE);
   }
}

/* TRUE iff the grid keys are the router's to take: the grid is on screen
 * and the keyboard focus is in it (or nowhere). With the focus elsewhere
 * -- a header-bar button reached with Tab -- Return presses that button
 * and the arrows move between the buttons, as in any GTK window. */
static gboolean
_focus_is_the_views(GgazeWindow *p_win) {
   if (_get_view(p_win) != GGAZE_VIEW_GRID) {
      return (TRUE); /* the large view's arrows: wherever the focus is */
   }
   GtkWidget *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
   return (p_focus == NULL || p_win->p_grid == NULL ||
           gtk_widget_is_ancestor(p_focus, GTK_WIDGET(p_win->p_grid)));
}

/* In the grid, vi navigation takes the same capture path as the arrow
 * and page keys. Leave other chords and large-view edit modes alone. */
static gboolean
_vi_cursor_key(guint u_keyval, GdkModifierType e_state) {
   guint           u_key  = gdk_keyval_to_lower(u_keyval);
   GdkModifierType e_mods = e_state & gtk_accelerator_get_default_mod_mask();
   if (e_mods == GDK_CONTROL_MASK) {
      return (u_key == GDK_KEY_b || u_key == GDK_KEY_f);
   }
   return ((e_mods == 0 || e_mods == GDK_SHIFT_MASK) &&
           (u_key == GDK_KEY_h || u_key == GDK_KEY_j || u_key == GDK_KEY_k ||
            u_key == GDK_KEY_l || u_key == GDK_KEY_g));
}

/* Run the key's action from the ONE key table when a widget's own binding
 * would otherwise answer it first (_widget_bound_key). The grid used to
 * catch its keys in a handler of its own -- a second copy of the table's
 * rows (arrows, Page keys, Shift+arrows, Return, Ctrl+a) that called the
 * same grid functions the table's actions call, that every key change had
 * to be made in as well, and that no test executed. TRUE iff the key ran
 * its action. */
static gboolean
_table_key_before_widgets(GgazeWindow *p_win, guint u_keyval,
                          GdkModifierType e_state) {
   GgazeViewMode e_view = _get_view(p_win);
   gboolean      b_vi =
      e_view == GGAZE_VIEW_GRID && _vi_cursor_key(u_keyval, e_state);
   if (!b_vi && (!_widget_bound_key(e_view, u_keyval, e_state) ||
                 !_focus_is_the_views(p_win))) {
      return (FALSE);
   }
   const char *c_action = shortcuts_global_action(u_keyval, e_state);
   if (c_action == NULL) {
      return (FALSE);
   }
   /* Tab can leave focus on a header button. Global letter shortcuts
    * moved the highlight behind it without scrolling the grid, and
    * Return still pressed the button. Restore focus before moving so
    * even a step at the edge lands on the current cell. */
   if (b_vi && !_focus_is_the_views(p_win)) {
      _focus_current_view(p_win);
   }
   gtk_widget_activate_action(GTK_WIDGET(p_win), c_action, NULL);
   return (TRUE);
}

/* The window's key router (capture phase, so it runs before anything
 * below the window and before the GLOBAL-scope shortcut table, which is
 * consulted in the bubble phase at the root). First the edit keys: the
 * active tool's, then the open panel's, are answered (edit-mode.c) and
 * STOPPED, so the table never turns the crop tool's `h` into win.prev --
 * and, with neither on screen, a key goes on to that table untouched (a
 * digit then does nothing). Then the keys a widget's own binding would
 * answer before the table (_table_key_before_widgets). A popover with keyboard
 * focus (the m / e / ! choosers, the menu) keeps answering its own keys: the
 * move popup's digits must pick a destination, not a preset, and its arrows
 * move its own selection. */
static gboolean
_key_router_cb(GtkEventControllerKey *p_c, guint u_keyval, guint u_kc,
               GdkModifierType e_state, gpointer p_data) {
   (void)p_c;
   (void)u_kc;
   GgazeWindow *p_win   = GGAZE_WINDOW(p_data);
   GtkWidget   *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
   if (p_focus != NULL &&
       gtk_widget_get_ancestor(p_focus, GTK_TYPE_POPOVER) != NULL) {
      return (GDK_EVENT_PROPAGATE);
   }
   /* The name-filter prompt is text. Edit keys, arrows and Return would
    * otherwise be claimed here, in the capture phase, before the entry. */
   if (p_win->p_help_overlay != NULL || _filter_entry_focused(p_win)) {
      return (GDK_EVENT_PROPAGATE);
   }
   if (_showing_video(p_win)) {
      const char *c_action =
         shortcuts_mode_action(GGAZE_KEY_MODE_VIDEO, u_keyval, e_state);
      if (c_action != NULL) {
         gtk_widget_activate_action(GTK_WIDGET(p_win), c_action, NULL);
         return (GDK_EVENT_STOP);
      }
   }
   if (ggaze_window_edit_key(p_win, u_keyval, e_state) ||
       _table_key_before_widgets(p_win, u_keyval, e_state)) {
      return (GDK_EVENT_STOP);
   }
   return (GDK_EVENT_PROPAGATE);
}

static void
_init_key_router(GgazeWindow *p_win) {
   GtkEventController *p_kc = gtk_event_controller_key_new();
   gtk_event_controller_set_propagation_phase(p_kc, GTK_PHASE_CAPTURE);
   g_signal_connect(p_kc, "key-pressed", G_CALLBACK(_key_router_cb), p_win);
   gtk_widget_add_controller(GTK_WIDGET(p_win), p_kc);
}

/* --- FileOps report op ---------------------------------------------------- */

static void
_fo_report(gpointer p_host, const char *c_msg) {
   _show_status(GGAZE_WINDOW(p_host), c_msg);
}

/* --- DeleteConfirm host ops (window side of the bulk-delete flow) -------- */

static void
_dc_show_status(gpointer p_host, const char *c_msg) {
   _show_status(GGAZE_WINDOW(p_host), c_msg);
}

static void
_dc_perform_delete(gpointer p_host, GList *p_files) {
   _do_delete_files(GGAZE_WINDOW(p_host), p_files);
}

static GFile *
_dc_current_dir(gpointer p_host) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   return (p_win->p_nav != NULL ? navigator_get_dir(p_win->p_nav) : NULL);
}

static const DeleteConfirmHostOps _DELETE_CONFIRM_OPS = {
   .show_status    = _dc_show_status,
   .perform_delete = _dc_perform_delete,
   .current_dir    = _dc_current_dir,
};

/* --- SaveGate host ops (window side of the Save/Discard/Cancel gate) ----- */

static gboolean
_sg_is_dirty(gpointer p_host) {
   return (ggaze_window_enhance_is_dirty(GGAZE_WINDOW(p_host)));
}

static void
_sg_show_status(gpointer p_host, const char *c_msg) {
   _show_status(GGAZE_WINDOW(p_host), c_msg);
}

#if GGAZE_HAVE_GEGL
/* The gate's Save, between the click and the export's landing. */
typedef struct {
   GgazeWindow       *p_win;
   SaveGateSaveDoneFn fn_done;
   gpointer           p_done_data;
} _GateSave;

/* The export the gate's Save started (or joined) has landed. A success is
 * the go-ahead to discard the preview and proceed -- unless the edit
 * moved on while the copy was written (dp4): the window stays usable for
 * the seconds an export takes, and a preset toggled then is not in the
 * file. Discarding it unasked was the bug; the request is dropped instead
 * and the newer edit stays, unsaved (FALSE: "keep the preview, do not
 * proceed", exactly as for a failed export). */
static void
_sg_save_landed(gboolean b_ok, gpointer p_data) {
   _GateSave   *p_gs  = (_GateSave *)p_data;
   GgazeWindow *p_win = p_gs->p_win;
   if (b_ok && !p_win->b_disposed &&
       enhance_ctrl_is_dirty(p_win->p_enhance_ctrl)) {
      _show_status(p_win, "The edit changed while the copy was saved "
                          "\u2014 staying here, nothing was discarded");
      b_ok = FALSE;
   }
   p_gs->fn_done(b_ok, p_gs->p_done_data);
   g_free(p_gs);
}

/* The Save button (the SaveGate host's do_save op): completes fn_done with
 * TRUE iff the user's action may proceed. "Nothing to save" is NOT a
 * failure: the preview can legitimately be gone by the time the prompt is
 * answered (the slideshow timer and the folder's GFileMonitor both run
 * behind a modal dialog, and either can clear the mask), and there is then
 * nothing left to protect. Reporting it and proceeding is the honest
 * outcome. A real export failure completes with FALSE: it must not be
 * silently downgraded to Discard -- the mask and preview stay so the user
 * can retry, and the window stays alive so the error message is readable.
 * The export itself runs in a worker (enhance_ctrl_save_async).
 *
 * Nor is there anything to save when the preview is no longer DIRTY: the
 * prompt was raised for an edit whose export (`s`, pressed just before)
 * had not landed yet; it landed while the prompt was up, and the state on
 * screen is that saved copy. Asking only "can it be saved" then exported
 * the very same state again, to X-enhanced-1.jpg (6o4). The status line
 * already names the copy ("Saved ..."), so nothing is said over it. */
static void
_sg_do_save(gpointer p_host, gboolean b_as, SaveGateSaveDoneFn fn_done,
            gpointer p_done_data) {
   GgazeWindow *p_win = GGAZE_WINDOW(p_host);
   if (!enhance_ctrl_can_save(p_win->p_enhance_ctrl)) {
      _show_status(p_win, "Nothing to save \u2014 the preview is gone");
      fn_done(TRUE, p_done_data);
      return;
   }
   if (!enhance_ctrl_is_dirty(p_win->p_enhance_ctrl)) {
      fn_done(TRUE, p_done_data); /* saved meanwhile: proceed */
      return;
   }
   _GateSave *p_gs   = g_new0(_GateSave, 1);
   p_gs->p_win       = p_win; /* kept alive by the gate's own context */
   p_gs->fn_done     = fn_done;
   p_gs->p_done_data = p_done_data;
   _save_photo(p_win, b_as, _sg_save_landed, p_gs);
}

static void
_sg_discard(gpointer p_host) {
   enhance_ctrl_discard(GGAZE_WINDOW(p_host)->p_enhance_ctrl);
}
#else /* !GGAZE_HAVE_GEGL */
/* Without GEGL is_dirty is always FALSE, so the gate never prompts and these
 * are never called -- stubs that keep the ops table whole in every build. */
static void
_sg_do_save(gpointer p_host, gboolean b_as, SaveGateSaveDoneFn fn_done,
            gpointer p_done_data) {
   (void)p_host;
   (void)b_as;
   fn_done(TRUE, p_done_data);
}

static void
_sg_discard(gpointer p_host) {
   (void)p_host;
}
#endif

static const SaveGateHostOps _SAVE_GATE_OPS = {
   .is_dirty          = _sg_is_dirty,
   .do_save           = _sg_do_save,
   .discard           = _sg_discard,
   .show_status       = _sg_show_status,
   .quit_continuation = _proceed_quit,
};

/* Re-apply preferences live when the user edits them in Preferences instead
 * of waiting for a restart: the engine lists + viewer prefs through
 * _on_pref_changed, the folder-shaped keys through _on_folder_pref_changed.
 */
static void
_watch_pref_keys(GgazeWindow *p_win) {
   GSettings *p_gs = settings_get_gsettings(p_win->p_settings);
   if (p_gs == NULL) {
      return;
   }
   static const char *KEYS[] = {
      "destinations", "editors",         "scripts",    "enhance-presets",
      "background",   "scroll-behavior", "show-hints",
   };
   for (gsize i = 0; i < G_N_ELEMENTS(KEYS); i++) {
      char *c_sig = g_strdup_printf("changed::%s", KEYS[i]);
      g_signal_connect(p_gs, c_sig, G_CALLBACK(_on_pref_changed), p_win);
      g_free(c_sig);
   }
   static const char *FOLDER_KEYS[] = {
      "sort",         "wrap",           "hide-raw-sidecars",
      "hide-trashed", "thumbnail-size", "compact-grid",
   };
   for (gsize i = 0; i < G_N_ELEMENTS(FOLDER_KEYS); i++) {
      char *c_sig = g_strdup_printf("changed::%s", FOLDER_KEYS[i]);
      g_signal_connect(p_gs, c_sig, G_CALLBACK(_on_folder_pref_changed), p_win);
      g_free(c_sig);
   }
}

/* The view-load pipeline, thumbnail cache, per-folder trash/grid
 * placeholders, and the configured engines (mover/opener/runner, plus the
 * GEGL enhancer when built in) fed from GSettings. */
static void
_init_engines_and_settings(GgazeWindow *p_win) {
   p_win->p_viewload  = viewload_new(&_VIEWLOAD_OPS, p_win, 4);
   p_win->p_thumb     = thumbnail_new();
   p_win->p_trash     = NULL; /* created on open */
   p_win->p_grid      = NULL; /* created on open */
   p_win->i_grid_size = 128;
   p_win->p_settings  = settings_new();
   _restore_window_geometry(p_win);
   p_win->p_mover  = mover_new();
   p_win->p_opener = opener_new();
   p_win->p_runner = runner_new();
   p_win->p_undo   = undo_new();
   p_win->p_fileops =
      fileops_new(p_win->p_mover, p_win->p_undo, _fo_report, p_win);
   fileops_set_hints(p_win->p_fileops, hints_enabled());
   p_win->p_delete_confirm = delete_confirm_new(&_DELETE_CONFIRM_OPS, p_win);
   p_win->p_save_gate      = save_gate_new(&_SAVE_GATE_OPS, p_win);
   if (p_win->p_settings != NULL) {
      p_win->i_grid_size =
         CLAMP(settings_get_thumbnail_size(p_win->p_settings), 64, 512);
      p_win->b_compact_grid = settings_get_compact_grid(p_win->p_settings);
      _watch_pref_keys(p_win);
   }
#if GGAZE_HAVE_GEGL
   _init_enhance_state(p_win); /* must run before _load_engine_lists below,
                                * which feeds settings into the controller's
                                * enhancer once it exists */
#endif
   /* Feed the configured a(ss) lists into the engines now that all of them
    * (incl. the GEGL enhancer) exist. */
   _load_engine_lists(p_win, NULL);
}

/* Wrap p_win->p_stack (built already) in a GtkOverlay with the auto-hiding
 * info label floating on top, stand it in a column (the GEGL build appends
 * the key-hint bar under it, _init_tool_state -- below the picture rather
 * than over it, so the bar never hides the part of the image being
 * cropped), put that and the edit side-panel slot in a row, and make the
 * row the window's child. The slot is an empty box until `a` appends the
 * panel to it, so it costs no width while closed. Split out of
 * _init_stack_and_viewer to keep it under the ~30-line convention. */
static void
_init_info_overlay(GgazeWindow *p_win) {
   p_win->p_overlay = gtk_overlay_new();
   gtk_overlay_set_child(GTK_OVERLAY(p_win->p_overlay), p_win->p_stack);
   p_win->p_info    = info_overlay_new(GTK_OVERLAY(p_win->p_overlay));
   p_win->p_loading = _new_pill(GTK_OVERLAY(p_win->p_overlay), "Loading\u2026",
                                GTK_ALIGN_CENTER);
   gtk_widget_set_hexpand(p_win->p_overlay, TRUE);
   gtk_widget_set_vexpand(p_win->p_overlay, TRUE);
   GtkWidget *p_column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   gtk_widget_set_hexpand(p_column, TRUE);
   gtk_box_append(GTK_BOX(p_column), p_win->p_overlay);
   p_win->p_side_slot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
   gtk_widget_set_vexpand(p_win->p_side_slot, TRUE);
   GtkWidget *p_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
   gtk_box_append(GTK_BOX(p_row), p_column);
   gtk_box_append(GTK_BOX(p_row), p_win->p_side_slot);
   gtk_window_set_child(GTK_WINDOW(p_win), p_row);
}

/* Use the first listed key, with the shorter F5 for slideshow.
 * Both navigation arrows still work when the panel owns h and l. */
static GtkWidget *
_header_content(const char *c_icon, const char *c_action) {
   GtkWidget *p_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
   if (c_icon != NULL) {
      gtk_box_append(GTK_BOX(p_box), gtk_image_new_from_icon_name(c_icon));
   }
   char       *c_keys = shortcuts_keys_for_action(c_action);
   char      **a_keys = g_strsplit(c_keys, " / ", 2);
   const char *c_key  = a_keys[0];
   if (g_str_equal(c_action, "win.slideshow") && a_keys[1] != NULL) {
      c_key = a_keys[1];
   }
   GtkWidget *p_label = gtk_label_new(c_key);
   if (c_icon != NULL) {
      hints_bind(p_label);
   }
   gtk_widget_add_css_class(p_label, "caption");
   gtk_widget_add_css_class(p_label, "dim-label");
   gtk_box_append(GTK_BOX(p_box), p_label);
   g_strfreev(a_keys);
   g_free(c_keys);
   return (p_box);
}

/* One header-bar icon button bound to a win.* action, with the title and
 * live keys from the shortcuts table as its tooltip ("Next image (l / Right)").
 */
static GtkWidget *
_header_button(const char *c_icon, const char *c_action) {
   GtkWidget *p_btn = gtk_button_new();
   gtk_widget_add_css_class(p_btn, "ggaze-header-key");
   gtk_button_set_child(GTK_BUTTON(p_btn), _header_content(c_icon, c_action));
   /* A click must not move the keyboard focus onto the button: the next
    * Return or Space would press it again instead of reaching the view
    * (Space is "hold to compare"; after a click on Next it changed the
    * image). The buttons stay reachable with Tab. */
   gtk_widget_set_focus_on_click(p_btn, FALSE);
   gtk_actionable_set_action_name(GTK_ACTIONABLE(p_btn), c_action);
   char *c_tip = shortcuts_tooltip_for_action(c_action);
   hints_bind_text(p_btn, "tooltip-text", c_tip != NULL ? c_tip : c_action,
                   shortcuts_label_for_action(c_action));
   g_free(c_tip);
   return (p_btn);
}

/* The menu's sections, top to bottom: each a NULL-terminated run of
 * (action, fallback label) pairs. The label shown is the shortcuts table's
 * short label; every row also shows its bound keys. */
typedef struct {
   const char *c_action;
   const char *c_fallback;
} MenuEntry;

static const MenuEntry _MENU_FILES[] = {
   {"win.open", "Open image"},
   {"win.open-folder", "Open folder"},
#if GGAZE_HAVE_RAW && GGAZE_HAVE_GEGL
   {"win.raw-export", "Export RAW to JPEG…"},
#endif
   {"win.refresh", "Refresh folder"},
   {"win.back", "Back one step"},
   {"win.parent-folder", "Back / parent folder"},
   {NULL, NULL},
};
static const MenuEntry _MENU_EDIT[] = {
   {"win.copy", "Copy"},
   {"win.move", "Move to..."},
   {"win.open-external", "Open in..."},
   {"win.run-script", "Run script..."},
#if GGAZE_HAVE_GEGL /* a build without it offers no edit entries at all */
   {"win.enhance", "Edit panel"},
   {"win.jpeg-export", "Batch enhance JPEGs…"},
   {"win.repeat-enhance", "Repeat last saved presets"},
   {"win.crop", "Crop"},
   {"win.straighten", "Straighten"},
   {"win.rotate-ccw", "Rotate left"},
   {"win.rotate-cw", "Rotate right"},
   {"win.enhance-save", "Save over original"},
   {"win.enhance-save-as", "Save As…"},
   {"win.edit-revert", "Revert or restore edits"},
   {"win.edit-undo", "Undo edit"},
   {"win.edit-redo", "Redo edit"},
#endif
   {NULL, NULL},
};
static const MenuEntry _MENU_TRASH[] = {
   {"win.trash", "Trash"}, {"win.delete", "Delete permanently"},
   {"win.undo", "Undo"},   {"win.empty-trash", "Empty Trash"},
   {NULL, NULL},
};
/* Marks and the two ends of the folder: key-only until qo4, against the
 * spec's "every action is reachable two ways". */
static const MenuEntry _MENU_SELECT[] = {
   {"win.first", "First image"},
   {"win.last", "Last image"},
   {"win.mark", "Mark / unmark or keep range"},
   {"win.mark-range", "Mark range"},
   {"win.mark-all", "Mark all"},
   {"win.clear-marks", "Clear all marks"},
   {"win.marked-only", "Show marked only"},
   {NULL, NULL},
};
static const MenuEntry _MENU_VIEW[] = {
   {"win.prev", "Previous image"},
   {"win.next", "Next image"},
   {"win.toggle-view", "Toggle grid / large"},
   {"win.compact-grid", "Compact grid"},
   {"win.filter", "Filter by name"},
   {"win.fullscreen", "Fullscreen"},
   {"win.slideshow", "Slideshow"},
   {"win.info", "Info overlay"},
   {"win.loupe", "Square loupe"},
   {"win.loupe-smaller", "Smaller loupe"},
   {"win.loupe-larger", "Larger loupe"},
   {"win.zoom-in", "Zoom in"},
   {"win.zoom-out", "Zoom out"},
   {"win.zoom-reset", "Fit / 100%"},
   {NULL, NULL},
};
static const MenuEntry _MENU_APP[] = {
   {"win.preferences", "Preferences"},
   {"win.toggle-hints", "Toggle keyboard hints"},
   {"win.shortcuts", "Keyboard shortcuts"},
   {"win.about", "About ggaze"},
   {"win.quit", "Quit"},
   {NULL, NULL},
};
#if GGAZE_HAVE_VIDEO
static const MenuEntry _MENU_VIDEO[] = {
   {"win.video-play", NULL},         {"win.video-mute", NULL},
   {"win.video-autoplay", NULL},     {"win.video-back", NULL},
   {"win.video-forward", NULL},      {"win.video-back-long", NULL},
   {"win.video-forward-long", NULL}, {"win.video-prev-frame", NULL},
   {"win.video-next-frame", NULL},   {"win.video-slower", NULL},
   {"win.video-faster", NULL},       {"win.video-reset-rate", NULL},
   {"win.video-save", NULL},         {NULL, NULL},
};

static void
_action_video(GSimpleAction *p_action, GVariant *p_v, gpointer p_data) {
   (void)p_v;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   if (_showing_video(p_win)) {
      video_view_action(p_win->p_video, g_action_get_name(G_ACTION(p_action)));
   }
}

static void
_add_video_actions(GgazeWindow *p_win) {
   for (const MenuEntry *p_e = _MENU_VIDEO; p_e->c_action != NULL; p_e++) {
      GSimpleAction *p_act =
         g_simple_action_new(p_e->c_action + strlen("win."), NULL);
      g_simple_action_set_enabled(p_act, FALSE);
      g_signal_connect(p_act, "activate", G_CALLBACK(_action_video), p_win);
      g_action_map_add_action(G_ACTION_MAP(p_win), G_ACTION(p_act));
      g_object_unref(p_act);
   }
}
#endif

static const MenuEntry *const _MENU_SECTIONS[] = {
   _MENU_FILES, _MENU_EDIT, _MENU_TRASH, _MENU_SELECT, _MENU_VIEW,
#if GGAZE_HAVE_VIDEO
   _MENU_VIDEO,
#endif
   _MENU_APP,
};

/* Run before search_list filters the opening menu. A key such as Ctrl+z
 * must only find the action that is available in this context. */
static void
_menu_update_keys(GtkWidget *p_entry, GtkWidget *p_groups) {
   GgazeWindow *p_win  = GGAZE_WINDOW(gtk_widget_get_root(p_entry));
   GgazeKeyMode e_mode = GGAZE_KEY_MODE_NONE;
#if GGAZE_HAVE_GEGL
   e_mode = edit_mode_get_mode(p_win->p_edit_mode);
#endif
   if (_showing_video(p_win)) {
      e_mode = GGAZE_KEY_MODE_VIDEO;
   }
   for (GtkWidget *p_group       = gtk_widget_get_first_child(p_groups);
        p_group != NULL; p_group = gtk_widget_get_next_sibling(p_group)) {
      for (GtkWidget *p_row     = gtk_widget_get_first_child(p_group);
           p_row != NULL; p_row = gtk_widget_get_next_sibling(p_row)) {
         if (!GTK_IS_BUTTON(p_row)) {
            continue;
         }
         const char *c_action =
            gtk_actionable_get_action_name(GTK_ACTIONABLE(p_row));
         char *c_keys = shortcuts_live_keys(c_action, e_mode);
         search_list_row_keys(p_row, c_keys);
         g_free(c_keys);
      }
   }
}

/* Keep typing in the menu isolated from the window's GLOBAL bindings.
 * Resume them before a chosen action can open another prompt. */
static void
_menu_map_cb(GtkWidget *p_menu, gpointer p_data) {
   GtkWidget *p_entry =
      gtk_widget_get_first_child(gtk_popover_get_child(GTK_POPOVER(p_menu)));
   gtk_editable_set_text(GTK_EDITABLE(p_entry), "");
   gtk_widget_grab_focus(p_entry);
   _pause_shortcuts(GGAZE_WINDOW(p_data), TRUE);
}

/* GtkMenuButton takes focus back after ::closed. Once that finishes,
 * return Enter to the photo unless the action already moved focus. */
static gboolean
_menu_focus_cb(gpointer p_data) {
   GgazeWindow *p_win   = GGAZE_WINDOW(p_data);
   GtkWidget   *p_focus = gtk_root_get_focus(GTK_ROOT(p_win));
   if (!p_win->b_disposed && p_focus != NULL &&
       gtk_widget_is_ancestor(p_focus, p_win->p_menu_btn) &&
       !gtk_widget_get_ancestor(p_focus, GTK_TYPE_POPOVER)) {
      _focus_current_view(p_win);
   }
   return (G_SOURCE_REMOVE);
}

static void
_menu_closed_cb(GtkWidget *p_menu, gpointer p_data) {
   (void)p_menu;
   GgazeWindow *p_win = GGAZE_WINDOW(p_data);
   _pause_shortcuts(p_win, FALSE);
   if (!p_win->b_disposed) {
      g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, _menu_focus_cb,
                      g_object_ref(p_win), g_object_unref);
   }
}

/* Ctrl+n/p work while typing too. Bare j/k belong to the query until
 * focus has moved onto an action. */
static gboolean
_menu_key_cb(GtkEventControllerKey *p_ctrl, guint u_key, guint u_code,
             GdkModifierType e_mods, gpointer p_data) {
   (void)u_code;
   GtkWidget *p_menu =
      gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(p_ctrl));
   if (u_key == GDK_KEY_F3 &&
       !(e_mods & gtk_accelerator_get_default_mod_mask())) {
      hints_toggle();
      return (TRUE);
   }
   if (shortcuts_text_zoom_key(gtk_popover_get_child(GTK_POPOVER(p_menu)),
                               u_key, e_mods)) {
      return (TRUE);
   }
   GtkWidget *p_focus = gtk_root_get_focus(gtk_widget_get_root(p_menu));

   gboolean b_row = p_focus != NULL &&
                    !gtk_widget_is_ancestor(p_focus, p_data) &&
                    p_focus != p_data;
   e_mods &= gtk_accelerator_get_default_mod_mask();
   gboolean b_next = (e_mods == GDK_CONTROL_MASK && u_key == GDK_KEY_n) ||
                     (b_row && e_mods == 0 && u_key == GDK_KEY_j);
   gboolean b_prev = (e_mods == GDK_CONTROL_MASK && u_key == GDK_KEY_p) ||
                     (b_row && e_mods == 0 && u_key == GDK_KEY_k);
   if (!b_next && !b_prev) {
      return (FALSE);
   }
   gtk_widget_child_focus(gtk_popover_get_child(GTK_POPOVER(p_menu)),
                          b_next ? GTK_DIR_TAB_FORWARD : GTK_DIR_TAB_BACKWARD);
   return (TRUE);
}

/* List assigned shortcuts by name. Keep the path searchable and available
 * as a tooltip when multiple destinations have similar names. */
static void
_refresh_move_menu(GgazeWindow *p_win) {
   GtkBox    *p_section = GTK_BOX(p_win->p_menu_moves);
   GtkWidget *p_child;
   while ((p_child = gtk_widget_get_first_child(p_win->p_menu_moves))) {
      gtk_box_remove(p_section, p_child);
   }
   const GPtrArray *p_dests = mover_get_dests(p_win->p_mover);
   gboolean         b_any   = p_dests != NULL && p_dests->len > 0;
   gtk_widget_set_visible(p_win->p_menu_moves, b_any);
   if (!b_any) {
      return;
   }
   gtk_box_append(p_section, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
   for (guint u = 0; u < MIN(9u, p_dests->len); u++) {
      const SettingsPair *p_pair   = g_ptr_array_index(p_dests, u);
      char               *c_action = g_strdup_printf("win.move-%u", u + 1);
      char               *c_keys   = shortcuts_keys_for_action(c_action);
      char      *c_label = g_strdup_printf("Move to %s", p_pair->c_name);
      char      *c_help = g_strconcat(shortcuts_title_for_action(c_action), " ",
                                      p_pair->c_value, NULL);
      GtkWidget *p_row  = search_list_row(c_help, c_label, c_keys, c_action);
      gtk_widget_set_tooltip_text(p_row, p_pair->c_value);
      gtk_box_append(p_section, p_row);
      g_free(c_help);
      g_free(c_label);
      g_free(c_keys);
      g_free(c_action);
   }
}

static GtkWidget *
_build_main_menu(GgazeWindow *p_win) {
   GtkWidget *p_menu   = gtk_popover_new();
   GtkWidget *p_groups = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   for (gsize u_s = 0; u_s < G_N_ELEMENTS(_MENU_SECTIONS); u_s++) {
      GtkWidget *p_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
      if (u_s != 0) {
         gtk_box_append(GTK_BOX(p_section),
                        gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
      }
      for (const MenuEntry *p_e = _MENU_SECTIONS[u_s]; p_e->c_action != NULL;
           p_e++) {
         const char *c_action = p_e->c_action;
         const char *c_label  = shortcuts_label_for_action(c_action);
         char       *c_keys   = shortcuts_keys_for_action(c_action);
         /* Search the full help text too, e.g. "magnify" or "DNG". */
         const char *c_help = shortcuts_title_for_action(c_action);
         if (g_str_has_prefix(c_action, "win.video-")) {
            c_help = "Video";
         }
         GtkWidget *p_item = search_list_row(
            c_help != NULL ? c_help : "",
            c_label != NULL ? c_label : p_e->c_fallback, c_keys, c_action);
         gtk_box_append(GTK_BOX(p_section), p_item);
         g_free(c_keys);
      }
      gtk_box_append(GTK_BOX(p_groups), p_section);
      if (_MENU_SECTIONS[u_s] == _MENU_EDIT) {
         p_win->p_menu_moves = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
         _refresh_move_menu(p_win);
         gtk_box_append(GTK_BOX(p_groups), p_win->p_menu_moves);
      }
   }
   GtkWidget *p_entry = gtk_search_entry_new();
   gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(p_entry),
                                         "Search actions or keys");
   g_signal_connect_object(p_entry, "map", G_CALLBACK(_menu_update_keys),
                           p_groups, 0);
   GtkWidget *p_list = search_list_new(p_entry, p_groups);
   gtk_widget_set_size_request(p_list, 360, 420);
   gtk_popover_set_child(GTK_POPOVER(p_menu), p_list);
   g_signal_connect_swapped(p_entry, "stop-search",
                            G_CALLBACK(gtk_popover_popdown), p_menu);
   GtkEventController *p_keys = gtk_event_controller_key_new();
   gtk_event_controller_set_propagation_phase(p_keys, GTK_PHASE_CAPTURE);
   g_signal_connect(p_keys, "key-pressed", G_CALLBACK(_menu_key_cb), p_entry);
   gtk_widget_add_controller(p_menu, p_keys);
   g_signal_connect(p_menu, "map", G_CALLBACK(_menu_map_cb), p_win);
   g_signal_connect_after(p_menu, "closed", G_CALLBACK(_menu_closed_cb), p_win);
   return (p_menu);
}

/* Header bar (libadwaita, decision #29): prev/next/toggle on the left, the
 * main menu on the right, every button tooltipped with its keys so the
 * keyboard-first UI is discoverable with a mouse. */
static void
_init_header_bar(GgazeWindow *p_win) {
   GtkWidget *p_header = adw_header_bar_new();
   GtkWidget *p_prev   = _header_button("go-previous-symbolic", "win.prev");
   GtkWidget *p_next   = _header_button("go-next-symbolic", "win.next");
   p_win->p_prev_key   = GTK_LABEL(
      gtk_widget_get_last_child(gtk_button_get_child(GTK_BUTTON(p_prev))));
   p_win->p_next_key = GTK_LABEL(
      gtk_widget_get_last_child(gtk_button_get_child(GTK_BUTTON(p_next))));
   adw_header_bar_pack_start(ADW_HEADER_BAR(p_header), p_prev);
   adw_header_bar_pack_start(ADW_HEADER_BAR(p_header), p_next);
   adw_header_bar_pack_start(
      ADW_HEADER_BAR(p_header),
      _header_button("view-grid-symbolic", "win.toggle-view"));
   p_win->p_menu_btn = gtk_menu_button_new();
   gtk_widget_add_css_class(p_win->p_menu_btn, "ggaze-header-key");
   gtk_widget_set_focus_on_click(p_win->p_menu_btn, FALSE); /* as above */
   gtk_menu_button_set_child(GTK_MENU_BUTTON(p_win->p_menu_btn),
                             _header_content("open-menu-symbolic", "win.menu"));
   gtk_menu_button_set_primary(GTK_MENU_BUTTON(p_win->p_menu_btn), TRUE);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(p_win->p_menu_btn),
                               _build_main_menu(p_win));
   char *c_tip = shortcuts_tooltip_for_action("win.menu");
   hints_bind_text(p_win->p_menu_btn, "tooltip-text", c_tip, "Main menu");
   g_free(c_tip);
   p_win->p_menu_slot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
   gtk_box_append(GTK_BOX(p_win->p_menu_slot), p_win->p_menu_btn);
   adw_header_bar_pack_end(ADW_HEADER_BAR(p_header), p_win->p_menu_slot);
   adw_header_bar_pack_end(ADW_HEADER_BAR(p_header),
                           _header_button(NULL, "win.shortcuts"));
   adw_header_bar_pack_end(
      ADW_HEADER_BAR(p_header),
      _header_button("view-fullscreen-symbolic", "win.fullscreen"));
   adw_header_bar_pack_end(
      ADW_HEADER_BAR(p_header),
      _header_button("media-playback-start-symbolic", "win.slideshow"));
   adw_header_bar_pack_end(ADW_HEADER_BAR(p_header),
                           _header_button("zoom-in-symbolic", "win.loupe"));
   _init_filter_entry(p_win, p_header);
   gtk_window_set_titlebar(GTK_WINDOW(p_win), p_header);
}

/* GTK hides the titlebar in fullscreen. Keep the same F10 button and
 * popover in the top right corner, visible on hover or keyboard focus. */
static void
_fullscreen_changed(GgazeWindow *p_win) {
   if (p_win->b_disposed) {
      return;
   }
   gboolean   b_full = gtk_window_is_fullscreen(GTK_WINDOW(p_win));
   GtkWidget *p_btn  = p_win->p_menu_btn;
   if (!b_full && p_win->p_help_overlay != NULL) {
      _close_help(p_win);
   }
   if (b_full == (p_win->p_full_controls != NULL)) {
      return;
   }
   gtk_menu_button_popdown(GTK_MENU_BUTTON(p_btn));
   g_object_ref(p_btn);
   if (b_full) {
      gtk_box_remove(GTK_BOX(p_win->p_menu_slot), p_btn);
      GtkWidget *p_bar       = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
      p_win->p_full_controls = p_bar;
      gtk_widget_set_halign(p_bar, GTK_ALIGN_END);
      gtk_widget_set_valign(p_bar, GTK_ALIGN_START);
      gtk_widget_add_css_class(p_bar, "ggaze-full-menu");
      gtk_box_append(GTK_BOX(p_bar),
                     _header_button("view-restore-symbolic", "win.fullscreen"));
      gtk_box_append(GTK_BOX(p_bar), p_btn);
      gtk_overlay_add_overlay(GTK_OVERLAY(p_win->p_overlay), p_bar);
   } else {
      GtkWidget *p_bar = g_steal_pointer(&p_win->p_full_controls);
      gtk_box_remove(GTK_BOX(p_bar), p_btn);
      gtk_overlay_remove_overlay(GTK_OVERLAY(p_win->p_overlay), p_bar);
      gtk_box_append(GTK_BOX(p_win->p_menu_slot), p_btn);
   }
   g_object_unref(p_btn);
}

static void
_init_pointer_menu(GgazeWindow *p_win) {
   GtkGesture *p_click = gtk_gesture_click_new();
   gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(p_click),
                                 GDK_BUTTON_SECONDARY);
   g_signal_connect_swapped(p_click, "released",
                            G_CALLBACK(gtk_menu_button_popup),
                            p_win->p_menu_btn);
   gtk_widget_add_controller(p_win->p_stack, GTK_EVENT_CONTROLLER(p_click));
   g_signal_connect(p_win, "notify::fullscreened",
                    G_CALLBACK(_fullscreen_changed), NULL);
}

/* The grid/large GtkStack (+ its info overlay), the empty-state page and the
 * viewer widget. The "grid" child is created on open; until then the empty
 * page tells a first-time user what to do instead of a placeholder label. */
static void
_init_stack_and_viewer(GgazeWindow *p_win) {
   p_win->p_stack = gtk_stack_new();
   gtk_stack_set_transition_type(GTK_STACK(p_win->p_stack),
                                 GTK_STACK_TRANSITION_TYPE_CROSSFADE);
   _init_info_overlay(p_win);

   p_win->p_status_page = adw_status_page_new();
   adw_status_page_set_icon_name(ADW_STATUS_PAGE(p_win->p_status_page),
                                 "image-x-generic-symbolic");
   adw_status_page_set_title(ADW_STATUS_PAGE(p_win->p_status_page),
                             "Nothing open");
   _describe_start_page(p_win);
   gtk_stack_add_named(GTK_STACK(p_win->p_stack), p_win->p_status_page,
                       VIEW_NAMES[GGAZE_VIEW_EMPTY]);

   GtkWidget *p_grid = gtk_label_new("");
   gtk_stack_add_named(GTK_STACK(p_win->p_stack), p_grid,
                       VIEW_NAMES[GGAZE_VIEW_GRID]);

   p_win->p_viewer = ggaze_viewer_new();
   gtk_widget_set_hexpand(p_win->p_viewer, TRUE);
   gtk_widget_set_vexpand(p_win->p_viewer, TRUE);
   gtk_stack_add_named(GTK_STACK(p_win->p_stack), p_win->p_viewer,
                       VIEW_NAMES[GGAZE_VIEW_LARGE]);
   g_signal_connect(p_win->p_viewer, "navigate",
                    G_CALLBACK(_on_viewer_navigate), p_win);
   g_signal_connect(p_win->p_viewer, "toggle-info",
                    G_CALLBACK(_on_viewer_toggle_info), p_win);
   g_signal_connect(p_win->p_viewer, "toggle-fullscreen",
                    G_CALLBACK(_on_viewer_toggle_fullscreen), p_win);
#if GGAZE_HAVE_GEGL
   g_signal_connect(p_win->p_viewer, "loupe-zoom-changed",
                    G_CALLBACK(_on_loupe_zoom_changed), p_win);
#endif
   g_signal_connect(p_win->p_viewer, "zoom-changed",
                    G_CALLBACK(_on_viewer_zoom_changed), p_win);
   _apply_viewer_prefs(p_win);

   _set_view(p_win, GGAZE_VIEW_EMPTY);
}

/* One win.enhance-N action per preset row a digit reaches (1..GGAZE_
 * ENHANCE_DIGIT_PRESETS -- the rows past them, user presets, are the
 * panel's j / k / Enter and card clicks alone, ai2), all sharing one
 * handler that reads the index from the action's data -- so the count
 * lives in enhancer.h and no handler parses its name;
 * and the edit panel's selection / strength actions (8i2), likewise one
 * handler reading its _PANEL_OPS row. */
static void
_add_enhance_actions(GgazeWindow *p_win) {
   for (gsize u = 0; u < G_N_ELEMENTS(_PANEL_OPS); u++) {
      GSimpleAction *p_act = g_simple_action_new(_PANEL_OPS[u].c_name, NULL);
      g_object_set_data(G_OBJECT(p_act), "ggaze-panel-op", GSIZE_TO_POINTER(u));
      g_signal_connect(p_act, "activate", G_CALLBACK(_action_panel_op), p_win);
      g_action_map_add_action(G_ACTION_MAP(p_win), G_ACTION(p_act));
      g_object_unref(p_act);
   }
   for (gint i = 0; i < GGAZE_ENHANCE_DIGIT_PRESETS; i++) {
      char          *c_name = g_strdup_printf("enhance-%d", i + 1);
      GSimpleAction *p_act  = g_simple_action_new(c_name, NULL);
      g_object_set_data(G_OBJECT(p_act), "ggaze-preset-idx",
                        GINT_TO_POINTER(i));
      g_signal_connect(p_act, "activate", G_CALLBACK(_action_enhance_n), p_win);
      g_action_map_add_action(G_ACTION_MAP(p_win), G_ACTION(p_act));
      g_object_unref(p_act);
      g_free(c_name);
   }
}

static void
_add_move_actions(GgazeWindow *p_win) {
   for (guint u = 0; u < 9; u++) {
      char          *c_name = g_strdup_printf("move-%u", u + 1);
      GSimpleAction *p_act  = g_simple_action_new(c_name, NULL);
      g_object_set_data(G_OBJECT(p_act), "move-index", GUINT_TO_POINTER(u));
      g_signal_connect(p_act, "activate", G_CALLBACK(_action_direct_move),
                       p_win);
      g_action_map_add_action(G_ACTION_MAP(p_win), G_ACTION(p_act));
      g_object_unref(p_act);
      g_free(c_name);
   }
}

static void
ggaze_window_init(GgazeWindow *p_win) {
   _ensure_css();
   _init_engines_and_settings(p_win);
   _init_header_bar(p_win);
   _init_stack_and_viewer(p_win);
   _init_pointer_menu(p_win);
#if GGAZE_HAVE_GEGL
   _init_tool_state(p_win); /* after the viewer it draws on exists */
#endif
   _init_key_router(p_win);

   /* Actions + keybindings (decision #10/#12). */
   g_action_map_add_action_entries(G_ACTION_MAP(p_win), ACTIONS,
                                   G_N_ELEMENTS(ACTIONS), p_win);
#if GGAZE_HAVE_VIDEO
   _add_video_actions(p_win);
#endif
   _add_enhance_actions(p_win);
   _add_move_actions(p_win);
   shortcuts_install(GTK_WIDGET(p_win));
   p_win->p_shortcuts = _borrow_shortcut_controller(GTK_WIDGET(p_win));

   /* File/folder drag-and-drop (decision #27). */
   GtkDropTarget *p_drop =
      gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
   g_signal_connect(p_drop, "drop", G_CALLBACK(_drop_cb), p_win);
   g_signal_connect(p_drop, "enter", G_CALLBACK(_drop_enter_cb), p_win);
   g_signal_connect(p_drop, "leave", G_CALLBACK(_drop_leave_cb), p_win);
   gtk_widget_add_controller(GTK_WIDGET(p_win), GTK_EVENT_CONTROLLER(p_drop));

   /* Native window close (WM "X"/Alt+F4): gate it through the same
    * Save/Discard/Cancel prompt win.quit uses (tu0 review round 2, issue
    * 2) -- see _on_close_request. */
   g_signal_connect(p_win, "close-request", G_CALLBACK(_on_close_request),
                    p_win);
}

/* --- public -------------------------------------------------------------- */

GgazeWindow *
ggaze_window_new(GgazeApp *p_app) {
   /* No size here: the window restores its own (_restore_window_geometry;
    * the schema's default is 800x600). */
   return (GGAZE_WINDOW(
      g_object_new(GGAZE_TYPE_WINDOW, "application", p_app, NULL)));
}

/* Drop the previous navigator (if any) before ggaze_window_open builds a
 * fresh one: disconnect its signal handlers, detach the grid that was
 * watching it, and release it. */
static void
_open_reset_existing_nav(GgazeWindow *p_win) {
   if (p_win->p_nav == NULL) {
      return;
   }
   g_signal_handlers_disconnect_by_data(p_win->p_nav, p_win);
   if (p_win->p_grid != NULL) {
      ggaze_grid_detach(p_win->p_grid);
   }
   viewload_set_navigator(p_win->p_viewload, NULL);
   fileops_set_folder(p_win->p_fileops, NULL, NULL);
   g_clear_object(&p_win->p_nav);
}

/* Resolve the open target: a directory arg lists itself with no initial
 * current file; a file arg lists its parent with that file as the initial
 * current file. *p_out_dir is NULL (nothing else touched) if the parent
 * directory can't be determined. Returns TRUE if p_arg is itself a
 * directory. */
static gboolean
_open_resolve_target(GFile *p_arg, GFile **p_out_dir, GFile **p_out_start) {
   *p_out_start = NULL;
   GFileType e_type =
      g_file_query_file_type(p_arg, G_FILE_QUERY_INFO_NONE, NULL);
   gboolean b_is_dir = (e_type == G_FILE_TYPE_DIRECTORY);
   if (b_is_dir) {
      *p_out_dir = (GFile *)g_object_ref(p_arg);
   } else {
      *p_out_dir   = g_file_get_parent(p_arg);
      *p_out_start = (GFile *)g_object_ref(p_arg);
   }
   return (b_is_dir);
}

/* Build the new navigator for p_dir, wire it up, and point it at p_start (if
 * any). Also resets the per-folder trash/undo state, since a move or trash
 * undo recorded against the folder just left must not silently apply to the
 * new one. The "changed" handler is connected only AFTER the cursor is
 * placed: navigator_set_current_file() emits "changed" only when the
 * resolved index differs from the navigator's default i_current == 0 (a
 * file that happens to sort first in its folder never triggers it, and a
 * folder open places no cursor at all), so nothing an open needs may hang
 * on that signal. _open_now does all of it itself, unconditionally and
 * once: the info overlay (gu0), the tools' and the enhance controller's
 * choke point (wb2 sixth review: a tool and a saved transform used to
 * survive into a folder whose file sorted first) and the load. Connecting
 * before the cursor only made the index != 0 case load the file twice.
 * Every open goes through here with its start file, the multi-file one
 * included: it used to open the folder first and place the cursor
 * afterwards, which -- by the rule above -- emitted "changed" for a start
 * file at any index other than 0 and ran the choke point, the load and the
 * enhance panel's preview batch a second time (gd2). Now the start file
 * arrives with the folder and the grid intent, so one pass is all there
 * is. */
static void
_open_build_navigator(GgazeWindow *p_win, GFile *p_dir, GFile *p_start,
                      GgazeSort e_sort, gboolean b_wrap, gboolean b_hide_raw) {
   p_win->p_nav = navigator_new(p_dir, e_sort, b_wrap, b_hide_raw);
   viewload_set_navigator(p_win->p_viewload, p_win->p_nav);
   g_clear_pointer(&p_win->p_trash, trash_delete);
   mover_clear_last(p_win->p_mover);
   undo_reset(p_win->p_undo);
   if (p_start != NULL) {
      navigator_set_current_file(p_win->p_nav, p_start);
   }
   g_signal_connect(p_win->p_nav, "changed", G_CALLBACK(_nav_changed_cb),
                    p_win);
}

/* Read the sort/wrap/hide-raw/hide-trashed preferences from settings
 * (defaults if the wrapper is absent) for ggaze_window_open() to apply to
 * the freshly-built navigator and grid. */
static void
_open_read_prefs(GgazeWindow *p_win, GgazeSort *pe_sort, gboolean *pb_wrap,
                 gboolean *pb_hide_raw, gboolean *pb_hide_trashed) {
   *pe_sort         = GGAZE_SORT_NAME;
   *pb_wrap         = TRUE;
   *pb_hide_raw     = TRUE;
   *pb_hide_trashed = FALSE;
   if (p_win->p_settings != NULL) {
      *pe_sort         = settings_get_sort(p_win->p_settings);
      *pb_wrap         = settings_get_wrap(p_win->p_settings);
      *pb_hide_raw     = settings_get_hide_raw(p_win->p_settings);
      *pb_hide_trashed = settings_get_hide_trashed(p_win->p_settings);
   }
}

/* Grid signals -> window actions. The grid reports intent
 * ("mark-requested", "activate", "open-folder"); only the window knows
 * which win.* action that maps to, so the widget stays usable without
 * one. Its keys are not signals: the key router runs them from the table. */
static void
_on_grid_mark_requested(GgazeGrid *p_grid, gpointer p_data) {
   (void)p_grid;
   gtk_widget_activate_action(GTK_WIDGET(p_data), "win.mark", NULL);
}

static void
_on_grid_open_folder(GgazeGrid *p_grid, GFile *p_folder, gpointer p_data) {
   (void)p_grid;
   _browse_to(GGAZE_WINDOW(p_data), p_folder);
}

/* The folder the grid's ".." cell (and Backspace) leads to: the parent of
 * the open folder while that lies below the browse root, else NULL -- the
 * way back up ends at the folder the user opened. Transfer full. */
static GFile *
_browse_parent(GgazeWindow *p_win) {
   if (p_win->p_nav == NULL || p_win->p_browse_root == NULL) {
      return (NULL);
   }
   GFile *p_dir = navigator_get_dir(p_win->p_nav);
   if (!g_file_has_prefix(p_dir, p_win->p_browse_root)) {
      return (NULL);
   }
   return (g_file_get_parent(p_dir));
}

/* Replace the "grid" stack page with a fresh GgazeGrid bound to the window's
 * (already-built) navigator, and give the folder a fresh Trash instance. */
static void
_open_rebuild_grid(GgazeWindow *p_win, gboolean b_hide_trashed) {
   GtkWidget *p_old =
      gtk_stack_get_child_by_name(GTK_STACK(p_win->p_stack), "grid");
   if (p_old != NULL) {
      if (GGAZE_IS_GRID(p_old)) {
         ggaze_grid_detach(GGAZE_GRID(p_old));
      }
      gtk_stack_remove(GTK_STACK(p_win->p_stack), p_old);
   }
   GFile *p_navdir = navigator_get_dir(p_win->p_nav);
   p_win->p_trash  = trash_new(p_navdir);
   fileops_set_folder(p_win->p_fileops, p_win->p_nav, p_win->p_trash);
   p_win->p_grid = GGAZE_GRID(ggaze_grid_new(
      p_win->p_nav, p_win->p_thumb, p_win->i_grid_size, b_hide_trashed));
   ggaze_grid_set_compact(p_win->p_grid, p_win->b_compact_grid);
   g_signal_connect(p_win->p_grid, "activate", G_CALLBACK(_on_grid_activate),
                    p_win);
   g_signal_connect(p_win->p_grid, "mark-requested",
                    G_CALLBACK(_on_grid_mark_requested), p_win);
   g_signal_connect(p_win->p_grid, "open-folder",
                    G_CALLBACK(_on_grid_open_folder), p_win);
   GFile *p_up = _browse_parent(p_win);
   ggaze_grid_set_parent_folder(p_win->p_grid, p_up);
   g_clear_object(&p_up);
   _set_grid_removed_hint(p_win);
   /* Route every grid/thumbnail selection through the dirty-preview gate
    * (tu0 review round 2, issue 1) instead of letting gridview.c call
    * navigator_set_current_file() directly. */
   ggaze_grid_set_select_func(p_win->p_grid, _grid_select_gate, p_win);
   gtk_stack_add_named(GTK_STACK(p_win->p_stack), GTK_WIDGET(p_win->p_grid),
                       "grid");
}

/* Why the requested file p_arg (basename c_name) is not what the navigator
 * ended up on, as a status line to own, or NULL when it is exactly the
 * current file. Four cases, told apart because each asks for a different
 * fix from the user: the path does not exist (a typo); its name starts
 * with '.' (the listing drops every dotfile before it looks at the type,
 * so neither "not an image" nor the RAW message below is true -- a macOS
 * AppleDouble "._IMG_0001.CR2" has a RAW name but was never a sidecar
 * candidate); it exists but the listing skipped it as a RAW sidecar of a
 * JPEG twin (the hide-raw preference -- calling that "not an image" sent
 * people looking for a broken file); or it is a file of this folder that
 * is not an image at all. */
static char *
_open_target_mismatch(GgazeWindow *p_win, GFile *p_arg, const char *c_name,
                      const char *c_display) {
   if (!g_file_query_exists(p_arg, NULL)) {
      return (
         g_strdup_printf("%s not found \u2014 opened its folder", c_display));
   }
   GFile *p_cur = navigator_get_current(p_win->p_nav);
   if (p_cur != NULL && g_file_equal(p_cur, p_arg)) {
      return (NULL);
   }
   if (c_name[0] == '.') {
      /* Checked before the RAW rule: the dotfile filter runs first in the
       * listing, so a RAW-named dotfile never reached the RAW pruning. */
      return (g_strdup_printf("%s is a hidden dotfile, never listed "
                              "\u2014 opened the folder",
                              c_display));
   }
   if (navigator_get_hide_raw(p_win->p_nav) && navigator_is_raw_name(c_name)) {
      /* A RAW with no JPEG twin is listed even with the preference on, so a
       * RAW that exists and is not current can only be a pruned sidecar. */
      return (g_strdup_printf("%s is a RAW sidecar hidden by Preferences "
                              "\u2014 opened the folder",
                              c_display));
   }
   return (g_strdup_printf(
      "%s is not an image in this folder \u2014 opened the folder", c_display));
}

/* After the folder is open: say when the requested file was not what the
 * user thinks it is (_open_target_mismatch) instead of silently showing the
 * folder's first image under a title that never mentions the mistake. A
 * folder arg asked for nothing more specific, so there is nothing to
 * report for it. */
static void
_report_open_target(GgazeWindow *p_win, GFile *p_arg, gboolean b_is_dir) {
   if (b_is_dir || p_win->p_nav == NULL) {
      return;
   }
   char *c_name    = g_file_get_basename(p_arg);
   char *c_display = g_filename_display_name(c_name);
   char *c_msg     = _open_target_mismatch(p_win, p_arg, c_name, c_display);
   g_free(c_display);
   if (c_msg != NULL) {
      _show_status(p_win, c_msg);
      g_free(c_msg);
   }
   g_free(c_name);
}

/* The open is confirmed to proceed: drop any stale info overlay
 * unconditionally before tearing down/rebuilding the navigator -- the
 * "changed" signal is NOT a reliable trigger for an open (see
 * _open_build_navigator), so this must not depend on whether it happens to
 * fire (gu0 fresh-context review). Before the teardown/rebuild, so there
 * is no window where new content is already showing but the old overlay is
 * still up. The slideshow goes with the folder. */
static void
_open_leave_previous(GgazeWindow *p_win) {
   _dismiss_info_for_nav(p_win);
   _slideshow_stop(p_win, NULL);
   _filter_drop(p_win); /* the folder being left takes its filter with it */
   _open_reset_existing_nav(p_win);
}

/* The navigator for p_dir (cursor on p_start, if any) and the grid over it,
 * from the current preferences. Between the two, the tools' and the enhance
 * controller's choke point: an open replaces the current file without
 * "changed" firing for it (_open_build_navigator), and a tool or a
 * transform left over from the previous file used to survive into the new
 * folder -- A's saved turn under B's title, the crop rectangle drawn over
 * A's render, Enter applying A's turn and crop to B, `s` exporting A again.
 * Told here, with the new navigator in place, the tool leaves and the
 * controller resets exactly as they do for a navigation (the panel is
 * re-pointed at the new file, not closed), and before _set_view, whose
 * abandon would otherwise re-render the transform a crop tool was hiding
 * onto the new file. */
static void
_open_rebuild(GgazeWindow *p_win, GFile *p_dir, GFile *p_start) {
   GgazeSort e_sort;
   gboolean  b_wrap;
   gboolean  b_hide_raw;
   gboolean  b_hide_trashed;
   _open_read_prefs(p_win, &e_sort, &b_wrap, &b_hide_raw, &b_hide_trashed);
#if GGAZE_HAVE_RAW
   /* Opening a RAW explicitly must reach it even beside a JPEG twin.
    * Only this navigator sees the override. */
   if (p_start != NULL && b_hide_raw) {
      char *c_name = g_file_get_basename(p_start);
      if (loader_raw_name(c_name) && c_name[0] != '.' &&
          g_file_query_exists(p_start, NULL)) {
         b_hide_raw = FALSE;
      }
      g_free(c_name);
   }
#endif
   _open_build_navigator(p_win, p_dir, p_start, e_sort, b_wrap, b_hide_raw);
#if GGAZE_HAVE_GEGL
   _edit_state_nav_changed(p_win);
#endif
   _open_rebuild_grid(p_win, b_hide_trashed);
}

/* The actual open logic (was ggaze_window_open's whole body before tu0 added
 * the dirty-preview gate below). Kept as a separate static function so the
 * public entry points can defer it behind a Save/Discard/Cancel prompt
 * without duplicating any of it. b_grid asks for the grid even when p_arg
 * is a file: the multi-file open (decision #27) lands in the grid with its
 * first file current. The start file travels WITH the folder into
 * _open_rebuild, so the cursor is placed before the "changed" handler is
 * connected and the choke point, the load and the enhance panel's preview
 * batch below run exactly once (gd2: opening the folder and placing the
 * cursor afterwards ran them twice for any start file not sorted first).
 * b_browse marks an open that moves within the place being browsed (a
 * folder cell, "..", Backspace): the browse root stays, where every other
 * open makes its folder the new root. */
static void
_open_now(GgazeWindow *p_win, GFile *p_arg, gboolean b_grid,
          gboolean b_browse) {
   GFile   *p_dir    = NULL;
   GFile   *p_start  = NULL;
   gboolean b_is_dir = _open_resolve_target(p_arg, &p_dir, &p_start);
   if (p_dir == NULL) {
      /* Resolve failed (e.g. a non-directory GFile whose g_file_get_parent()
       * returns NULL) -- bail out before touching anything so the window
       * keeps showing exactly what it showed before this call, info overlay
       * included (gu0 round-2 review: dismissing here would hide a still-
       * valid overlay for an open that never happened). */
      g_clear_object(&p_start);
      return;
   }
   /* The folder being left, to put the highlight back on its cell when
    * this open goes up to its parent ("..", Backspace). */
   GFile *p_from = (b_browse && p_win->p_nav != NULL)
                      ? g_object_ref(navigator_get_dir(p_win->p_nav))
                      : NULL;
   if (!b_browse) {
      g_set_object(&p_win->p_browse_root, p_dir); /* a new place to browse */
   }
   _open_leave_previous(p_win);
   _open_rebuild(p_win, p_dir, p_start);
   if (p_from != NULL) {
      /* Only on the way UP: going down, the folder left is the new grid's
       * ".." cell, and the highlight belongs on the first image. */
      if (g_file_has_parent(p_from, p_dir)) {
         ggaze_grid_select_folder(p_win->p_grid, p_from);
      }
      g_object_unref(p_from);
   }
   g_clear_object(&p_dir);
   g_clear_object(&p_start);

   /* Folder arg → start in the thumbnail grid (folder-to-grid behavior,
    * docs/ui-and-interactions.md 33-47); file arg → large view on that image
    * unless the caller wants the grid. _load_current is run either way so
    * the large view is ready when toggled. */
   _set_view(p_win, (b_is_dir || b_grid) ? GGAZE_VIEW_GRID : GGAZE_VIEW_LARGE);
   _load_current(p_win);
   _update_empty_state(p_win);
   _report_open_target(p_win, p_arg, b_is_dir);
}

typedef struct {
   GgazeWindow *p_win;    /* owned ref */
   GFile       *p_arg;    /* owned ref */
   gboolean     b_grid;   /* land in the grid even for a file arg */
   gboolean     b_browse; /* a move within the browse root (see _open_now) */
} _OpenCtx;

static gboolean
_proceed_open(gpointer p_data) {
   _OpenCtx *p_ctx = (_OpenCtx *)p_data;
   _open_now(p_ctx->p_win, p_ctx->p_arg, p_ctx->b_grid, p_ctx->b_browse);
   return (G_SOURCE_REMOVE);
}

/* See _move_idx_ctx_free: _maybe_save_then owns the ctx on every exit path. */
static void
_open_ctx_free(gpointer p_data) {
   _OpenCtx *p_ctx = (_OpenCtx *)p_data;
   g_object_unref(p_ctx->p_win);
   g_object_unref(p_ctx->p_arg);
   g_free(p_ctx);
}

/* Both public opens: queue _open_now(p_arg, b_grid) behind the Save/
 * Discard/Cancel gate (the ctx owns its refs on every exit path). */
static void
_open_gated(GgazeWindow *p_win, GFile *p_arg, gboolean b_grid,
            gboolean b_browse) {
   _OpenCtx *p_ctx = g_new(_OpenCtx, 1);
   p_ctx->p_win    = (GgazeWindow *)g_object_ref(p_win);
   p_ctx->p_arg    = (GFile *)g_object_ref(p_arg);
   p_ctx->b_grid   = b_grid;
   p_ctx->b_browse = b_browse;
   save_gate_maybe_save_then(p_win->p_save_gate, _proceed_open, p_ctx,
                             _open_ctx_free);
}

/* Open p_arg (File->Open dialog, drag-and-drop, or single-instance
 * re-activation onto an existing window) -- see window.h. If an unsaved
 * (GEGL) enhance preview is active on the CURRENTLY displayed file, prompts
 * Save/Discard/Cancel first (the gu0-class gap this task closes: a plain
 * "changed" signal is not a reliable choke point for this path -- see
 * _open_build_navigator's comment -- so the gate lives here, before any
 * teardown/rebuild, not inside _open_now). Proceeds immediately if nothing
 * is dirty; either way a tool and a preview that survived the gate (saved,
 * or Save just wrote them) are ended by the open itself (_open_rebuild). */
void
ggaze_window_open(GgazeWindow *p_win, GFile *p_arg) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   g_return_if_fail(G_IS_FILE(p_arg));
   _open_gated(p_win, p_arg, FALSE, FALSE);
}

/* Several files: open the FIRST one's folder in the grid with it current
 * (decision #27) -- one gated pass with the start file, exactly like a
 * single-file open but landing in the grid (see _open_now). One file: the
 * usual large-view open. The first entry decides everything and the rest
 * only ask for the grid: a first entry that is itself a folder opens THAT
 * folder (not its parent), as ggaze_window_open would; a first entry that
 * is missing, not an image, or a hidden RAW sidecar opens its folder on the
 * first-sorted image with _report_open_target's status line saying so
 * (it used to be silent, because the old two-step open reported the
 * folder, never the file). */
void
ggaze_window_open_files(GgazeWindow *p_win, GFile **pp_files, gint i_n_files) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   if (pp_files == NULL || i_n_files <= 0) {
      return;
   }
   g_return_if_fail(G_IS_FILE(pp_files[0]));
   _open_gated(p_win, pp_files[0], i_n_files > 1, FALSE);
}

/* Step the cursor by i_dir and give a cue at the folder edge: "Wrapped to
 * first/last image" when wrap took the user around (easy to miss while
 * culling, and the reason people re-review a folder), "First/Last image"
 * when wrap is off and nothing happened. */
static void
_step(GgazeWindow *p_win, gint i_dir) {
   if (p_win->p_nav == NULL) {
      return;
   }
   gint     i_before = navigator_get_current_index(p_win->p_nav);
   gboolean b_moved =
      (i_dir > 0) ? navigator_next(p_win->p_nav) : navigator_prev(p_win->p_nav);
   gint i_after = navigator_get_current_index(p_win->p_nav);
   if (!b_moved) {
      if (navigator_get_remaining(p_win->p_nav) > 1) {
         _show_status(p_win, (i_dir > 0) ? "Last image" : "First image");
      }
      return;
   }
   if (i_before >= 0 && i_after >= 0 &&
       ((i_dir > 0 && i_after < i_before) ||
        (i_dir < 0 && i_after > i_before))) {
      _show_status(p_win, (i_dir > 0) ? "Wrapped to first image"
                                      : "Wrapped to last image");
   }
}

void
ggaze_window_prev(GgazeWindow *p_win) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   _step(p_win, -1); /* emits "changed" -> _load_current */
}

void
ggaze_window_next(GgazeWindow *p_win) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   _step(p_win, 1);
}

void
ggaze_window_first(GgazeWindow *p_win) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   if (p_win->p_nav != NULL) {
      navigator_first(p_win->p_nav);
   }
}

void
ggaze_window_last(GgazeWindow *p_win) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   if (p_win->p_nav != NULL) {
      navigator_last(p_win->p_nav);
   }
}

GtkStack *
ggaze_window_get_stack(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), NULL);
   return (GTK_STACK(p_win->p_stack));
}

void
ggaze_window_clear_texture_cache(GgazeWindow *p_win) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   viewload_clear_cache(p_win->p_viewload);
}

void
ggaze_window_flush_file_ops(GgazeWindow *p_win) {
   g_return_if_fail(GGAZE_IS_WINDOW(p_win));
   if (p_win->p_fileops != NULL) {
      fileops_flush(p_win->p_fileops);
   }
}

guint
ggaze_window_load_count(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), 0);
   return (p_win->u_load_count);
}

GtkWidget *
ggaze_window_get_info_label(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), NULL);
   return (info_overlay_get_label(p_win->p_info));
}

GtkWidget *
ggaze_window_get_info_histogram(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), NULL);
   return (info_overlay_get_histogram(p_win->p_info));
}

/* The content provider win.copy would set on the clipboard, without touching
 * the clipboard itself (so the decision is testable independently of the
 * display-backend-dependent system clipboard). Marks -> text/uri-list (+
 * text/plain); no marks -> the DISPLAYED texture as image/png (the enhanced
 * preview when a preset is active, else the original). NULL when nothing is
 * open / no marks and no texture displayed. See window.h. */
GdkContentProvider *
ggaze_window_get_copy_provider(GgazeWindow *p_win) {
   g_return_val_if_fail(GGAZE_IS_WINDOW(p_win), NULL);
   if (p_win->p_nav == NULL) {
      return (NULL);
   }
   guint u_marks = navigator_get_mark_count(p_win->p_nav);
   if (u_marks > 0) {
      GList *p_marks = navigator_get_marks(p_win->p_nav); /* transfer full */
      GdkContentProvider *p_prov = clipboard_build_uri_provider(p_marks);
      g_list_free_full(p_marks, (GDestroyNotify)g_object_unref);
      return (p_prov);
   }
   GFile *p_cur = navigator_get_current(p_win->p_nav);
   if (navigator_is_video_file(p_cur)) {
      GList t_one = {.data = p_cur};
      return (clipboard_build_uri_provider(&t_one));
   }
   GdkTexture *p_tex = ggaze_viewer_get_texture(GGAZE_VIEWER(p_win->p_viewer));
   if (p_tex == NULL) {
      return (NULL);
   }
   return (clipboard_build_texture_provider(p_tex));
}
