/*:*
 * ggaze — keybinding -> GAction map (single source of truth)
 *
 * The SHORTCUTS[] table binds keys to "win.*" actions (shortcuts_install) AND
 * drives the "?" help window (shortcuts_build_help), so the help can never
 * drift from the live keybindings. Each row carries a human-readable c_title
 * and a help c_group; entries sharing a title within a group merge into one
 * help row with a list of keys (h / Left, 1 / 2 / ... / 8, ...).
 * A row may add a short c_label for the F10 menu ("Crop" where the help
 * says "Crop tool (Enter applies, Esc cancels)").
 * Rows may also be scoped to a key mode (the edit panel, a tool) and name a
 * short hint for the modes' key-hint bars -- see shortcuts.h, "KEY MODES".
 * See docs/ui-and-interactions.md keybindings table.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include "shortcuts.h"

#include <gtk/gtk.h>
#include <string.h>

#include "hints.h"
#include "ggaze-config.h"
#include "search-list.h"

typedef struct {
   guint           u_keyval;
   GdkModifierType e_mods;
   const char     *c_action; /* e.g. "win.next"; NULL for a help-only row or
                              * a tool key (answered through e_op) */
   const char *c_title;      /* help label; NULL hides the row from help */
   const char *c_group;      /* help group; NULL hides the row from help */
   guint       u_scope;      /* 0: a GLOBAL row (bound by shortcuts_install
                              * when it has an action); else the modes
                              * (GGAZE_KEY_MODE_BIT) whose router answers
                              * it -- never bound globally */
   guint       u_hints;      /* the modes whose key-hint bar lists it */
   const char *c_hint;       /* its short label there ("crop", "move") */
   guint       u_rank;       /* its place in those bars (ascending); rows
                              * that sort next to each other with the same
                              * c_hint merge into one segment */
   GgazeKeyOp  e_op;         /* a tool row's meaning (tool-ctrl.c) */
   const char *c_label;      /* the short menu label ("Crop"); NULL: the
                              * menu uses c_title */
   guint u_preset;           /* a preset digit row's preset number (1-8),
                              * 0 otherwise: the hint bar lists it only
                              * while that many presets exist */
} ShortcutEntry;

/* Mode masks, to keep the rows below readable. */
#define _PANEL GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_PANEL)
#define _CROP GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_CROP)
#define _STR GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_STRAIGHTEN)

/* A GLOBAL row the edit panel's hint bar also lists. */
#define _PANEL_HINT(hint, rank)                                                \
   .u_hints = _PANEL, .c_hint = (hint), .u_rank = (rank)

#define _MOVE_ROW(n)                                                           \
   {GDK_KEY_##n, GDK_ALT_MASK, "win.move-" #n,                                 \
    "Move marks or the current photo directly to destination " #n,             \
    "Move destinations"}

/* One preset digit: scoped to the open panel (the cards are its GUI), so a
 * digit with the panel closed does nothing edit-related. */
#define _PRESET_ROW(key, n)                                                    \
   {key,                                                                       \
    0,                                                                         \
    "win.enhance-" #n,                                                         \
    "Toggle preset 1-8 (layered; panel open)",                                 \
    "Edit panel",                                                              \
    .u_scope  = _PANEL,                                                        \
    .u_hints  = _PANEL,                                                        \
    .c_hint   = "presets",                                                     \
    .u_rank   = 10,                                                            \
    .u_preset = (n)}

/* A tool key: no action -- the tool answers it by its op while it is the
 * mode on screen -- and listed in that tool's hint bar. */
#define _TOOL_ROW(key, mods, title, group, mode, hint, rank, op)               \
   {key,                                                                       \
    mods,                                                                      \
    NULL,                                                                      \
    title,                                                                     \
    group,                                                                     \
    .u_scope = (mode),                                                         \
    .u_hints = (mode),                                                         \
    .c_hint  = (hint),                                                         \
    .u_rank  = (rank),                                                         \
    .e_op    = (op)}

/* A key of the open edit panel that fires a win.* action (the panel's
 * rows beside the digits), in the "Edit panel" help group; hint NULL
 * leaves it out of the bar (a second key for the same thing). */
#define _PANEL_ROW(key, mods, action, title, hint, rank, label)                \
   {key,                                                                       \
    mods,                                                                      \
    action,                                                                    \
    title,                                                                     \
    "Edit panel",                                                              \
    .u_scope = _PANEL,                                                         \
    .u_hints = _PANEL,                                                         \
    .c_hint  = (hint),                                                         \
    .u_rank  = (rank),                                                         \
    .c_label = (label)}

#define _UNDO_TITLE "Undo the last edit step (panel open)"
#define _NEXT_TITLE "Select the next preset card (panel open)"
#define _PREV_TITLE "Select the previous preset card (panel open)"
#define _TOGGLE_TITLE "Toggle the selected preset (panel open)"
#define _DOWN_TITLE "Lower the selected preset's strength (turns it on)"
#define _UP_TITLE "Raise the selected preset's strength (turns it on)"
#define _DOWN5_TITLE "Lower the selected preset's strength five steps"
#define _UP5_TITLE "Raise the selected preset's strength five steps"
#define _REDO_TITLE "Redo the edit step undone last (panel open)"

#define _CROP_GROUP "Crop tool (c)"
#define _STR_GROUP "Straighten tool (r)"

/* Ordered by help group so shortcuts_build_help can render groups in this
 * order; within a group, rows that share a title (and so merge into one help
 * row) are kept adjacent. The binding controller does not depend on this
 * order -- triggers are distinct -- so reordering is safe; the hint bars
 * order by u_rank, not by position. */
/* Keyboard first (decision #7): every action has a vi-style key, listed
 * first, AND a traditional one (cursor keys, Home/End, PageUp/PageDown,
 * Delete, F-keys, Ctrl chords) so both habits work; the help merges the two
 * into one row per action. */
/* The plain global rows leave the mode fields out (zero: global, no hint,
 * no op) rather than spell five zeros on every line; -Wextra's
 * missing-field-initializers would flag each of them, so it is silenced
 * for the table alone. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
static const ShortcutEntry SHORTCUTS[] = {
   /* Navigation */
   {GDK_KEY_h, 0, "win.prev", "Previous image", "Navigation"},
   {GDK_KEY_Left, 0, "win.prev", "Previous image", "Navigation"},
   {GDK_KEY_Page_Up, 0, "win.page-up",
    "Cursor up one page (grid) / previous image (large view)", "Navigation"},
   {GDK_KEY_b, GDK_CONTROL_MASK, "win.page-up",
    "Cursor up one page (grid) / previous image (large view)", "Navigation"},
   {GDK_KEY_l, 0, "win.next", "Next image", "Navigation"},
   {GDK_KEY_Right, 0, "win.next", "Next image", "Navigation"},
   {GDK_KEY_Page_Down, 0, "win.page-down",
    "Cursor down one page (grid) / next image (large view)", "Navigation"},
   {GDK_KEY_f, GDK_CONTROL_MASK, "win.page-down",
    "Cursor down one page (grid) / next image (large view)", "Navigation"},
   {GDK_KEY_j, 0, "win.cursor-down", "Cursor down one row (grid) / pan down",
    "Navigation"},
   {GDK_KEY_Down, 0, "win.cursor-down", "Cursor down one row (grid) / pan down",
    "Navigation"},
   {GDK_KEY_k, 0, "win.cursor-up", "Cursor up one row (grid) / pan up",
    "Navigation"},
   {GDK_KEY_Up, 0, "win.cursor-up", "Cursor up one row (grid) / pan up",
    "Navigation"},
   {GDK_KEY_K, GDK_SHIFT_MASK, "win.extend-up",
    "Extend the marks one row up (grid) / pan up", "Navigation"},
   {GDK_KEY_Up, GDK_SHIFT_MASK, "win.extend-up",
    "Extend the marks one row up (grid) / pan up", "Navigation"},
   {GDK_KEY_J, GDK_SHIFT_MASK, "win.extend-down",
    "Extend the marks one row down (grid) / pan down", "Navigation"},
   {GDK_KEY_Down, GDK_SHIFT_MASK, "win.extend-down",
    "Extend the marks one row down (grid) / pan down", "Navigation"},
   {GDK_KEY_H, GDK_SHIFT_MASK, "win.pan-left",
    "Pan left (large view) / extend the marks (grid)", "Navigation"},
   {GDK_KEY_Left, GDK_SHIFT_MASK, "win.pan-left",
    "Pan left (large view) / extend the marks (grid)", "Navigation"},
   {GDK_KEY_L, GDK_SHIFT_MASK, "win.pan-right",
    "Pan right (large view) / extend the marks (grid)", "Navigation"},
   {GDK_KEY_Right, GDK_SHIFT_MASK, "win.pan-right",
    "Pan right (large view) / extend the marks (grid)", "Navigation"},
   {GDK_KEY_g, 0, "win.first", "First image", "Navigation"},
   {GDK_KEY_Home, 0, "win.first", "First image", "Navigation"},
   {GDK_KEY_G, GDK_SHIFT_MASK, "win.last", "Last image", "Navigation"},
   {GDK_KEY_End, 0, "win.last", "Last image", "Navigation"},
   /* View */
   {GDK_KEY_t, 0, "win.toggle-view",
    "Toggle large view and grid (visible thumbnails load first)", "View",
    .c_label = "Toggle large / grid"},
   {GDK_KEY_T, GDK_SHIFT_MASK, "win.compact-grid",
    "Toggle edge-to-edge thumbnails. The uncropped preview follows the "
    "highlight until you move the pointer",
    "View", .c_label = "Compact grid"},
#define _OPEN_GRID_TITLE                                                       \
   "Open the highlighted item. In the grid, h j k l bring focus back "         \
   "from the toolbar"
   {GDK_KEY_Return, 0, "win.enter-large", _OPEN_GRID_TITLE, "View",
    .c_label = "Open highlighted item"},
   {GDK_KEY_KP_Enter, 0, "win.enter-large", _OPEN_GRID_TITLE, "View"},
   {GDK_KEY_f, 0, "win.fullscreen",
    "Toggle fullscreen (Esc and Back stay fullscreen)", "View",
    .c_label = "Fullscreen"},
   {GDK_KEY_F11, 0, "win.fullscreen",
    "Toggle fullscreen (Esc and Back stay fullscreen)", "View",
    .c_label = "Fullscreen"},
   {GDK_KEY_S, GDK_SHIFT_MASK, "win.slideshow", "Start / stop slideshow",
    "View"},
   {GDK_KEY_F5, 0, "win.slideshow", "Start / stop slideshow", "View"},
