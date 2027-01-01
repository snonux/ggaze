/*:*
 * ggaze — thumbnail grid view
 *
 * GgazeGrid wraps a GtkFlowBox (in a GtkScrolledWindow): one cell per
 * navigator file, thumbnails loaded lazily (async, while visible) from the
 * thumbnail cache. Removed (trashed/deleted) cells are dimmed; marked cells
 * get a check badge. Resize (+/-) updates the cell size and reflows. Enter or
 * double-click emits "activate". Cursor follows navigator.current.
 *
 * Ahead of the images come the folder cells: ".." when the owner names a
 * parent to go back to, then the navigator's sub-folders. A sub-folder
 * shows a preview of an image inside it (one in the folder itself, or else
 * the first a depth-first walk of its sub-folders finds) once that
 * thumbnail is ready, and the folder icon until then; ".." stays an up
 * icon. A folder is never navigator.current and never marked, so the
 * highlight can rest on one while current stays where it was. Enter or a
 * double-click on one emits "open-folder" instead of "activate". The
 * preview paints on its own: it does not hold up the image cells, which
 * still fill strictly from the top.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "gridview.h"

#include <glib.h>

#include "folderpreview.h"
#include "pathutil.h"

/* Per-cell data, attached to the GtkPicture via qdata. */
typedef struct {
   GFile     *p_file;    /* owned ref */
   GtkWidget *p_badge;   /* video label borrowed from slot, NULL for photos */
   GTask     *p_task;    /* borrowed until _thumb_finish_cb */
   gboolean   b_visible; /* intersects the last viewport scan */
   gboolean   b_done;    /* thumbnail painted for the current size bucket */
   gboolean   b_stale;   /* resize or rewrite while a request was in
                          * flight: ask again when that one lands */
   GdkTexture *p_ready;  /* decoded, waiting for earlier visible cells */
} CellData;

static const char *CELL_DATA_KEY    = "ggaze-cell-data";
static const char *FOLDER_PIC_KEY   = "ggaze-folder-pic";
static const char *FOLDER_THUMB_KEY = "ggaze-folder-thumb";

/* Upper bound on the cells of one row (GtkFlowBox wants one): more than
 * fit a very wide monitor at the smallest thumbnail size (64 px). */
#define GGAZE_GRID_MAX_COLUMNS 128

struct _GgazeGrid {
   GtkWidget   parent_instance;
   Navigator  *p_nav;
   Thumbnail  *p_thumb;
   GHashTable *p_cells;      /* GFile -> child, both borrowed from the flow */
   GtkWidget  *p_flow;       /* GtkFlowBox */
   GtkWidget  *p_scrolled;   /* GtkScrolledWindow */
   GFile      *p_parent;     /* the ".." cell's folder (owned) or NULL */
   GFile      *p_ext_anchor; /* where the running Shift+cursor
                              * selection began (owned) or NULL */
   GFile *p_ext_cursor;      /* the cell it last moved to (owned):
                              * the run goes on only from there */
   char *c_removed_hint;     /* what a placeholder says (owned) or
                              * NULL: nothing */
   int              i_size;
   gboolean         b_compact;
   gboolean         b_hover;
   gboolean         b_pointer_known;
   graphene_point_t t_hover; /* viewport position, independent of scrolling */
   gboolean         b_hide_trashed;
   gboolean         b_extending; /* applying an approved Shift move */
   guint            u_nav_handler;
   guint            u_visible_idle; /* queued viewport thumbnail scan */
   GCancellable    *p_cancel;       /* cancels pending thumbnails on dispose */
   GgazeGridSelectFunc fn_select;   /* selection gate hook, or NULL */
   gpointer            p_select_data; /* fn_select's user data */
};

G_DEFINE_TYPE(GgazeGrid, ggaze_grid, GTK_TYPE_WIDGET)

/* Signals (see gridview.h). The grid never names a window action: it says
 * what the user asked for and the owner decides what that means. */
static guint u_activate_signal    = 0;
static guint u_mark_signal        = 0;
static guint u_open_folder_signal = 0;

static void _queue_visible_thumbnails(GgazeGrid *p_grid);

/* --- cell walking --------------------------------------------------------
 *
 * Every cell is a GtkFlowBoxChild carrying its GFile as "file" qdata and a
 * vertical box (slot + caption) as its child. The SLOT is what gives the
 * cell its size: an i_size x i_size GtkOverlay with no main child, over
 * which the GtkPicture (and a removed image's notice) are laid -- overlay
 * children take no part in the size negotiation, so a cell is as large as
 * the thumbnail size says and not as large as the texture painted on it
 * (see _make_slot). A folder cell has its icon where the slot is. These
 * helpers are the one place that layout is known; the walks that used to
 * repeat it go through _foreach_cell / _find_cell / _cell_picture. */

/* The cell's file (borrowed from the child's qdata), or NULL. */
static GFile *
_cell_file(GtkWidget *p_child) {
   return ((GFile *)g_object_get_data(G_OBJECT(p_child), "file"));
}

/* The folder a folder cell stands for (borrowed), or NULL for an image
 * cell. */
static GFile *
_cell_folder(GtkWidget *p_child) {
   return ((GFile *)g_object_get_data(G_OBJECT(p_child), "folder"));
}

/* What a cell is identified by across a refresh: its file or its folder. */
static GFile *
_cell_key(GtkWidget *p_child) {
   GFile *p_f = _cell_file(p_child);
   return ((p_f != NULL) ? p_f : _cell_folder(p_child));
}

/* The highlighted cell, or NULL. */
static GtkWidget *
_selected_cell(GgazeGrid *p_grid) {
   if (p_grid->p_flow == NULL) {
      return (NULL);
   }
   GList *p_sel =
      gtk_flow_box_get_selected_children(GTK_FLOW_BOX(p_grid->p_flow));
   GtkWidget *p_child = (p_sel != NULL) ? GTK_WIDGET(p_sel->data) : NULL;
   g_list_free(p_sel);
   return (p_child);
}

/* TRUE when p_widget or a descendant holds the keyboard. */
static gboolean
_focus_inside(GtkWidget *p_widget) {
   GtkRoot *p_root = gtk_widget_get_root(p_widget);
   if (p_root == NULL) {
      return (FALSE);
   }
   GtkWidget *p_focus = gtk_root_get_focus(p_root);
   if (p_focus == NULL) {
      return (FALSE);
   }
   return (p_focus == p_widget || gtk_widget_is_ancestor(p_focus, p_widget));
}

/* The grid may move the keyboard onto a cell when it is on screen and
 * either already has it, or nothing does (the cell that had it is about
 * to go). Grabbing on every refresh of a mapped grid pulled focus out of
 * the name-filter prompt, and focusing a cell the refresh had just
 * removed crashed in GTK's focus-change walk. */
static gboolean
_may_focus_cell(GgazeGrid *p_grid) {
   if (!gtk_widget_get_mapped(GTK_WIDGET(p_grid))) {
      return (FALSE);
   }
   GtkRoot *p_root = gtk_widget_get_root(GTK_WIDGET(p_grid));
   if (p_root == NULL) {
      return (FALSE);
   }
   if (gtk_root_get_focus(p_root) == NULL) {
      return (TRUE);
   }
   return (_focus_inside(GTK_WIDGET(p_grid)));
}

/* Drop keyboard focus before p_widget is destroyed, while it is still a
 * widget GTK can walk. */
static void
_release_focus(GtkWidget *p_widget) {
   if (!_focus_inside(p_widget)) {
      return;
   }
   GtkRoot *p_root = gtk_widget_get_root(p_widget);
   if (p_root != NULL) {
      gtk_root_set_focus(p_root, NULL);
   }
}

/* Highlight p_child and, when the grid may take the keyboard (see
 * _may_focus_cell), move focus onto it. */
static void
_select_cell(GgazeGrid *p_grid, GtkWidget *p_child) {
   gtk_flow_box_select_child(GTK_FLOW_BOX(p_grid->p_flow),
                             GTK_FLOW_BOX_CHILD(p_child));
   if (_may_focus_cell(p_grid)) {
      gtk_widget_grab_focus(p_child);
   }
}

/* The cell's content box (picture + caption), or NULL. */
static GtkWidget *
_cell_box(GtkWidget *p_child) {
   return (gtk_flow_box_child_get_child(GTK_FLOW_BOX_CHILD(p_child)));
}

typedef void (*GgazeGridCellFn)(GgazeGrid *p_grid, GtkWidget *p_child,
                                gpointer p_data);

/* Call fn for every cell in flow-box order. Safe against fn removing the
 * cell it was handed (the next sibling is fetched first). */
static void
_foreach_cell(GgazeGrid *p_grid, GgazeGridCellFn fn, gpointer p_data) {
   if (p_grid->p_flow == NULL) {
      return;
   }
   GtkWidget *p_child = gtk_widget_get_first_child(p_grid->p_flow);
   while (p_child != NULL) {
      GtkWidget *p_next = gtk_widget_get_next_sibling(p_child);
      fn(p_grid, p_child, p_data);
      p_child = p_next;
   }
}

/* The cell showing p_file, or NULL when it has none (hidden or gone). */
static GtkWidget *
_find_cell(GgazeGrid *p_grid, GFile *p_file) {
   if (p_grid->p_cells == NULL || p_file == NULL) {
      return (NULL);
   }
   GtkWidget *p_child = g_hash_table_lookup(p_grid->p_cells, p_file);
   return (p_child != NULL && _cell_file(p_child) != NULL ? p_child : NULL);
}

/* Apply the "ggaze-marked" badge state to one cell's box. */
static void
_set_marked(GtkWidget *p_box, gboolean b_marked) {
   if (b_marked) {
      gtk_widget_add_css_class(p_box, "ggaze-marked");
   } else {
      gtk_widget_remove_css_class(p_box, "ggaze-marked");
   }
}

static const char *CELL_HINT_KEY = "ggaze-cell-hint";

/* The cell's slot (first child of its box): the overlay of an image cell,
 * the icon of a folder cell. */
static GtkWidget *
_box_slot(GtkWidget *p_box) {
   return (gtk_widget_get_first_child(p_box));
}

/* The picture of an image cell's box (the slot's first overlay child), or
 * NULL for a folder cell. A folder's slot is an overlay too, but its
 * preview is filled by the folder-preview path and must not join the
 * front-to-back paint: a slow directory walk would hold every image
 * thumbnail below that cell. */
static GtkWidget *
_box_picture(GtkWidget *p_box) {
   GtkWidget *p_parent = gtk_widget_get_parent(p_box);
   if (p_parent != NULL && _cell_folder(p_parent) != NULL) {
      return (NULL);
   }
   GtkWidget *p_slot = _box_slot(p_box);
   return (GTK_IS_OVERLAY(p_slot) ? gtk_widget_get_first_child(p_slot) : NULL);
}

/* The notice a removed image's placeholder shows where its picture was,
 * made the first time the cell needs it (most cells never do) and laid
 * over the slot like the picture, so it cannot change the cell's size: as
 * a sibling of the picture its natural width (a dozen characters) made a
 * 64 px cell -- and, the grid being homogeneous, every cell -- wider the
 * moment an image was trashed. It wraps inside the slot instead. */
static GtkWidget *
_removed_hint(GgazeGrid *p_grid, GtkWidget *p_box) {
   GtkWidget *p_hint = g_object_get_data(G_OBJECT(p_box), CELL_HINT_KEY);
   if (p_hint != NULL) {
      return (p_hint);
   }
   p_hint = gtk_label_new(p_grid->c_removed_hint);
   gtk_label_set_justify(GTK_LABEL(p_hint), GTK_JUSTIFY_CENTER);
   gtk_label_set_wrap(GTK_LABEL(p_hint), TRUE);
   gtk_label_set_max_width_chars(GTK_LABEL(p_hint), 1); /* wrap to the slot */
   gtk_widget_set_halign(p_hint, GTK_ALIGN_FILL);
   gtk_widget_set_valign(p_hint, GTK_ALIGN_CENTER);
   gtk_widget_add_css_class(p_hint, "caption");
   gtk_widget_add_css_class(p_hint, "ggaze-removed-hint");
   gtk_overlay_add_overlay(GTK_OVERLAY(_box_slot(p_box)), p_hint);
   g_object_set_data(G_OBJECT(p_box), CELL_HINT_KEY, p_hint);
   return (p_hint);
}

