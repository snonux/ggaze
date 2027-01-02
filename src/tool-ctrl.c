/*:*
 * ggaze — the interactive crop (c) and straighten (r) tools
 *
 * See tool-ctrl.h. The state machine (start / key / drag / apply / cancel /
 * abandon), the two overlays, and the glue between widget pixels (the
 * viewer's geometry) and image pixels (croprect.c / transform.c).
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/
#include "tool-ctrl.h"

#include <math.h>

#include <glib.h>
#include <graphene.h>
#include <gtk/gtk.h>

#include "croprect.h"
#include "hints.h"
#include "transform.h"
#include "shortcuts.h"

/* How close (widget px) the pointer must be to an edge or corner to grab it
 * rather than move the rectangle; scaled into image px per drag. */
#define _HIT_TOLERANCE_PX 12.0
/* Side of the corner handle squares, widget px. */
#define _HANDLE_PX 8.0
/* The straighten grid: lines at every 1/8 of the image. */
#define _GRID_DIVISIONS 8

/* Keep the current tool and any errors visible with hints disabled. */
static const char *_CROP_HINT =
   "Crop — drag inside to move, drag an edge or corner to resize · "
   "Enter applies, Esc cancels";
static const char *_RENDERING =
   "Preview still rendering — try again in a moment";
static const char *_NO_PICTURE =
   "No picture on screen yet — wait for the image, or press Esc to leave "
   "the tool";

struct ToolCtrl {
   EnhanceCtrl           *p_ec;   /* borrowed: the transform being edited */
   const ToolCtrlHostOps *p_ops;  /* borrowed */
   gpointer               p_host; /* the window, borrowed */

   GgazeTool e_tool;  /* which tool has the view (NONE = idle) */
   GFile    *p_file;  /* owned: the file the tool started on, so a
                       * navigation away can be told from a rescan */
   Transform t_saved; /* the transform at tool start (Esc restores) */
   Transform t_work;  /* the transform on the preview while editing */

   /* crop */
   CropRect t_rect;         /* the rectangle, in base-image px */
   gboolean b_rect_set;     /* t_rect has been laid out (needs the base
                             * size) */
   CropRectAspect e_aspect; /* the lock `a` cycled to ... */
   gdouble        d_aspect; /* ... as a ratio w/h, 0 = free (ORIGINAL is
                             * the base's shape when it was picked) */
   CropRect t_aspect_ref;   /* the rectangle the cycle fits each lock
                             * into: the one the user left before the
                             * first `a` (see _rect_aspect_cycle) ... */
   CropRect t_aspect_out;   /* ... and what the last `a` made of it, to
                             * tell a later hand edit (a new reference)
                             * from a run of `a` presses */
   gboolean b_aspect_run;   /* t_aspect_ref / _out are this session's */
   gint     i_base_w;       /* the base size t_rect was laid out on (0 = none
                             * yet), so a base that changed size under it can
                             * be told and the rectangle re-clamped */
   gint i_base_h;

   /* an in-progress pointer drag */
   CropRectHit e_hit;        /* crop: what the drag grabbed */
   CropRect    t_drag_start; /* crop: the rectangle when it began */
   gboolean    b_revertable; /* crop: a pinch CANCELled a drag that had
                              * grabbed t_drag_start; a DRAG_REVERT (the
                              * pinch was a tap) puts it back */
   gdouble  d_drag_x0;       /* where it began, image px */
   gdouble  d_drag_y0;
   gboolean b_line;    /* straighten: a horizon line is being drawn */
   gdouble  d_line_x1; /* its far end, image px (the near end is the
                        * drag start above) */
   gdouble d_line_y1;
};

/* --- host-op wrappers ---------------------------------------------------- */

static GgazeViewer *
_viewer(ToolCtrl *p_tc) {
   return (p_tc->p_ops->get_viewer(p_tc->p_host));
}

static void
_status(ToolCtrl *p_tc, const char *c_msg) {
   p_tc->p_ops->show_status(p_tc->p_host, c_msg);
}

static void
_finish_first(ToolCtrl *p_tc) {
   _status(p_tc,
           hints_enabled()
              ? "Finish the current tool first (Enter applies, Esc cancels)"
              : "Finish the current tool first");
}

static void
_release_compare(ToolCtrl *p_tc) {
   _status(p_tc, hints_enabled() ? "Release Space first — the tools work on "
                                   "the preview, not the original"
                                 : "End the comparison first");
}

static GFile *
_current_file(ToolCtrl *p_tc) {
   return (p_tc->p_ops->get_current_file(p_tc->p_host));
}

static void
_redraw(ToolCtrl *p_tc) {
   GgazeViewer *p_v = _viewer(p_tc);
   if (p_v != NULL) {
      gtk_widget_queue_draw(GTK_WIDGET(p_v));
   }
}

/* TRUE iff the texture on screen is exactly the one the controller
 * rendered for the state the tool edits -- the base the crop rectangle is
 * laid out on, the picture a horizon slope is measured on. An identity
 * test, not a size comparison: the same size cannot tell 0 from 180
 * degrees, +a from -a, or a preset toggled with the tool up from the base
 * it replaced, and a rectangle over (or a slope on) the wrong picture lies
 * about what Enter will do. */
static gboolean
_shown_is_current(ToolCtrl *p_tc) {
   GgazeViewer *p_v = _viewer(p_tc);
   return (p_v != NULL && enhance_ctrl_is_current_render(
                             p_tc->p_ec, ggaze_viewer_get_texture(p_v)));
}

/* Say why the tool cannot work on the picture right now. With no texture
 * on screen at all the base is unknown, for one of the reasons below the
 * controller cannot tell apart without a new host op: the reload after a
 * rewrite failed (viewload clears the canvas and reports "Cannot show
 * ...") and no render is coming, or the file's first decode is still in
 * flight and one is. So the message must be true of both: it names the
 * state, allows for the picture that may still land, and names Esc as
 * the way out -- "still rendering, try again" was, after a failed reload,
 * a promise nothing kept, repeated on every key until the user guessed
 * Esc; "the image did not load" would be a lie during a first decode.
 * With a picture up, a render IS pending (or the base's decode is), and
 * waiting is the right advice. */
static void
_say_not_ready(ToolCtrl *p_tc) {
   GgazeViewer *p_v = _viewer(p_tc);
   if (p_v == NULL || ggaze_viewer_get_texture(p_v) == NULL) {
      _status(p_tc, hints_enabled() ? _NO_PICTURE : "No picture on screen yet");
   } else {
      _status(p_tc, _RENDERING);
   }
}

/* TRUE iff the controller can name the picture the tool works on: the
 * original's identity and size, learned as the window showed its decode
 * (enhance_ctrl_texture_shown), so this and _shown_is_current -- run per
 * frame and per pointer motion -- are pure reads. FALSE while the original
 * is not decoded yet. The crop tool gets this through _ensure_rect (the
 * base size); the straighten tool at 0 degrees, with nothing rendered, has
 * to ask before measuring a horizon. */
