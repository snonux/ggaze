# 10. Repeating an edit and working in batches

[Contents](README.md) · [← Crop, straighten and rotate](09-framing.md) · [Camera RAW and JPEG pairs →](11-raw.md)

A group taken in the same light often wants the same adjustment. You
can try it on each picture and decide one at a time, or save
a whole selection in one go.

| What you want | Use | Where the settings come from |
|---|---|---|
| A preview on the next picture | `Shift+a` | Your last successful single-photo save with presets in this window |
| Enhance several JPEGs | `Ctrl+Shift+s` | The presets currently enabled in the editor |
| JPEGs developed from DNG or RAF | `Ctrl+e` | Camera development, with an option to add the active presets |
| One edited photo including the framing | `s` to replace, `Ctrl+Alt+s` for a copy | Everything committed on this photo |

## Repeat the last enhancement

1. Open a photo, press `a` and choose the presets. Adjust the strengths.
2. Replace it with `s` or save a copy with `Ctrl+Alt+s`. Wait for **Saved**.
3. Move to another photo with the arrows. If you made a copy, it may
   be next to the original in name order.
4. Press `Shift+a`. Check the result, tune it if needed and press `s`
   to replace that photo. Use `Ctrl+Alt+s` to keep both versions.

![Brightness and Saturation from Alpine Dusk repeated on Blue Ridge](images/repeat.webp)

Repeat replaces the preset choices on the second picture in one undo
step. Its own crop, angle and rotation stay put. It doesn't write
anything until you save. With the panel open, `u` takes you back to
the previous choices.

A save with only a crop leaves your previous preset choice available.
Changing a preset in Preferences in a way that changes that saved
combination can invalidate it. Closing ggaze forgets the combination.

## Batch enhance JPEGs

For this example I'm making a lighter copy of **Blue Ridge**, **Dunes**
and **Aurora**. Mark the originals first, before adjusting the preview.
That avoids having to leave an unsaved edit to select the others.

1. In the grid, mark each photo with `v`. For a whole folder, start
   with a clear selection, filter if needed and use `Ctrl+a`.
2. Check the count. `Ctrl+m` helps you review the group. Clear any
   filename filter to see marks it hid.
3. Open one of the selected photos. Press `a`, then `2` for Brightness.
   Check the strength with `h` and `l` and compare with `Space`.

   ![Three originals marked and Brightness enabled on Aurora](images/batch-preview.webp)

4. Press `Ctrl+Shift+s`, or choose **Batch enhance JPEGs** in `F10`.
   Check the number of eligible pictures, the skipped count and the
   preset list. You need at least one enabled preset.
5. For this example, click **Save As** or press `Alt+a`. ggaze saves
   a full-size `-enhanced` copy beside each original, one at a time.

**Save** or `Enter` replaces every selected JPEG, including hidden
marks. Check the count carefully. Replacement can remove camera
metadata and cannot be undone. Use **Save As** to keep the originals.

![JPEG batch confirmation listing three eligible pictures and the active preset](images/batch.webp)

The batch accepts `.jpg` and `.jpeg` in either case. Other extensions
are skipped. If there are marks, only marked files are considered.
With no marks it tries the current file. A crop, rotation or
straightening on the example photo is left out of **every** batch result.

## Stop or check the result

Press `Esc` before starting to cancel. During the run it means
**stop after this file**. Completed saves stay on disk. At the
end, check how many succeeded, failed or remain, then press `Esc` to
close the result.

![Batch result showing three saved, zero failed and zero remaining](images/batch-done.webp)

When **Save** replaces the example photo, its presets are already
in the file. ggaze clears them and keeps any unsaved framing. If you
chose **Save As**, the example preview stays as it was. You may
still see **Unsaved edits**. If the batch already made the only copy
you want, revert the preview with `x` or choose **Discard** when
leaving. If you also want its special crop, finish the crop and save
separately with `Ctrl+Alt+s`.

## Find the copies

These steps apply after **Save As**.

In the grid, check the title. If you see **Marked only**, press
`Ctrl+m` first. The new copies are unmarked. Clear the marks on the
originals before acting on the copies. Press `/` and type `-enhanced`.

Existing names are safe.
If a name was already in use, the next copy gets a number. The
originals and their new neighbours look like this before filtering.

![The grid after saving one individual edit and three JPEG batch copies](images/copies.webp)

For another pass, clear earlier marks and select the originals again.
A copy is an ordinary JPEG too. Marking everything after a batch can
include your newly enhanced files.

[Contents](README.md) · [← Crop, straighten and rotate](09-framing.md) · [Camera RAW and JPEG pairs →](11-raw.md)