/* Apply the "ggaze-removed" appearance to one image cell's box: a grey box
 * (the CSS is the window's) with, in place of the picture, the notice that
 * says how to clear it; the caption dimmed. The cell itself (the box's
 * flow-box child, once it has one) goes insensitive with it, so a click
 * cannot put the highlight on a placeholder: its file is gone, and
 * navigator.current is never a removed one. */
static void
_set_removed(GgazeGrid *p_grid, GtkWidget *p_box, gboolean b_removed) {
   if (b_removed == gtk_widget_has_css_class(p_box, "ggaze-removed")) {
      return;
   }
   if (b_removed) {
      gtk_widget_add_css_class(p_box, "ggaze-removed");
   } else {
      gtk_widget_remove_css_class(p_box, "ggaze-removed");
   }
   gtk_widget_set_visible(_removed_hint(p_grid, p_box), b_removed);
   gtk_widget_set_visible(_box_picture(p_box), !b_removed);
   GtkWidget *p_child = gtk_widget_get_parent(p_box);
   if (p_child != NULL) {
      gtk_widget_set_sensitive(p_child, !b_removed);
   }
}

/* TRUE iff p_child is the placeholder of a trashed / deleted image. */
static gboolean
_cell_is_removed(GgazeGrid *p_grid, GtkWidget *p_child) {
   GFile *p_f = _cell_file(p_child);
   return (p_f != NULL && navigator_is_removed(p_grid->p_nav, p_f));
}

static void
_cell_data_free(gpointer p_void) {
   CellData *p_d = (CellData *)p_void;
   g_clear_object(&p_d->p_file);
   g_clear_object(&p_d->p_ready);
   g_free(p_d);
}

static CellData *
_cell_data(GtkWidget *p_pic) {
   return ((CellData *)g_object_get_data(G_OBJECT(p_pic), CELL_DATA_KEY));
}

/* Route a navigator.current change request through the installed select gate
 * (see gridview.h GgazeGridSelectFunc), so a window-level dirty-preview
 * prompt can run before the navigator's "changed" signal actually fires.
 * Without a gate the move is approved immediately. */
static gboolean
_grid_select(GgazeGrid *p_grid, GFile *p_file, GFile *p_extend_from) {
   if (p_grid->fn_select != NULL) {
      return (p_grid->fn_select(p_grid, p_file, p_extend_from,
                                p_grid->p_select_data));
   }
   return (ggaze_grid_apply_selection(p_grid, p_file, p_extend_from));
}

/* --- thumbnail request --------------------------------------------------- */

static void _request_folder_preview(GgazeGrid *p_grid, GtkWidget *p_child,
                                    GPtrArray *p_visible);

/* The cell's picture, or NULL (a folder cell has none). */
static GtkWidget *
_cell_picture(GtkWidget *p_child) {
   GtkWidget *p_box = _cell_box(p_child);
   return ((p_box != NULL) ? _box_picture(p_box) : NULL);
}

GdkTexture *
ggaze_grid_get_preview(GgazeGrid *p_grid, GFile *p_file) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), NULL);
   GtkWidget *p_child = _find_cell(p_grid, p_file);
   if (p_child == NULL || p_grid->p_nav == NULL ||
       _cell_is_removed(p_grid, p_child) ||
       navigator_was_modified(p_grid->p_nav, p_file)) {
      return (NULL);
   }
   GtkWidget *p_pic = _cell_picture(p_child);
   CellData  *p_d   = _cell_data(p_pic);
   if (!p_d->b_done || p_d->b_stale) {
      return (NULL);
   }
   GdkTexture *p_tex = p_d->p_ready;
   if (p_tex == NULL) {
      GdkPaintable *p_image = gtk_picture_get_paintable(GTK_PICTURE(p_pic));
      if (!GDK_IS_TEXTURE(p_image)) {
         return (NULL);
      }
      p_tex = GDK_TEXTURE(p_image);
   }
   /* Never wait on remote I/O for a speculative preview. */
   return (g_file_is_native(p_file) && thumbnail_is_current(p_tex, p_file)
              ? p_tex
              : NULL);
}

static void
_show_duration(GtkWidget *p_badge, GdkTexture *p_tex) {
   gint64 i_us       = thumbnail_get_duration_us(p_tex);
   gint64 i_s        = i_us / G_USEC_PER_SEC;
   char   c_text[40] = "▶";
   if (i_s >= 3600) {
      g_snprintf(c_text, sizeof(c_text), "▶ %" G_GINT64_FORMAT ":%02d:%02d",
                 i_s / 3600, (int)(i_s / 60 % 60), (int)(i_s % 60));
   } else if (i_us > 0) {
      g_snprintf(c_text, sizeof(c_text), "▶ %d:%02d", (int)(i_s / 60),
                 (int)(i_s % 60));
   }
   gtk_label_set_text(GTK_LABEL(p_badge), c_text);
}

/* Paint in flow order within the viewport. An unfinished offscreen
 * thumbnail may already be decoding when we scroll past it. It must
 * never hold up the new page. Previously painted cells (resize/rewrite)
 * and failed requests leave no gap. */
static void
_paint_ready_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_grid;
   gboolean  *p_blocked = (gboolean *)p_data;
   GtkWidget *p_pic     = _cell_picture(p_child);
   CellData  *p_d       = (p_pic != NULL) ? _cell_data(p_pic) : NULL;
   if (p_d == NULL || (*p_blocked && p_d->b_visible)) {
      return;
   }
   if (p_d->p_ready != NULL) {
      gtk_picture_set_paintable(GTK_PICTURE(p_pic),
                                (GdkPaintable *)p_d->p_ready);
      if (p_d->p_badge != NULL) {
         _show_duration(p_d->p_badge, p_d->p_ready);
      }
      g_clear_object(&p_d->p_ready);
   } else if (p_d->b_visible && p_d->p_task != NULL &&
              gtk_picture_get_paintable(GTK_PICTURE(p_pic)) == NULL) {
      *p_blocked = TRUE;
   }
}

static void
_paint_ready(GgazeGrid *p_grid) {
   gboolean b_blocked = FALSE;
   _foreach_cell(p_grid, _paint_ready_step, &b_blocked);
}

/* A request is over (decoded, failed or cancelled): keep its texture for
 * _paint_ready, ask again if the file was rewritten meanwhile, and let the
 * cells this one was holding up paint. */
static void
_thumb_settle(GtkWidget *p_pic, CellData *p_d, GdkTexture *p_tex) {
   GgazeGrid *p_grid =
      GGAZE_GRID(gtk_widget_get_ancestor(p_pic, GGAZE_TYPE_GRID));
   p_d->p_task = NULL;
   if (p_grid == NULL) {
      return;
   }
   /* A cell is tied to one file throughout its lifetime. */
   if (p_tex != NULL) {
      g_set_object(&p_d->p_ready, p_tex);
      p_d->b_done = TRUE; /* no re-request until the size changes */
   }
   if (p_d->b_stale) {
      /* The file was rewritten while this request read it: what it decoded
       * (if anything) is shown until the fresh thumbnail replaces it. */
      p_d->b_stale = FALSE;
      p_d->b_done  = FALSE;
      _queue_visible_thumbnails(p_grid);
   }
   _paint_ready(p_grid);
}

static void
_thumb_finish_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   GtkWidget *p_pic = (GtkWidget *)p_data;
   CellData  *p_d   = _cell_data(p_pic);
   if (p_d == NULL) {
      g_object_unref(p_pic);
      return;
   }
   /* If the grid was detached/disposed after this request was issued, drop
    * the result without painting the (possibly orphaned) picture.
    * g_task_propagate_pointer also yields NULL for a cancelled task, but
    * checking the cancellable explicitly keeps the widget-touch path out of
    * cancelled grids entirely. */
   GCancellable *p_cancel = g_task_get_cancellable(G_TASK(p_res));
   if (p_cancel != NULL && g_cancellable_is_cancelled(p_cancel)) {
      p_d->p_task = NULL;
      g_object_unref(p_pic);
      return;
   }
   GError     *p_err = NULL;
   GdkTexture *p_tex = thumbnail_get_finish(p_res, &p_err);
   g_clear_error(&p_err);
   _thumb_settle(p_pic, p_d, p_tex);
   g_clear_object(&p_tex);
   g_object_unref(p_pic);
}

/* A scan also covers one page below the viewport, for scrolling down. */
typedef enum {
   _OUTSIDE,
   _VISIBLE,
   _AHEAD
} PicturePosition;

static PicturePosition
_picture_position(GgazeGrid *p_grid, GtkWidget *p_pic) {
   graphene_rect_t t_bounds;
   if (p_pic == NULL || !gtk_widget_get_visible(p_pic) ||
       !gtk_widget_compute_bounds(p_pic, p_grid->p_flow, &t_bounds)) {
      return (_OUTSIDE);
   }
   GtkAdjustment *p_hadjustment = gtk_scrolled_window_get_hadjustment(
      GTK_SCROLLED_WINDOW(p_grid->p_scrolled));
   GtkAdjustment *p_vadjustment = gtk_scrolled_window_get_vadjustment(
      GTK_SCROLLED_WINDOW(p_grid->p_scrolled));
   double d_left  = gtk_adjustment_get_value(p_hadjustment);
   double d_top   = gtk_adjustment_get_value(p_vadjustment);
   double d_right = d_left + gtk_adjustment_get_page_size(p_hadjustment);
   double d_page  = gtk_adjustment_get_page_size(p_vadjustment);
   if (t_bounds.origin.x >= d_right ||
       t_bounds.origin.x + t_bounds.size.width <= d_left ||
       t_bounds.origin.y + t_bounds.size.height <= d_top ||
       t_bounds.origin.y >= d_top + 2.0 * d_page) {
      return (_OUTSIDE);
   }
   return (t_bounds.origin.y < d_top + d_page ? _VISIBLE : _AHEAD);
}

static void
_request_thumbnail(GgazeGrid *p_grid, GtkWidget *p_pic, GPtrArray *p_visible) {
   CellData       *p_d   = _cell_data(p_pic);
   PicturePosition e_pos = _picture_position(p_grid, p_pic);
   p_d->b_visible        = e_pos == _VISIBLE;
   if (e_pos == _OUTSIDE || p_d->b_done) {
      return;
   }
   if (p_d->p_task == NULL) {
      p_d->p_task = thumbnail_get_async(p_grid->p_thumb, p_d->p_file,
                                        p_grid->i_size, p_grid->p_cancel,
                                        _thumb_finish_cb, g_object_ref(p_pic));
   }
   if (p_d->b_visible) {
      g_ptr_array_add(p_visible, p_d->p_task);
   }
}

static gboolean
_request_visible_idle_cb(gpointer p_data) {
   GgazeGrid *p_grid      = GGAZE_GRID(p_data);
   p_grid->u_visible_idle = 0;
   if (!gtk_widget_get_mapped(GTK_WIDGET(p_grid)) || p_grid->p_thumb == NULL ||
       p_grid->p_cancel == NULL) {
      return (G_SOURCE_REMOVE);
   }
   GPtrArray *p_visible = g_ptr_array_new();
   for (GtkWidget *p_child       = gtk_widget_get_first_child(p_grid->p_flow);
        p_child != NULL; p_child = gtk_widget_get_next_sibling(p_child)) {
      GtkWidget *p_pic = _cell_picture(p_child);
      if (p_pic != NULL) {
         _request_thumbnail(p_grid, p_pic, p_visible);
      } else {
         _request_folder_preview(p_grid, p_child, p_visible);
      }
   }
   /* Include requests made by earlier scans. Promoting in reverse keeps
    * the queue in reading order ahead of old pages and prefetches. */
   for (guint u = p_visible->len; u > 0; u--) {
      thumbnail_prioritize(p_grid->p_thumb,
                           g_ptr_array_index(p_visible, u - 1));
   }
   g_ptr_array_unref(p_visible);
   _paint_ready(p_grid); /* scrolling may have moved a gap offscreen */
   return (G_SOURCE_REMOVE);
}