static gboolean
_original_known(ToolCtrl *p_tc) {
   gint i_w, i_h;
   return (enhance_ctrl_get_orig_size(p_tc->p_ec, &i_w, &i_h));
}

/* --- drawing helpers ------------------------------------------------------ */

static void
_fill(GtkSnapshot *p_snap, gdouble d_x, gdouble d_y, gdouble d_w, gdouble d_h,
      const GdkRGBA *p_col) {
   if (d_w <= 0.0 || d_h <= 0.0) {
      return;
   }
   graphene_rect_t t_r =
      GRAPHENE_RECT_INIT((float)d_x, (float)d_y, (float)d_w, (float)d_h);
   gtk_snapshot_append_color(p_snap, p_col, &t_r);
}

/* A 1-px-wide frame around the rectangle (drawn as a border so the four
 * sides are one node). */
static void
_frame(GtkSnapshot *p_snap, gdouble d_x, gdouble d_y, gdouble d_w, gdouble d_h,
       float f_width, const GdkRGBA *p_col) {
   GskRoundedRect t_rr;
   gsk_rounded_rect_init_from_rect(
      &t_rr,
      &GRAPHENE_RECT_INIT((float)d_x, (float)d_y, (float)d_w, (float)d_h),
      0.0f);
   const float   f_widths[4] = {f_width, f_width, f_width, f_width};
   const GdkRGBA t_cols[4]   = {*p_col, *p_col, *p_col, *p_col};
   gtk_snapshot_append_border(p_snap, &t_rr, f_widths, t_cols);
}

/* A straight line of f_width between two widget points (the only diagonal
 * thing drawn: the horizon), with a translucent dark halo so it reads on
 * any picture. */
static void
_line(GtkSnapshot *p_snap, gdouble d_x0, gdouble d_y0, gdouble d_x1,
      gdouble d_y1) {
   GskPathBuilder *p_b = gsk_path_builder_new();
   gsk_path_builder_move_to(p_b, (float)d_x0, (float)d_y0);
   gsk_path_builder_line_to(p_b, (float)d_x1, (float)d_y1);
   GskPath      *p_path  = gsk_path_builder_free_to_path(p_b);
   GskStroke    *p_halo  = gsk_stroke_new(5.0f);
   GskStroke    *p_core  = gsk_stroke_new(2.0f);
   const GdkRGBA t_dark  = {0.0f, 0.0f, 0.0f, 0.55f};
   const GdkRGBA t_light = {1.0f, 0.85f, 0.2f, 1.0f};
   gtk_snapshot_append_stroke(p_snap, p_path, p_halo, &t_dark);
   gtk_snapshot_append_stroke(p_snap, p_path, p_core, &t_light);
   gsk_stroke_free(p_halo);
   gsk_stroke_free(p_core);
   gsk_path_unref(p_path);
}

/* --- the crop overlay ----------------------------------------------------- */

/* TRUE iff the rectangle is laid out on the base the controller names now:
 * the size the tool measured when it laid the rectangle out is the one the
 * transform gives for the original as known now. The controller says when
 * that moved (tool_ctrl_original_changed lays the rectangle out again), so
 * this is the guard behind that notification: a render of a rewritten
 * file that landed before the file's own decode, or any base change the
 * tool was not told of, hides the rectangle instead of drawing it where
 * it does not belong. A pure read of the controller, like _ensure_rect. */
static gboolean
_rect_on_base(ToolCtrl *p_tc) {
   gint i_w, i_h;
   return (enhance_ctrl_get_base_size(p_tc->p_ec, &i_w, &i_h) &&
           i_w == p_tc->i_base_w && i_h == p_tc->i_base_h);
}

/* The overlay's own condition for drawing the rectangle, and the test
 * seam's for reporting it (tool_ctrl_get_crop_rect): laid out, over the
 * rendered base it was laid out on (_shown_is_current: not while the base
 * preview is still rendering, or Space holds the original), and on the
 * base the controller names now (_rect_on_base). A rectangle over another
 * picture, or over the same picture at another size, would lie about what
 * Enter will crop. */
static gboolean
_rect_visible(ToolCtrl *p_tc) {
   return (p_tc->b_rect_set && _shown_is_current(p_tc) && _rect_on_base(p_tc));
}

/* Dim everything outside the rectangle, draw thirds inside it, a black-
 * haloed white frame, and the four corner handles. Nothing is drawn while
 * the rectangle is not visible (_rect_visible). */
static void
_draw_crop(ToolCtrl *p_tc, GtkSnapshot *p_snap, const GgazeViewerGeom *p_g) {
   if (!_rect_visible(p_tc)) {
      return;
   }
   const GdkRGBA t_dim    = {0.0f, 0.0f, 0.0f, 0.55f};
   const GdkRGBA t_white  = {1.0f, 1.0f, 1.0f, 1.0f};
   const GdkRGBA t_black  = {0.0f, 0.0f, 0.0f, 0.6f};
   const GdkRGBA t_thirds = {1.0f, 1.0f, 1.0f, 0.35f};
   gdouble       d_s      = p_g->d_scale;
   gdouble       d_x      = p_g->d_x + p_tc->t_rect.d_x * d_s;
   gdouble       d_y      = p_g->d_y + p_tc->t_rect.d_y * d_s;
   gdouble       d_w      = p_tc->t_rect.d_w * d_s;
   gdouble       d_h      = p_tc->t_rect.d_h * d_s;
   gdouble       d_iw     = p_g->i_img_w * d_s;
   gdouble       d_ih     = p_g->i_img_h * d_s;
   _fill(p_snap, p_g->d_x, p_g->d_y, d_iw, d_y - p_g->d_y, &t_dim);
   _fill(p_snap, p_g->d_x, d_y + d_h, d_iw, p_g->d_y + d_ih - (d_y + d_h),
         &t_dim);
   _fill(p_snap, p_g->d_x, d_y, d_x - p_g->d_x, d_h, &t_dim);
   _fill(p_snap, d_x + d_w, d_y, p_g->d_x + d_iw - (d_x + d_w), d_h, &t_dim);
   for (gint i = 1; i < 3; i++) {
      _fill(p_snap, d_x + d_w * i / 3.0 - 0.5, d_y, 1.0, d_h, &t_thirds);
      _fill(p_snap, d_x, d_y + d_h * i / 3.0 - 0.5, d_w, 1.0, &t_thirds);
   }
   _frame(p_snap, d_x - 1.5, d_y - 1.5, d_w + 3.0, d_h + 3.0, 1.0f, &t_black);
   _frame(p_snap, d_x - 0.5, d_y - 0.5, d_w + 1.0, d_h + 1.0, 1.0f, &t_white);
   gdouble d_hh = _HANDLE_PX / 2.0;
   _fill(p_snap, d_x - d_hh, d_y - d_hh, _HANDLE_PX, _HANDLE_PX, &t_white);
   _fill(p_snap, d_x + d_w - d_hh, d_y - d_hh, _HANDLE_PX, _HANDLE_PX,
         &t_white);
   _fill(p_snap, d_x - d_hh, d_y + d_h - d_hh, _HANDLE_PX, _HANDLE_PX,
         &t_white);
   _fill(p_snap, d_x + d_w - d_hh, d_y + d_h - d_hh, _HANDLE_PX, _HANDLE_PX,
         &t_white);
}

