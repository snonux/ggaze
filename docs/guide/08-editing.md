# 8. Editing a photo

[Contents](README.md) · [← Trash, delete and undo](07-trash.md) · [Crop, straighten and rotate →](09-framing.md)

Open a photo and press `a`. The edit panel sits beside it, with the
original at the top and a row for each preset. If there's no panel,
check [which features were built](01-installing.md#which-features-do-i-have).

![The edit panel beside Alpine Dusk with eight preset cards, transform buttons and Save copy](images/panel.webp)

## A little more light

Here I'd like to see more detail in the hills. Press `2` for
**Brightness**. The check mark says the preset is on. Press `l`
once to lift the exposure from +0.5 to +0.6. Then try `4` for
**Saturation**. Both rows are on now.

![Brightness and Saturation enabled together on the mountain scene](images/presets.webp)

Press `4` again if the sky is too strong. A second press switches a
preset off. The order down the panel is the order ggaze applies them,
regardless of which you picked first. Zoom in and drag to the detail
you care about before adjusting a preset. The preview keeps your zoom
and pan as you change the strength or switch a preset off. Press `0`
to fit the photo again.

Press **`F3`** for a quieter view. The preset names, sliders, check
marks and action buttons stay visible. The shortcut badges and the
strip of reminders disappear. All keys still work. Press `F3` again
to bring the reminders back.

![The same edit with key badges and the reminder strip hidden](images/quiet.webp)

## What the eight presets do

| Key | Preset | Try it when… |
|---|---|---|
| `1` | Auto-fix | The picture looks flat. It stretches the contrast. |
| `2` | Brightness | The picture needs more or less exposure. |
| `3` | Contrast | You want to separate light and dark tones. |
| `4` | Saturation | You want stronger colour or a quieter palette. |
| `5` | Warm | You want to try GEGL’s colour enhancement. |
| `6` | Cool | You want a darker exposure. The starting adjustment is −0.3. |
| `7` | Sharpen | Edges look slightly soft. Check them with the loupe. |
| `8` | Denoise | A noisy shadow distracts from the subject. Watch for lost texture. |

**Warm** and **Auto-fix** are on/off switches. Their GEGL operations
have no strength setting, so neither row has a slider. Warm enhances
colour and Cool lowers exposure. For precise camera white balance,
use a dedicated editor.

## Move between cards

`j` selects the next row and `k` the previous one. `Enter` toggles
the selected row. You can also click a card. Selection tells you which
row the controls change. Check marks tell you which rows are in the
picture.

On a row with a slider, drag it or use `h` and `l` for one step.
`Shift+h` and `Shift+l` take five steps. Adjusting a value enables
that preset. The remaining rows are simple switches. The same controls
work on [presets you add](13-settings.md#make-your-own-preset).

With the panel open, **the left and right arrows still browse photos**.
The letter keys tune the edit. Look at the strip under the picture if
you forget which keys are active.

## Before and after

Hold `Space` or press and hold **Original** at the top of the edit
panel to see the original. Release to see the edit again.
The position and magnification stay put, even under the loupe. Try
this on the skyline or a face to see exactly what changed.

![The original shown while Space is held, with the edit choices still checked](images/compare.webp)

For a split view, keep holding `Space` and move the pointer over the
photo. A vertical line follows you. The **left** side shows the
original and the **right** side shows the current edit. Sweep the
line across the mountain to judge the brightening. No click is needed.
Release `Space` to see the full edit again. Opening the menu or
switching windows also ends the comparison.

![The vertical divider across Alpine Dusk with the darker original on the left and the brightened edit on the right](images/split.webp)

The preview may be smaller than the camera file. Let a busy preview
settle, then zoom into an important detail. Saving renders the edit
at full resolution, subject to your crop and other transforms.

## Undo, redo or start again

Use `u` or `Ctrl+z` with the panel open to undo an edit step.
`Shift+u`, `Ctrl+Shift+z` or `Ctrl+y` reapplies it. Try changing a
slider and undoing the adjustment. You can also undo a crop or a
repeated enhancement. The Undo command in `F10` follows the same rule.
Close the panel to undo a move or a trip to Trash instead.

Press **`x`** in large view to return to the original. **Press `x`
again** to bring back the whole edit, including slider settings,
crops and rotation. Keep tapping to switch back and forth. This
works even after you close the panel with `a` or `Esc`.

With the mouse, click **Revert**. The same button now says **Restore**.
You can also choose **Revert or restore edits** in `F10`.

![Alpine Dusk back at the original with the Restore button beside Save copy](images/restore.webp)

To skip the save question, press `x` once from the edited view and
then `→`. Restore works only **before you leave the photo**. Copies
you already saved stay on disk. Switching a preset off by hand is
a separate edit. Use `u` in the panel to undo that step.

## Save a copy

Press `s` or `Ctrl+s`. Look under **Save copy** for the suggested
filename. Watch the line change from **Saving** to **Saved as**.
The next available name then appears under the button.

![A saved Alpine Dusk edit with the next available output name below Save copy](images/saved.webp)

For `01-alpine-dusk.jpg` the first copy is
`01-alpine-dusk-enhanced.jpg`. Change the edit and save again for
`01-alpine-dusk-enhanced-1.jpg`. Existing files are preserved. Pressing
Save twice while the identical edit is still being written joins that
save. Wait for it to finish before unplugging a drive.

JPEG, PNG and WebP keep their format. JPEG quality is 95. DNG and RAF
develop to JPEG. Other formats can produce a name like
`scan.tiff-enhanced.jpg`. Keep the camera original for its metadata.
An edited copy can omit the camera’s EXIF information.

## If you leave with work unsaved

Try pressing `→` after changing the exposure. ggaze asks what to do.

![Save, Discard and Cancel choices before leaving the edited photograph](images/unsaved.webp)

| Choice | Result |
|---|---|
| **Save** · `Alt+s` | Write a copy, then continue if the save succeeds. |
| **Discard** · `Alt+d` | Leave without saving this preview. |
| **Cancel** · `Alt+c` | Stay here and keep working. |

If saving fails, read the message and check the folder’s free space
and write permissions. Your preview stays available. There is no
automatic save of the edit when you browse.

[Contents](README.md) · [← Trash, delete and undo](07-trash.md) · [Crop, straighten and rotate →](09-framing.md)