static void
_queue_visible_thumbnails(GgazeGrid *p_grid) {
   if (p_grid->p_cancel == NULL || p_grid->u_visible_idle != 0) {
      return;
   }
   p_grid->u_visible_idle = g_idle_add_full(
      G_PRIORITY_DEFAULT_IDLE, _request_visible_idle_cb, p_grid, NULL);
}

static void
_on_pic_map(GtkWidget *p_pic, gpointer p_data) {
   (void)p_data;
   GgazeGrid *p_grid =
      GGAZE_GRID(gtk_widget_get_ancestor(p_pic, GGAZE_TYPE_GRID));
   if (p_grid != NULL) {
      _queue_visible_thumbnails(p_grid);
   }
}

static void
_on_adjustment_changed(GtkAdjustment *p_adjustment, gpointer p_data) {
   (void)p_adjustment;
   _queue_visible_thumbnails(GGAZE_GRID(p_data));
}

/* --- cell construction --------------------------------------------------- */

/* The caption under a cell. Its natural width is one character, so the
 * slot alone decides how wide a cell wants to be: with the usual twenty
 * characters a 64 px cell asked for ~140 px. It is ellipsized to whatever
 * width the cell is given. */
static GtkWidget *
_make_caption(const char *c_text) {
   GtkWidget *p_label = gtk_label_new(c_text);
   gtk_label_set_max_width_chars(GTK_LABEL(p_label), 1);
   gtk_label_set_ellipsize(GTK_LABEL(p_label), PANGO_ELLIPSIZE_END);
   gtk_widget_add_css_class(p_label, "caption");
   return (p_label);
}

/* Keep the play marker even if the decoder has no poster or duration.
 * The badge follows the picture's visibility on removal and restore. */
static GtkWidget *
_video_badge(GtkWidget *p_slot, GtkWidget *p_pic) {
   GtkWidget *p_badge = gtk_label_new("▶");
   gtk_widget_add_css_class(p_badge, "ggaze-video-badge");
   gtk_widget_add_css_class(p_badge, "caption");
   gtk_widget_set_can_target(p_badge, FALSE);
   gtk_widget_set_halign(p_badge, GTK_ALIGN_END);
   gtk_widget_set_valign(p_badge, GTK_ALIGN_END);
   gtk_widget_set_margin_end(p_badge, 4);
   gtk_widget_set_margin_bottom(p_badge, 4);
   gtk_overlay_add_overlay(GTK_OVERLAY(p_slot), p_badge);
   g_object_bind_property(p_pic, "visible", p_badge, "visible",
                          G_BINDING_SYNC_CREATE);
   return (p_badge);
}

/* An image cell's slot: an i_size x i_size overlay with the picture laid
 * over it. The picture used to be a plain child of the cell's box, and a
 * GtkPicture's natural size is its paintable's: the thumbnail cache hands
 * out 128 or 256 px textures, so every size from 64 to 128 gave the same
 * cells (and 160 to 256 another), and one portrait picture made its row --
 * the grid is homogeneous: every row -- as tall as the bucket. An overlay
 * child is given the overlay's size and asked for none. */
static GtkWidget *
_make_slot(GgazeGrid *p_grid, GFile *p_file) {
   GtkWidget *p_slot = gtk_overlay_new();
   gtk_widget_set_size_request(p_slot, p_grid->i_size, p_grid->i_size);
   GtkWidget *p_pic = gtk_picture_new();
   gtk_picture_set_content_fit(GTK_PICTURE(p_pic), GTK_CONTENT_FIT_CONTAIN);
   gtk_overlay_add_overlay(GTK_OVERLAY(p_slot), p_pic);
   CellData *p_d = g_new0(CellData, 1);
   p_d->p_file   = (GFile *)g_object_ref(p_file);
   if (navigator_is_video_file(p_file)) {
      p_d->p_badge = _video_badge(p_slot, p_pic);
   }
   g_object_set_data_full(G_OBJECT(p_pic), CELL_DATA_KEY, p_d, _cell_data_free);
   g_signal_connect(p_pic, "map", G_CALLBACK(_on_pic_map), NULL);
   return (p_slot);
}

static GtkWidget *
_make_cell(GgazeGrid *p_grid, GFile *p_file) {
   GtkWidget *p_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_widget_set_size_request(p_box, p_grid->i_size + 4, p_grid->i_size + 18);
   gtk_box_append(GTK_BOX(p_box), _make_slot(p_grid, p_file));
   char *c_name = pathutil_display_basename(p_file);
   gtk_box_append(GTK_BOX(p_box), _make_caption(c_name));
   g_free(c_name);

   gtk_widget_add_css_class(p_box, "ggaze-cell");

   GtkWidget *p_child = gtk_flow_box_child_new();
   gtk_flow_box_child_set_child(GTK_FLOW_BOX_CHILD(p_child), p_box);
   _set_marked(p_box, navigator_is_marked(p_grid->p_nav, p_file));
   _set_removed(p_grid, p_box, navigator_is_removed(p_grid->p_nav, p_file));
   g_object_set_data_full(G_OBJECT(p_child), "file", g_object_ref(p_file),
                          (GDestroyNotify)g_object_unref);
   return (p_child);
}

/* --- folder preview ------------------------------------------------------
 *
 * A sub-folder cell keeps the folder icon until a worker has found an
 * image (folderpreview_find) and the thumbnail pool has decoded it. ".."
 * is not previewed: it is the way up, and an arrow says that better than
 * a picture of the parent. The preview's picture is not an image cell's
 * picture (_box_picture), so it never blocks the grid filling from the top.
 */

typedef struct {
   GFile *p_image; /* owned; the file to thumbnail, once the search
                    * has found one */
   gboolean b_searching;
   gboolean b_searched; /* finished, whether or not it found one */
   GTask   *p_task;     /* borrowed until _folder_thumb_cb */
   gboolean b_done;     /* asked for a thumbnail at the current size */
   gboolean b_again;    /* the size changed while that request ran */
} FolderThumb;

typedef struct {
   GgazeSort e_sort;
   gboolean  b_hide_raw;
} FolderFind;

static void
_folder_thumb_free(gpointer p_void) {
   FolderThumb *p_f = (FolderThumb *)p_void;
   g_clear_object(&p_f->p_image);
   g_free(p_f);
}

static FolderThumb *
_folder_thumb(GtkWidget *p_pic) {
   return ((FolderThumb *)g_object_get_data(G_OBJECT(p_pic), FOLDER_THUMB_KEY));
}

static GtkWidget *
_folder_pic(GtkWidget *p_child) {
   return ((GtkWidget *)g_object_get_data(G_OBJECT(p_child), FOLDER_PIC_KEY));
}

static GtkWidget *
_overlay_by_class(GtkWidget *p_pic, const char *c_class) {
   GtkWidget *p_slot = gtk_widget_get_parent(p_pic);
   if (p_slot == NULL) {
      return (NULL);
   }
   GtkWidget *p_child = gtk_widget_get_first_child(p_slot);
   while (p_child != NULL) {
      if (gtk_widget_has_css_class(p_child, c_class)) {
         return (p_child);
      }
      p_child = gtk_widget_get_next_sibling(p_child);
   }
   return (NULL);
}

/* The icon goes once a preview covers the slot; the badge stays so the
 * cell still reads as a folder next to the image cells. */
static void
_show_folder_preview(GtkWidget *p_pic, GdkTexture *p_tex) {
   gtk_picture_set_paintable(GTK_PICTURE(p_pic), (GdkPaintable *)p_tex);
   GtkWidget *p_icon = _overlay_by_class(p_pic, "ggaze-folder-icon");
   if (p_icon != NULL) {
      gtk_widget_set_visible(p_icon, FALSE);
   }
   GtkWidget *p_badge = _overlay_by_class(p_pic, "ggaze-folder-badge");
   if (p_badge != NULL) {
      gtk_widget_set_visible(p_badge, TRUE);
   }
}

static void _request_folder_thumb(GgazeGrid *p_grid, GtkWidget *p_pic,
                                  FolderThumb *p_f);

/* TRUE when the picture is no longer in a live grid, or the request was
 * cancelled. *pp_grid is the grid when one is still there. */
static gboolean
_folder_dropped(GtkWidget *p_pic, GCancellable *p_cancel, GgazeGrid **pp_grid) {
   *pp_grid = (GgazeGrid *)gtk_widget_get_ancestor(p_pic, GGAZE_TYPE_GRID);
   if (*pp_grid == NULL || (*pp_grid)->p_thumb == NULL) {
      return (TRUE);
   }
   return (p_cancel != NULL && g_cancellable_is_cancelled(p_cancel));
}

static void
_folder_thumb_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   GtkWidget    *p_pic    = (GtkWidget *)p_data;
   FolderThumb  *p_f      = _folder_thumb(p_pic);
   GCancellable *p_cancel = g_task_get_cancellable(G_TASK(p_res));
   GgazeGrid    *p_grid   = NULL;
   gboolean      b_drop   = _folder_dropped(p_pic, p_cancel, &p_grid);
   GError       *p_err    = NULL;
   GdkTexture   *p_tex    = thumbnail_get_finish(p_res, &p_err);
   g_clear_error(&p_err);
   if (p_f != NULL) {
      p_f->p_task = NULL;
   }
   if (b_drop || p_f == NULL) {
      g_clear_object(&p_tex);
      g_object_unref(p_pic);
      return;
   }
   /* A failed decode keeps the folder icon. A resize asks again. */
   if (p_tex != NULL) {
      _show_folder_preview(p_pic, p_tex);
   }
   p_f->b_done = TRUE;
   g_clear_object(&p_tex);
   if (p_f->b_again) {
      p_f->b_again = FALSE;
      p_f->b_done  = FALSE;
      _queue_visible_thumbnails(p_grid);
   }
   g_object_unref(p_pic);
}

static void
_request_folder_thumb(GgazeGrid *p_grid, GtkWidget *p_pic, FolderThumb *p_f) {
   if (p_f->p_image == NULL || p_f->b_done || p_f->p_task != NULL) {
      return;
   }
   if (p_grid->p_thumb == NULL || p_grid->p_cancel == NULL) {
      return;
   }
   p_f->p_task = thumbnail_get_async(p_grid->p_thumb, p_f->p_image,
                                     p_grid->i_size, p_grid->p_cancel,
                                     _folder_thumb_cb, g_object_ref(p_pic));
}

static void
_folder_find_thread(GTask *p_task, gpointer p_src, gpointer p_data,
                    GCancellable *p_cancel) {
   FolderFind *p_find = (FolderFind *)p_data;

   /* Kept out of the declaration above: clang-format 18 and 22 wrap a
    * multi-line initializer inside an alignment run differently. */
   GFile *p_image = folderpreview_find(G_FILE(p_src), p_find->e_sort,
                                       p_find->b_hide_raw, p_cancel);
   g_task_return_pointer(p_task, p_image, (GDestroyNotify)g_object_unref);
}

static void
_folder_found_cb(GObject *p_src, GAsyncResult *p_res, gpointer p_data) {
   (void)p_src;
   GtkWidget    *p_pic    = (GtkWidget *)p_data;
   FolderThumb  *p_f      = _folder_thumb(p_pic);
   GCancellable *p_cancel = g_task_get_cancellable(G_TASK(p_res));
   GgazeGrid    *p_grid   = NULL;
   gboolean      b_drop   = _folder_dropped(p_pic, p_cancel, &p_grid);
   GError       *p_err    = NULL;
   GFile        *p_image  = g_task_propagate_pointer(G_TASK(p_res), &p_err);
   g_clear_error(&p_err);
   if (p_f != NULL) {
      p_f->b_searching = FALSE;
      /* A cancelled search may be asked again; a finished one may not. */
      p_f->b_searched = !b_drop;
   }
   if (b_drop || p_f == NULL || p_image == NULL) {
      g_clear_object(&p_image);
      g_object_unref(p_pic);
      return;
   }
   p_f->p_image = p_image;
   _queue_visible_thumbnails(p_grid);
   g_object_unref(p_pic);
}