/* --- the straighten overlay ----------------------------------------------- */

/* A grid over the whole image (the centre lines a little stronger) to judge
 * the level against, and the horizon line while one is being dragged. */
static void
_draw_straighten(ToolCtrl *p_tc, GtkSnapshot *p_snap,
                 const GgazeViewerGeom *p_g) {
   const GdkRGBA t_faint  = {1.0f, 1.0f, 1.0f, 0.3f};
   const GdkRGBA t_centre = {1.0f, 1.0f, 1.0f, 0.6f};
   gdouble       d_iw     = p_g->i_img_w * p_g->d_scale;
   gdouble       d_ih     = p_g->i_img_h * p_g->d_scale;
   for (gint i = 1; i < _GRID_DIVISIONS; i++) {
      const GdkRGBA *p_c = (i * 2 == _GRID_DIVISIONS) ? &t_centre : &t_faint;
      gdouble        d_f = (gdouble)i / _GRID_DIVISIONS;
      _fill(p_snap, p_g->d_x + d_iw * d_f - 0.5, p_g->d_y, 1.0, d_ih, p_c);
      _fill(p_snap, p_g->d_x, p_g->d_y + d_ih * d_f - 0.5, d_iw, 1.0, p_c);
   }
   if (p_tc->b_line) {
      gdouble d_s = p_g->d_scale;
      _line(p_snap, p_g->d_x + p_tc->d_drag_x0 * d_s,
            p_g->d_y + p_tc->d_drag_y0 * d_s, p_g->d_x + p_tc->d_line_x1 * d_s,
            p_g->d_y + p_tc->d_line_y1 * d_s);
   }
}

/* The viewer's overlay callbacks (viewer.h). */
static void
_draw_cb(GtkSnapshot *p_snap, const GgazeViewerGeom *p_g, gpointer p_data) {
   ToolCtrl *p_tc = (ToolCtrl *)p_data;
   if (p_tc->e_tool == GGAZE_TOOL_CROP) {
      _draw_crop(p_tc, p_snap, p_g);
   } else if (p_tc->e_tool == GGAZE_TOOL_STRAIGHTEN) {
      _draw_straighten(p_tc, p_snap, p_g);
   }
}

static void
_drag_cb(GgazeViewerDragPhase e_phase, gdouble d_x, gdouble d_y,
         gpointer p_data) {
   tool_ctrl_drag((ToolCtrl *)p_data, e_phase, d_x, d_y);
}

/* --- session -------------------------------------------------------------- */

/* Tell the host the key mode changed (a tool started or ended), so the
 * key-hint bar follows every way a session ends -- Enter, Esc, a
 * navigation, a discard, the view switching -- not just the keys. */
static void
_mode_changed(ToolCtrl *p_tc) {
   if (p_tc->p_ops->mode_changed != NULL) {
      p_tc->p_ops->mode_changed(p_tc->p_host);
   }
}

/* Drop the overlay and every per-session field; the transform is left to the
 * caller (apply commits it, cancel and abandon restore it, a discard resets
 * it). */
static void
_leave(ToolCtrl *p_tc) {
   p_tc->e_tool       = GGAZE_TOOL_NONE;
   p_tc->b_line       = FALSE;
   p_tc->e_hit        = CROPRECT_HIT_NONE;
   p_tc->b_revertable = FALSE;
   g_clear_object(&p_tc->p_file);
   enhance_ctrl_set_step_base(p_tc->p_ec, NULL); /* the session is over */
   GgazeViewer *p_v = _viewer(p_tc);
   if (p_v != NULL) {
      ggaze_viewer_set_overlay(p_v, NULL, NULL, NULL);
      ggaze_viewer_hold_first_frame(p_v, FALSE); /* an animation plays on */
   }
   _mode_changed(p_tc);
}

/* Common start: needs a current file; records what Esc will restore, puts
 * the large view up and installs the overlay. */
static gboolean
_begin(ToolCtrl *p_tc, GgazeTool e_tool) {
   GFile *p_cur = _current_file(p_tc);
   if (p_cur == NULL) {
      _status(p_tc, "Nothing open to crop or straighten");
      return (FALSE);
   }
   p_tc->p_ops->ensure_large_view(p_tc->p_host);
   p_tc->e_tool = e_tool;
   g_set_object(&p_tc->p_file, p_cur);
   p_tc->t_saved = *enhance_ctrl_get_transform(p_tc->p_ec);
   p_tc->t_work  = p_tc->t_saved;
   /* A step taken under the tool (a preset digit) records the transform
    * the tool started from, never the straighten tool's live angle. */
   enhance_ctrl_set_step_base(p_tc->p_ec, &p_tc->t_saved);
   ggaze_viewer_set_overlay(_viewer(p_tc), _draw_cb, _drag_cb, p_tc);
   /* The tool frames and applies against the first frame of an animation
    * (the texture the controller renders from), so that is what it shows
    * (viewer.h ggaze_viewer_hold_first_frame). */
   ggaze_viewer_hold_first_frame(_viewer(p_tc), TRUE);
   _mode_changed(p_tc);
   return (TRUE);
}

/* The rectangle was laid out for another base size -- the crop the tool
 * opened on, before the base was known at all, or the file rewritten under
 * the tool: keep it where it still covers something (croprect_clamp: an
 * edge past the border comes back to it), and start over from the whole
 * base when nothing of it is inside. A crop a straighten pushed entirely
 * outside the view crops nothing (the chain applies its intersection with
 * the base, transform_effective_crop), so the whole base IS the crop in
 * effect; clamping such a rectangle in used to hand the user an 8-px sliver
 * at the nearest corner that nobody drew. */
static void
_refit_rect(ToolCtrl *p_tc, gint i_w, gint i_h) {
   p_tc->b_revertable = FALSE; /* t_drag_start is on the old base */
   CropRect t_in      = p_tc->t_rect;
   croprect_intersect(&t_in, i_w, i_h);
   if (t_in.d_w <= 0.0 || t_in.d_h <= 0.0) {
      croprect_init_full(&p_tc->t_rect, i_w, i_h);
   } else {
      croprect_clamp(&p_tc->t_rect, i_w, i_h);
   }
}

/* Lay the rectangle out on the base image (the whole of it, or the crop the
 * tool started with -- refitted, see _refit_rect), or refit it when the
 * base changed size under it (a rewrite in place, tool_ctrl_original_
 * changed). FALSE while the base size is not known yet -- the file's
 * decode has not been shown -- in which case it is laid out as soon as it
 * is (tool_ctrl_original_changed again). A pure read of the controller:
 * nothing is looked up. */
