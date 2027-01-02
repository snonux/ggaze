# 11. Camera RAW and JPEG pairs

[Contents](README.md) · [← Repeating an edit and working in batches](10-batch.md) · [Copying, external programs and scripts →](12-commands.md)

If you set the camera to RAW+JPEG, you may have come home with
`DSCF0162.RAF` and `DSCF0162.JPG`. Open the folder in ggaze and
you'll usually see just the JPEG. Both files are still on disk.

## Show both halves of a pair

Press `o` and open the DNG or RAF directly. Press `t` to see the
folder again. ggaze reveals the pairs for that folder session.

![Two files named frame, a DNG and a JPEG, visible side by side](images/pair.webp)

Here I paired the little DNG from ggaze’s test suite with a landscape
JPEG by giving them the same base name. They show different pictures
on purpose. The names are how ggaze finds a pair.

To see both files every time, press `,` and turn off **General → Hide
RAW sidecars**. A RAW with no matching JPEG is visible either way.

**Moving, trashing or deleting the JPEG leaves a hidden RAW alone.**
If you want to move a pair to Keep, reveal both, mark both and use
`m`. Check the mark count before you move on.

## From the camera preview to a developed photo

The grid can use a preview stored in the RAW by your camera. When
you open it, give ggaze a few seconds. LibRaw develops the full
image in 16-bit sRGB with the camera white balance. The colours can
change as you go from the camera’s preview to the developed image.
For example, the preview may include a Fuji film simulation.

RAW support requires LibRaw 0.21 or later. A Ricoh GR IV DNG and a
Fujifilm X100V RAF have been tested with 0.22.3. Camera support
depends on the version installed.

## Make a JPEG from one RAW

With GEGL available, press `a` and [edit as usual](08-editing.md).
Crop if you wish. Press `s` to open **Save As**. Accept the suggested
`DSCF0162-enhanced.jpg` beside the RAW or choose a new name. The camera JPEG stays where it is. Keep the original
if you need the camera’s EXIF information. The copy leaves it out.

## Develop a whole shoot

1. Reveal the RAW files. Clear old marks and mark the frames you
   want. If you have only RAFs to export, try `/`, type `.raf`,
   press `Enter` and use `Ctrl+a`.
2. Press `Ctrl+e` or choose **Export RAW to JPEG** in `F10`.
   Check the count. Only DNG and RAF files qualify. With no marks,
   ggaze tries the current file.
3. For plain development, leave **Apply active presets** off. If
   you've tried a preset on one frame and want it on the whole
   group, `Alt+p` turns it on at the strength you chose.

![Exporting a DNG with Apply active presets checked and Brightness enabled](images/raw.webp)

Press `Enter` to start. ggaze works in the current sort order and
saves full-size files beside the originals, adding a number if needed.
As with [batch JPEG enhancement](10-batch.md), the batch leaves
out crop, rotation and straightening. Press `Esc` to stop after the
current photo. Read the result and press `Esc` to close it.

[Contents](README.md) · [← Repeating an edit and working in batches](10-batch.md) · [Copying, external programs and scripts →](12-commands.md)