static void
_start_folder_search(GgazeGrid *p_grid, GtkWidget *p_pic, FolderThumb *p_f,
                     GFile *p_folder) {
   if (p_grid->p_nav == NULL || p_grid->p_cancel == NULL) {
      return;
   }
   FolderFind *p_find = g_new(FolderFind, 1);
   p_find->e_sort     = navigator_get_sort(p_grid->p_nav);
   p_find->b_hide_raw = navigator_get_hide_raw(p_grid->p_nav);
   p_f->b_searching   = TRUE;

   GTask *p_task = g_task_new(p_folder, p_grid->p_cancel, _folder_found_cb,
                              g_object_ref(p_pic));
   g_task_set_task_data(p_task, p_find, g_free);
   g_task_run_in_thread(p_task, _folder_find_thread);
   g_object_unref(p_task);
}

static void
_request_folder_preview(GgazeGrid *p_grid, GtkWidget *p_child,
                        GPtrArray *p_visible) {
   GtkWidget *p_pic = _folder_pic(p_child);
   if (p_pic == NULL || p_grid->p_thumb == NULL) {
      return;
   }
   GtkWidget      *p_slot = gtk_widget_get_parent(p_pic);
   PicturePosition e_pos  = _picture_position(p_grid, p_slot);
   if (e_pos == _OUTSIDE) {
      return;
   }
   FolderThumb *p_f = _folder_thumb(p_pic);
   if (p_f == NULL || p_f->b_searching) {
      return;
   }
   if (p_f->p_image != NULL) {
      _request_folder_thumb(p_grid, p_pic, p_f);
      if (e_pos == _VISIBLE && p_f->p_task != NULL) {
         g_ptr_array_add(p_visible, p_f->p_task);
      }
      return;
   }
   if (p_f->b_searched) {
      return;
   }
   GFile *p_folder = _cell_folder(p_child);
   if (p_folder != NULL) {
      _start_folder_search(p_grid, p_pic, p_f, p_folder);
   }
}

/* The large folder icon, resized with the cell, and a fresh thumbnail
 * request when the cell's size moved to another bucket. */
static void
_resize_folder_slot(GgazeGrid *p_grid, GtkWidget *p_child) {
   GtkWidget *p_pic = _folder_pic(p_child);
   if (p_pic == NULL) {
      return;
   }
   GtkWidget *p_icon = _overlay_by_class(p_pic, "ggaze-folder-icon");
   if (GTK_IS_IMAGE(p_icon)) {
      gtk_image_set_pixel_size(GTK_IMAGE(p_icon), p_grid->i_size / 2);
   }
   FolderThumb *p_f = _folder_thumb(p_pic);
   if (p_f == NULL) {
      return;
   }
   p_f->b_done = FALSE;
   if (p_f->p_task != NULL) {
      p_f->b_again = TRUE;
   }
}

static GtkWidget *
_flow_child(GtkWidget *p_box, GFile *p_folder) {
   GtkWidget *p_child = gtk_flow_box_child_new();
   gtk_flow_box_child_set_child(GTK_FLOW_BOX_CHILD(p_child), p_box);
   g_object_set_data_full(G_OBJECT(p_child), "folder", g_object_ref(p_folder),
                          (GDestroyNotify)g_object_unref);
   return (p_child);
}

/* ".." : an up icon, no preview. */
static GtkWidget *
_make_up_cell(GgazeGrid *p_grid, GFile *p_folder) {
   GtkWidget *p_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_widget_set_size_request(p_box, p_grid->i_size + 4, p_grid->i_size + 18);
   gtk_widget_add_css_class(p_box, "ggaze-cell");
   GtkWidget *p_icon = gtk_image_new_from_icon_name("go-up-symbolic");
   gtk_image_set_pixel_size(GTK_IMAGE(p_icon), p_grid->i_size / 2);
   gtk_widget_set_size_request(p_icon, p_grid->i_size, p_grid->i_size);
   gtk_box_append(GTK_BOX(p_box), p_icon);
   gtk_box_append(GTK_BOX(p_box), _make_caption(".."));
   return (_flow_child(p_box, p_folder));
}

static GtkWidget *
_named_icon(const char *c_icon, int i_px, const char *c_class) {
   GtkWidget *p_img = gtk_image_new_from_icon_name(c_icon);
   gtk_image_set_pixel_size(GTK_IMAGE(p_img), i_px);
   gtk_widget_add_css_class(p_img, c_class);
   return (p_img);
}

static GtkWidget *
_slot_picture(GtkWidget *p_slot) {
   GtkWidget *p_child = gtk_widget_get_first_child(p_slot);
   while (p_child != NULL) {
      if (GTK_IS_PICTURE(p_child)) {
         return (p_child);
      }
      p_child = gtk_widget_get_next_sibling(p_child);
   }
   return (NULL);
}

/* Sub-folder slot: folder icon, then the preview picture over it, then a
 * small badge drawn last so it sits on top of the picture. */
static GtkWidget *
_make_preview_slot(GgazeGrid *p_grid) {
   GtkWidget *p_slot = gtk_overlay_new();
   gtk_widget_set_size_request(p_slot, p_grid->i_size, p_grid->i_size);
   GtkWidget *p_icon =
      _named_icon("folder-symbolic", p_grid->i_size / 2, "ggaze-folder-icon");
   gtk_widget_set_halign(p_icon, GTK_ALIGN_CENTER);
   gtk_widget_set_valign(p_icon, GTK_ALIGN_CENTER);
   gtk_overlay_add_overlay(GTK_OVERLAY(p_slot), p_icon);

   GtkWidget *p_pic = gtk_picture_new();
   gtk_picture_set_content_fit(GTK_PICTURE(p_pic), GTK_CONTENT_FIT_CONTAIN);
   gtk_widget_set_halign(p_pic, GTK_ALIGN_FILL);
   gtk_widget_set_valign(p_pic, GTK_ALIGN_FILL);
   gtk_overlay_add_overlay(GTK_OVERLAY(p_slot), p_pic);
   g_signal_connect(p_pic, "map", G_CALLBACK(_on_pic_map), NULL);
   g_object_set_data_full(G_OBJECT(p_pic), FOLDER_THUMB_KEY,
                          g_new0(FolderThumb, 1), _folder_thumb_free);

   GtkWidget *p_badge =
      _named_icon("folder-symbolic", 16, "ggaze-folder-badge");
   gtk_widget_set_halign(p_badge, GTK_ALIGN_END);
   gtk_widget_set_valign(p_badge, GTK_ALIGN_END);
   gtk_widget_set_margin_end(p_badge, 4);
   gtk_widget_set_margin_bottom(p_badge, 4);
   gtk_widget_set_visible(p_badge, FALSE);
   gtk_overlay_add_overlay(GTK_OVERLAY(p_slot), p_badge);
   return (p_slot);
}

static GtkWidget *
_make_preview_cell(GgazeGrid *p_grid, GFile *p_folder) {
   GtkWidget *p_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_widget_set_size_request(p_box, p_grid->i_size + 4, p_grid->i_size + 18);
   gtk_widget_add_css_class(p_box, "ggaze-cell");
   GtkWidget *p_slot = _make_preview_slot(p_grid);
   gtk_box_append(GTK_BOX(p_box), p_slot);
   char *c_name = pathutil_display_basename(p_folder);
   gtk_box_append(GTK_BOX(p_box), _make_caption(c_name));
   g_free(c_name);
   GtkWidget *p_child = _flow_child(p_box, p_folder);
   g_object_set_data(G_OBJECT(p_child), FOLDER_PIC_KEY, _slot_picture(p_slot));
   return (p_child);
}

/* A folder cell: the same box as an image cell, so both kinds line up.
 * The ".." cell is the one for p_grid->p_parent. */
static GtkWidget *
_make_folder_cell(GgazeGrid *p_grid, GFile *p_folder) {
   gboolean b_up =
      (p_grid->p_parent != NULL && g_file_equal(p_folder, p_grid->p_parent));
   if (b_up) {
      return (_make_up_cell(p_grid, p_folder));
   }
   return (_make_preview_cell(p_grid, p_folder));
}

/* Tell the owner to open p_folder. It may replace this grid in response, so
 * the folder is held across the emission. */
static void
_emit_open_folder(GgazeGrid *p_grid, GFile *p_folder) {
   g_object_ref(p_folder);
   g_signal_emit(p_grid, u_open_folder_signal, 0, p_folder);
   g_object_unref(p_folder);
}

static void
_on_child_activated(GtkFlowBox *p_flow, GtkFlowBoxChild *p_child,
                    gpointer p_data) {
   (void)p_flow;
   GgazeGrid *p_grid   = GGAZE_GRID(p_data);
   GFile     *p_folder = _cell_folder(GTK_WIDGET(p_child));
   if (p_folder != NULL) {
      _emit_open_folder(p_grid, p_folder);
      return;
   }
   GFile *p_file = (GFile *)g_object_get_data(G_OBJECT(p_child), "file");
   if (p_file != NULL) {
      _grid_select(p_grid, p_file, NULL);
   }
   g_signal_emit(p_grid, u_activate_signal, 0);
}

/* A click (or one of GtkFlowBox's own Home / End bindings) moved the
 * highlight: keep navigator.current in step through the select gate, so the
 * per-image actions (d/D/m/e/!/i) and the header act on the cell the user is
 * looking at, not on whatever was current before the click. Re-entrant
 * selections made by _select_current land on the file that is already
 * current and are no-ops in the navigator. */
static void
_on_selection_changed(GtkFlowBox *p_flow, gpointer p_data) {
   (void)p_flow;
   GGAZE_GRID(p_data)->b_hover = FALSE;
   ggaze_grid_sync_current(GGAZE_GRID(p_data));
}

/* Toggle the mark on the cell at (i_x, i_y) — see gridview.h.
 *
 * The owner's mark handler targets the FLOWBOX SELECTION, not
 * navigator.current -- window.c's _action_mark prefers
 * ggaze_grid_get_selected_file() while the grid is the visible stack child --
 * so gtk_flow_box_select_child() below is what makes the mark land on this
 * cell. The _grid_select() call next to it
 * is a separate concern: it keeps navigator.current (header, large view,
 * prefetch) in step with the cell the user just pointed at, and since tu0 may
 * legitimately be refused or deferred by the installed select gate when an
 * unsaved enhance preview is active. The mark applies either way. */
gboolean
ggaze_grid_mark_at_pos(GgazeGrid *p_grid, gint i_x, gint i_y) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), FALSE);
   if (p_grid->p_nav == NULL || p_grid->p_flow == NULL) {
      return (FALSE);
   }
   GtkFlowBoxChild *p_child =
      gtk_flow_box_get_child_at_pos(GTK_FLOW_BOX(p_grid->p_flow), i_x, i_y);
   if (p_child == NULL || _cell_folder(GTK_WIDGET(p_child)) != NULL) {
      return (FALSE); /* nothing there, or a folder: no mark to toggle */
   }
   /* Select the cell (this is what win.mark acts on), keep navigator.current
    * in step with it through the gate, then ask the owner to toggle the mark
    * ("mark-requested": badge + header update happen there). */
   gtk_flow_box_select_child(GTK_FLOW_BOX(p_grid->p_flow), p_child);
   GFile *p_file = _cell_file(GTK_WIDGET(p_child));
   if (p_file != NULL) {
      _grid_select(p_grid, p_file, NULL);
   }
   g_signal_emit(p_grid, u_mark_signal, 0);
   return (TRUE);
}

/* Middle-click on a grid cell toggles its mark (pointer-accessible marks).
 * The gesture callback is deliberately nothing but a button filter plus a
 * coordinate hand-off: driving a real middle-click needs a synthesized
 * pointer press, which GTK4 exposes no supported API for, so everything
 * worth testing lives in ggaze_grid_mark_at_pos() where a test can reach it
 * (tu0 review round 4). */
