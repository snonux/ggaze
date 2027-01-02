# 14. Keyboard, mouse and touch

[Contents](README.md) · [← Preferences and your data](13-settings.md) · [Picking a frame from a video →](15-video.md)

If a key suddenly does something different, look at what's open.
In the grid `j` goes down a row. In the editor it picks the next
preset. With the crop tool active it moves the rectangle down. In a
[video](15-video.md) it jumps five seconds ahead.

## Ask ggaze

Click **?** in the header or press `?` or `F1`. You can also choose
**Help · Keyboard shortcuts and mouse** from the menu.
Search for `move destinations` and you'll see
how to set them up as well as which keys move the photos.

![Keyboard help showing the setup steps and direct destination keys](images/help-move.webp)

Type `prvimg` to find Previous image. The letters have to be in
order, but they don't have to be next to one another. Try `unsaved`,
`batch enhance jpeg` or `batch raw`. `Ctrl+n` and `Ctrl+p` or the
down and up arrows scroll the list. In fullscreen, help sits over the
photo until you close it. Use `Ctrl++` (or `Ctrl+=`), `Ctrl+-` and
`Ctrl+0` in help or the action menu to enlarge, shrink and reset the
text. In help you can also click **−**, **Reset** or **+** above the
search box. These shortcuts leave the photo alone.

If you want to run the command, use `F10`. Search by name or key.
Use `Ctrl+n` or `Down` to focus a result. Once a row has focus,
`j` and `k` move between results too. `Enter` runs the highlighted
action. `Esc` closes either search.

The `m`, `e` and `!` choosers have a different layout. Click an entry
or press its displayed key. Use `j` and `k` or the down and up arrows
to move, then `Enter` or `Space` to choose. Press `F3` if you need to see the keys. If a long list assigns
`j` or `k` to a row, pressing that letter chooses it immediately.
Use the arrows in that case. You can also use `Ctrl+n` and `Ctrl+p`
or `Tab` and `Shift+Tab`. The list scrolls to follow the selection and
wraps at the ends. Search help for `chooser` for a reminder.

## Hide the keyboard reminders

