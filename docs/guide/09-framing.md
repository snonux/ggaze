# 9. Crop, straighten and rotate

[Contents](README.md) · [← Editing a photo](08-editing.md) · [Repeating an edit and working in batches →](10-batch.md)

The edit panel has four transform buttons. You can go straight to
any of them from the grid with a photo highlighted. The picture opens
large and the panel comes with it.

With the mouse, open **Edit panel** from the menu and click the
tool under **Transform**. The buttons below the picture show their
keyboard equivalents. **Apply** keeps the change and **Cancel** puts
the framing back where you started.

## Turn the picture upright

Press `]` to turn clockwise by 90°, `[` to turn the other way.
Two turns give you 180°. Each press is an edit step.

ggaze already reads camera orientation when loading a photo. Rotate
if the picture still needs turning. Here is a deliberately sideways
seascape so the direction of the turn is easy to see.

![The sea after a clockwise quarter turn, with the horizon now vertical](images/rotate.webp)

## Straighten a horizon

Press `r`. When the grid appears, drag a line along something that
ought to be horizontal. On a seascape, draw along the waterline from
one side of the picture to the other. Release and wait for the preview.

![The straighten tool showing a tilted horizon against a level grid](images/straighten.webp)

- Click **Left** or **Right** for a small correction. `h` or `-`
  nudges anticlockwise, `l` or `+` clockwise. Each step is
  half a degree. The range is 45° either way.
- Click **Auto-crop** or press `a`. It starts on and trims the empty corners
  left by the turn. Turn it off to see the entire rotated picture.
  A PNG can keep transparent corners. A JPEG fills them with black.
- `Enter` keeps the change. `Esc` or `r` again restores the starting
  angle.

If the horizon drag won't start, release `Space` and let the last
preview finish. Opening either tool closes the loupe so you can drag
on the photo.

## Make a square crop

Choose **Crop**, then click **Aspect** once for a square. On the
keyboard, press `c`, then `a`. The part outside the rectangle
is shaded. Drag inside the rectangle to place the subject. Drag a
corner or an edge to resize it. The lines divide the crop into thirds.

![The square crop box on Sunset Sea with the sides shaded](images/crop.webp)

Press `Enter` to try the crop. Reopen it with `c` if you'd like to
move the frame a little. `Esc` or `c` again cancels the current
adjustment and keeps the crop you had before entering the tool.

![Sunset Sea after accepting the square crop](images/cropped.webp)

## Fine adjustments from the keyboard

Think of `h`, `j`, `k` and `l` as the left, bottom, top and right
edges. Here are three things you can do to the left side.

| Keys | Result |
|---|---|
| `h` | Move the whole rectangle left. |
| `Shift+h` | Grow it by moving the left edge out. |
| `Ctrl+h` | Trim it by moving the left edge in. |

Use the same modifiers with the other directions. Each step is 1%
of the shorter image dimension. Tapping `a` cycles through **Free,
1:1, 3:2, 4:3, 16:9, Original**, then back to Free. Original uses
the photo’s proportions. Cycling through the choices fits each one
inside the frame you started with.

## Save the framing

ggaze applies the presets, quarter turns, straightening and final crop
in that order. If you've already cropped and then change the angle,
check the edges again. If the title says **crop (outside view)**,
move the crop back onto the picture or adjust the angle before saving.

Finish the active tool with `Enter`. Press `s` to replace the original
with the framed image or `Ctrl+Alt+s` to save a separate file and
keep the full frame. Both commands include the framing. [Repeat and batch enhancement](10-batch.md)
share the preset choices, leaving each photo’s geometry to you.

[Contents](README.md) · [← Editing a photo](08-editing.md) · [Repeating an edit and working in batches →](10-batch.md)