static void
_on_flow_middle_pressed(GtkGesture *p_g, gint i_n_press, gdouble d_x,
                        gdouble d_y, gpointer p_data) {
   (void)i_n_press;
   if (gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(p_g)) !=
       GDK_BUTTON_MIDDLE) {
      return;
   }
   ggaze_grid_mark_at_pos(GGAZE_GRID(p_data), (gint)d_x, (gint)d_y);
}

/* --- refresh ------------------------------------------------------------- */

/* Highlight the current file's cell and, when the grid may take the
 * keyboard, move focus onto it. An unmapped grid (it refreshes behind the
 * large view whenever the listing changes -- a `d` creates .Trash, a
 * script writes a file) must not be given the focus: that parked the
 * toplevel on a widget that can never receive a key, and every key after
 * that was dropped. _on_map re-grabs once the grid is shown again. A
 * mapped grid that does not have the keyboard (the name-filter prompt
 * does) keeps it there. */
static void
_select_current(GgazeGrid *p_grid) {
   GtkWidget *p_child =
      _find_cell(p_grid, navigator_get_current(p_grid->p_nav));
   if (p_child == NULL) {
      /* No image to rest on (a folder of sub-folders only, or every image
       * removed): the highlight stays on the folder cell it is on, else
       * the first folder cell takes it, so the keys have a cursor. It
       * never stays on a removed image's placeholder: Enter there opened
       * the large view on a file that is gone. */
      GtkWidget *p_sel   = _selected_cell(p_grid);
      GtkWidget *p_first = gtk_widget_get_first_child(p_grid->p_flow);
      if (p_sel != NULL && _cell_folder(p_sel) != NULL) {
         return;
      }
      if (p_first == NULL || _cell_folder(p_first) == NULL) {
         gtk_flow_box_unselect_all(GTK_FLOW_BOX(p_grid->p_flow));
         return;
      }
      p_child = p_first;
   }
   _select_cell(p_grid, p_child);
}

/* The grid came on screen (toggle from the large view, folder open): put
 * keyboard focus on the highlighted cell now that it can take it. */
static void
_on_map(GtkWidget *p_widget, gpointer p_data) {
   (void)p_data;
   GgazeGrid *p_grid = GGAZE_GRID(p_widget);
   if (p_grid->p_nav == NULL) {
      return;
   }
   GtkWidget *p_sel = _selected_cell(p_grid);
   if (p_sel != NULL && _cell_folder(p_sel) != NULL) {
      gtk_widget_grab_focus(p_sel); /* the highlight rests on a folder */
   } else {
      _select_current(p_grid);
   }
}

/* Sync navigator.current to the flowbox's currently-selected child, so that
 * leaving the grid (Enter or toggle-to-large) opens the highlighted cell,
 * not a stale current left over from when the grid was entered. Mirrors the
 * sync _on_child_activated does for a double-click.
 *
 * Returns whatever the select gate returns, i.e. navigator_set_current_file's
 * own contract: TRUE ONLY when current actually MOVED. FALSE covers all three
 * of "no selection", "the highlighted cell already IS current" (navigator.c's
 * i_current == i early return) and "a dirty enhance preview deferred the
 * change behind the Save/Discard/Cancel prompt". window.c's _action_toggle_view
 * relies on exactly this: TRUE means nav_changed_cb has already reloaded, so
 * only the FALSE cases still need a _load_current of their own. */
gboolean
ggaze_grid_sync_current(GgazeGrid *p_grid) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), FALSE);
   if (p_grid->p_nav == NULL) {
      return (FALSE);
   }
   GList *p_sel =
      gtk_flow_box_get_selected_children(GTK_FLOW_BOX(p_grid->p_flow));
   if (p_sel == NULL) {
      return (FALSE);
   }
   GFile *p_file = _cell_file(GTK_WIDGET(p_sel->data));
   g_list_free(p_sel);
   if (p_file == NULL) {
      return (FALSE);
   }
   return (_grid_select(p_grid, p_file, NULL));
}

/* Running best-match for _nearest_cell_in_row_direction's walk. */
typedef struct {
   GtkWidget      *p_cur;
   graphene_rect_t r_cur;
   int             i_dy;
   GtkWidget      *p_best;
   float           f_best_dy;
   float           f_best_dx;
} NearestSearch;

/* One step of the nearest-cell search: a laid-out cell in the wanted vertical
 * direction wins if it is in a nearer row, or in the same row and nearer to
 * the current column. */
static void
_nearest_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   NearestSearch  *p_s = (NearestSearch *)p_data;
   graphene_rect_t r;
   /* A removed image's placeholder is no place for the cursor: a row of
    * nothing else is stepped over. */
   if (p_child == p_s->p_cur || _cell_is_removed(p_grid, p_child) ||
       !gtk_widget_compute_bounds(p_child, p_grid->p_flow, &r) ||
       r.size.width == 0) {
      return;
   }
   float f_dy = r.origin.y - p_s->r_cur.origin.y;
   if (!((p_s->i_dy > 0 && f_dy > 0) || (p_s->i_dy < 0 && f_dy < 0))) {
      return;
   }
   float f_ady = ABS(f_dy);
   float f_adx = ABS(r.origin.x - p_s->r_cur.origin.x);
   if (p_s->p_best == NULL || f_ady < p_s->f_best_dy ||
       (f_ady == p_s->f_best_dy && f_adx < p_s->f_best_dx)) {
      p_s->p_best    = p_child;
      p_s->f_best_dy = f_ady;
      p_s->f_best_dx = f_adx;
   }
}

/* The laid-out cell in the row below (i_dy > 0) or above (i_dy < 0) p_cur
 * that is closest to p_cur's column, or NULL when there is none (or the grid
 * is not laid out yet). Pure geometry over the flow box. */
static GtkWidget *
_nearest_cell_in_row_direction(GgazeGrid *p_grid, GtkWidget *p_cur, int i_dy) {
   NearestSearch st = {p_cur, {{0, 0}, {0, 0}}, i_dy, NULL, 0.0f, 0.0f};
   if (!gtk_widget_compute_bounds(p_cur, p_grid->p_flow, &st.r_cur) ||
       st.r_cur.size.width == 0) {
      return (NULL); /* not laid out yet */
   }
   _foreach_cell(p_grid, _nearest_step, &st);
   return (st.p_best);
}

/* How many rows a page move covers: the complete rows the viewport shows,
 * so Page Down puts the cursor exactly one screenful further -- and always
 * at least one. p_cur's laid-out height is the row height (the flow box is
 * homogeneous). */
static int
_rows_per_page(GgazeGrid *p_grid, GtkWidget *p_cur) {
   graphene_rect_t r;
   if (!gtk_widget_compute_bounds(p_cur, p_grid->p_flow, &r) ||
       r.size.height <= 0) {
      return (1);
   }
   GtkAdjustment *p_vadj = gtk_scrolled_window_get_vadjustment(
      GTK_SCROLLED_WINDOW(p_grid->p_scrolled));
   int i_rows = (int)(gtk_adjustment_get_page_size(p_vadj) / r.size.height);
   return (MAX(1, i_rows));
}

/* Move the grid cursor i_rows rows down (i_dy = +1) or up (i_dy = -1),
 * each step to the cell of the next row closest to the column it came
 * from, stopping at the grid's edge. Updates navigator.current so the
 * header and large-view preview track the move (the "changed" emission
 * re-selects via _on_nav_changed). Returns the cell the cursor was sent
 * to, or NULL when there was nowhere to go. */
static GtkWidget *
_move_cursor_rows(GgazeGrid *p_grid, GtkWidget *p_cur, int i_dy, int i_rows) {
   GtkWidget *p_best = p_cur;
   for (int i = 0; i < i_rows; i++) {
      GtkWidget *p_next = _nearest_cell_in_row_direction(p_grid, p_best, i_dy);
      if (p_next == NULL) {
         break;
      }
      p_best = p_next;
   }
   if (p_best == p_cur) {
      return (NULL);
   }
   if (_cell_folder(p_best) != NULL || _cell_folder(p_cur) != NULL) {
      /* Onto or off a folder cell: the highlight moves by itself (a folder
       * is never navigator.current); landing on an image, the selection
       * handler brings current along through the gate. */
      _select_cell(p_grid, p_best);
      return (p_best);
   }
   GFile *p_f = _cell_file(p_best);
   if (p_f != NULL) {
      _grid_select(p_grid, p_f, NULL);
   }
   return (p_best);
}

/* One row down (i_dy = +1) or up (i_dy = -1). */
void
ggaze_grid_move_cursor(GgazeGrid *p_grid, int i_dy) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   GtkWidget *p_cur = _selected_cell(p_grid);
   if (p_grid->p_nav != NULL && p_cur != NULL) {
      _move_cursor_rows(p_grid, p_cur, i_dy, 1);
   }
}

/* The vertical position of p_child in the flow box (0 when not laid out). */
static double
_cell_top(GgazeGrid *p_grid, GtkWidget *p_child) {
   graphene_rect_t r;
   if (!gtk_widget_compute_bounds(p_child, p_grid->p_flow, &r)) {
      return (0.0);
   }
   return ((double)r.origin.y);
}

/* One page down or up (Page Down / Page Up): the cursor moves by the rows
 * the viewport shows and the view scrolls by the same distance, so the
 * cursor keeps its place on screen and the next screenful of pictures
 * comes up under it. Moving the focus alone only scrolled far enough to
 * bring the new cell into sight -- one row for a cursor in the top row. */
void
ggaze_grid_move_page(GgazeGrid *p_grid, int i_dy) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   GtkWidget *p_cur = _selected_cell(p_grid);
   if (p_grid->p_nav == NULL || p_cur == NULL) {
      return;
   }
   GtkAdjustment *p_vadj = gtk_scrolled_window_get_vadjustment(
      GTK_SCROLLED_WINDOW(p_grid->p_scrolled));
   double     d_view = gtk_adjustment_get_value(p_vadj);
   double     d_from = _cell_top(p_grid, p_cur);
   GtkWidget *p_to =
      _move_cursor_rows(p_grid, p_cur, i_dy, _rows_per_page(p_grid, p_cur));
   /* Only when the cursor really went there (the select gate may have
    * deferred the move behind a prompt). */
   if (p_to != NULL && _selected_cell(p_grid) == p_to) {
      double d_max = gtk_adjustment_get_upper(p_vadj) -
                     gtk_adjustment_get_page_size(p_vadj);
      gtk_adjustment_set_value(p_vadj,
                               CLAMP(d_view + _cell_top(p_grid, p_to) - d_from,
                                     0.0, MAX(d_max, 0.0)));
   }
}

/* Shift + a cursor key: move the highlight one cell (i_dx) or one row
 * (i_dy) and mark everything from where the run of such moves began to the
 * new cell -- the file-manager multi-selection, on ggaze's marks. Moving
 * back towards the start unmarks again (navigator_extend_marks). A run
 * goes on only from the cell the last such move reached: any other cursor
 * move ends it and unmarks what it marked (_end_shift_selection). Folder
 * cells take no part (they cannot be marked): the move stops before one. */
void
ggaze_grid_extend_selection(GgazeGrid *p_grid, int i_dx, int i_dy) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   GtkWidget *p_cur  = _selected_cell(p_grid);
   GFile     *p_from = (p_cur != NULL) ? _cell_file(p_cur) : NULL;
   if (p_grid->p_nav == NULL || p_from == NULL) {
      return;
   }
   GtkWidget *p_to = NULL;
   if (i_dy != 0) {
      p_to = _nearest_cell_in_row_direction(p_grid, p_cur, i_dy);
   } else {
      p_to = p_cur;
      do { /* the next cell that is not a removed image's placeholder */
         p_to = (i_dx < 0) ? gtk_widget_get_prev_sibling(p_to)
                           : gtk_widget_get_next_sibling(p_to);
      } while (p_to != NULL && _cell_is_removed(p_grid, p_to));
   }
   GFile *p_target = (p_to != NULL) ? _cell_file(p_to) : NULL;
   if (p_target == NULL) {
      return;
   }
   _grid_select(p_grid, p_target, p_from);
}