static gboolean
_ensure_rect(ToolCtrl *p_tc) {
   gint i_w, i_h;
   if (!enhance_ctrl_get_base_size(p_tc->p_ec, &i_w, &i_h) || i_w < 1 ||
       i_h < 1) {
      return (FALSE);
   }
   if (!p_tc->b_rect_set) {
      croprect_init_full(&p_tc->t_rect, i_w, i_h);
      p_tc->b_rect_set = TRUE;
   } else if (i_w != p_tc->i_base_w || i_h != p_tc->i_base_h) {
      _refit_rect(p_tc, i_w, i_h);
   }
   p_tc->i_base_w = i_w;
   p_tc->i_base_h = i_h;
   return (TRUE);
}

/* `c`: show the base (the committed transform minus its crop) and lay the
 * rectangle out on it -- the previous crop, if there was one, so it can be
 * adjusted rather than redrawn (unless nothing of it is inside the base:
 * then the whole base, _refit_rect). The base is a PREVIEW override, not a
 * commit: the committed crop keeps counting as work while the tool is open,
 * so `s` in the tool still exports it and navigating away still prompts
 * for it (committing "no crop" here used to lose it silently). */
static void
_start_crop(ToolCtrl *p_tc) {
   if (!_begin(p_tc, GGAZE_TOOL_CROP)) {
      return;
   }
   p_tc->b_rect_set    = p_tc->t_saved.b_crop;
   p_tc->t_rect        = p_tc->t_saved.t_crop;
   p_tc->e_aspect      = CROPRECT_ASPECT_FREE;
   p_tc->d_aspect      = 0.0;
   p_tc->b_aspect_run  = FALSE;
   p_tc->i_base_w      = 0;
   p_tc->i_base_h      = 0;
   p_tc->t_work.b_crop = FALSE;
   enhance_ctrl_set_preview_transform(p_tc->p_ec, &p_tc->t_work);
   _ensure_rect(p_tc); /* now if the size is known, else on first use */
   _redraw(p_tc);
   _status(p_tc, hints_enabled() ? _CROP_HINT : "Crop");
}

/* The angle as the status lines say it: "0.0°", "1.5° CW", "2.0° CCW" --
 * a zero angle has no direction (it used to read "0.0° CW"). g_ascii_formatd
 * keeps a decimal point regardless of locale. Caller frees. */