#if GGAZE_HAVE_VIDEO
   {GDK_KEY_space, 0, "win.video-play", "Play or pause", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_M, GDK_SHIFT_MASK, "win.video-mute", "Mute or unmute audio",
    "Video", .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_p, 0, "win.video-autoplay", "Toggle autoplay for new clips",
    "Video", .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_k, 0, "win.video-back", "Back 5 seconds", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_j, 0, "win.video-forward", "Forward 5 seconds", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_K, GDK_SHIFT_MASK, "win.video-back-long", "Back 30 seconds",
    "Video", .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_J, GDK_SHIFT_MASK, "win.video-forward-long", "Forward 30 seconds",
    "Video", .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_comma, 0, "win.video-prev-frame", "Previous frame", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_period, 0, "win.video-next-frame", "Next frame", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_bracketleft, 0, "win.video-slower", "Slower playback", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_bracketright, 0, "win.video-faster", "Faster playback", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_backslash, 0, "win.video-reset-rate", "Normal speed", "Video",
    .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_s, GDK_CONTROL_MASK, "win.video-save", "Save frame as JPEG",
    "Video", .u_scope = GGAZE_KEY_MODE_BIT(GGAZE_KEY_MODE_VIDEO)},
   {GDK_KEY_h, 0, NULL, "Previous file in a mixed folder", "Video"},
   {GDK_KEY_l, 0, NULL, "Next file in a mixed folder", "Video"},
   {GDK_KEY_comma, GDK_CONTROL_MASK, NULL, "Open Preferences during playback",
    "Video"},
#endif
   {GDK_KEY_i, 0, "win.info", "Toggle info overlay", "View"},
   {GDK_KEY_slash, 0, "win.filter", "Filter images by name", "View",
    .c_label = "Filter by name"},
   {GDK_KEY_z, 0, "win.loupe",
    "Toggle the square loupe to magnify a detail. Use +, − or the wheel "
    "to zoom",
    "View", .c_label = "Square loupe"},
   {GDK_KEY_bracketleft, GDK_ALT_MASK, "win.loupe-smaller",
    "Decrease loupe size (also Ctrl+wheel)", "View",
    .c_label = "Smaller loupe"},
   {GDK_KEY_bracketright, GDK_ALT_MASK, "win.loupe-larger",
    "Increase loupe size (also Ctrl+wheel)", "View", .c_label = "Larger loupe"},
   {GDK_KEY_h, GDK_ALT_MASK, "win.loupe-left", "Move loupe left", "View"},
   {GDK_KEY_j, GDK_ALT_MASK, "win.loupe-down", "Move loupe down", "View"},
   {GDK_KEY_k, GDK_ALT_MASK, "win.loupe-up", "Move loupe up", "View"},
   {GDK_KEY_l, GDK_ALT_MASK, "win.loupe-right", "Move loupe right", "View"},
   {GDK_KEY_F10, 0, "win.menu", "Search the main menu by action or key", "View",
    .c_label = "Main menu"},
   /* Selection (marks) */
   {GDK_KEY_v, 0, "win.mark",
    "Keep a Shift selection or toggle the current mark", "Selection (marks)",
    .c_label = "Mark / unmark or keep range"},
   {GDK_KEY_V, GDK_SHIFT_MASK, "win.mark-range",
    "Range-mark from last mark to current", "Selection (marks)",
    .c_label = "Mark range"},
   {GDK_KEY_a, GDK_CONTROL_MASK, "win.mark-all", "Mark all",
    "Selection (marks)"},
   {GDK_KEY_A, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "win.clear-marks",
    "Clear all marks, including hidden ones, and leave marked-only view",
    "Selection (marks)", .c_label = "Clear all marks"},
   {GDK_KEY_m, GDK_CONTROL_MASK, "win.marked-only",
    "Toggle showing only marked images", "Selection (marks)",
    .c_label = "Show marked only"},
   /* Files */
   {GDK_KEY_o, 0, "win.open", "Open file", "Files"},
   {GDK_KEY_o, GDK_CONTROL_MASK, "win.open", "Open file", "Files"},
   {GDK_KEY_O, GDK_SHIFT_MASK, "win.open-folder", "Open folder", "Files"},
   {GDK_KEY_O, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "win.open-folder",
    "Open folder", "Files"},
   {GDK_KEY_r, GDK_CONTROL_MASK, "win.refresh",
    "Refresh the folder (clears the grey boxes of trashed / deleted images)",
    "Files", .c_label = "Refresh folder"},
   {GDK_KEY_e, 0, "win.open-external", "Open in external program", "Files"},
   {GDK_KEY_exclam, 0, "win.run-script", "Run a configured shell script",
    "Files"},
   {GDK_KEY_m, 0, "win.move", "Move marked/current to a destination", "Files"},
   {GDK_KEY_comma, 0, NULL, "Open Preferences to set up direct moves",
    "Move destinations"},
   {GDK_KEY_2, GDK_CONTROL_MASK, NULL,
    "In Commands, list order assigns the first nine shortcuts",
    "Move destinations"},
   {GDK_KEY_1, GDK_ALT_MASK, NULL,
    "In Commands, add a relative subfolder like ./Keep beside each photo "
    "or an absolute path for a fixed folder",
    "Move destinations"},
   _MOVE_ROW(1),
   _MOVE_ROW(2),
   _MOVE_ROW(3),
   _MOVE_ROW(4),
   _MOVE_ROW(5),
   _MOVE_ROW(6),
   _MOVE_ROW(7),
   _MOVE_ROW(8),
   _MOVE_ROW(9),
   {GDK_KEY_d, 0, "win.trash", "Trash", "Files"},
   {GDK_KEY_Delete, 0, "win.trash", "Trash", "Files"},
   {GDK_KEY_D, GDK_SHIFT_MASK, "win.delete", "Delete permanently", "Files"},
   {GDK_KEY_Delete, GDK_SHIFT_MASK, "win.delete", "Delete permanently",
    "Files"},
   {GDK_KEY_u, 0, "win.undo", "Undo last trash or move", "Files"},
   {GDK_KEY_z, GDK_CONTROL_MASK, "win.undo", "Undo last trash or move",
    "Files"},
   {GDK_KEY_E, GDK_SHIFT_MASK, "win.empty-trash",
    "Empty this folder's Trash (asks first)", "Files"},
   {GDK_KEY_y, 0, "win.copy", "Copy image / marked files", "Files"},
   {GDK_KEY_c, GDK_CONTROL_MASK, "win.copy", "Copy image / marked files",
    "Files"},
/* Context reminders and dialog keys have no action here. They are
 * searchable without installing any bindings on the main window. */
#if GGAZE_HAVE_RAW
   {GDK_KEY_o, 0, NULL,
    "Open a Ricoh GR IV DNG or Fujifilm X100V RAF directly to reveal JPEG "
    "pairs",
    "Camera RAW"},
   {GDK_KEY_comma, 0, NULL,
    "Show pairs in every folder by turning off Hide RAW sidecars in "
    "Preferences → General",
    "Camera RAW"},
#if GGAZE_HAVE_GEGL
   {GDK_KEY_s, 0, NULL,
    "Save one edited RAW as JPEG, including crop and rotation", "Camera RAW"},
#define _BATCH_GROUP "Batch RAW export to JPEG (DNG / RAF)"
   {GDK_KEY_a, GDK_CONTROL_MASK, NULL,
    "Select all visible images. Export skips other formats", _BATCH_GROUP},
   {GDK_KEY_v, 0, NULL, "Mark individual photos instead", _BATCH_GROUP},
   {GDK_KEY_e, GDK_CONTROL_MASK, "win.raw-export",
    "Batch export marked RAW photos to JPEG (DNG / RAF), or the current RAW "
    "if none are marked",
    _BATCH_GROUP, .c_label = "Export RAW to JPEG…"},
   {GDK_KEY_p, GDK_ALT_MASK, NULL,
    "Apply active presets at their current strengths (optional, no crop or "
    "rotation)",
    _BATCH_GROUP},
   {GDK_KEY_Return, 0, NULL,
    "Start saving full-size JPEG copies beside the originals", _BATCH_GROUP},
   {GDK_KEY_Escape, 0, NULL, "Cancel, stop after this file or close the result",
    _BATCH_GROUP},
#endif
#endif
   /* Edit panel (GEGL; docs/ui-and-interactions.md "The edit panel"). `a`
    * opens the one panel every edit lives in; c / r / [ / ] open it first
    * when it is closed, then act; the digits and x belong to it alone. */
   {GDK_KEY_a, 0, "win.enhance",
    "Open / close the edit panel (presets, crop, straighten, rotate, save)",
    "Edit panel", _PANEL_HINT(SHORTCUTS_HINT_CLOSE, 90),
    .c_label = "Edit panel"},
#if GGAZE_HAVE_GEGL
   {GDK_KEY_A, GDK_SHIFT_MASK, "win.repeat-enhance",
    "In this window, repeat the last saved enhancement. Apply presets and "
    "strengths only, keeping this photo’s crop and rotation",
    "Edit panel", .c_label = "Repeat last saved presets"},
#define _JPEG_GROUP "Batch enhance JPEGs"
   {GDK_KEY_v, 0, NULL,
    "Mark photos to include. Hidden marks count. If none are marked, use "
    "the current photo",
    _JPEG_GROUP},
   {GDK_KEY_a, 0, NULL, "Open the edit panel and enable presets with 1–8",
    _JPEG_GROUP},
   {GDK_KEY_S, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "win.jpeg-export",
    "Batch enhance marked JPEGs with active presets at full size", _JPEG_GROUP,
    .c_label = "Batch enhance JPEGs…"},
   {GDK_KEY_Return, 0, NULL,
    "Save over the original JPEGs. Skip crop, rotation and straightening",
    _JPEG_GROUP},
   {GDK_KEY_a, GDK_ALT_MASK, NULL,
    "Save As separate copies beside the originals", _JPEG_GROUP},
   {GDK_KEY_Escape, 0, NULL, "Cancel, stop after this file or close the result",
    _JPEG_GROUP},