static gboolean
_finish_selection(GgazeGrid *p_grid, gboolean b_keep) {
   if (p_grid->p_nav == NULL || p_grid->p_ext_anchor == NULL) {
      return (FALSE);
   }
   g_clear_object(&p_grid->p_ext_anchor);
   g_clear_object(&p_grid->p_ext_cursor);
   navigator_finish_selection(p_grid->p_nav, b_keep); /* may re-enter */
   return (TRUE);
}

gboolean
ggaze_grid_keep_selection(GgazeGrid *p_grid) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), FALSE);
   return (_finish_selection(p_grid, TRUE));
}

gboolean
ggaze_grid_apply_selection(GgazeGrid *p_grid, GFile *p_target, GFile *p_from) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), FALSE);
   if (p_grid->p_nav == NULL) {
      return (FALSE);
   }
   if (p_from == NULL || navigator_get_marked_only(p_grid->p_nav)) {
      return (navigator_set_current_file(p_grid->p_nav, p_target));
   }

   /* The target may have disappeared while the prompt was up. Keep the
    * old range through the synchronous cursor signal until we know. */
   g_object_ref(p_from);
   g_object_ref(p_target);
   p_grid->b_extending = TRUE;
   gboolean b_moved    = navigator_set_current_file(p_grid->p_nav, p_target);
   p_grid->b_extending = FALSE;
   if (b_moved) {
      if (p_grid->p_ext_anchor == NULL || p_grid->p_ext_cursor == NULL ||
          !g_file_equal(p_grid->p_ext_cursor, p_from)) {
         _finish_selection(p_grid, TRUE);
         g_set_object(&p_grid->p_ext_anchor, p_from);
      }
      g_set_object(&p_grid->p_ext_cursor, p_target);
      navigator_extend_marks(p_grid->p_nav, p_grid->p_ext_anchor, p_from,
                             p_target);
   }
   g_object_unref(p_from);
   g_object_unref(p_target);
   return (b_moved);
}

/* Borrowed pointer to the selected cell's file (NULL if nothing selected). */
GFile *
ggaze_grid_get_selected_file(GgazeGrid *p_grid) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), NULL);
   if (p_grid->p_flow == NULL) {
      return (NULL);
   }
   GList *p_sel =
      gtk_flow_box_get_selected_children(GTK_FLOW_BOX(p_grid->p_flow));
   if (p_sel == NULL) {
      return (NULL);
   }
   GFile *p_file = _cell_file(GTK_WIDGET(p_sel->data));
   g_list_free(p_sel);
   return (p_file); /* borrowed: owned by the cell's qdata */
}

/* Toggle just one cell's "ggaze-marked" css class to match the navigator's
 * mark set, without rebuilding the grid (so toggling a mark doesn't reflow or
 * re-request thumbnails). */
void
ggaze_grid_update_mark_badge(GgazeGrid *p_grid, GFile *p_file) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (p_file == NULL || p_grid->p_nav == NULL) {
      return;
   }
   GtkWidget *p_child = _find_cell(p_grid, p_file);
   GtkWidget *p_box   = (p_child != NULL) ? _cell_box(p_child) : NULL;
   if (p_box != NULL) {
      _set_marked(p_box, navigator_is_marked(p_grid->p_nav, p_file));
   }
}

/* Keep the same cells and cached thumbnails in either layout. Folder
 * names stay visible even when image captions are hidden. */
static void
_layout_cell(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_data;
   GtkWidget *p_box     = _cell_box(p_child);
   GtkWidget *p_slot    = _box_slot(p_box);
   gboolean   b_compact = p_grid->b_compact;
   int        i_size    = p_grid->i_size;
   gtk_widget_set_size_request(p_box, b_compact ? i_size : i_size + 4,
                               b_compact ? i_size : i_size + 18);
   gtk_widget_set_vexpand(p_slot, b_compact);
   GtkWidget *p_pic = _box_picture(p_box);
   if (p_pic != NULL) {
      gtk_widget_set_visible(gtk_widget_get_last_child(p_box), !b_compact);
      gtk_picture_set_content_fit(GTK_PICTURE(p_pic),
                                  b_compact ? GTK_CONTENT_FIT_COVER
                                            : GTK_CONTENT_FIT_CONTAIN);
   }
}

void
ggaze_grid_set_compact(GgazeGrid *p_grid, gboolean b_compact) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (b_compact == p_grid->b_compact) {
      return;
   }
   p_grid->b_compact = b_compact;
   p_grid->b_hover   = FALSE;
   if (b_compact) {
      gtk_widget_add_css_class(p_grid->p_flow, "ggaze-compact");
   } else {
      gtk_widget_remove_css_class(p_grid->p_flow, "ggaze-compact");
   }
   _foreach_cell(p_grid, _layout_cell, NULL);
   _queue_visible_thumbnails(p_grid);
}

/* A scroll can move a different tile under a stationary pointer.
 * Resolve it from viewport coordinates after layout, without changing
 * which file the keyboard acts on. Keyboard selection ends the hover. */
static GtkWidget *
_preview_cell(GgazeGrid *p_grid) {
   graphene_point_t t_point;
   if (p_grid->b_hover &&
       gtk_widget_compute_point(GTK_WIDGET(p_grid), p_grid->p_flow,
                                &p_grid->t_hover, &t_point)) {
      GtkFlowBoxChild *p_cell = gtk_flow_box_get_child_at_pos(
         GTK_FLOW_BOX(p_grid->p_flow), t_point.x, t_point.y);
      if (p_cell != NULL) {
         return (GTK_WIDGET(p_cell));
      }
   }
   return (_selected_cell(p_grid));
}

/* Paint the complete thumbnail above the grid. It cannot affect layout,
 * steal a click or trigger another decode. Constrain it to the viewport
 * even at the ends of a row and for panoramic or portrait images. */
static void
_grid_snapshot(GtkWidget *p_widget, GtkSnapshot *p_snap) {
   GgazeGrid *p_grid = GGAZE_GRID(p_widget);
   gtk_widget_snapshot_child(p_widget, p_grid->p_scrolled, p_snap);
   if (!p_grid->b_compact) {
      return;
   }
   GtkWidget      *p_cell = _preview_cell(p_grid);
   GtkWidget      *p_pic  = p_cell != NULL ? _cell_picture(p_cell) : NULL;
   graphene_rect_t t_tile;
   if (p_pic == NULL || !gtk_widget_get_mapped(p_pic) ||
       !gtk_widget_compute_bounds(p_pic, p_widget, &t_tile)) {
      return;
   }
   GdkPaintable   *p_image = gtk_picture_get_paintable(GTK_PICTURE(p_pic));
   float           f_w     = gtk_widget_get_width(p_widget);
   float           f_h     = gtk_widget_get_height(p_widget);
   graphene_rect_t t_view  = GRAPHENE_RECT_INIT(0, 0, f_w, f_h);
   if (!GDK_IS_TEXTURE(p_image) || f_w <= 6 || f_h <= 6 ||
       !graphene_rect_intersection(&t_view, &t_tile, NULL)) {
      return;
   }
   float f_iw    = gdk_texture_get_width(GDK_TEXTURE(p_image));
   float f_ih    = gdk_texture_get_height(GDK_TEXTURE(p_image));
   float f_limit = 2.25f * p_grid->i_size;
   float f_scale =
      MIN(MIN(f_limit, f_w - 6) / f_iw, MIN(f_limit, f_h - 6) / f_ih);
   float           f_width  = f_iw * f_scale;
   float           f_height = f_ih * f_scale;
   float           f_x = t_tile.origin.x + (t_tile.size.width - f_width) / 2;
   float           f_y = t_tile.origin.y + (t_tile.size.height - f_height) / 2;
   graphene_rect_t t_rect =
      GRAPHENE_RECT_INIT(CLAMP(f_x, 3, f_w - f_width - 3),
                         CLAMP(f_y, 3, f_h - f_height - 3), f_width, f_height);
   graphene_rect_t t_frame = t_rect;
   graphene_rect_inset(&t_frame, -3, -3);
   GdkRGBA t_edge = {1, 1, 1, 1};
   if (gtk_widget_has_css_class(_cell_box(p_cell), "ggaze-marked")) {
      gtk_widget_get_color(_cell_box(p_cell), &t_edge);
   }
   gtk_snapshot_append_color(p_snap, &t_edge, &t_frame);
   graphene_rect_inset(&t_frame, 2, 2);
   const GdkRGBA t_bg = {0.08, 0.08, 0.08, 1};
   gtk_snapshot_append_color(p_snap, &t_bg, &t_frame);
   gtk_snapshot_append_texture(p_snap, GDK_TEXTURE(p_image), &t_rect);
}

static void
_hover_cell(GtkEventControllerMotion *p_controller, double d_x, double d_y,
            gpointer p_data) {
   (void)p_controller;
   GgazeGrid *p_grid = GGAZE_GRID(p_data);
   /* GTK can report motion at the same viewport point as the keyboard
    * scrolls a new row under it. Only actual pointer movement should
    * take the preview back from the selected cell. */
   graphene_point_t t_point = GRAPHENE_POINT_INIT(d_x, d_y);
   if (p_grid->b_pointer_known &&
       graphene_point_equal(&p_grid->t_hover, &t_point)) {
      return;
   }
   p_grid->b_pointer_known = TRUE;
   p_grid->t_hover         = t_point;
   if (!p_grid->b_compact) {
      return;
   }
   p_grid->b_hover = TRUE;
   gtk_widget_queue_draw(GTK_WIDGET(p_grid));
}

static void
_leave_grid(GtkEventControllerMotion *p_controller, gpointer p_data) {
   (void)p_controller;
   GgazeGrid *p_grid       = GGAZE_GRID(p_data);
   p_grid->b_pointer_known = FALSE;
   if (p_grid->b_hover) {
      p_grid->b_hover = FALSE;
      gtk_widget_queue_draw(GTK_WIDGET(p_grid));
   }
}

/* Put p_file's cell at u_pos: the kept one from p_cells (GFile -> its
 * flow-box child), an image cell's mark/removed look brought up to date,
 * or a new one of the kind b_folder says. */
static void
_place_cell(GgazeGrid *p_grid, GHashTable *p_cells, GFile *p_file, guint u_pos,
            gboolean b_folder) {
   GtkWidget *p_child = (GtkWidget *)g_hash_table_lookup(p_cells, p_file);
   if (p_child == NULL) {
      p_child = b_folder ? _make_folder_cell(p_grid, p_file)
                         : _make_cell(p_grid, p_file);
      if (p_grid->b_compact) {
         _layout_cell(p_grid, p_child, NULL);
      }
      gtk_flow_box_insert(GTK_FLOW_BOX(p_grid->p_flow), p_child, (int)u_pos);
      g_hash_table_insert(p_cells, _cell_key(p_child), p_child);
      return;
   }
   if (!b_folder) {
      GtkWidget *p_box = _cell_box(p_child);
      _set_marked(p_box, navigator_is_marked(p_grid->p_nav, p_file));
      _set_removed(p_grid, p_box, navigator_is_removed(p_grid->p_nav, p_file));
   }
   if (gtk_flow_box_child_get_index(GTK_FLOW_BOX_CHILD(p_child)) !=
       (int)u_pos) {
      /* Moved (a re-sort, a file inserted before it): the same widget, its
       * painted thumbnail included, goes to the new position. */
      g_object_ref(p_child);
      gtk_flow_box_remove(GTK_FLOW_BOX(p_grid->p_flow), p_child);
      gtk_flow_box_insert(GTK_FLOW_BOX(p_grid->p_flow), p_child, (int)u_pos);
      g_object_unref(p_child);
   }
}

/* What gets a cell, in flow order (borrowed GFiles): the folders first --
 * ".." when there is a parent to go back to, then the sub-folders --
 * followed by everything listed, minus the removed files while those are
 * hidden. *p_folders receives how many of the entries are folders. */