static char *
_angle_text(gdouble d_degrees) {
   char c_num[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_formatd(c_num, sizeof(c_num), "%.1f", fabs(d_degrees));
   if (d_degrees == 0.0) {
      return (g_strdup_printf("%s°", c_num));
   }
   return (g_strdup_printf("%s° %s", c_num, d_degrees < 0.0 ? "CCW" : "CW"));
}

/* TRUE iff the working transform carries a crop that lies entirely outside
 * the base at the working angle: kept (a nudge back applies it again), but
 * cropping nothing meanwhile, which the status line must say. */
static gboolean
_crop_outside(ToolCtrl *p_tc) {
   gint i_ow, i_oh;
   return (p_tc->t_work.b_crop &&
           enhance_ctrl_get_orig_size(p_tc->p_ec, &i_ow, &i_oh) &&
           transform_crop_is_outside(&p_tc->t_work, i_ow, i_oh));
}

/* The straighten status line: the current angle, the keys, the auto-crop
 * state, and a crop that is outside the view at this angle. Re-shown on
 * every change so the angle is always readable. */
static void
_straighten_status(ToolCtrl *p_tc) {
   char    *c_angle = _angle_text(p_tc->t_work.d_degrees);
   gboolean b_hints = hints_enabled();
   char    *c_msg =
      g_strdup_printf("Straighten %s%s · auto-crop %s%s%s", c_angle,
                      b_hints ? " — drag along the horizon" : "",
                      p_tc->t_work.b_autocrop ? "on" : "off",
                      b_hints ? " · Enter applies, Esc cancels" : "",
                      _crop_outside(p_tc) ? " · crop outside the view at "
                                            "this angle (nothing cropped)"
                                          : "");
   _status(p_tc, c_msg);
   g_free(c_msg);
   g_free(c_angle);
}

static void
_start_straighten(ToolCtrl *p_tc) {
   if (!_begin(p_tc, GGAZE_TOOL_STRAIGHTEN)) {
      return;
   }
   _redraw(p_tc);
   _straighten_status(p_tc);
}

/* Push the working transform to the preview (straighten: every nudge and
 * horizon drag renders live). */
static void
_push_work(ToolCtrl *p_tc) {
   enhance_ctrl_set_transform(p_tc->p_ec, &p_tc->t_work);
   _redraw(p_tc);
}

/* --- crop editing --------------------------------------------------------- */

/* One keyboard step: 1% of the base's shorter side, at least a pixel, so a
 * press moves a visible amount on any image size. */
static gdouble
_nudge_step(ToolCtrl *p_tc) {
   return (MAX(1.0, floor(MIN(p_tc->i_base_w, p_tc->i_base_h) / 100.0)));
}

static void
_rect_move(ToolCtrl *p_tc, gdouble d_dx, gdouble d_dy) {
   croprect_move(&p_tc->t_rect, d_dx, d_dy, p_tc->i_base_w, p_tc->i_base_h);
   _redraw(p_tc);
}

static void
_rect_resize(ToolCtrl *p_tc, CropRectHit e_edge, gdouble d_dx, gdouble d_dy) {
   croprect_resize(&p_tc->t_rect, e_edge, d_dx, d_dy, p_tc->d_aspect,
                   p_tc->i_base_w, p_tc->i_base_h);
   _redraw(p_tc);
}

/* `a`: the next aspect lock in the cycle (croprect.h: free, 1:1, 3:2, 4:3,
 * 16:9, original), fitted around the centre and said on the status line
 * with the one after it -- the hint bar names the key, only the status
 * line can name the lock now in force. "original" is the base's shape at
 * the moment it is picked.
 *
 * Every lock is fitted into the SAME reference rectangle: the one the user
 * left before the run of `a` presses (any move, resize or drag since the
 * last press starts a new run from the rectangle as it is then). Fitting
 * each lock into the previous lock's result instead -- croprect_set_aspect
 * takes the largest shape inside the CURRENT rectangle -- shrank the
 * rectangle a little with every press of a cycling key, and coming round
 * to "free" gave back that shrunk remnant rather than what was drawn. */
static void
_rect_aspect_cycle(ToolCtrl *p_tc) {
   if (!p_tc->b_aspect_run ||
       !croprect_equal(&p_tc->t_rect, &p_tc->t_aspect_out)) {
      p_tc->t_aspect_ref = p_tc->t_rect; /* a new run from what is drawn */
      p_tc->b_aspect_run = TRUE;
   }
   p_tc->e_aspect = croprect_aspect_next(p_tc->e_aspect);
   p_tc->d_aspect =
      croprect_aspect_ratio(p_tc->e_aspect, p_tc->i_base_w, p_tc->i_base_h);
   p_tc->t_rect = p_tc->t_aspect_ref;
   croprect_set_aspect(&p_tc->t_rect, p_tc->d_aspect, p_tc->i_base_w,
                       p_tc->i_base_h);
   p_tc->t_aspect_out = p_tc->t_rect;
   _redraw(p_tc);
   const char *c_aspect = croprect_aspect_name(p_tc->e_aspect);
   char       *c_msg;
   if (hints_enabled()) {
      const char *c_next =
         croprect_aspect_name(croprect_aspect_next(p_tc->e_aspect));
      c_msg =
         g_strdup_printf("Crop aspect: %s (a: next is %s)", c_aspect, c_next);
   } else {
      c_msg = g_strdup_printf("Crop aspect: %s", c_aspect);
   }
   _status(p_tc, c_msg);
   g_free(c_msg);
}

/* Which edge a keyboard crop op moves and which way, in steps: a move
 * shifts the whole rectangle (HIT_INSIDE); a grow moves the side the key
 * points at outward, a shrink moves it inward -- the four sides alike (the
 * old H/L/J/K reached only the right and bottom edges). */
static const struct {
   GgazeKeyOp  e_op;
   CropRectHit e_edge;
   gint        i_dx;
   gint        i_dy;
} _CROP_STEPS[] = {
   {GGAZE_KEY_OP_CROP_MOVE_LEFT, CROPRECT_HIT_INSIDE, -1, 0},
   {GGAZE_KEY_OP_CROP_MOVE_RIGHT, CROPRECT_HIT_INSIDE, 1, 0},
   {GGAZE_KEY_OP_CROP_MOVE_UP, CROPRECT_HIT_INSIDE, 0, -1},
   {GGAZE_KEY_OP_CROP_MOVE_DOWN, CROPRECT_HIT_INSIDE, 0, 1},
   {GGAZE_KEY_OP_CROP_GROW_LEFT, CROPRECT_HIT_LEFT, -1, 0},
   {GGAZE_KEY_OP_CROP_GROW_RIGHT, CROPRECT_HIT_RIGHT, 1, 0},
   {GGAZE_KEY_OP_CROP_GROW_TOP, CROPRECT_HIT_TOP, 0, -1},
   {GGAZE_KEY_OP_CROP_GROW_BOTTOM, CROPRECT_HIT_BOTTOM, 0, 1},
   {GGAZE_KEY_OP_CROP_SHRINK_LEFT, CROPRECT_HIT_LEFT, 1, 0},
   {GGAZE_KEY_OP_CROP_SHRINK_RIGHT, CROPRECT_HIT_RIGHT, -1, 0},
   {GGAZE_KEY_OP_CROP_SHRINK_TOP, CROPRECT_HIT_TOP, 0, 1},
   {GGAZE_KEY_OP_CROP_SHRINK_BOTTOM, CROPRECT_HIT_BOTTOM, 0, -1},
};

/* One crop editing op (shortcuts.c maps the keys to it; Enter / Esc and
 * the tool keys are handled before this, and a key that maps to no op
 * never gets here, so q, s, ?, t, Space ... keep their meaning at every
 * moment of the session). Every edit needs the rectangle laid out, which
 * needs the base size: until that is known the op is consumed with a
 * status line rather than passed on to, say, win.prev (an earlier version
 * swallowed every plain key in that state, and `q` could not quit). */
static void
_crop_op(ToolCtrl *p_tc, GgazeKeyOp e_op) {
   /* A key edit made while two fingers were down is kept: a REVERT that
    * follows must not undo it along with the first finger's jitter. */
   p_tc->b_revertable = FALSE;
   if (!_ensure_rect(p_tc)) {
      _say_not_ready(p_tc);
      return;
   }
   if (e_op == GGAZE_KEY_OP_CROP_ASPECT) {
      _rect_aspect_cycle(p_tc);
      return;
   }
   gdouble d_step = _nudge_step(p_tc);
   for (gsize u = 0; u < G_N_ELEMENTS(_CROP_STEPS); u++) {
      if (_CROP_STEPS[u].e_op != e_op) {
         continue;
      }
      gdouble d_dx = _CROP_STEPS[u].i_dx * d_step;
      gdouble d_dy = _CROP_STEPS[u].i_dy * d_step;
      if (_CROP_STEPS[u].e_edge == CROPRECT_HIT_INSIDE) {
         _rect_move(p_tc, d_dx, d_dy);
      } else {
         _rect_resize(p_tc, _CROP_STEPS[u].e_edge, d_dx, d_dy);
      }
      return;
   }
}

/* TRUE iff the rectangle can be edited or committed right now: laid out on
 * a known base, with that base's render on screen -- and not the original
 * Space is holding in its place. Otherwise says why, when b_say: "Release
 * Space first" before "still rendering" (or "no picture on screen",
 * _say_not_ready), as the straighten tool orders them, because under a
 * held Space the screen shows the original whether or not a render is
 * pending, and advising to wait for a render the user cannot see land was
 * wrong (it used to be the only message). A drag says it on BEGIN only,
 * not on every refused motion event. */
static gboolean
_crop_editable(ToolCtrl *p_tc, gboolean b_say) {
   if (enhance_ctrl_is_hold_original(p_tc->p_ec)) {
      if (b_say) {
         _release_compare(p_tc);
      }
      return (FALSE);
   }
   if (!_ensure_rect(p_tc) || !_shown_is_current(p_tc)) {
      if (b_say) {
         _say_not_ready(p_tc);
      }
      return (FALSE);
   }
   return (TRUE);
}

/* DRAG_REVERT (viewer.h): the drag a pinch CANCELled was a two-finger
 * tap's first finger, so the rectangle goes back to what that drag
 * grabbed. Nothing to do when the CANCEL grabbed nothing (the drag began
 * outside the rectangle, its BEGIN was refused, it went to another tool),
 * or when the base changed size since (_refit_rect: the saved rectangle
 * is on the old base). */
static void
_crop_revert(ToolCtrl *p_tc) {
   if (!p_tc->b_revertable) {
      return;
   }
   p_tc->b_revertable = FALSE;
   p_tc->t_rect       = p_tc->t_drag_start;
   _redraw(p_tc);
}

/* A drag over the crop rectangle: BEGIN decides what was grabbed, every
 * later phase re-derives the rectangle from the one at BEGIN plus the total
 * offset (croprect_drag), so a drag never accumulates clamping error. Each
 * phase is refused while the rectangle is not editable (_crop_editable:
 * the base preview is still rendering, Space holds the original): pointer
 * pixels mapped through another picture's geometry would land on the wrong
 * image pixels -- the same guard under which _draw_crop hides the
 * rectangle, so nothing invisible can be edited. A BEGIN grabs nothing
 * until it is accepted, and an END lets go whether or not it is: a refused
 * BEGIN used to leave the previous gesture's grab and start point in place
 * (a gesture whose END was refused too, or one GTK cancelled without an
 * END), and the first UPDATE accepted after the render landed re-derived
 * the rectangle from that stale start -- a jump to a corner resize nobody
 * made. A CANCEL (a pinch took the drag over, viewer.h) lets go and keeps
 * the rectangle as the last UPDATE left it: that is what the user saw
 * under the finger, and snapping it back would undo a drag they watched
 * land. It re-derives nothing, since its point is the last UPDATE's. A
 * REVERT after it (the pinch was a two-finger tap, so the drag was only
 * its first finger's jitter) puts back the rectangle the drag grabbed
 * (_crop_revert). CANCEL and REVERT read neither p_g nor the point: they
 * arrive with p_g NULL (_drag_release) when the viewer has no picture. */
static void
_crop_drag(ToolCtrl *p_tc, const GgazeViewerGeom *p_g,
           GgazeViewerDragPhase e_phase, gdouble d_ix, gdouble d_iy) {
   CropRectHit e_hit = p_tc->e_hit; /* the grab an UPDATE / END continues */
   if (e_phase == GGAZE_VIEWER_DRAG_REVERT) {
      _crop_revert(p_tc);
      return;
   }
   if (e_phase != GGAZE_VIEWER_DRAG_UPDATE) {
      p_tc->e_hit = CROPRECT_HIT_NONE;
   }
   /* Only the CANCEL of a drag that grabbed something can be reverted;
    * any other phase starts or finishes a drag, which is then kept. */
   p_tc->b_revertable =
      (e_phase == GGAZE_VIEWER_DRAG_CANCEL && e_hit != CROPRECT_HIT_NONE);
   if (e_phase == GGAZE_VIEWER_DRAG_CANCEL) {
      return;
   }
   if (!_crop_editable(p_tc, e_phase == GGAZE_VIEWER_DRAG_BEGIN)) {
      return;
   }
   if (e_phase == GGAZE_VIEWER_DRAG_BEGIN) {
      p_tc->e_hit        = croprect_hit(&p_tc->t_rect, d_ix, d_iy,
                                        _HIT_TOLERANCE_PX / p_g->d_scale);
      p_tc->t_drag_start = p_tc->t_rect;
      p_tc->d_drag_x0    = d_ix;
      p_tc->d_drag_y0    = d_iy;
      return;
   }
   if (e_hit == CROPRECT_HIT_NONE) {
      return; /* began outside the rectangle, or its BEGIN was refused */
   }
   croprect_drag(&p_tc->t_rect, &p_tc->t_drag_start, e_hit,
                 d_ix - p_tc->d_drag_x0, d_iy - p_tc->d_drag_y0, p_tc->d_aspect,
                 p_tc->i_base_w, p_tc->i_base_h);
   _redraw(p_tc);
}

/* Enter in the crop tool: commit the rectangle (none, if it still covers the
 * whole base) and leave. Refused, with the reason, while the rectangle is
 * not editable (_crop_editable): the rectangle was laid out on a picture
 * the user has not seen it over. */
static gboolean
_apply_crop(ToolCtrl *p_tc) {
   if (!_crop_editable(p_tc, TRUE)) {
      return (FALSE);
   }
   Transform t_new = p_tc->t_work;
   CropRect  t_r   = p_tc->t_rect;
   croprect_round(&t_r);
   if (croprect_is_full(&t_r, p_tc->i_base_w, p_tc->i_base_h)) {
      t_new.b_crop = FALSE;
   } else {
      t_new.b_crop = TRUE;
      t_new.t_crop = t_r;
   }
   Transform t_from = p_tc->t_saved; /* _leave ends the session */
   _leave(p_tc);
   enhance_ctrl_set_transform(p_tc->p_ec, &t_new);
   enhance_ctrl_record_tool_step(p_tc->p_ec, EDIT_STEP_CROP,
                                 t_new.b_crop ? "crop" : "crop removed",
                                 &t_from);
   const char *c_cropped =
      hints_enabled()
         ? "Cropped — s saves, Ctrl+Alt+s saves a copy, u undoes, x reverts"
         : "Cropped";
   _status(p_tc, t_new.b_crop ? c_cropped : "Crop removed (the whole image)");
   return (TRUE);
}

/* --- straighten editing --------------------------------------------------- */

/* Every change of the angle or the auto-crop flag goes through here: the
 * base image changes size with it, so a crop committed earlier is kept over
 * the same content (transform_rebase_crop, anchored on the centre the
 * straighten turns about). It is kept even when the base has shrunk past
 * it -- nothing is cropped then, the status line (_crop_outside) and the
 * title say so, and a nudge back applies it again; an earlier version
 * dropped it, which lost the rectangle for good one nudge too far. */
static void
_change_straighten(ToolCtrl *p_tc, gdouble d_degrees, gboolean b_autocrop) {
   Transform t_old         = p_tc->t_work;
   p_tc->t_work.d_degrees  = d_degrees;
   p_tc->t_work.b_autocrop = b_autocrop;
   gint i_ow, i_oh;
   if (p_tc->t_work.b_crop &&
       enhance_ctrl_get_orig_size(p_tc->p_ec, &i_ow, &i_oh)) {
      transform_rebase_crop(&p_tc->t_work, &t_old, i_ow, i_oh);
   }
   _push_work(p_tc);
   _straighten_status(p_tc);
}

static void
_nudge(ToolCtrl *p_tc, gdouble d_delta) {
   _change_straighten(p_tc,
                      transform_clamp_angle(p_tc->t_work.d_degrees + d_delta),
                      p_tc->t_work.b_autocrop);
}

/* One straighten op (shortcuts.c maps h / - / _ and l / + / = to the
 * nudges and `a` -- `A` before 6i2 -- to the auto-crop toggle). */
static void
_straighten_op(ToolCtrl *p_tc, GgazeKeyOp e_op) {
   switch (e_op) {
   case GGAZE_KEY_OP_STRAIGHTEN_CCW:
      _nudge(p_tc, -TRANSFORM_ANGLE_STEP);
      break;
   case GGAZE_KEY_OP_STRAIGHTEN_CW:
      _nudge(p_tc, TRANSFORM_ANGLE_STEP);
      break;
   case GGAZE_KEY_OP_STRAIGHTEN_AUTOCROP:
      _change_straighten(p_tc, p_tc->t_work.d_degrees,
                         !p_tc->t_work.b_autocrop);
      break;
   default:
      break; /* not a straighten op: the table scopes it to the crop tool */
   }
}

/* TRUE iff a horizon slope measured on the texture on screen means what
 * the drag intends: the screen must show the render of t_work, since the
 * slope ADDS to t_work's angle. While a render is pending the screen lags
 * t_work (twenty fast `l` presses and a drag levelled by 20 degrees instead
 * of 10), and under a held Space it shows the original (a slope against 0
 * degrees, added to the current angle). Refusing says why. */
static gboolean
_horizon_measurable(ToolCtrl *p_tc) {
   if (enhance_ctrl_is_hold_original(p_tc->p_ec)) {
      _release_compare(p_tc);
      return (FALSE);
   }
   if (!_original_known(p_tc) || !_shown_is_current(p_tc)) {
      _say_not_ready(p_tc);
      return (FALSE);
   }
   return (TRUE);
}

/* A drag in the straighten tool draws the horizon; on END the line's slope
 * (relative to the preview as it is now, so it ADDS to the current angle)
 * becomes the new angle and the image levels -- provided the preview on
 * screen IS the current one (_horizon_measurable), else the END is refused
 * with a status line and the drag can be repeated once it is. An UPDATE or
 * END without a BEGIN -- the drag started before `r` was pressed, or a
 * stale end -- has no line to level by and is ignored, the way _crop_drag
 * ignores a drag that began outside the rectangle (it used to apply
 * whatever the start coordinates last held: a lone END at (300, 200)
 * levelled by 35 degrees). A CANCEL (a second finger turned the drag into
 * a pinch, viewer.h) drops the line without levelling: the line was never
 * finished, and a finger that jittered by (1, 1) px before the pinch
 * would otherwise level the image by 45 degrees. A REVERT (that pinch was
 * a tap) finds the line already dropped: nothing was levelled, so nothing
 * is undone. */
static void
_straighten_drag(ToolCtrl *p_tc, GgazeViewerDragPhase e_phase, gdouble d_ix,
                 gdouble d_iy) {
   if (e_phase == GGAZE_VIEWER_DRAG_CANCEL ||
       e_phase == GGAZE_VIEWER_DRAG_REVERT) {
      if (p_tc->b_line) {
         p_tc->b_line = FALSE;
         _redraw(p_tc);
      }
      return;
   }
   if (e_phase == GGAZE_VIEWER_DRAG_BEGIN) {
      p_tc->b_line    = TRUE;
      p_tc->d_drag_x0 = d_ix;
      p_tc->d_drag_y0 = d_iy;
   } else if (!p_tc->b_line) {
      return;
   }
   p_tc->d_line_x1 = d_ix;
   p_tc->d_line_y1 = d_iy;
   if (e_phase == GGAZE_VIEWER_DRAG_END) {
      p_tc->b_line  = FALSE;
      gdouble d_deg = transform_horizon_degrees(p_tc->d_drag_x0,
                                                p_tc->d_drag_y0, d_ix, d_iy);
      if (d_deg != 0.0 && _horizon_measurable(p_tc)) {
         _change_straighten(
            p_tc, transform_clamp_angle(p_tc->t_work.d_degrees + d_deg),
            p_tc->t_work.b_autocrop);
      }
   }
   _redraw(p_tc);
}

/* Enter in the straighten tool: the angle is already on the preview (every
 * nudge pushed it), so committing is leaving -- and recording the one
 * undoable step from the angle the tool started at (the nudges in between
 * are not steps: u takes the whole straighten back). */
static gboolean
_apply_straighten(ToolCtrl *p_tc) {
   char     *c_angle = _angle_text(p_tc->t_work.d_degrees);
   char     *c_label = g_strdup_printf("straighten %s", c_angle);
   Transform t_from  = p_tc->t_saved; /* _leave ends the session */

   char *c_msg = g_strdup_printf(
      "Straightened %s%s", c_angle,
      hints_enabled()
         ? " — s saves, Ctrl+Alt+s saves a copy, u undoes, x reverts"
         : "");
   _leave(p_tc);
   enhance_ctrl_record_tool_step(p_tc->p_ec, EDIT_STEP_STRAIGHTEN, c_label,
                                 &t_from);
   _status(p_tc, c_msg);
   g_free(c_label);
   g_free(c_msg);
   g_free(c_angle);
   return (TRUE);
}

/* --- keys shared by both tools -------------------------------------------- */

/* The tool keys themselves (c, r, [, ]), recognised by the GLOBAL action
 * the table binds them to rather than by a second copy of the keys: the
 * same tool's key cancels (a toggle, like `a` for the panel), the other
 * tool's key and the quarter turns are refused until this tool is finished
 * (a tool switch or a turn under a laid-out rectangle would silently move
 * it). FALSE for any other action -- the key is not the tool's. */
static gboolean
_tool_action_key(ToolCtrl *p_tc, const char *c_action) {
   GgazeTool e_own = GGAZE_TOOL_NONE;
   if (g_strcmp0(c_action, "win.crop") == 0) {
      e_own = GGAZE_TOOL_CROP;
   } else if (g_strcmp0(c_action, "win.straighten") == 0) {
      e_own = GGAZE_TOOL_STRAIGHTEN;
   } else if (g_strcmp0(c_action, "win.rotate-cw") != 0 &&
              g_strcmp0(c_action, "win.rotate-ccw") != 0) {
      return (FALSE);
   }
   if (e_own != GGAZE_TOOL_NONE && e_own == p_tc->e_tool) {
      tool_ctrl_cancel(p_tc);
   } else {
      _finish_first(p_tc);
   }
   return (TRUE);
}

/* The key mode of the active tool (shortcuts.h): which rows of the table
 * are the tool's. */
static GgazeKeyMode
_key_mode(ToolCtrl *p_tc) {
   return (p_tc->e_tool == GGAZE_TOOL_CROP ? GGAZE_KEY_MODE_CROP
                                           : GGAZE_KEY_MODE_STRAIGHTEN);
}

/* --- public API ----------------------------------------------------------- */

ToolCtrl *
tool_ctrl_new(EnhanceCtrl *p_ec, const ToolCtrlHostOps *p_ops,
              gpointer p_host) {
   g_return_val_if_fail(p_ec != NULL && p_ops != NULL, NULL);
   ToolCtrl *p_tc = g_new0(ToolCtrl, 1);
   p_tc->p_ec     = p_ec;
   p_tc->p_ops    = p_ops;
   p_tc->p_host   = p_host;
   transform_init(&p_tc->t_saved);
   transform_init(&p_tc->t_work);
   return (p_tc);
}

void
tool_ctrl_delete(ToolCtrl *p_tc) {
   if (p_tc == NULL) {
      return;
   }
   g_clear_object(&p_tc->p_file);
   g_free(p_tc);
}

void
tool_ctrl_dispose(ToolCtrl *p_tc) {
   if (p_tc != NULL && p_tc->e_tool != GGAZE_TOOL_NONE) {
      _leave(p_tc);
   }
}

GgazeTool
tool_ctrl_get_tool(ToolCtrl *p_tc) {
   g_return_val_if_fail(p_tc != NULL, GGAZE_TOOL_NONE);
   return (p_tc->e_tool);
}

void
tool_ctrl_toggle_crop(ToolCtrl *p_tc) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_CROP) {
      tool_ctrl_cancel(p_tc);
   } else if (p_tc->e_tool == GGAZE_TOOL_STRAIGHTEN) {
      _finish_first(p_tc);
   } else {
      _start_crop(p_tc);
   }
}