#endif
   _PRESET_ROW(GDK_KEY_1, 1),
   _PRESET_ROW(GDK_KEY_2, 2),
   _PRESET_ROW(GDK_KEY_3, 3),
   _PRESET_ROW(GDK_KEY_4, 4),
   _PRESET_ROW(GDK_KEY_5, 5),
   _PRESET_ROW(GDK_KEY_6, 6),
   _PRESET_ROW(GDK_KEY_7, 7),
   _PRESET_ROW(GDK_KEY_8, 8),
   /* The selected card (8i2): with the panel open j / k move the
    * selection, Enter toggles it, h / l lower / raise its strength (Shift:
    * five steps) -- shadowing the vi navigation and pan keys only while
    * the panel is the key mode. The vi keys ALONE: the arrows stay global
    * (Left / Right and Page Up / Page Down change the image, Up / Down and
    * Shift+arrows pan), so flicking through a folder with the arrows while
    * the panel is open never moves a strength. One hint segment each:
    * "j/k select", "Enter toggle", "h/l strength"; Shift is in `?`. */
   _PANEL_ROW(GDK_KEY_j, 0, "win.edit-select-next", _NEXT_TITLE, "select", 11,
              NULL),
   _PANEL_ROW(GDK_KEY_k, 0, "win.edit-select-prev", _PREV_TITLE, "select", 12,
              NULL),
   _PANEL_ROW(GDK_KEY_Return, 0, "win.edit-toggle-selected", _TOGGLE_TITLE,
              "toggle", 13, NULL),
   _PANEL_ROW(GDK_KEY_KP_Enter, 0, "win.edit-toggle-selected", _TOGGLE_TITLE,
              NULL, 13, NULL),
   _PANEL_ROW(GDK_KEY_h, 0, "win.edit-strength-down", _DOWN_TITLE, "strength",
              14, NULL),
   _PANEL_ROW(GDK_KEY_l, 0, "win.edit-strength-up", _UP_TITLE, "strength", 15,
              NULL),
   _PANEL_ROW(GDK_KEY_H, GDK_SHIFT_MASK, "win.edit-strength-down-5",
              _DOWN5_TITLE, NULL, 16, NULL),
   _PANEL_ROW(GDK_KEY_L, GDK_SHIFT_MASK, "win.edit-strength-up-5", _UP5_TITLE,
              NULL, 17, NULL),
   {GDK_KEY_c, 0, "win.crop", "Crop tool (Enter applies, Esc cancels)",
    "Edit panel", _PANEL_HINT("crop", 20), .c_label = "Crop"},
   {GDK_KEY_r, 0, "win.straighten",
    "Straighten tool (Enter applies, Esc cancels)", "Edit panel",
    _PANEL_HINT("straighten", 21), .c_label = "Straighten"},
   {GDK_KEY_bracketleft, 0, "win.rotate-ccw", "Rotate 90° counter-clockwise",
    "Edit panel", _PANEL_HINT("rotate", 22), .c_label = "Rotate left"},
   {GDK_KEY_bracketright, 0, "win.rotate-cw",
    "Rotate 90° clockwise (repeat for 180 / 270)", "Edit panel",
    _PANEL_HINT("rotate", 23), .c_label = "Rotate right"},
   {GDK_KEY_s, 0, "win.enhance-save",
    "Save over the original JPEG, PNG or WebP. Other formats open Save As",
    "Edit panel", _PANEL_HINT("save", 30), .c_label = "Save over original"},
   {GDK_KEY_s, GDK_CONTROL_MASK, "win.enhance-save",
    "Save over the original JPEG, PNG or WebP. Other formats open Save As",
    "Edit panel"},
   {GDK_KEY_s, GDK_CONTROL_MASK | GDK_ALT_MASK, "win.enhance-save-as",
    "Save As a new JPEG, PNG or WebP copy and keep the original", "Edit panel",
    _PANEL_HINT("save as", 31), .c_label = "Save As…"},
   {GDK_KEY_x, 0, "win.edit-revert",
    "Revert to the original. Press x again to restore unsaved edits on this "
    "photo, even with the panel closed",
    "Edit panel", _PANEL_HINT("revert/restore", 32),
    .c_label = "Revert or restore edits"},
   /* Undo / redo of edit steps (7i2): the open panel's own u and Ctrl+z,
    * which shadow the global file undo only while it is the key mode --
    * with the panel closed or hidden they are win.undo again. One hint
    * segment for both ("u/Shift+u undo/redo"). */
   _PANEL_ROW(GDK_KEY_u, 0, "win.edit-undo", _UNDO_TITLE, "undo/redo", 32,
              "Undo edit"),
   _PANEL_ROW(GDK_KEY_z, GDK_CONTROL_MASK, "win.edit-undo", _UNDO_TITLE, NULL,
              32, "Undo edit"),
   _PANEL_ROW(GDK_KEY_U, GDK_SHIFT_MASK, "win.edit-redo", _REDO_TITLE,
              "undo/redo", 33, "Redo edit"),
   _PANEL_ROW(GDK_KEY_Z, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "win.edit-redo",
              _REDO_TITLE, NULL, 33, "Redo edit"),
   _PANEL_ROW(GDK_KEY_y, GDK_CONTROL_MASK, "win.edit-redo", _REDO_TITLE, NULL,
              33, "Redo edit"),
   {GDK_KEY_space, 0, NULL,
    "Hold to compare, even when zoomed in. Move the pointer to show the "
    "original on the left and the current edit on the right",
    "Edit panel", _PANEL_HINT("hold: original", 40)},
   /* Crop tool: modal -- answered by the tool (edit-mode.c routes the key
    * to tool-ctrl.c, which switches on e_op) while it is active and free
    * otherwise (`h` is win.prev the moment it ends). All four sides are
    * symmetric: Shift grows the side the key points at, Ctrl shrinks it. */
   _TOOL_ROW(GDK_KEY_h, 0, "Move the rectangle", _CROP_GROUP, _CROP, "move", 10,
             GGAZE_KEY_OP_CROP_MOVE_LEFT),
   _TOOL_ROW(GDK_KEY_j, 0, "Move the rectangle", _CROP_GROUP, _CROP, "move", 11,
             GGAZE_KEY_OP_CROP_MOVE_DOWN),
   _TOOL_ROW(GDK_KEY_k, 0, "Move the rectangle", _CROP_GROUP, _CROP, "move", 12,
             GGAZE_KEY_OP_CROP_MOVE_UP),
   _TOOL_ROW(GDK_KEY_l, 0, "Move the rectangle", _CROP_GROUP, _CROP, "move", 13,
             GGAZE_KEY_OP_CROP_MOVE_RIGHT),
   _TOOL_ROW(GDK_KEY_H, GDK_SHIFT_MASK, "Grow that side outward", _CROP_GROUP,
             _CROP, "grow", 20, GGAZE_KEY_OP_CROP_GROW_LEFT),
   _TOOL_ROW(GDK_KEY_J, GDK_SHIFT_MASK, "Grow that side outward", _CROP_GROUP,
             _CROP, "grow", 21, GGAZE_KEY_OP_CROP_GROW_BOTTOM),
   _TOOL_ROW(GDK_KEY_K, GDK_SHIFT_MASK, "Grow that side outward", _CROP_GROUP,
             _CROP, "grow", 22, GGAZE_KEY_OP_CROP_GROW_TOP),
   _TOOL_ROW(GDK_KEY_L, GDK_SHIFT_MASK, "Grow that side outward", _CROP_GROUP,
             _CROP, "grow", 23, GGAZE_KEY_OP_CROP_GROW_RIGHT),
   _TOOL_ROW(GDK_KEY_h, GDK_CONTROL_MASK, "Shrink that side inward",
             _CROP_GROUP, _CROP, "shrink", 30, GGAZE_KEY_OP_CROP_SHRINK_LEFT),
   _TOOL_ROW(GDK_KEY_j, GDK_CONTROL_MASK, "Shrink that side inward",
             _CROP_GROUP, _CROP, "shrink", 31, GGAZE_KEY_OP_CROP_SHRINK_BOTTOM),
   _TOOL_ROW(GDK_KEY_k, GDK_CONTROL_MASK, "Shrink that side inward",
             _CROP_GROUP, _CROP, "shrink", 32, GGAZE_KEY_OP_CROP_SHRINK_TOP),
   _TOOL_ROW(GDK_KEY_l, GDK_CONTROL_MASK, "Shrink that side inward",
             _CROP_GROUP, _CROP, "shrink", 33, GGAZE_KEY_OP_CROP_SHRINK_RIGHT),
   _TOOL_ROW(GDK_KEY_a, 0,
             "Cycle the aspect: free, 1:1, 3:2, 4:3, 16:9, original",
             _CROP_GROUP, _CROP, "aspect", 40, GGAZE_KEY_OP_CROP_ASPECT),
   _TOOL_ROW(GDK_KEY_Return, 0, "Apply the crop", _CROP_GROUP, _CROP, "apply",
             80, GGAZE_KEY_OP_TOOL_APPLY),
   _TOOL_ROW(GDK_KEY_KP_Enter, 0, "Apply the crop", _CROP_GROUP, _CROP, NULL,
             81, GGAZE_KEY_OP_TOOL_APPLY),
   _TOOL_ROW(GDK_KEY_Escape, 0, "Cancel (restore what the tool started from)",
             _CROP_GROUP, _CROP, "cancel", 90, GGAZE_KEY_OP_TOOL_CANCEL),
   /* Straighten tool: modal like the crop tool. */
   _TOOL_ROW(GDK_KEY_h, 0, "Nudge ½° counter-clockwise", _STR_GROUP, _STR,
             "nudge ½°", 10, GGAZE_KEY_OP_STRAIGHTEN_CCW),
   _TOOL_ROW(GDK_KEY_minus, 0, "Nudge ½° counter-clockwise", _STR_GROUP, _STR,
             "nudge ½°", 12, GGAZE_KEY_OP_STRAIGHTEN_CCW),
   _TOOL_ROW(GDK_KEY_underscore, 0, "Nudge ½° counter-clockwise", _STR_GROUP,
             _STR, NULL, 14, GGAZE_KEY_OP_STRAIGHTEN_CCW),
   _TOOL_ROW(GDK_KEY_l, 0, "Nudge ½° clockwise", _STR_GROUP, _STR, "nudge ½°",
             11, GGAZE_KEY_OP_STRAIGHTEN_CW),
   _TOOL_ROW(GDK_KEY_plus, 0, "Nudge ½° clockwise", _STR_GROUP, _STR,
             "nudge ½°", 13, GGAZE_KEY_OP_STRAIGHTEN_CW),
   _TOOL_ROW(GDK_KEY_equal, 0, "Nudge ½° clockwise", _STR_GROUP, _STR, NULL, 15,
             GGAZE_KEY_OP_STRAIGHTEN_CW),
   _TOOL_ROW(GDK_KEY_a, 0, "Toggle the auto-crop of the rotated corners",
             _STR_GROUP, _STR, "auto-crop", 20,
             GGAZE_KEY_OP_STRAIGHTEN_AUTOCROP),
   _TOOL_ROW(GDK_KEY_Return, 0, "Apply the angle", _STR_GROUP, _STR, "apply",
             80, GGAZE_KEY_OP_TOOL_APPLY),
   _TOOL_ROW(GDK_KEY_KP_Enter, 0, "Apply the angle", _STR_GROUP, _STR, NULL, 81,
             GGAZE_KEY_OP_TOOL_APPLY),
   _TOOL_ROW(GDK_KEY_Escape, 0, "Cancel (back to the starting angle)",
             _STR_GROUP, _STR, "cancel", 90, GGAZE_KEY_OP_TOOL_CANCEL),
   /* Zoom: `0` is zoom only -- it no longer reverts edits (that is x). */
   {GDK_KEY_plus, 0, "win.zoom-in", "Zoom in (large) / bigger thumbnails",
    "Zoom", .c_label = "Zoom in"},
   {GDK_KEY_equal, 0, "win.zoom-in", "Zoom in (large) / bigger thumbnails",
    "Zoom"},
   {GDK_KEY_minus, 0, "win.zoom-out", "Zoom out (large) / smaller thumbnails",
    "Zoom", .c_label = "Zoom out"},
   {GDK_KEY_underscore, 0, "win.zoom-out",
    "Zoom out (large) / smaller thumbnails", "Zoom"},
   {GDK_KEY_plus, GDK_CONTROL_MASK, "win.zoom-in",
    "Zoom in (large) / bigger thumbnails", "Zoom"},
   {GDK_KEY_equal, GDK_CONTROL_MASK, "win.zoom-in",
    "Zoom in (large) / bigger thumbnails", "Zoom"},
   {GDK_KEY_KP_Add, 0, "win.zoom-in", "Zoom in (large) / bigger thumbnails",
    "Zoom"},
   {GDK_KEY_KP_Subtract, 0, "win.zoom-out",
    "Zoom out (large) / smaller thumbnails", "Zoom"},
   {GDK_KEY_KP_0, 0, "win.zoom-reset",
    "Toggle fit / 100% (large), reset thumbnail size (grid)", "Zoom"},
   {GDK_KEY_minus, GDK_CONTROL_MASK, "win.zoom-out",
    "Zoom out (large) / smaller thumbnails", "Zoom"},
   {GDK_KEY_0, 0, "win.zoom-reset",
    "Toggle fit / 100% (large), reset thumbnail size (grid)", "Zoom",
    .c_label = "Fit / 100%"},
   {GDK_KEY_0, GDK_CONTROL_MASK, "win.zoom-reset",
    "Toggle fit / 100% (large), reset thumbnail size (grid)", "Zoom"},
   /* Keys local to a search field, a menu or a dialog. */
   {GDK_KEY_F10, 0, NULL,
    "Right-click for the main menu. The current selection stays active",
    "Mouse and touch"},
   {GDK_KEY_v, 0, NULL,
    "Middle-click to toggle a thumbnail mark or keep a Shift selection at its "
    "endpoint",
    "Mouse and touch"},
   {GDK_KEY_Return, 0, NULL, "Double-click a thumbnail to open it",
    "Mouse and touch"},
   {GDK_KEY_0, 0, NULL, "Double-click a photo for fit or 100%. Drag to pan",
    "Mouse and touch"},
   {GDK_KEY_f, 0, NULL, "Middle-click a large photo for fullscreen",
    "Mouse and touch"},
   {GDK_KEY_z, 0, NULL, "Click or drag to move the loupe", "Mouse and touch"},
   {GDK_KEY_plus, 0, NULL,
    "Wheel or pinch to zoom. Change wheel in Preferences", "Mouse and touch"},
   {GDK_KEY_i, 0, NULL, "Tap with two fingers for image information",
    "Mouse and touch"},
   {GDK_KEY_h, 0, NULL, "Swipe right for the previous photo",
    "Mouse and touch"},
   {GDK_KEY_l, 0, NULL, "Swipe left for the next photo", "Mouse and touch"},
