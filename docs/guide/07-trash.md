# 7. Trash, delete and undo

[Contents](README.md) · [← Moving photos into folders](06-moving.md) · [Editing a photo →](08-editing.md)

When I work through a long series, I use the ordinary Trash key for
rejects and leave emptying the folder until I've looked at the keepers.
That gives me a way back if I'm one frame too quick.

## Put a picture in the bin

Check the mark count first. Press `d` or `Delete`. With no marks,
the current picture goes into a hidden directory called `.Trash`
**inside the open folder**. ggaze steps on to a neighbouring photo.
With marks, one press puts the whole marked set in the bin.

![A grey cell where the first image was and a message naming the trashed photo](images/trash.webp)

The grey cell helps you keep your place. The number in the header
counts pictures still available to view. Use `Ctrl+r` to close the
gaps or turn on **Hide trashed items** in Preferences.

## Undo a mistake

Press `u` or `Ctrl+z` in the viewer. If you're editing, first close
the edit panel with `a`. With the panel visible, `u` undoes an edit.

![The picture restored to the grid after Undo](images/restored.webp)

- Three presses of `d` take three presses of `u` to undo, newest first.
  One `d` on a marked selection takes one `u`.
- ggaze remembers up to 64 trash operations in the current folder
  session. The last move sits among them in the order you made it.
  Trash, move, trash will undo as trash, move, trash.
- Check the message if only some files came back. A file already using
  the old name is left in place. Resolve the name conflict before
  retrying. Other undo steps can still run.

## Recover a photo tomorrow

Reopening a folder starts a new undo history. The files are still in
that folder’s `.Trash` unless you emptied it.

In GNOME Files, open the photo folder, press `Ctrl+h` to show hidden
files, and open `.Trash`. Move the photograph back to the folder you
want. If it has a numbered suffix, check for another file with the
original name before renaming it. Use `Ctrl+r` in ggaze to refresh.

Looking in the desktop’s Trash won't find these pictures. Each shoot
has its own bin. Copying a whole directory, including hidden files,
can also copy its rejects.

## Delete permanently

> **`Shift+d` or `Shift+Delete` can erase the current photo
> immediately.** There is no undo. For a first pass use `d`.

ggaze asks for confirmation if several images are marked, or if the
only marked image is different from the one on screen. Check the
count, especially if a filename filter is hiding some of the marks.

![A confirmation asking whether to delete three marked images permanently](images/delete.webp)

`Esc` or `Alt+c` cancels. `Alt+d` confirms permanent deletion.
A single on-screen target can go straight to deletion without this
question.

## Empty this folder’s Trash

`Shift+e` opens the confirmation. It applies to the **contents of the
current folder’s bin**, including pictures from earlier visits. Inspect
the bin first. `Esc` cancels, `Alt+e` confirms. Once emptied, those
photos and their trash undo steps are gone.

[Contents](README.md) · [← Moving photos into folders](06-moving.md) · [Editing a photo →](08-editing.md)