void
tool_ctrl_toggle_straighten(ToolCtrl *p_tc) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_STRAIGHTEN) {
      tool_ctrl_cancel(p_tc);
   } else if (p_tc->e_tool == GGAZE_TOOL_CROP) {
      _finish_first(p_tc);
   } else {
      _start_straighten(p_tc);
   }
}

gboolean
tool_ctrl_key(ToolCtrl *p_tc, guint u_keyval, GdkModifierType e_state) {
   g_return_val_if_fail(p_tc != NULL, FALSE);
   if (p_tc->e_tool == GGAZE_TOOL_NONE) {
      return (FALSE);
   }
   /* The table says which keys are the tool's (a chord only when a row
    * names it: Ctrl+h shrinks a crop side, Ctrl+s still saves). */
   GgazeKeyOp e_op = shortcuts_mode_op(_key_mode(p_tc), u_keyval, e_state);
   switch (e_op) {
   case GGAZE_KEY_OP_NONE:
      return (
         _tool_action_key(p_tc, shortcuts_global_action(u_keyval, e_state)));
   case GGAZE_KEY_OP_TOOL_APPLY:
      tool_ctrl_apply(p_tc);
      return (TRUE);
   case GGAZE_KEY_OP_TOOL_CANCEL:
      tool_ctrl_cancel(p_tc);
      return (TRUE);
   default:
      break;
   }
   if (p_tc->e_tool == GGAZE_TOOL_CROP) {
      _crop_op(p_tc, e_op);
   } else {
      _straighten_op(p_tc, e_op);
   }
   return (TRUE);
}