#if GGAZE_HAVE_GEGL
   {GDK_KEY_space, 0, NULL, "Hold Original in the edit panel to compare",
    "Mouse and touch"},
   {GDK_KEY_c, 0, NULL, "Drag the crop box or its edges. Click Apply or Cancel",
    "Mouse and touch"},
   {GDK_KEY_r, 0, NULL,
    "Drag along the horizon to straighten. Click Apply or Cancel",
    "Mouse and touch"},
#endif
   {GDK_KEY_j, 0, NULL, "Next row unless j is a listed hotkey",
    "Move, program and script choosers"},
   {GDK_KEY_k, 0, NULL, "Previous row unless k is a listed hotkey",
    "Move, program and script choosers"},
   {GDK_KEY_n, GDK_CONTROL_MASK, NULL, "Next row",
    "Move, program and script choosers"},
   {GDK_KEY_p, GDK_CONTROL_MASK, NULL, "Previous row",
    "Move, program and script choosers"},
   {GDK_KEY_Tab, 0, NULL, "Next row", "Move, program and script choosers"},
   {GDK_KEY_Tab, GDK_SHIFT_MASK, NULL, "Previous row",
    "Move, program and script choosers"},
   {GDK_KEY_Down, 0, NULL, "Next row", "Move, program and script choosers"},
   {GDK_KEY_Up, 0, NULL, "Previous row", "Move, program and script choosers"},
   {GDK_KEY_Return, 0, NULL, "Choose the focused row or click an entry",
    "Move, program and script choosers"},
   {GDK_KEY_space, 0, NULL, "Choose the focused row or click an entry",
    "Move, program and script choosers"},
   {GDK_KEY_Escape, 0, NULL, "Close the chooser without choosing",
    "Move, program and script choosers"},
   {GDK_KEY_n, GDK_CONTROL_MASK, NULL,
    "Scroll help down or focus the next menu result", "Help and menu search"},
   {GDK_KEY_p, GDK_CONTROL_MASK, NULL,
    "Scroll help up or focus the previous menu result", "Help and menu search"},
   {GDK_KEY_Down, 0, NULL, "Scroll help down or focus the next menu result",
    "Help and menu search"},
   {GDK_KEY_Up, 0, NULL, "Scroll help up or focus the previous menu result",
    "Help and menu search"},
   {GDK_KEY_j, 0, NULL, "Next action when a menu row has focus",
    "Help and menu search"},
   {GDK_KEY_k, 0, NULL, "Previous action when a menu row has focus",
    "Help and menu search"},
   {GDK_KEY_Return, 0, NULL, "Run the focused menu action",
    "Help and menu search"},
   {GDK_KEY_Escape, 0, NULL, "Close keyboard help or the menu",
    "Help and menu search"},
   {GDK_KEY_plus, GDK_CONTROL_MASK, NULL, "Increase text size",
    "Help and menu search"},
   {GDK_KEY_minus, GDK_CONTROL_MASK, NULL, "Decrease text size",
    "Help and menu search"},
   {GDK_KEY_0, GDK_CONTROL_MASK, NULL, "Reset text size",
    "Help and menu search"},
#if GGAZE_HAVE_GEGL
   {GDK_KEY_s, GDK_ALT_MASK, NULL, "Save over the original and continue",
    "Unsaved edits"},
   {GDK_KEY_a, GDK_ALT_MASK, NULL, "Save As a new file and continue",
    "Unsaved edits"},
   {GDK_KEY_d, GDK_ALT_MASK, NULL, "Discard edits and continue",
    "Unsaved edits"},
   {GDK_KEY_c, GDK_ALT_MASK, NULL, "Cancel and keep editing", "Unsaved edits"},
#endif
   {GDK_KEY_d, GDK_ALT_MASK, NULL, "Confirm permanent delete", "Confirmations"},
   {GDK_KEY_e, GDK_ALT_MASK, NULL, "Confirm empty trash", "Confirmations"},
   {GDK_KEY_c, GDK_ALT_MASK, NULL, "Cancel delete or empty trash",
    "Confirmations"},
   {GDK_KEY_w, GDK_ALT_MASK, NULL, "Open the website", "About ggaze (F2)"},
   {GDK_KEY_l, GDK_ALT_MASK, NULL, "Open the license", "About ggaze (F2)"},
   {GDK_KEY_Escape, 0, NULL, "Close About", "About ggaze (F2)"},
   {GDK_KEY_1, GDK_CONTROL_MASK, NULL, "General settings", "Preferences"},
   {GDK_KEY_2, GDK_CONTROL_MASK, NULL, "Commands and lists", "Preferences"},
   {GDK_KEY_Tab, 0, NULL, "Focus the next setting or list entry",
    "Preferences"},
   {GDK_KEY_space, 0, NULL, "Toggle the focused switch", "Preferences"},
   {GDK_KEY_Return, 0, NULL, "Open a list of choices", "Preferences"},
   {GDK_KEY_Down, 0, NULL, "Adjust thumbnail size or slideshow delay",
    "Preferences"},
   {GDK_KEY_Up, 0, NULL, "Adjust thumbnail size or slideshow delay",
    "Preferences"},
   {GDK_KEY_1, GDK_ALT_MASK, NULL, "Add a move destination in Commands",
    "Preferences"},
   {GDK_KEY_2, GDK_ALT_MASK, NULL, "Add an external program in Commands",
    "Preferences"},
   {GDK_KEY_3, GDK_ALT_MASK, NULL, "Add a shell script in Commands",
    "Preferences"},
#if GGAZE_HAVE_GEGL
   {GDK_KEY_4, GDK_ALT_MASK, NULL, "Add an edit preset in Commands",
    "Preferences"},
   {GDK_KEY_g, GDK_ALT_MASK, NULL, "Focus the GEGL graph field", "Preferences"},
#endif
   {GDK_KEY_e, GDK_ALT_MASK, NULL, "Edit the focused list entry",
    "Preferences"},
   {GDK_KEY_k, GDK_ALT_MASK, NULL, "Move the focused entry up", "Preferences"},
   {GDK_KEY_j, GDK_ALT_MASK, NULL, "Move the focused entry down",
    "Preferences"},
   {GDK_KEY_r, GDK_ALT_MASK, NULL, "Remove the focused entry", "Preferences"},
   {GDK_KEY_n, GDK_ALT_MASK, NULL, "Focus the name field", "Preferences"},
   {GDK_KEY_f, GDK_ALT_MASK, NULL, "Focus the folder field", "Preferences"},
   {GDK_KEY_c, GDK_ALT_MASK, NULL, "Focus the program command field",
    "Preferences"},
   {GDK_KEY_s, GDK_ALT_MASK, NULL, "Focus the shell command field",
    "Preferences"},
   {GDK_KEY_Return, 0, NULL, "Save or add the entry", "Preferences"},
   {GDK_KEY_Escape, 0, NULL, "Cancel the form or close Preferences",
    "Preferences"},
   /* General: what belongs to no one view or feature. These rows sat under
    * "View" (Preferences), "Selection (marks)" (Esc) and "Files" (Backspace,
    * Quit), where nobody looks for them; the group comes last in the help
    * because groups appear in the order of their first row. */
   /* Esc never discards an edit: it closes the panel and keeps the
    * preview (x reverts; the gate asks on navigate / quit). */
   {GDK_KEY_Escape, 0, "win.back",
    "Back one step without quitting (loupe, slideshow, tool, panel, "
    "filename filter, marked only, marks, grid or parent folder)",
    "General", _PANEL_HINT(SHORTCUTS_HINT_CLOSE, 91),
    .c_label = "Back one step"},
   {GDK_KEY_BackSpace, 0, "win.parent-folder",
    "Close loupe / stop slideshow / cancel tool / close panel / "
    "back to grid (keeps marks) / parent folder (grid)",
    "General", .c_label = "Back / parent folder"},
   {GDK_KEY_Up, GDK_ALT_MASK, "win.parent-folder",
    "Close loupe / stop slideshow / cancel tool / close panel / "
    "back to grid (keeps marks) / parent folder (grid)",
    "General"},
