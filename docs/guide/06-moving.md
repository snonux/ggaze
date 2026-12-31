# 6. Moving photos into folders

[Contents](README.md) · [← Choosing the keepers](05-marks.md) · [Trash, delete and undo →](07-trash.md)

## Make a Keep folder for every shoot

If you always sort photos the same way, set this up once. Here we'll
use `Alt+1` for **Keep**. A picture taken in May will go into May’s
Keep folder and one taken in June into June’s.

1. Press `,` for **Preferences** and `Ctrl+2` for **Commands**.
2. In **Move destinations**, click **+** or press `Alt+1`.
3. Enter `Keep` as the name and `./Keep` as the folder. `Alt+n` and
   `Alt+f` take you to those fields.
4. Press `Enter` to add it. Close Preferences with `Esc`.

![The destination form with a name of Portfolio and a relative folder of ./Portfolio](images/add-folder.webp)

Here I'm adding another destination called **Portfolio** the same
way. The name is what appears in the menu. The folder is where the
files go.

| Folder you enter | Where a file called `May/IMG_42.jpg` goes |
|---|---|
| `./Keep` | `May/Keep/IMG_42.jpg` |
| `./Keep/Print` | `May/Keep/Print/IMG_42.jpg` |
| `/home/alex/Pictures/Print` | `/home/alex/Pictures/Print/IMG_42.jpg` for every shoot |

The leading `./` matters. ggaze creates missing subfolders at move
time. Use an absolute path for one fixed destination. Relative paths
stay under the source folder. Empty components, `.` or `..` inside
the path and symbolic links along the relative path are refused.

## Check what will move

Mark the pictures you want with `v`. If you're moving just the current
photo, check that the title shows no marks. Press `m`.

![The move popup offering Keep, Print and Review for three images](images/move.webp)

The popup tells you **how many** images will move and numbers the
destinations. Click one or press its key. Here `1` is Keep. `Esc`
backs out before moving anything. If the numbers are hidden,
press `F3` in the popup to show them.

After `1` through `9` comes `0` and then `a` through `z`. The popup
shows the first 36 destinations. To use one further down the list,
move it higher in Preferences.

## Move in one keystroke

In the viewer, `Alt+1` through `Alt+9` send the same selection directly
to the first nine destinations. **The move starts immediately.** If
you're still learning the order, press `m` first to check it.

In `F10`, try `move to`. The menu shows the names and direct keys
together. You can also search for a folder path.

![The main menu showing Move to Keep, Move to Print and Move to Review with their Alt keys](images/destinations.webp)

To change the order, focus a destination in **Preferences → Commands**
and use `Alt+k` or `Alt+j` to move it up or down. The shortcuts follow
the order. In that dialog `Alt+1` **adds a destination**. Back in the
viewer it **moves photos**.

## Where did the photo go?

Here I cleared the marks, picked the first photo and pressed `Alt+1`.
The new Keep folder appears at the front. A grey cell shows where
the photo used to be. Press `Ctrl+r` to close the gap.

![A new Keep folder, a grey placeholder and a message offering undo](images/moved.webp)

If `IMG_42.jpg` already exists in Keep, ggaze tries `IMG_42-1.jpg`,
then `IMG_42-2.jpg` and so on. If a move stops partway through, read
the count in the message. Files moved before the error are already
in the destination.

## Bring them back

Close the edit panel first. Press `u` or `Ctrl+z` **before leaving
the folder**. One move, even a move of thirty photos, takes one undo.
Only the most recent successful move is remembered. Going into Keep
to check it opens another folder and starts a fresh undo history.

If the original path has filled up again, ggaze leaves the conflicting
file alone and reports what it couldn't restore. Check both folders.
[Trash and undo](07-trash.md) explains how moves fit into the history.

[Contents](README.md) · [← Choosing the keepers](05-marks.md) · [Trash, delete and undo →](07-trash.md)