/* CANCEL / REVERT (viewer.h): let go of whatever the drag held -- the crop
 * grab (and, on REVERT, the rectangle it grabbed), the straighten line.
 * Neither reads a point or the geometry, so they are handled before the
 * geometry guard in tool_ctrl_drag: the viewer CANCELs a drag when a new
 * texture is set, which may be NULL (nothing to map the point through),
 * and a CANCEL dropped there left the straighten line or the crop grab
 * live for a stray END / UPDATE to act on. */
static void
_drag_release(ToolCtrl *p_tc, GgazeViewerDragPhase e_phase) {
   if (p_tc->e_tool == GGAZE_TOOL_CROP) {
      _crop_drag(p_tc, NULL, e_phase, 0.0, 0.0);
   } else {
      _straighten_drag(p_tc, e_phase, 0.0, 0.0);
   }
}

void
tool_ctrl_drag(ToolCtrl *p_tc, GgazeViewerDragPhase e_phase, gdouble d_x,
               gdouble d_y) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_NONE) {
      return;
   }
   if (e_phase == GGAZE_VIEWER_DRAG_CANCEL ||
       e_phase == GGAZE_VIEWER_DRAG_REVERT) {
      _drag_release(p_tc, e_phase);
      return;
   }
   GgazeViewer    *p_v = _viewer(p_tc);
   GgazeViewerGeom t_g;
   if (p_v == NULL || !ggaze_viewer_get_geometry(p_v, &t_g) ||
       t_g.d_scale <= 0.0) {
      return;
   }
   gdouble d_ix = (d_x - t_g.d_x) / t_g.d_scale;
   gdouble d_iy = (d_y - t_g.d_y) / t_g.d_scale;
   if (p_tc->e_tool == GGAZE_TOOL_CROP) {
      _crop_drag(p_tc, &t_g, e_phase, d_ix, d_iy);
   } else {
      _straighten_drag(p_tc, e_phase, d_ix, d_iy);
   }
}