#define _PREF_TITLE                                                            \
   "Preferences → Commands for relative move destinations (./Keep)"
   {GDK_KEY_comma, 0, "win.preferences", _PREF_TITLE, "General",
    .c_label = "Preferences"},
   {GDK_KEY_comma, GDK_CONTROL_MASK, "win.preferences", _PREF_TITLE, "General"},
   {GDK_KEY_q, 0, "win.quit", "Quit", "General"},
   {GDK_KEY_F3, 0, "win.toggle-hints",
    "Show or hide keyboard hints and shortcut badges", "General",
    .c_label = "Toggle keyboard hints"},
   {GDK_KEY_F2, 0, "win.about", "About ggaze", "General"},
#define _HELP_TITLE                                                            \
   "Help for keyboard shortcuts, mouse controls and dialog keys"
   {GDK_KEY_question, 0, "win.shortcuts", _HELP_TITLE, "General",
    .c_label = "Help · Keyboard shortcuts and mouse"},
   {GDK_KEY_F1, 0, "win.shortcuts", _HELP_TITLE, "General"},
};
#pragma GCC diagnostic pop

void
shortcuts_foreach_global(ShortcutsBindingFn fn, gpointer p_data) {
   g_return_if_fail(fn != NULL);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      if (SHORTCUTS[u_i].c_action == NULL || SHORTCUTS[u_i].u_scope != 0) {
         continue; /* help-only (hold-Space), or a mode's key (edit-mode.c) */
      }
      fn(SHORTCUTS[u_i].c_action, SHORTCUTS[u_i].u_keyval,
         SHORTCUTS[u_i].e_mods, p_data);
   }
}

/* shortcuts_foreach_global callback: bind one row on the controller. */
static void
_bind_cb(const char *c_action, guint u_keyval, GdkModifierType e_mods,
         gpointer p_data) {
   GtkShortcut *p_s = gtk_shortcut_new(
      GTK_SHORTCUT_TRIGGER(gtk_keyval_trigger_new(u_keyval, e_mods)),
      gtk_named_action_new(c_action));
   gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(p_data), p_s);
}

void
shortcuts_install(GtkWidget *p_widget) {
   g_return_if_fail(GTK_IS_WIDGET(p_widget));
   GtkEventController *p_ctrl = gtk_shortcut_controller_new();
   /* GLOBAL scope: the viewer installs its own GtkEventControllerKey that
    * consumes key events before a MANAGED-scope window controller would see
    * them. GLOBAL-scope shortcuts are consulted for every key event at the
    * toplevel, so the win.* bindings fire regardless of which child has
    * focus. The name-filter prompt (`/`, a GtkSearchEntry) takes this
    * controller off the window while it holds the keyboard: bare letter
    * shortcuts (h/l/g/o/d/u/t/f/i/...) would otherwise eat the query.
    * Preferences text is a separate window, so it never sees this
    * controller. */
   gtk_shortcut_controller_set_scope(GTK_SHORTCUT_CONTROLLER(p_ctrl),
                                     GTK_SHORTCUT_SCOPE_GLOBAL);
   shortcuts_foreach_global(_bind_cb, p_ctrl);
   gtk_widget_add_controller(p_widget, GTK_EVENT_CONTROLLER(p_ctrl));
}

const char *
shortcuts_title_for_action(const char *c_action) {
   g_return_val_if_fail(c_action != NULL, NULL);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      if (g_strcmp0(SHORTCUTS[u_i].c_action, c_action) == 0) {
         return (SHORTCUTS[u_i].c_title);
      }
   }
   return (NULL);
}

const char *
shortcuts_label_for_action(const char *c_action) {
   g_return_val_if_fail(c_action != NULL, NULL);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      if (g_strcmp0(SHORTCUTS[u_i].c_action, c_action) == 0 &&
          SHORTCUTS[u_i].c_label != NULL) {
         return (SHORTCUTS[u_i].c_label);
      }
   }
   return (shortcuts_title_for_action(c_action));
}

/* TRUE iff c_label is already one of the " / "-joined labels in c_list. */
static gboolean
_keys_list_has(const char *c_list, const char *c_label) {
   char   **a_parts = g_strsplit(c_list, " / ", -1);
   gboolean b_has   = g_strv_contains((const char *const *)a_parts, c_label);
   g_strfreev(a_parts);
   return (b_has);
}

/* A tool or the edit panel can claim an otherwise global key. Keep the
 * menu and header in sync with what pressing it would actually do. */
static gboolean
_active_key(const ShortcutEntry *p_row, GgazeKeyMode e_mode) {
   if (p_row->u_scope != 0) {
      return ((p_row->u_scope & GGAZE_KEY_MODE_BIT(e_mode)) != 0);
   }
   if (e_mode == GGAZE_KEY_MODE_NONE) {
      return (TRUE);
   }
   if ((e_mode == GGAZE_KEY_MODE_CROP || e_mode == GGAZE_KEY_MODE_STRAIGHTEN) &&
       g_str_equal(p_row->c_action, "win.undo")) {
      return (FALSE);
   }
   return (shortcuts_mode_action(e_mode, p_row->u_keyval, p_row->e_mods) ==
              NULL &&
           (p_row->u_keyval == GDK_KEY_Escape ||
            shortcuts_mode_op(e_mode, p_row->u_keyval, p_row->e_mods) ==
               GGAZE_KEY_OP_NONE));
}

static char *
_action_keys(const char *c_action, gboolean b_live, GgazeKeyMode e_mode) {
   g_return_val_if_fail(c_action != NULL, NULL);
   GString *p_out = g_string_new(NULL);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      if (g_strcmp0(SHORTCUTS[u_i].c_action, c_action) != 0) {
         continue;
      }
      if (b_live && !_active_key(&SHORTCUTS[u_i], e_mode)) {
         continue;
      }
      /* The notation of the hint bar and the status lines ("d",
       * "Shift+d", "Ctrl+s"), not GTK's accelerator labels: those print
       * every letter as a capital, so the menu read "Trash (D / Delete)"
       * and "Delete permanently (Shift+D)" next to a README and toasts
       * that call the same two keys d and D. */
      char *c_label =
         shortcuts_key_label(SHORTCUTS[u_i].u_keyval, SHORTCUTS[u_i].e_mods);
      if (!_keys_list_has(p_out->str, c_label)) { /* Enter and keypad Enter */
         if (p_out->len > 0) {
            g_string_append(p_out, " / ");
         }
         g_string_append(p_out, c_label);
      }
      g_free(c_label);
   }
   if (p_out->len == 0) {
      g_string_free(p_out, TRUE);
      return (NULL);
   }
   return (g_string_free(p_out, FALSE));
}

char *
shortcuts_keys_for_action(const char *c_action) {
   return (_action_keys(c_action, FALSE, GGAZE_KEY_MODE_NONE));
}

char *
shortcuts_live_keys(const char *c_action, GgazeKeyMode e_mode) {
   return (_action_keys(c_action, TRUE, e_mode));
}

char *
shortcuts_tooltip_for_action(const char *c_action) {
   const char *c_title = shortcuts_title_for_action(c_action);
   char       *c_keys  = shortcuts_keys_for_action(c_action);
   if (c_title == NULL) {
      return (c_keys);
   }
   char *c_tip = c_keys != NULL ? g_strdup_printf("%s (%s)", c_title, c_keys)
                                : g_strdup(c_title);
   g_free(c_keys);
   return (c_tip);
}

/* --- key modes: matching ------------------------------------------------- */

/* The modifiers a row and a key press are compared on. Shift is handled
 * apart (_shift_matches); Caps Lock (_unlocked_keyval), NumLock and the
 * pointer buttons never count. */
#define _CHORD_MASK (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)

/* TRUE iff u_keyval is a letter (it has two cases). */
static gboolean
_is_letter(guint u_keyval) {
   guint u_lower = gdk_keyval_to_lower(u_keyval);
   return (gdk_keyval_to_upper(u_lower) != u_lower);
}

/* TRUE iff the letter u_keyval is shifted: by the modifier, or by arriving
 * upper-cased (what a real Shift+h press delivers). */
static gboolean
_letter_shifted(guint u_keyval, GdkModifierType e_mods) {
   return ((e_mods & GDK_SHIFT_MASK) != 0 ||
           u_keyval != gdk_keyval_to_lower(u_keyval));
}

/* Shift is compared for letters, where it is the difference between `h`
 * (move) and `Shift+h` (grow) whether the keyval arrives upper-cased (`H`,
 * a real key press) or with the modifier (`h` + Shift). For a key that
 * prints something else (`+`, `?`) the layout decides what Shift produces,
 * so it is part of the keyval and the state's Shift bit says nothing more.
 * For a key that prints nothing (the arrows, Enter, Esc) Shift does not
 * change the keyval: there it counts only in the STRICT pass of _find_row,
 * which lets a mode's explicit Shift twin win (the global `Shift+Left`
 * pans where `Left` is the previous image); the lenient pass after it
 * ignores Shift, so a key with no twin keeps working when Shift is held
 * (`Shift+Enter` still applies a crop, `Shift+Esc` still cancels it). */
static gboolean
_shift_matches(const ShortcutEntry *p_row, guint u_keyval,
               GdkModifierType e_state, gboolean b_strict) {
   if (!_is_letter(u_keyval)) {
      return (!b_strict || g_unichar_isprint(gdk_keyval_to_unicode(u_keyval)) ||
              (p_row->e_mods & GDK_SHIFT_MASK) == (e_state & GDK_SHIFT_MASK));
   }
   return (_letter_shifted(u_keyval, e_state) ==
           _letter_shifted(p_row->u_keyval, p_row->e_mods));
}

/* TRUE iff a press of u_keyval with e_state is p_row's key. */
static gboolean
_row_matches(const ShortcutEntry *p_row, guint u_keyval,
             GdkModifierType e_state, gboolean b_strict) {
   if (gdk_keyval_to_lower(p_row->u_keyval) != gdk_keyval_to_lower(u_keyval)) {
      return (FALSE);
   }
   if ((p_row->e_mods & _CHORD_MASK) != (e_state & _CHORD_MASK)) {
      return (FALSE);
   }
   return (_shift_matches(p_row, u_keyval, e_state, b_strict));
}

/* Caps Lock without Shift delivers a letter upper-cased (`H` + Lock for a
 * plain `h` press), which _letter_shifted would read as Shift+h: the crop
 * tool's `h` grew the rectangle instead of moving it, and its `a` fell
 * through to the global `a` and closed the panel under the tool. Such a
 * press is the unshifted letter, so match its lower case. Shift with Caps
 * Lock is still Shift (the modifier says so, whatever case the keyval
 * arrives in), and the Lock bit itself never counts (_CHORD_MASK). */
