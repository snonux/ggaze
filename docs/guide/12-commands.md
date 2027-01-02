# 12. Copying, external programs and scripts

[Contents](README.md) · [← Camera RAW and JPEG pairs](11-raw.md) · [Preferences and your data →](13-settings.md)

Suppose you have a picture open that you want to send to a friend,
a handful of originals to copy to a USB drive, and one frame you'd
like to retouch in GIMP. Each takes a slightly different route.

## Paste a picture

With **no marks**, open the photo and press `y` or `Ctrl+c`.
Switch to a chat or image editor and paste. The clipboard offers a
PNG image. For an animation you get the first frame.

If you have an edit on screen, check the size in the message after
copying. The live preview can be smaller than the original. For a
full-resolution edit, [save a copy](08-editing.md#save-a-copy) and open that
file before copying.

## Copy files to another folder

With **marks**, the same key copies the selected files. Mark a few
with `v`, press `Ctrl+c`, switch to Files, open the destination and
paste. A text editor can paste the list of paths instead. The files
in the source folder stay put.

If a chat pastes a filename when you expected pixels, check the
mark count. Even one mark changes what Copy puts on the clipboard.

## Open the photo in GIMP

1. Install the external application if you need it. In ggaze press
   `,`, then `Ctrl+2` for **Commands**.
2. Press `Alt+2`. Give the entry the name **GIMP**, use `Alt+c`
   for the command and enter `gimp %f`. Press `Enter` to add it.
3. Close Preferences with `Esc`. Open a photo, press `e` and pick
   the number next to GIMP.

![The external program menu offering GIMP and Krita for Alpine Dusk](images/editors.webp)

The program gets the current file on disk. Marks don't affect it.
To hand off your edit, save it and select the new file first.
`%f` stands for the path. If you leave it out, ggaze appends the
path as the last argument. You can keep browsing as the editor opens.

## Run a script

For an example that leaves your pictures alone, try a desktop
notification. This example assumes `notify-send` is installed.

1. In **Preferences → Commands** press `Alt+3`. Name the entry
   **Show filename**. Press `Alt+s` and type `notify-send Photo %f`.
2. Save the entry, close Preferences, open a photo and press `!`.
3. Press its number to run it or `Esc` to leave the menu.

![Show filename as the first entry in the script menu](images/scripts.webp)

Scripts run through `/bin/sh -c` with your permissions. Only add
commands you trust. A script can change files outside ggaze’s undo
history. You can use pipes and redirection here.

| In a script | Meaning |
|---|---|
| `%f` | Current image path |
| `%d` | Current folder path |
| `%%` | A literal percent sign |

Each path is passed as one argument even when it contains spaces.
You can write `%f` or `"%f"`. A script such as `~/bin/contact-sheet %d`
could operate on the whole folder. ggaze runs the command once,
even if twenty pictures are marked.

When the script finishes, ggaze refreshes the folder. If it fails,
look for the exit status and the first line of the error message.

[Contents](README.md) · [← Camera RAW and JPEG pairs](11-raw.md) · [Preferences and your data →](13-settings.md)