gboolean
tool_ctrl_apply(ToolCtrl *p_tc) {
   g_return_val_if_fail(p_tc != NULL, FALSE);
   switch (p_tc->e_tool) {
   case GGAZE_TOOL_CROP:
      return (_apply_crop(p_tc));
   case GGAZE_TOOL_STRAIGHTEN:
      return (_apply_straighten(p_tc));
   case GGAZE_TOOL_NONE:
   default:
      return (FALSE);
   }
}

void
tool_ctrl_cancel(ToolCtrl *p_tc) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_NONE) {
      return;
   }
   GgazeTool e_was   = p_tc->e_tool;
   Transform t_saved = p_tc->t_saved;
   _leave(p_tc);
   if (e_was == GGAZE_TOOL_CROP) {
      /* The crop tool never committed anything: dropping its base override
       * is the whole restore (and keeps a saved preview saved). */
      enhance_ctrl_set_preview_transform(p_tc->p_ec, NULL);
   } else {
      enhance_ctrl_set_transform(p_tc->p_ec, &t_saved);
   }
   _status(p_tc, e_was == GGAZE_TOOL_CROP ? "Crop cancelled"
                                          : "Straighten cancelled");
}

/* The view left the large page under the tool. An Esc without the status
 * line: the crop tool drops its base override so the committed crop is
 * back on the preview when the view returns (the override only re-renders,
 * it never switches views), and the straighten tool restores the angle it
 * started from -- its nudges were committed only to preview them live, and
 * an earlier version left the last nudge applied, so leaving the large view
 * quietly kept an edit that "ends a tool without applying it" promised to
 * drop. The restore's commit would pull the large view up again, so the
 * window calls this BEFORE it switches the stack (window.c _set_view). */
void
tool_ctrl_abandon(ToolCtrl *p_tc) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_NONE) {
      return;
   }
   GgazeTool e_was   = p_tc->e_tool;
   Transform t_saved = p_tc->t_saved;
   _leave(p_tc);
   if (e_was == GGAZE_TOOL_CROP) {
      enhance_ctrl_set_preview_transform(p_tc->p_ec, NULL);
   } else {
      enhance_ctrl_set_transform(p_tc->p_ec, &t_saved);
   }
}

void
tool_ctrl_discarded(ToolCtrl *p_tc) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_NONE) {
      return;
   }
   /* Only leave: the discard that called this resets the transform and a
    * crop tool's override together, so restoring t_saved or clearing the
    * override here would just render once more for nothing. Before this
    * hook the tool stayed up with its t_work / t_saved intact, and the
    * next nudge or Enter re-applied the "discarded" angle or turn. */
   _leave(p_tc);
}

void
tool_ctrl_nav_changed(ToolCtrl *p_tc) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_NONE) {
      return;
   }
   GFile *p_cur = _current_file(p_tc);
   if (p_cur == NULL || p_tc->p_file == NULL ||
       !g_file_equal(p_cur, p_tc->p_file)) {
      /* Another file: only leave. The controller's own nav_changed, which
       * runs right after this, resets the transform AND a crop tool's
       * override together; clearing the override here would render the
       * old transform onto the new file first and make that reset think
       * the preview already belongs to it. */
      _leave(p_tc);
   }
}

void
tool_ctrl_original_changed(ToolCtrl *p_tc) {
   g_return_if_fail(p_tc != NULL);
   if (p_tc->e_tool == GGAZE_TOOL_NONE) {
      return;
   }
   if (p_tc->e_tool == GGAZE_TOOL_CROP) {
      _ensure_rect(p_tc); /* the new base: laid out, or refitted */
   }
   _redraw(p_tc);
}

gboolean
tool_ctrl_get_crop_rect(ToolCtrl *p_tc, CropRect *p_rect, gint *p_base_w,
                        gint *p_base_h) {
   g_return_val_if_fail(p_tc != NULL && p_rect != NULL && p_base_w != NULL &&
                           p_base_h != NULL,
                        FALSE);
   if (p_tc->e_tool != GGAZE_TOOL_CROP || !_rect_visible(p_tc)) {
      return (FALSE); /* hidden: the same test _draw_crop makes */
   }
   *p_rect   = p_tc->t_rect;
   *p_base_w = p_tc->i_base_w;
   *p_base_h = p_tc->i_base_h;
   return (TRUE);
}