static guint
_unlocked_keyval(guint u_keyval, GdkModifierType e_state) {
   if ((e_state & GDK_LOCK_MASK) != 0 && (e_state & GDK_SHIFT_MASK) == 0) {
      return (gdk_keyval_to_lower(u_keyval));
   }
   return (u_keyval);
}

/* The first row scoped to e_mode (0: a global row) that u_keyval + e_state
 * matches -- Shift compared strictly or leniently (_shift_matches) -- and
 * that has an action (b_action) or an op (!b_action). */
static const ShortcutEntry *
_scan_rows(GgazeKeyMode e_mode, gboolean b_action, guint u_keyval,
           GdkModifierType e_state, gboolean b_strict) {
   guint u_bit = e_mode == GGAZE_KEY_MODE_NONE ? 0 : GGAZE_KEY_MODE_BIT(e_mode);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      const ShortcutEntry *p_row = &SHORTCUTS[u_i];
      gboolean             b_scoped =
         u_bit == 0 ? p_row->u_scope == 0 : (p_row->u_scope & u_bit) != 0;
      gboolean b_has =
         b_action ? p_row->c_action != NULL : p_row->e_op != GGAZE_KEY_OP_NONE;
      if (b_scoped && b_has &&
          _row_matches(p_row, u_keyval, e_state, b_strict)) {
         return (p_row);
      }
   }
   return (NULL);
}

/* The row of e_mode that u_keyval + e_state is: an exact match first (a
 * key that prints nothing matches its Shift twin when the mode has one),
 * then one that ignores Shift on such a key (no twin: Shift is noise). */
static const ShortcutEntry *
_find_row(GgazeKeyMode e_mode, gboolean b_action, guint u_keyval,
          GdkModifierType e_state) {
   u_keyval = _unlocked_keyval(u_keyval, e_state);
   const ShortcutEntry *p_row =
      _scan_rows(e_mode, b_action, u_keyval, e_state, TRUE);
   return (p_row != NULL
              ? p_row
              : _scan_rows(e_mode, b_action, u_keyval, e_state, FALSE));
}

const char *
shortcuts_mode_action(GgazeKeyMode e_mode, guint u_keyval,
                      GdkModifierType e_state) {
   if (e_mode == GGAZE_KEY_MODE_NONE) {
      return (NULL); /* a global key is the shortcut controller's */
   }
   const ShortcutEntry *p_row = _find_row(e_mode, TRUE, u_keyval, e_state);
   return (p_row != NULL ? p_row->c_action : NULL);
}

GgazeKeyOp
shortcuts_mode_op(GgazeKeyMode e_mode, guint u_keyval,
                  GdkModifierType e_state) {
   if (e_mode == GGAZE_KEY_MODE_NONE) {
      return (GGAZE_KEY_OP_NONE);
   }
   const ShortcutEntry *p_row = _find_row(e_mode, FALSE, u_keyval, e_state);
   return (p_row != NULL ? p_row->e_op : GGAZE_KEY_OP_NONE);
}

guint
shortcuts_tool_key(GgazeKeyMode e_mode, GgazeKeyOp e_op) {
   if ((e_mode != GGAZE_KEY_MODE_CROP && e_mode != GGAZE_KEY_MODE_STRAIGHTEN) ||
       e_op == GGAZE_KEY_OP_NONE) {
      return (0);
   }
   for (gsize u = 0; u < G_N_ELEMENTS(SHORTCUTS); u++) {
      const ShortcutEntry *p_row = &SHORTCUTS[u];
      if (p_row->e_op == e_op && p_row->e_mods == 0 &&
          (p_row->u_scope & GGAZE_KEY_MODE_BIT(e_mode)) != 0) {
         return (p_row->u_keyval);
      }
   }
   return (0);
}

const char *
shortcuts_global_action(guint u_keyval, GdkModifierType e_state) {
   const ShortcutEntry *p_row =
      _find_row(GGAZE_KEY_MODE_NONE, TRUE, u_keyval, e_state);
   return (p_row != NULL ? p_row->c_action : NULL);
}

/* --- key modes: labels and hint bars ------------------------------------- */

/* The modifier prefix ("Ctrl+", "Shift+", ...) of a key as the hint bar
 * prints it, appended to p_out. A letter's Shift may be carried by its
 * upper-case keyval alone. */
static void
_append_mods(GString *p_out, guint u_keyval, GdkModifierType e_mods) {
   if ((e_mods & GDK_CONTROL_MASK) != 0) {
      g_string_append(p_out, "Ctrl+");
   }
   if ((e_mods & GDK_ALT_MASK) != 0) {
      g_string_append(p_out, "Alt+");
   }
   if ((e_mods & GDK_SHIFT_MASK) != 0 ||
       (_is_letter(u_keyval) && gdk_keyval_to_lower(u_keyval) != u_keyval)) {
      g_string_append(p_out, "Shift+");
   }
}

/* The key itself without modifiers, appended to p_out: a letter in lower
 * case, the few named keys by the name on the keycap, anything printable
 * as its character, the rest by its keysym name. */
static void
_append_key(GString *p_out, guint u_keyval) {
   switch (u_keyval) {
   case GDK_KEY_Return:
   case GDK_KEY_KP_Enter:
      g_string_append(p_out, "Enter");
      return;
   case GDK_KEY_Escape:
      g_string_append(p_out, "Esc");
      return;
   case GDK_KEY_space:
      g_string_append(p_out, "Space");
      return;
   case GDK_KEY_BackSpace:
      g_string_append(p_out, "Backspace");
      return;
   case GDK_KEY_KP_Add:
      g_string_append(p_out, "keypad +");
      return;
   case GDK_KEY_KP_Subtract:
      g_string_append(p_out, "keypad -");
      return;
   case GDK_KEY_KP_0:
      g_string_append(p_out, "keypad 0");
      return;
   case GDK_KEY_Page_Up:
      g_string_append(p_out, "PgUp");
      return;
   case GDK_KEY_Page_Down:
      g_string_append(p_out, "PgDn");
      return;
   default:
      break;
   }
   gunichar u_ch = gdk_keyval_to_unicode(gdk_keyval_to_lower(u_keyval));
   if (u_ch > 0x20 && g_unichar_isprint(u_ch)) {
      g_string_append_unichar(p_out, u_ch);
   } else {
      const char *c_name = gdk_keyval_name(u_keyval);
      g_string_append(p_out, c_name != NULL ? c_name : "?");
   }
}

char *
shortcuts_key_label(guint u_keyval, GdkModifierType e_mods) {
   GString *p_out = g_string_new(NULL);
   _append_mods(p_out, u_keyval, e_mods);
   _append_key(p_out, u_keyval);
   return (g_string_free(p_out, FALSE));
}

/* TRUE iff the rows are three or more plain digit keys in ascending steps
 * of one -- printed as a range ("1–8") rather than eight keys. */
static gboolean
_is_digit_run(const GPtrArray *p_rows) {
   if (p_rows->len < 3) {
      return (FALSE);
   }
   const ShortcutEntry *p_first = g_ptr_array_index((GPtrArray *)p_rows, 0);
   for (guint u = 0; u < p_rows->len; u++) {
      const ShortcutEntry *p_row = g_ptr_array_index((GPtrArray *)p_rows, u);
      if (p_row->e_mods != 0 || p_row->u_keyval < GDK_KEY_0 ||
          p_row->u_keyval > GDK_KEY_9 ||
          p_row->u_keyval != p_first->u_keyval + u) {
         return (FALSE);
      }
   }
   return (TRUE);
}

/* The merged keys of one hint segment: a digit run as a range, keys that
 * share their modifiers with the prefix said once ("Shift+h/j/k/l"),
 * anything else "/"-joined in full ("a/Esc"). Caller frees. */
static char *
_join_keys(const GPtrArray *p_rows) {
   GString *p_out = g_string_new(NULL);
   if (_is_digit_run(p_rows)) {
      const ShortcutEntry *p_a = g_ptr_array_index((GPtrArray *)p_rows, 0);
      const ShortcutEntry *p_z =
         g_ptr_array_index((GPtrArray *)p_rows, p_rows->len - 1);
      g_string_append_printf(p_out, "%c–%c", (char)p_a->u_keyval,
                             (char)p_z->u_keyval);
      return (g_string_free(p_out, FALSE));
   }
   char *c_prefix = NULL;
   for (guint u = 0; u < p_rows->len; u++) {
      const ShortcutEntry *p_row = g_ptr_array_index((GPtrArray *)p_rows, u);
      GString             *p_mod = g_string_new(NULL);
      _append_mods(p_mod, p_row->u_keyval, p_row->e_mods);
      if (u == 0) {
         c_prefix = g_strdup(p_mod->str);
         g_string_append(p_out, p_mod->str);
      } else {
         g_string_append_c(p_out, '/');
         if (g_strcmp0(c_prefix, p_mod->str) != 0) {
            g_string_append(p_out, p_mod->str);
         }
      }
      _append_key(p_out, p_row->u_keyval);
      g_string_free(p_mod, TRUE);
   }
   g_free(c_prefix);
   return (g_string_free(p_out, FALSE));
}

/* Hint order: by rank, then by position in the table (the rows are one
 * static array, so their addresses are table order). */
static gint
_by_rank(gconstpointer p_a, gconstpointer p_b) {
   const ShortcutEntry *p_ra = *(const ShortcutEntry *const *)p_a;
   const ShortcutEntry *p_rb = *(const ShortcutEntry *const *)p_b;
   if (p_ra->u_rank != p_rb->u_rank) {
      return (p_ra->u_rank < p_rb->u_rank ? -1 : 1);
   }
   return (p_ra < p_rb ? -1 : (p_ra > p_rb ? 1 : 0));
}

/* The rows a hint bar lists for e_mode -- only those under c_hint when it
 * is non-NULL, only those of c_action when that is, and only the preset
 * digits of presets that exist (u_n_presets; G_MAXUINT: all) -- in hint
 * order. */
static GPtrArray *
_hint_rows(GgazeKeyMode e_mode, const char *c_hint, const char *c_action,
           guint u_n_presets) {
   GPtrArray *p_rows = g_ptr_array_new();
   guint      u_bit =
      e_mode == GGAZE_KEY_MODE_NONE ? ~0u : GGAZE_KEY_MODE_BIT(e_mode);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      const ShortcutEntry *p_row = &SHORTCUTS[u_i];
      if ((p_row->u_hints & u_bit) == 0 || p_row->c_hint == NULL ||
          p_row->u_preset > u_n_presets ||
          (c_hint != NULL && g_strcmp0(p_row->c_hint, c_hint) != 0) ||
          (c_action != NULL && g_strcmp0(p_row->c_action, c_action) != 0)) {
         continue;
      }
      g_ptr_array_add(p_rows, (gpointer)p_row);
   }
   g_ptr_array_sort(p_rows, _by_rank);
   return (p_rows);
}