static GPtrArray *
_wanted_files(GgazeGrid *p_grid, guint *p_folders) {
   GPtrArray *p_wanted = g_ptr_array_new();
   if (p_grid->p_parent != NULL && !navigator_get_marked_only(p_grid->p_nav)) {
      g_ptr_array_add(p_wanted, p_grid->p_parent);
   }
   guint u_dirs = navigator_get_subdir_count(p_grid->p_nav);
   for (guint u_i = 0; u_i < u_dirs; u_i++) {
      g_ptr_array_add(p_wanted, navigator_get_subdir(p_grid->p_nav, u_i));
   }
   *p_folders = p_wanted->len;
   guint u_n  = navigator_get_count(p_grid->p_nav);
   for (guint u_i = 0; u_i < u_n; u_i++) {
      GFile *p_file = navigator_get_file(p_grid->p_nav, u_i);
      if (p_file != NULL && !(p_grid->b_hide_trashed &&
                              navigator_is_removed(p_grid->p_nav, p_file))) {
         g_ptr_array_add(p_wanted, p_file);
      }
   }
   return (p_wanted);
}

/* The two tables of one reconcile: the files wanted (a set) and the kept
 * cells by file. Keys and values are borrowed. */
typedef struct {
   GHashTable *p_wanted;
   GHashTable *p_cells;
} Reconcile;

/* Drop a cell whose file is not wanted any more, index the others. Gone
 * cells leave BEFORE the kept ones are placed, so a kept cell's index only
 * differs from its new position when it really moved. */
static void
_sort_out_cell_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   Reconcile *p_rc = (Reconcile *)p_data;
   GFile     *p_f  = _cell_key(p_child);
   if (p_f != NULL && g_hash_table_contains(p_rc->p_wanted, p_f) &&
       GPOINTER_TO_INT(g_hash_table_lookup(p_rc->p_wanted, p_f)) ==
          (_cell_folder(p_child) != NULL)) {
      g_hash_table_insert(p_rc->p_cells, p_f, p_child);
   } else {
      _release_focus(p_child); /* before the cell is destroyed */
      gtk_flow_box_remove(GTK_FLOW_BOX(p_grid->p_flow), p_child);
   }
}

/* Bring the cells in line with the navigator's listing IN PLACE: a file
 * that is still listed keeps its cell (and the thumbnail painted on it),
 * only new files get a new cell and only gone ones lose theirs. This used
 * to throw every cell away and build the grid anew, which blanked it until
 * each thumbnail had been requested and decoded again -- once per rescan,
 * so a folder being written to made the whole grid blink. In-flight
 * thumbnail requests stay valid for the same reason; one for a cell that
 * left paints into an orphaned picture, which is harmless. */
void
ggaze_grid_refresh(GgazeGrid *p_grid) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (p_grid->p_cancel == NULL) {
      p_grid->p_cancel = g_cancellable_new();
   }
   guint      u_folders = 0;
   GPtrArray *p_wanted  = _wanted_files(p_grid, &u_folders);
   Reconcile  st_rc;
   st_rc.p_wanted =
      g_hash_table_new((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal);
   /* Drop the borrowed index before removing children. Keep the new
    * one for subsequent cursor steps and thumbnail lookups. */
   g_clear_pointer(&p_grid->p_cells, g_hash_table_unref);
   st_rc.p_cells =
      g_hash_table_new((GHashFunc)g_file_hash, (GEqualFunc)g_file_equal);
   for (guint u_i = 0; u_i < p_wanted->len; u_i++) {
      g_hash_table_insert(st_rc.p_wanted, g_ptr_array_index(p_wanted, u_i),
                          GINT_TO_POINTER(u_i < u_folders));
   }
   _foreach_cell(p_grid, _sort_out_cell_step, &st_rc);
   for (guint u_i = 0; u_i < p_wanted->len; u_i++) {
      _place_cell(p_grid, st_rc.p_cells,
                  (GFile *)g_ptr_array_index(p_wanted, u_i), u_i,
                  u_i < u_folders);
   }
   p_grid->p_cells = st_rc.p_cells;
   g_hash_table_unref(st_rc.p_wanted);
   g_ptr_array_unref(p_wanted);
   _queue_visible_thumbnails(p_grid);
   /* A highlight resting on a folder cell that is still there stays: only
    * a cursor move takes it back to navigator.current. */
   GtkWidget *p_sel = _selected_cell(p_grid);
   if (p_sel == NULL || _cell_folder(p_sel) == NULL) {
      _select_current(p_grid);
   }
}

/* A file the navigator reports as rewritten gets its thumbnail requested
 * again. The picture keeps the old one until the new one lands, so the cell
 * never goes blank. */
static void
_refresh_modified_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_data;
   GtkWidget *p_pic = _cell_picture(p_child);
   CellData  *p_d   = (p_pic != NULL) ? _cell_data(p_pic) : NULL;
   if (p_d == NULL || !navigator_was_modified(p_grid->p_nav, p_d->p_file)) {
      return;
   }
   p_d->b_done  = FALSE;
   p_d->b_stale = (p_d->p_task != NULL);
}

/* Update every cell's "ggaze-marked" badge from the navigator's mark set
 * in place (no rebuild), so mark changes and navigation don't blank the grid
 * by recreating cells. */
static void
_refresh_badge_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_data;
   GFile     *p_f   = _cell_file(p_child);
   GtkWidget *p_box = _cell_box(p_child);
   if (p_f != NULL && p_box != NULL) {
      _set_marked(p_box, navigator_is_marked(p_grid->p_nav, p_f));
   }
}

/* Update each cell's mark badge in place from the navigator (no rebuild). */
static void
_refresh_mark_badges(GgazeGrid *p_grid) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (p_grid->p_nav == NULL) {
      return;
   }
   _foreach_cell(p_grid, _refresh_badge_step, NULL);
}

/* Walk every cell and sync its dimmed/removed appearance to the
 * navigator's removed set in place (no rebuild), so a `d`/`D` trash or `u`
 * undo that changes only the removed set — not the listing count — still
 * dims or un-dims the right cell. Mirrors _refresh_mark_badges for
 * the "ggaze-removed" class + opacity instead of the mark badge. */
static void
_refresh_removed_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_data;
   GFile     *p_f   = _cell_file(p_child);
   GtkWidget *p_box = _cell_box(p_child);
   if (p_f != NULL && p_box != NULL) {
      _set_removed(p_grid, p_box, navigator_is_removed(p_grid->p_nav, p_f));
   }
}

static void
_refresh_removed_state(GgazeGrid *p_grid) {
   if (p_grid->p_nav == NULL) {
      return;
   }
   _foreach_cell(p_grid, _refresh_removed_step, NULL);
}

/* The cursor moved outside a Shift step. If a Shift+cursor selection is
 * up and we actually left p_ext_cursor, this was a plain
 * cursor key, a click or any other navigation: the selection is dropped,
 * as in a file manager -- it stays while the keys are merely released, and
 * goes with the next move made without Shift. Only the stretch that run
 * marked is unmarked; marks set elsewhere with `v` stay. */
static void
_end_shift_selection(GgazeGrid *p_grid) {
   if (p_grid->p_ext_anchor == NULL || p_grid->p_ext_cursor == NULL) {
      return;
   }
   GFile *p_cur = navigator_get_current(p_grid->p_nav);
   if (p_cur != NULL && g_file_equal(p_cur, p_grid->p_ext_cursor)) {
      return; /* a cursor notification without a change of file */
   }
   _finish_selection(p_grid, FALSE);
}

static void
_on_nav_changed(Navigator *p_nav, guint u_flags, gpointer p_data) {
   GgazeGrid *p_grid = GGAZE_GRID(p_data);
   if (p_grid->p_nav == NULL) {
      return;
   }
   if (navigator_get_marked_only(p_nav) ||
       ((u_flags & GGAZE_NAV_MARKS) != 0 &&
        navigator_get_mark_count(p_nav) == 0)) {
      /* Esc clears marks without moving. Forget the run before the next
       * Shift move can restore it or a plain move can undo a fresh mark. */
      _finish_selection(p_grid, TRUE);
   } else if ((u_flags & GGAZE_NAV_CURSOR) != 0 && !p_grid->b_extending) {
      _end_shift_selection(p_grid);
   }
   /* A changed listing is reconciled cell by cell (new, gone, moved or
    * renamed -- a same-count replace included). So is a removed-set change
    * while trashed items are hidden, because those cells must physically
    * leave the flowbox. Either also re-syncs every kept cell's mark and
    * removed look and the selection, so the in-place refreshes below are
    * only for the emissions without it. */
   if ((u_flags & GGAZE_NAV_LISTING) != 0 ||
       (p_grid->b_hide_trashed && (u_flags & GGAZE_NAV_REMOVED) != 0)) {
      ggaze_grid_refresh(p_grid);
   } else {
      if ((u_flags & GGAZE_NAV_MARKS) != 0) {
         _refresh_mark_badges(p_grid);
      }
      if ((u_flags & GGAZE_NAV_REMOVED) != 0) {
         _refresh_removed_state(p_grid);
      }
      if ((u_flags & GGAZE_NAV_CURSOR) != 0) {
         _select_current(p_grid);
      }
   }
   if ((u_flags & GGAZE_NAV_CONTENT) != 0) {
      _foreach_cell(p_grid, _refresh_modified_step, NULL);
      _queue_visible_thumbnails(p_grid);
   }
}

/* --- GObject ------------------------------------------------------------- */

static void
ggaze_grid_dispose(GObject *p_obj) {
   GgazeGrid *p_grid = GGAZE_GRID(p_obj);
   if (p_grid->u_visible_idle != 0) {
      g_source_remove(p_grid->u_visible_idle);
      p_grid->u_visible_idle = 0;
   }
   if (p_grid->p_cancel != NULL) {
      g_cancellable_cancel(p_grid->p_cancel);
      g_clear_object(&p_grid->p_cancel);
   }
   g_clear_object(&p_grid->p_parent);
   _finish_selection(p_grid, TRUE);
   if (p_grid->p_nav != NULL && p_grid->u_nav_handler != 0) {
      g_signal_handler_disconnect(p_grid->p_nav, p_grid->u_nav_handler);
      p_grid->u_nav_handler = 0;
   }
   p_grid->p_nav = NULL; /* detached; don't touch it after this */
   g_clear_pointer(&p_grid->p_cells, g_hash_table_unref);
   g_clear_pointer(&p_grid->p_scrolled, gtk_widget_unparent);
   G_OBJECT_CLASS(ggaze_grid_parent_class)->dispose(p_obj);
}

static void
ggaze_grid_finalize(GObject *p_obj) {
   GgazeGrid *p_grid = GGAZE_GRID(p_obj);
   /* p_nav/p_thumb are borrowed (owned by the window). */
   g_free(p_grid->c_removed_hint);
   G_OBJECT_CLASS(ggaze_grid_parent_class)->finalize(p_obj);
}

/* The grid itself is not focusable. After a search prompt or F10, return
 * the keyboard to the highlighted photo (or folder), wherever it is. */
static gboolean
_grab_focus(GtkWidget *p_widget) {
   GtkWidget *p_cell = _selected_cell(GGAZE_GRID(p_widget));
   return (p_cell != NULL && gtk_widget_grab_focus(p_cell));
}

static void
ggaze_grid_class_init(GgazeGridClass *p_klass) {
   GObjectClass   *p_oc = G_OBJECT_CLASS(p_klass);
   GtkWidgetClass *p_wc = GTK_WIDGET_CLASS(p_klass);
   p_oc->dispose        = ggaze_grid_dispose;
   p_oc->finalize       = ggaze_grid_finalize;
   p_wc->grab_focus     = _grab_focus;
   p_wc->snapshot       = _grid_snapshot;
   /* GgazeGrid has a single child (the GtkScrolledWindow holding the
    * GtkFlowBox); GtkBinLayout allocates it to fill the grid so the flowbox
    * actually gets sized and renders instead of staying a 0x0 black area. */
   gtk_widget_class_set_layout_manager_type(p_wc, GTK_TYPE_BIN_LAYOUT);
   u_activate_signal =
      g_signal_new("activate", G_TYPE_FROM_CLASS(p_klass), G_SIGNAL_RUN_LAST, 0,
                   NULL, NULL, g_cclosure_marshal_generic, G_TYPE_NONE, 0);
   u_mark_signal = g_signal_new("mark-requested", G_TYPE_FROM_CLASS(p_klass),
                                G_SIGNAL_RUN_LAST, 0, NULL, NULL,
                                g_cclosure_marshal_generic, G_TYPE_NONE, 0);
   u_open_folder_signal = g_signal_new(
      "open-folder", G_TYPE_FROM_CLASS(p_klass), G_SIGNAL_RUN_LAST, 0, NULL,
      NULL, g_cclosure_marshal_generic, G_TYPE_NONE, 1, G_TYPE_FILE);
}