Press **`F3`** or choose **Toggle keyboard hints** in `F10`. The setting
also lives in [Preferences](13-settings.md#general). ggaze remembers
your choice next time. Shortcut badges, key hints in tooltips and the
edit reminder strip disappear. Action names, warnings and confirmations
stay visible. You can still search the menu by key or open `F1` or `?`
for the complete list. Press `F3` again to show hints.

## Find and inspect

In grid view, if you tab to the toolbar, the arrows move between buttons.
Use `h j k l`, `g`, `Shift+g`, `Ctrl+b` or `Ctrl+f` to put the
keyboard back on the thumbnails and move the highlight in one step.
In search fields the letters still type normally.

| Keys | Action |
|---|---|
| `o` or `Ctrl+o`, add `Shift` for a folder | Open a picture or folder |
| `/`, `Enter` | Filter by filename and return focus to the pictures |
| `h` `j` `k` `l` or arrows | Left, down, up, right in the grid. In large view go back, pan down, pan up, go forward |
| `PgUp` or `Ctrl+b`, `PgDn` or `Ctrl+f` | A page in the grid, one photo in large view |
| `Shift+t` | Toggle compact thumbnails. Select or hover to see the full frame |
| `Home` or `g`, `End` or `Shift+g` | Beginning, end |
| `Enter`, `t` | Open the highlighted item, toggle grid and large view |
| `+` or `=`, `-`, `0` | Zoom in, out, switch fit and 100%. In the grid resize or reset thumbnails |
| `Shift` with arrows or `h j k l` | Pan in large view, extend marks in the grid |
| `z`, then `Alt+h j k l` | Toggle the square loupe, then move it with Alt held |
| `+` / `-` or wheel with the loupe open | Change magnification inside the square |
| `Alt+[` / `Alt+]` or `Ctrl` / `Shift` + wheel | Shrink or enlarge the square |
| `i` | Image information and histogram |
| `f` or `F11`, `Shift+s` or `F5` | Fullscreen, slideshow |
| `Ctrl+r` | Reread the folder and clear gaps |

For zoom, you can also hold `Ctrl` with `+`, `=`, `-` or `0`,
or use the numeric keypad. For capital letters, press `Shift`
explicitly. Caps Lock alone doesn't select the shifted action.

## Select and sort

| Keys | Action |
|---|---|
| `v` | Keep a [Shift selection](05-marks.md#keep-several-separate-runs), otherwise toggle one mark |
| `Shift+v`, `Ctrl+a` | Mark a range from the last single mark, mark the listing |
| `Ctrl+m` | Show marked photos only or return to the full listing |
| `Ctrl+Shift+a` | Clear all marks, including hidden ones, and leave marked-only review |
| `m`, `Alt+1` through `Alt+9` | Choose a destination, or move immediately |
| `d` or `Delete` | Trash |
| `u` or `Ctrl+z` outside the editor | Undo the last trash or move |
| `Shift+d` or `Shift+Delete` | Permanently delete. A single current photo can disappear immediately |
| `Shift+e` | Ask to empty this folder’s Trash |
| `y` or `Ctrl+c` | Copy pixels, or copy files when marked |
| `e`, `!` | Open the current file externally, run a script |

**Hidden marks still count.** Check [the selection rules](05-marks.md)
before moving or deleting files. In confirmations `Alt+d` deletes,
`Alt+e` empties Trash and `Alt+c` cancels.

## Edit and export

| Keys | Action |
|---|---|
| `a`, `1` to `8` | Toggle panel, switch built-in presets on or off |
| `j` / `k`, `Enter` | Select a preset and toggle it |
| `h` / `l`, with `Shift` for five steps | Adjust strength |
| Hold `Space` | See the whole original. Move the pointer for original on the left and edit on the right |
| `c`, `r`, `[`, `]` | Crop, straighten, turn left, turn right |
| `u` or `Ctrl+z` in the panel | Undo an edit |
| `Shift+u`, `Ctrl+Shift+z` or `Ctrl+y` | Redo an edit |
| `x` | Revert every edit in large view. Press again to restore them on the same photo, even with the panel closed |
| `s` or `Ctrl+s` | Replace the original JPEG, PNG or WebP |
| `Ctrl+Alt+s` | Save As a new file and keep the original |
| `Shift+a` | Repeat the last saved enhancement |
| `Ctrl+Shift+s` | Batch enhance JPEGs |
| `Ctrl+e`, then optionally `Alt+p` | Export RAW to JPEG, toggle active presets |

[Crop and straighten](09-framing.md) take over the movement keys.
`Enter` applies the tool, `Esc` cancels. In the unsaved edits dialog
use `Alt+s` to replace the original, `Alt+a` for Save As, `Alt+d` to
discard or `Alt+c` to stay. In a JPEG batch, `Enter` replaces the
originals and `Alt+a` saves separate copies.

## Mouse and touch

- **Main menu** — right-click the grid or photo, even in fullscreen.
  Choose an action or scroll to **Help**. Search help for `mouse`
  to see the keys alongside the gestures.

![Mouse and touch gestures alongside their keyboard equivalents](images/help-mouse.webp)

- **Grid** — middle-click a picture to toggle a mark. Middle-click the highlighted end of a Shift selection to keep the whole range.
- **Large view** — double-click to switch between fit and actual size.
  Drag to pan. Middle-click for fullscreen. Change the wheel action
  in [General](13-settings.md#general).
- **Loupe and tools** — click or drag to move the magnifier, adjust
  the crop or set the angle. Use **Apply** or **Cancel** below the
  picture. Hold **Original** in the editor to compare with the preview.
- **Touchscreen** — pinch around the detail you want to inspect. Move
  both fingers together to pan. Tap with two fingers for the info card.
  A touchpad pinch also works under Wayland.
- **Swipe** — flick left for the next picture, right for the previous
  one. If the picture is wider than the window, your finger pans it.
  Fit the picture and close the loupe or tool before swiping.

## Back out or quit

`Esc` backs out one step at a time. It deals with the loupe, slideshow,
tool and panel before clearing a filter, marked-only view
or the marks themselves. It can take you back to the grid and up
through folders as far as the starting folder. Fullscreen stays on
through all these steps. Toggle it with `f`, `F11` or the button in
the top right.

To get back to the grid **keeping your marks**, use `t`. `Backspace`
or `Alt+Up` also backs out of the active view and can take you to
the parent folder from the grid.

Press `Ctrl+,` for [Preferences and list shortcuts](13-settings.md).
`F2` opens About, with `Alt+w` for the website and `Alt+l` for
the license. `Esc` closes About. Press `q` in the viewer to quit.

[Contents](README.md) · [← Preferences and your data](13-settings.md) · [Picking a frame from a video →](15-video.md)