/* The merged keys of p_rows, or NULL when there are none. Frees p_rows. */
static char *
_keys_of(GPtrArray *p_rows) {
   char *c_keys = p_rows->len > 0 ? _join_keys(p_rows) : NULL;
   g_ptr_array_unref(p_rows);
   return (c_keys);
}

char *
shortcuts_hint_keys_for_action(const char *c_action) {
   g_return_val_if_fail(c_action != NULL, NULL);
   return (
      _keys_of(_hint_rows(GGAZE_KEY_MODE_NONE, NULL, c_action, G_MAXUINT)));
}

char *
shortcuts_hint_keys(GgazeKeyMode e_mode, const char *c_hint) {
   g_return_val_if_fail(c_hint != NULL, NULL);
   if (e_mode == GGAZE_KEY_MODE_NONE) {
      return (NULL);
   }
   return (_keys_of(_hint_rows(e_mode, c_hint, NULL, G_MAXUINT)));
}

/* A segment's label: the rows' c_hint -- but one preset digit alone ("1")
 * is "preset", not "presets". */
static const char *
_segment_label(const GPtrArray *p_seg) {
   const ShortcutEntry *p_first = g_ptr_array_index((GPtrArray *)p_seg, 0);
   if (p_first->u_preset != 0 && p_seg->len == 1) {
      return ("preset");
   }
   return (p_first->c_hint);
}

/* Append one "keys label" segment (keys in bold when b_markup). */
static void
_append_segment(GString *p_out, const GPtrArray *p_seg, gboolean b_markup) {
   const char *c_label = _segment_label(p_seg);
   char       *c_keys  = _join_keys(p_seg);
   if (p_out->len > 0) {
      g_string_append(p_out, "  ·  ");
   }
   if (b_markup) {
      char *c_k = g_markup_escape_text(c_keys, -1);
      char *c_l = g_markup_escape_text(c_label, -1);
      g_string_append_printf(p_out, "<b>%s</b>\u00a0%s", c_k, c_l);
      g_free(c_k);
      g_free(c_l);
   } else {
      g_string_append_printf(p_out, "%s\u00a0%s", c_keys, c_label);
   }
   g_free(c_keys);
}

char *
shortcuts_hint_for_mode(GgazeKeyMode e_mode, guint u_n_presets,
                        gboolean b_markup) {
   if (e_mode == GGAZE_KEY_MODE_NONE) {
      return (NULL);
   }
   GPtrArray *p_rows = _hint_rows(e_mode, NULL, NULL, u_n_presets);
   GString   *p_out  = g_string_new(NULL);
   GPtrArray *p_seg  = g_ptr_array_new();
   for (guint u = 0; u < p_rows->len; u++) {
      const ShortcutEntry *p_row = g_ptr_array_index(p_rows, u);
      const ShortcutEntry *p_seg0 =
         p_seg->len > 0 ? g_ptr_array_index(p_seg, 0) : NULL;
      if (p_seg0 != NULL && g_strcmp0(p_seg0->c_hint, p_row->c_hint) != 0) {
         _append_segment(p_out, p_seg, b_markup); /* the next label starts */
         g_ptr_array_set_size(p_seg, 0);
      }
      g_ptr_array_add(p_seg, (gpointer)p_row);
   }
   if (p_seg->len > 0) {
      _append_segment(p_out, p_seg, b_markup);
   }
   g_ptr_array_unref(p_seg);
   g_ptr_array_unref(p_rows);
   return (g_string_free(p_out, FALSE));
}

const char *
shortcuts_mode_title(GgazeKeyMode e_mode) {
   switch (e_mode) {
   case GGAZE_KEY_MODE_VIDEO:
      return ("Video");
   case GGAZE_KEY_MODE_PANEL:
      return ("Edit");
   case GGAZE_KEY_MODE_CROP:
      return ("Crop");
   case GGAZE_KEY_MODE_STRAIGHTEN:
      return ("Straighten");
   default:
      return (NULL);
   }
}

/* --- merged rows shared by the help window and man page --- */
typedef struct {
   const char *c_title;
   GString    *p_accels; /* owned; joined key labels */
} HelpRow;

static HelpRow *
_help_row_new(const char *c_title, const char *c_first_accel) {
   HelpRow *p_row  = g_new(HelpRow, 1);
   p_row->c_title  = c_title;
   p_row->p_accels = g_string_new(c_first_accel);
   return (p_row);
}

static void
_help_row_free(HelpRow *p_row) {
   if (p_row != NULL) {
      g_string_free(p_row->p_accels, TRUE);
      g_free(p_row);
   }
}

/* FALSE for the help groups of a feature this build does not have: the
 * edit panel and its two tools need GEGL. Their keys stay bound in every
 * build (pressing one says why nothing happens), but three help groups of
 * keys that cannot work only buried the ones that do. */
static gboolean
_group_in_this_build(const char *c_group) {
#if GGAZE_HAVE_GEGL
   (void)c_group;
   return (TRUE);
#else
   return (g_strcmp0(c_group, "Edit panel") != 0 &&
           g_strcmp0(c_group, _CROP_GROUP) != 0 &&
           g_strcmp0(c_group, _STR_GROUP) != 0);
#endif
}

/* Return the ordered list of distinct help groups by first appearance in
 * SHORTCUTS[] (the table is grouped, so this is the display order). */
static GPtrArray *
_help_groups(void) {
   GPtrArray *p_groups = g_ptr_array_new_with_free_func(g_free);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      const char *c_g = SHORTCUTS[u_i].c_group;
      if (c_g == NULL || !_group_in_this_build(c_g)) {
         continue;
      }
      gboolean b_found = FALSE;
      for (guint u_j = 0; u_j < p_groups->len; u_j++) {
         if (g_strcmp0((const char *)g_ptr_array_index(p_groups, u_j), c_g) ==
             0) {
            b_found = TRUE;
            break;
         }
      }
      if (!b_found) {
         g_ptr_array_add(p_groups, g_strdup(c_g));
      }
   }
   return (p_groups);
}

/* Collect merged help rows for one group, preserving first-appearance order
 * and merging same-title entries (h+Left, 1..8, plus+equal, ...) into one row.
 */
static GPtrArray *
_help_rows_for_group(const char *c_group) {
   GPtrArray *p_rows =
      g_ptr_array_new_with_free_func((GDestroyNotify)_help_row_free);
   for (gsize u_i = 0; u_i < G_N_ELEMENTS(SHORTCUTS); u_i++) {
      if (SHORTCUTS[u_i].c_title == NULL ||
          g_strcmp0(SHORTCUTS[u_i].c_group, c_group) != 0) {
         continue;
      }
      /* One-keystroke rows are merged by title (h Left, 1..8, ...). */
      char *c_accel =
         shortcuts_key_label(SHORTCUTS[u_i].u_keyval, SHORTCUTS[u_i].e_mods);
      HelpRow *p_row = NULL;
      for (guint u_j = 0; u_j < p_rows->len; u_j++) {
         HelpRow *p_existing = (HelpRow *)g_ptr_array_index(p_rows, u_j);
         if (g_strcmp0(p_existing->c_title, SHORTCUTS[u_i].c_title) == 0) {
            p_row = p_existing;
            break;
         }
      }
      if (p_row == NULL) {
         p_row = _help_row_new(SHORTCUTS[u_i].c_title, c_accel);
         g_ptr_array_add(p_rows, p_row);
      } else if (!_keys_list_has(p_row->p_accels->str, c_accel)) {
         g_string_append(p_row->p_accels, " / ");
         g_string_append(p_row->p_accels, c_accel);
      }
      g_free(c_accel);
   }
   return (p_rows);
}

/* c_text with what roff would read as markup made literal: a backslash,
 * a hyphen (else typeset as a typographic one that cannot be searched or
 * pasted as the key it is), and a control character at the start. Caller
 * frees. */
static char *
_roff_escape(const char *c_text) {
   GString *p_out = g_string_new(NULL);
   if (c_text[0] == '.' || c_text[0] == '\'') {
      g_string_append(p_out, "\\&");
   }
   for (const char *c_p = c_text; *c_p != '\0'; c_p++) {
      if (*c_p == '\\') {
         g_string_append(p_out, "\\e");
      } else if (*c_p == '-') {
         g_string_append(p_out, "\\-");
      } else {
         g_string_append_c(p_out, *c_p);
      }
   }
   return (g_string_free(p_out, FALSE));
}

char *
shortcuts_dump_roff(void) {
   GString   *p_out    = g_string_new(NULL);
   GPtrArray *p_groups = _help_groups();
   for (guint u_g = 0; u_g < p_groups->len; u_g++) {
      const char *c_group = (const char *)g_ptr_array_index(p_groups, u_g);
      char       *c_head  = _roff_escape(c_group);
      g_string_append_printf(p_out, ".SS %s\n", c_head);
      g_free(c_head);
      GPtrArray *p_rows = _help_rows_for_group(c_group);
      for (guint u_r = 0; u_r < p_rows->len; u_r++) {
         HelpRow *p_row   = (HelpRow *)g_ptr_array_index(p_rows, u_r);
         char    *c_keys  = _roff_escape(p_row->p_accels->str);
         char    *c_title = _roff_escape(p_row->c_title);
         g_string_append_printf(p_out, ".TP\n.B %s\n%s\n", c_keys, c_title);
         g_free(c_title);
         g_free(c_keys);
      }
      g_ptr_array_unref(p_rows);
   }
   g_ptr_array_unref(p_groups);
   return (g_string_free(p_out, FALSE));
}

/* The styles are shared, but each help or menu owns its zoom level.
 * Relative sizes respect the user's theme and desktop text scaling. */
#define GGAZE_TEXT_MIN_STEP (-2)
#define GGAZE_TEXT_MAX_STEP 8

