#ifndef GGAZE_INFO_OVERLAY_H
#define GGAZE_INFO_OVERLAY_H

/*:*
 * ggaze — info overlay + transient status line
 *
 * The one card floating over the grid/large stack: the EXIF/dimensions text
 * plus an RGB/luminance histogram of the displayed texture (`i`, both
 * gathered asynchronously in one GTask -- info.c for the metadata,
 * histogram.c for the binning -- so a big PNG/TIFF cannot freeze the UI)
 * and every transient status message ("Copied image", "Move to X failed:
 * ..."). It owns the card box (label + histogram plot), the auto-hide timer
 * and the in-flight request, so window.c only says "show status", "show info
 * for this file with this texture", "dismiss". Extracted from window.c
 * (SRP): the window was the only door into this logic and had grown a test
 * hook for the label because of it.
 *
 * The struct is reference counted internally: the async info request holds a
 * ref, so a window that closes mid-decode never leaves the completion
 * callback pointing at freed memory. info_overlay_dispose() (window dispose,
 * no widget touch afterwards) + info_overlay_delete() (window finalize) is the
 * lifecycle, mirroring save-gate/delete-confirm.
 *
 * Copyright (c) 2026 ggaze contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *:*/

#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>

G_BEGIN_DECLS

typedef struct InfoOverlay InfoOverlay;

/* Create the card (label + histogram plot) and add it as an overlay child of
 * p_overlay (top-left, hidden). The overlay widget is borrowed; it must
 * outlive the InfoOverlay's dispose. */
InfoOverlay *info_overlay_new(GtkOverlay *p_overlay);

/* Cancel the auto-hide timer and any in-flight info request, and stop
 * touching the label from now on (window dispose). */
void info_overlay_dispose(InfoOverlay *p_io);

/* Drop the owner's reference (window finalize, after dispose). */
void info_overlay_delete(InfoOverlay *p_io);

/* Show a transient status line. The auto-hide delay grows with the message
 * length (2 s for a short confirmation, up to 8 s for a long failure text)
 * so an error is readable before it disappears. It replaces a file card,
 * one still being gathered included: a card that landed a moment later
 * used to overwrite the status ("Cannot show ...", "Trashed ...") that
 * the user had not read yet. */
void info_overlay_show_status(InfoOverlay *p_io, const char *c_msg);

/* Show a message that describes what is on screen and so stays until that
 * changes: "Cannot show x.jpg: ..." over the cleared canvas. No auto-hide;
 * it goes with info_overlay_dismiss (navigation), is replaced by a status
 * line or a card, and info_overlay_clear_standing takes it down when the
 * picture did arrive after all (a reload). A failure used to be a status
 * line: a few seconds, then a blank view with no explanation. */
void info_overlay_show_standing(InfoOverlay *p_io, const char *c_msg);
void info_overlay_clear_standing(InfoOverlay *p_io);

/* Gather + show the EXIF/dimensions card for p_file, with a histogram of
 * p_tex when one is given. p_tex must be a texture of p_file's pixels (or
 * an enhance preview of them); the overlay cannot check that, so the caller
 * proves it -- window.c passes the displayed texture only when viewload's
 * cache entry for navigator.current (or the enhance override of it) IS the
 * displayed texture, and NULL otherwise (grid view, a decode still in
 * flight with the previous picture still up), which shows the card without
 * a plot rather than with another file's. Async; cancels any request still
 * in flight, last-write-wins. Stays up for 5 s. The texture is never binned
 * before `i` is pressed, so the plot can neither block the UI nor delay the
 * first paint of the picture. */
void info_overlay_show_for_file(InfoOverlay *p_io, GFile *p_file,
                                GdkTexture *p_tex);

/* `i` semantics: hide the card if it is showing for p_file, else show it. */
void info_overlay_toggle_for_file(InfoOverlay *p_io, GFile *p_file,
                                  GdkTexture *p_tex);

/* The displayed texture changed under the card: p_tex is the texture now on
 * screen, vouched for by the caller as the current file's exactly as for
 * show_for_file (hold-Space showing the original, a landed enhance preview,
 * a decode landing under a card opened while it was in flight), or NULL when
 * the screen shows nothing the card may plot. While a file card is up its
 * plot is cleared at once and p_tex re-binned asynchronously (a
 * histogram-only request under the same cancel / last-write-wins rules; the
 * auto-hide timer is not touched, the text does not change); while the
 * card's own gather is still in flight, that gather restarts with p_tex.
 * A status line and a hidden card ignore it, as does a repeat of the texture
 * already plotted. window.c calls this from its one texture choke point and
 * from its view switch (the grid shows no picture, so `t` under a card
 * passes NULL and `t` back passes the picture again), so "histogram of the
 * image on screen" holds for the card's whole lifetime. */
void info_overlay_texture_changed(InfoOverlay *p_io, GdkTexture *p_tex);

/* Hide the label, cancel the timer and any in-flight request (navigation:
 * the previous file's card must never outlive the file it describes). */
void info_overlay_dismiss(InfoOverlay *p_io);

/* TRUE iff a file card is on screen or on its way (its gather in flight):
 * what the owner asks before a navigation dismisses it, to bring the card
 * up again for the file it navigated to. A status line is no card. */
gboolean info_overlay_card_is_wanted(InfoOverlay *p_io);

/* The label widget (borrowed) -- tests assert on its visibility/text. Its
 * own visible flag follows the card's, so "is the card up" reads the same
 * way it did when the label WAS the card. */
GtkWidget *info_overlay_get_label(InfoOverlay *p_io);

/* The histogram plot (a GgazeHistogramView, borrowed): visible only while
 * the card shows a file that had a displayed texture. Tests assert on its
 * visibility and on ggaze_histogram_view_get_histogram(). */
GtkWidget *info_overlay_get_histogram(InfoOverlay *p_io);

G_END_DECLS

#endif /* GGAZE_INFO_OVERLAY_H */