static void
ggaze_grid_init(GgazeGrid *p_grid) {
   p_grid->i_size         = 128;
   p_grid->b_hide_trashed = FALSE;
   /* Owned cancellable for in-flight thumbnail requests. detach/dispose
    * cancel it so a closing/replaced grid's worker threads and main-thread
    * finish callbacks stop touching (possibly freed) picture widgets. */
   p_grid->p_cancel   = g_cancellable_new();
   p_grid->p_scrolled = gtk_scrolled_window_new();
   gtk_widget_set_parent(p_grid->p_scrolled, GTK_WIDGET(p_grid));
   gtk_widget_set_hexpand(p_grid->p_scrolled, TRUE);
   gtk_widget_set_vexpand(p_grid->p_scrolled, TRUE);
   GtkAdjustment *p_hadjustment = gtk_scrolled_window_get_hadjustment(
      GTK_SCROLLED_WINDOW(p_grid->p_scrolled));
   GtkAdjustment *p_vadjustment = gtk_scrolled_window_get_vadjustment(
      GTK_SCROLLED_WINDOW(p_grid->p_scrolled));
   g_signal_connect(p_hadjustment, "changed",
                    G_CALLBACK(_on_adjustment_changed), p_grid);
   g_signal_connect(p_vadjustment, "changed",
                    G_CALLBACK(_on_adjustment_changed), p_grid);
   g_signal_connect(p_hadjustment, "value-changed",
                    G_CALLBACK(_on_adjustment_changed), p_grid);
   g_signal_connect(p_vadjustment, "value-changed",
                    G_CALLBACK(_on_adjustment_changed), p_grid);
   p_grid->p_flow               = gtk_flow_box_new();
   GtkEventController *p_motion = gtk_event_controller_motion_new();
   g_signal_connect(p_motion, "motion", G_CALLBACK(_hover_cell), p_grid);
   g_signal_connect(p_motion, "leave", G_CALLBACK(_leave_grid), p_grid);
   gtk_widget_add_controller(GTK_WIDGET(p_grid), p_motion);
   gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(p_grid->p_flow), TRUE);
   /* As many cells in a row as fit: the default of 7 capped every row at
    * seven cells however wide the window and however small the cells. */
   gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(p_grid->p_flow),
                                          GGAZE_GRID_MAX_COLUMNS);
   /* Rows keep their own height: stretched to fill (the default) a folder
    * with fewer rows than the window is tall had them divided over the
    * whole viewport, the highlight box with them. */
   gtk_widget_set_valign(p_grid->p_flow, GTK_ALIGN_START);
   gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(p_grid->p_flow),
                                             FALSE);
   g_signal_connect(p_grid->p_flow, "selected-children-changed",
                    G_CALLBACK(_on_selection_changed), p_grid);
   g_signal_connect(p_grid, "map", G_CALLBACK(_on_map), NULL);
   g_signal_connect(p_grid->p_flow, "child-activated",
                    G_CALLBACK(_on_child_activated), p_grid);
   /* No key controller: the grid binds no key. Its keys are rows of the
    * ONE key table (shortcuts.c), and the window's key router runs them
    * ahead of GtkFlowBox's own bindings (window.c
    * _table_key_before_widgets). */
   /* Middle-click on a cell toggles its mark (pointer-accessible marks). */
   GtkGesture *p_middle = gtk_gesture_click_new();
   gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(p_middle),
                                 GDK_BUTTON_MIDDLE);
   g_signal_connect(p_middle, "pressed", G_CALLBACK(_on_flow_middle_pressed),
                    p_grid);
   gtk_widget_add_controller(p_grid->p_flow, GTK_EVENT_CONTROLLER(p_middle));
   gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p_grid->p_scrolled),
                                 p_grid->p_flow);
}

/* --- public ------------------------------------------------------------- */

GtkWidget *
ggaze_grid_new(Navigator *p_nav, Thumbnail *p_thumb, int i_size,
               gboolean b_hide_trashed) {
   g_return_val_if_fail(GGAZE_IS_NAVIGATOR(p_nav), NULL);
   GgazeGrid *p_grid      = GGAZE_GRID(g_object_new(GGAZE_TYPE_GRID, NULL));
   p_grid->p_nav          = p_nav;
   p_grid->p_thumb        = p_thumb;
   p_grid->i_size         = (i_size <= 0) ? 128 : i_size;
   p_grid->b_hide_trashed = b_hide_trashed;
   p_grid->u_nav_handler =
      g_signal_connect(p_nav, "changed", G_CALLBACK(_on_nav_changed), p_grid);
   ggaze_grid_refresh(p_grid);
   return (GTK_WIDGET(p_grid));
}

void
ggaze_grid_set_select_func(GgazeGrid *p_grid, GgazeGridSelectFunc fn,
                           gpointer p_user_data) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   p_grid->fn_select     = fn;
   p_grid->p_select_data = p_user_data;
}

/* Give the cell its new size -- the slot (or a folder cell's icon) is what
 * sizes it -- and forget that its picture was painted, so it is requested
 * again: a different size may map to a different thumbnail bucket. */
static void
_resize_cell_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_data;
   GtkWidget *p_box = _cell_box(p_child);
   if (p_box == NULL) {
      return;
   }
   GtkWidget *p_slot = _box_slot(p_box);
   if (GTK_IS_IMAGE(p_slot)) { /* the ".." cell's icon */
      gtk_image_set_pixel_size(GTK_IMAGE(p_slot), p_grid->i_size / 2);
   }
   _resize_folder_slot(p_grid, p_child);
   gtk_widget_set_size_request(p_slot, p_grid->i_size, p_grid->i_size);
   GtkWidget *p_pic = _box_picture(p_box);
   CellData  *p_d   = (p_pic != NULL) ? _cell_data(p_pic) : NULL;
   if (p_d != NULL) {
      p_d->b_stale = p_d->p_task != NULL;
      p_d->b_done  = FALSE;
   }
   _layout_cell(p_grid, p_child, NULL);
}

/* One cell's notice gets the new text (only cells that ever were a
 * placeholder have one). */
static void
_retext_hint_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_data;
   GtkWidget *p_box  = _cell_box(p_child);
   GtkWidget *p_hint = (p_box != NULL)
                          ? g_object_get_data(G_OBJECT(p_box), CELL_HINT_KEY)
                          : NULL;
   if (p_hint != NULL) {
      gtk_label_set_text(GTK_LABEL(p_hint), p_grid->c_removed_hint);
   }
}

void
ggaze_grid_set_removed_hint(GgazeGrid *p_grid, const char *c_text) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (g_strcmp0(p_grid->c_removed_hint, c_text) == 0) {
      return;
   }
   g_free(p_grid->c_removed_hint);
   p_grid->c_removed_hint = g_strdup(c_text);
   _foreach_cell(p_grid, _retext_hint_step, NULL);
}

void
ggaze_grid_set_thumbnail_size(GgazeGrid *p_grid, int i_size) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (i_size <= 0) {
      i_size = 128;
   }
   if (p_grid->i_size == i_size) {
      return;
   }
   p_grid->i_size = i_size;
   _foreach_cell(p_grid, _resize_cell_step, NULL);
   gtk_widget_queue_resize(p_grid->p_flow);
   _queue_visible_thumbnails(p_grid);
}

int
ggaze_grid_get_thumbnail_size(GgazeGrid *p_grid) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), 0);
   return (p_grid->i_size);
}

void
ggaze_grid_set_hide_trashed(GgazeGrid *p_grid, gboolean b_hide) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (p_grid->b_hide_trashed == b_hide) {
      return;
   }
   p_grid->b_hide_trashed = b_hide;
   ggaze_grid_refresh(p_grid);
}

void
ggaze_grid_detach(GgazeGrid *p_grid) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   _finish_selection(p_grid, TRUE);
   if (p_grid->p_cancel != NULL) {
      g_cancellable_cancel(p_grid->p_cancel);
      g_clear_object(&p_grid->p_cancel);
   }
   if (p_grid->p_nav != NULL && p_grid->u_nav_handler != 0) {
      g_signal_handler_disconnect(p_grid->p_nav, p_grid->u_nav_handler);
      p_grid->u_nav_handler = 0;
   }
   p_grid->p_nav = NULL;
}

static void
_count_image_cell_step(GgazeGrid *p_grid, GtkWidget *p_child, gpointer p_data) {
   (void)p_grid;
   if (_cell_file(p_child) != NULL) {
      (*(guint *)p_data)++;
   }
}

guint
ggaze_grid_get_count(GgazeGrid *p_grid) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), 0);
   guint u_count = 0;
   _foreach_cell(p_grid, _count_image_cell_step, &u_count);
   return (u_count);
}

/* --- folder cells -------------------------------------------------------- */

void
ggaze_grid_set_parent_folder(GgazeGrid *p_grid, GFile *p_parent) {
   g_return_if_fail(GGAZE_IS_GRID(p_grid));
   if (p_grid->p_parent == p_parent ||
       (p_grid->p_parent != NULL && p_parent != NULL &&
        g_file_equal(p_grid->p_parent, p_parent))) {
      return;
   }
   g_set_object(&p_grid->p_parent, p_parent);
   if (p_grid->p_nav != NULL) {
      ggaze_grid_refresh(p_grid);
   }
}

guint
ggaze_grid_get_folder_count(GgazeGrid *p_grid) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), 0);
   if (p_grid->p_nav == NULL || navigator_get_marked_only(p_grid->p_nav)) {
      return (0);
   }
   return (navigator_get_subdir_count(p_grid->p_nav) +
           ((p_grid->p_parent != NULL) ? 1 : 0));
}

GFile *
ggaze_grid_get_selected_folder(GgazeGrid *p_grid) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), NULL);
   GtkWidget *p_sel = _selected_cell(p_grid);
   return ((p_sel != NULL) ? _cell_folder(p_sel) : NULL);
}

gboolean
ggaze_grid_select_folder(GgazeGrid *p_grid, GFile *p_folder) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), FALSE);
   if (p_grid->p_flow == NULL || p_folder == NULL) {
      return (FALSE);
   }
   GtkWidget *p_child = gtk_widget_get_first_child(p_grid->p_flow);
   while (p_child != NULL) {
      GFile *p_f = _cell_folder(p_child);
      if (p_f != NULL && g_file_equal(p_f, p_folder)) {
         _select_cell(p_grid, p_child);
         return (TRUE);
      }
      p_child = gtk_widget_get_next_sibling(p_child);
   }
   return (FALSE);
}

gboolean
ggaze_grid_step_folder(GgazeGrid *p_grid, int i_dir) {
   g_return_val_if_fail(GGAZE_IS_GRID(p_grid), FALSE);
   GtkWidget *p_sel = _selected_cell(p_grid);
   if (p_sel == NULL) {
      return (FALSE);
   }
   /* The next cell that is not a removed image's placeholder: the
    * highlight on one made a file that is gone navigator.current. */
   GtkWidget *p_to = p_sel;
   do {
      p_to = (i_dir < 0) ? gtk_widget_get_prev_sibling(p_to)
                         : gtk_widget_get_next_sibling(p_to);
   } while (p_to != NULL && _cell_is_removed(p_grid, p_to));
   if (_cell_folder(p_sel) == NULL &&
       (p_to == NULL || _cell_folder(p_to) == NULL)) {
      return (FALSE); /* image to image: the owner's prev/next */
   }
   if (p_to != NULL) {
      _select_cell(p_grid, p_to);
   }
   return (TRUE);
}