static void
_ensure_help_css(GtkWidget *p_root) {
   GdkDisplay *p_display = gtk_widget_get_display(p_root);
   if (g_object_get_data(G_OBJECT(p_display), "ggaze-help-css") != NULL) {
      return;
   }
   GtkCssProvider *p_css = gtk_css_provider_new();
   GString        *p_style =
      g_string_new(".ggaze-help-overlay { background: rgba(0,0,0,0.18); }"
                   ".ggaze-help-card { border-radius: 14px; "
                   "box-shadow: 0 6px 24px rgba(0,0,0,0.45); }");
   for (int i = GGAZE_TEXT_MIN_STEP; i <= GGAZE_TEXT_MAX_STEP; i++) {
      int i_percent = 100 + i * 10;
      g_string_append_printf(p_style, ".ggaze-text-%d { font-size: %d%%; }",
                             i_percent, i_percent);
   }
   gtk_css_provider_load_from_string(p_css, p_style->str);
   g_string_free(p_style, TRUE);
   gtk_style_context_add_provider_for_display(
      p_display, GTK_STYLE_PROVIDER(p_css),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   g_object_set_data_full(G_OBJECT(p_display), "ggaze-help-css", p_css,
                          g_object_unref);
}

gboolean
shortcuts_text_zoom_key(GtkWidget *p_root, guint u_key,
                        GdkModifierType e_mods) {
   if ((e_mods & (_CHORD_MASK | GDK_META_MASK)) != GDK_CONTROL_MASK) {
      return (FALSE);
   }
   int i_old =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(p_root), "ggaze-text-step"));
   int i_step;
   switch (u_key) {
   case GDK_KEY_plus:
   case GDK_KEY_equal:
   case GDK_KEY_KP_Add:
      i_step = MIN(i_old + 1, GGAZE_TEXT_MAX_STEP);
      break;
   case GDK_KEY_minus:
   case GDK_KEY_underscore:
   case GDK_KEY_KP_Subtract:
      i_step = MAX(i_old - 1, GGAZE_TEXT_MIN_STEP);
      break;
   case GDK_KEY_0:
   case GDK_KEY_KP_0:
      i_step = 0;
      break;
   default:
      return (FALSE);
   }
   _ensure_help_css(p_root);
   char c_class[32];
   g_snprintf(c_class, sizeof(c_class), "ggaze-text-%d", 100 + i_old * 10);
   gtk_widget_remove_css_class(p_root, c_class);
   g_snprintf(c_class, sizeof(c_class), "ggaze-text-%d", 100 + i_step * 10);
   gtk_widget_add_css_class(p_root, c_class);
   g_object_set_data(G_OBJECT(p_root), "ggaze-text-step",
                     GINT_TO_POINTER(i_step));
   return (TRUE);
}

/* Escape closes help even after tabbing away from the search field.
 * Ctrl+n/p and arrows scroll without taking focus away from the query. */
static gboolean
_help_key_cb(GtkEventControllerKey *p_ctrl, guint u_key, guint u_code,
             GdkModifierType e_mods, gpointer p_data) {
   (void)u_code;
   GtkWidget *p_root =
      gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(p_ctrl));
   if (u_key == GDK_KEY_Escape) {
      if (GTK_IS_WINDOW(p_root)) {
         gtk_window_close(GTK_WINDOW(p_root));
      } else {
         gtk_widget_activate_action(p_root, "win.shortcuts", NULL);
      }
      return (TRUE);
   }
   if (u_key == GDK_KEY_F3 && !(e_mods & _CHORD_MASK)) {
      hints_toggle();
      return (TRUE);
   }
   if (shortcuts_text_zoom_key(p_root, u_key, e_mods)) {
      return (TRUE);
   }
   /* Tabbing out would give the photo or grid keyboard focus behind the
    * card. Wrap at either end just as the modal help window does. */
   if (!GTK_IS_WINDOW(p_root) &&
       (u_key == GDK_KEY_Tab || u_key == GDK_KEY_ISO_Left_Tab)) {
      GtkDirectionType e_dir = (e_mods & GDK_SHIFT_MASK) != 0
                                  ? GTK_DIR_TAB_BACKWARD
                                  : GTK_DIR_TAB_FORWARD;
      if (!gtk_widget_child_focus(p_root, e_dir)) {
         gtk_root_set_focus(gtk_widget_get_root(p_root), NULL);
         gtk_widget_child_focus(p_root, e_dir);
      }
      return (TRUE);
   }
   gboolean b_ctrl = (e_mods & GDK_CONTROL_MASK) != 0;
   gboolean b_down = u_key == GDK_KEY_Down || (b_ctrl && u_key == GDK_KEY_n);
   if (!b_down && u_key != GDK_KEY_Up && !(b_ctrl && u_key == GDK_KEY_p)) {
      return (FALSE);
   }
   GtkAdjustment *p_adj  = gtk_scrolled_window_get_vadjustment(p_data);
   double         d_step = gtk_adjustment_get_step_increment(p_adj);
   gtk_adjustment_set_value(p_adj, gtk_adjustment_get_value(p_adj) +
                                      (b_down ? d_step : -d_step));
   return (TRUE);
}

static void
_zoom_clicked(GtkButton *p_button, gpointer p_root) {
   guint u_key =
      GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(p_button), "ggaze-zoom-key"));
   shortcuts_text_zoom_key(p_root, u_key, GDK_CONTROL_MASK);
}

static GtkWidget *
_help_toolbar(GtkWidget *p_root) {
   GtkWidget *p_bar   = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
   GtkWidget *p_title = gtk_label_new("Keyboard shortcuts");
   gtk_label_set_xalign(GTK_LABEL(p_title), 0);
   gtk_label_set_ellipsize(GTK_LABEL(p_title), PANGO_ELLIPSIZE_END);
   gtk_widget_set_hexpand(p_title, TRUE);
   gtk_widget_add_css_class(p_title, "heading");
   gtk_box_append(GTK_BOX(p_bar), p_title);
   GtkWidget *p_zoom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
   gtk_widget_add_css_class(p_zoom, "linked");
   gtk_box_append(GTK_BOX(p_bar), p_zoom);
   static const struct {
      const char *c_text;
      guint       u_key;
      const char *c_tip;
   } a_buttons[] = {{"−", GDK_KEY_minus, "Decrease text size (Ctrl+-)"},
                    {"Reset", GDK_KEY_0, "Reset text size (Ctrl+0)"},
                    {"+", GDK_KEY_plus, "Increase text size (Ctrl++)"}};
   for (guint u = 0; u < G_N_ELEMENTS(a_buttons); u++) {
      GtkWidget *p_btn = gtk_button_new_with_label(a_buttons[u].c_text);
      gtk_widget_set_tooltip_text(p_btn, a_buttons[u].c_tip);
      gtk_widget_set_focus_on_click(p_btn, FALSE);
      g_object_set_data(G_OBJECT(p_btn), "ggaze-zoom-key",
                        GUINT_TO_POINTER(a_buttons[u].u_key));
      g_signal_connect_object(p_btn, "clicked", G_CALLBACK(_zoom_clicked),
                              p_root, 0);
      gtk_box_append(GTK_BOX(p_zoom), p_btn);
   }
   if (!GTK_IS_WINDOW(p_root)) {
      GtkWidget *p_close = gtk_button_new_with_label("Close");
      gtk_actionable_set_action_name(GTK_ACTIONABLE(p_close), "win.shortcuts");
      gtk_widget_set_tooltip_text(p_close, "Close keyboard help (Esc)");
      gtk_box_append(GTK_BOX(p_bar), p_close);
   }
   return (p_bar);
}

static GtkWidget *
_help_contents(GtkWidget *p_root) {
   GtkWidget *p_sections = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
   /* Keep the overlay scrollbar clear of the rightmost key labels. */
   gtk_widget_set_margin_end(p_sections, 14);
   GPtrArray *p_groups = _help_groups();
   for (guint u_g = 0; u_g < p_groups->len; u_g++) {
      const char *c_group   = g_ptr_array_index(p_groups, u_g);
      GtkWidget  *p_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
      GtkWidget  *p_heading = gtk_label_new(c_group);
      gtk_widget_add_css_class(p_heading, "heading");
      gtk_label_set_xalign(GTK_LABEL(p_heading), 0);
      gtk_box_append(GTK_BOX(p_section), p_heading);
      GPtrArray *p_rows = _help_rows_for_group(c_group);
      for (guint u_r = 0; u_r < p_rows->len; u_r++) {
         HelpRow   *p_row  = g_ptr_array_index(p_rows, u_r);
         GtkWidget *p_item = search_list_row(c_group, p_row->c_title,
                                             p_row->p_accels->str, NULL);
         gtk_box_append(GTK_BOX(p_section), p_item);
      }
      g_ptr_array_unref(p_rows);
      gtk_box_append(GTK_BOX(p_sections), p_section);
   }
   g_ptr_array_unref(p_groups);
   GtkWidget *p_entry = gtk_search_entry_new();
   gtk_search_entry_set_placeholder_text(
      GTK_SEARCH_ENTRY(p_entry), "Search keys, mouse controls or sections");
   GtkWidget *p_list = search_list_new(p_entry, p_sections);
   gtk_box_prepend(GTK_BOX(p_list), _help_toolbar(p_root));
   gtk_widget_set_margin_top(p_list, 12);
   gtk_widget_set_margin_bottom(p_list, 12);
   gtk_widget_set_margin_start(p_list, 18);
   gtk_widget_set_margin_end(p_list, 18);
   g_signal_connect_swapped(p_entry, "map", G_CALLBACK(gtk_widget_grab_focus),
                            p_entry);
   GtkEventController *p_keys = gtk_event_controller_key_new();
   gtk_event_controller_set_propagation_phase(p_keys, GTK_PHASE_CAPTURE);
   g_signal_connect(p_keys, "key-pressed", G_CALLBACK(_help_key_cb),
                    gtk_widget_get_last_child(p_list));
   gtk_widget_add_controller(p_root, p_keys);
   return (p_list);
}

GtkWindow *
shortcuts_build_help(GtkWindow *p_parent) {
   GtkWindow *p_win = GTK_WINDOW(gtk_window_new());
   gtk_window_set_title(p_win, "ggaze — Keyboard shortcuts and mouse controls");
   gtk_window_set_default_size(p_win, 660, 580);
   gtk_window_set_modal(p_win, TRUE);
   gtk_window_set_transient_for(p_win, p_parent);
   gtk_window_set_destroy_with_parent(p_win, TRUE);
   gtk_window_set_child(p_win, _help_contents(GTK_WIDGET(p_win)));
   return (p_win);
}

/* Keep the card bounded on a large screen and leave the photo visible
 * around it. Use the actual allocation so narrow windows can shrink it. */
static gboolean
_help_position(GtkOverlay *p_overlay, GtkWidget *p_card, GdkRectangle *p_rect,
               gpointer p_data) {
   (void)p_card;
   (void)p_data;
   int i_width    = gtk_widget_get_width(GTK_WIDGET(p_overlay));
   int i_height   = gtk_widget_get_height(GTK_WIDGET(p_overlay));
   p_rect->width  = CLAMP(i_width - 48, 1, 760);
   p_rect->height = CLAMP(i_height - 48, 1, 660);
   p_rect->x      = (i_width - p_rect->width) / 2;
   p_rect->y      = (i_height - p_rect->height) / 2;
   return (TRUE);
}

GtkWidget *
shortcuts_build_help_overlay(void) {
   GtkWidget *p_root = gtk_overlay_new();
   _ensure_help_css(p_root);
   gtk_widget_add_css_class(p_root, "ggaze-help-overlay");
   GtkWidget *p_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   gtk_widget_add_css_class(p_card, "background");
   gtk_widget_add_css_class(p_card, "ggaze-help-card");
   gtk_box_append(GTK_BOX(p_card), _help_contents(p_root));
   gtk_overlay_add_overlay(GTK_OVERLAY(p_root), p_card);
   g_signal_connect(p_root, "get-child-position", G_CALLBACK(_help_position),
                    NULL);
   return (p_root);
}
