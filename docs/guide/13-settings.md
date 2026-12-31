# 13. Preferences and your data

[Contents](README.md) · [← Copying, external programs and scripts](12-commands.md) · [Keyboard, mouse and touch →](14-keyboard.md)

Press `,` or `Ctrl+,`. I usually set up **General** once, then come
back to **Commands** when I have a new sorting destination or an
idea for an edit.

## General

`Ctrl+1` brings you here. Use `Tab` to reach a setting, `Space` to
flip a switch, `Enter` to see a list of choices and the up and down
arrows to adjust a number. The changes take effect as you go.

![General preferences with wrap enabled and thumbnails set to 192 pixels](images/settings.webp)

| Setting | Starts at | When to change it |
|---|---|---|
| Sort order | Name | Try modification time for recently changed files, or size to find large ones. |
| Wrap at folder ends | On | Turn off for a single pass through a shoot. |
| Background | Dark | Compare against black, grey or a checkerboard for transparency. |
| Scroll behavior | Zoom | Pan when zoomed, or browse photos with the wheel. |
| Slideshow delay | 3 seconds | Set between 0.1 and 3600 seconds. |
| Keyboard hints | On | Press `F3` here or in the viewer to hide key reminders. Press it again to restore them. |
| Compact grid | Off | Fill the tiles and float a complete preview above the highlighted photo. Toggle with `Shift+t`. |
| Thumbnail size | 128 pixels | Choose 64 to 512. I used 192 here. |
| Hide trashed items | Off | Close the gaps left by removed pictures immediately. |
| Hide RAW sidecars | On | Turn off to see [both files in a pair](11-raw.md). |
| Preset thumbnails in the edit panel | On | Turn off to skip rendering the little examples. |

Some rows depend on the features built into your copy of ggaze.

## Commands

`Ctrl+2` opens the four lists. The entries in this screenshot are
examples you can add yourself. A fresh setup has empty lists.

![Commands with three destinations, two editors and a notification script](images/commands.webp)

| Add an entry | List | Jump to its value |
|---|---|---|
| `Alt+1` | [Move destinations](06-moving.md) | `Alt+f` for folder |
| `Alt+2` | [External programs](12-commands.md) | `Alt+c` for command |
| `Alt+3` | [Shell scripts](12-commands.md#run-a-script) | `Alt+s` for shell command |
| `Alt+4` | Edit presets | `Alt+g` for GEGL graph |

In a form, `Alt+n` takes you to the name. `Enter` saves and `Esc`
cancels. In a list, `Tab` to an entry. Use `Alt+e` to edit it,
`Alt+k` or `Alt+j` to move it up or down and `Alt+r` to remove it.
After reordering, check the new assignments with `m`, `e` or `!`
before using a familiar number.

## Make your own preset

Here's a small exposure adjustment with a slider. In **Commands**
press `Alt+4`, type **Gentle light**, press `Alt+g` and enter

```
gegl:exposure exposure={s:0.2:-1..1:0.1}
```

![The Add entry form with Gentle light and a tunable exposure graph](images/add-preset.webp)

Press `Enter`, close Preferences and open a photo. Press `a` and
use `j` to reach **Gentle light** below the eight built-ins. Press
`Enter` to turn it on. The starting exposure is 0.2. Each press of
`h` or `l` changes it by 0.1, from −1 to +1.

For a fixed effect, try `gegl:exposure exposure=0.2`. One number in
a graph can use the slider form `{s:DEFAULT:MIN..MAX:STEP}`. You can
omit the last `:STEP`. Use a decimal point. ggaze uses the first 24
custom presets in list order. See [the GEGL notes](../gegl.md) for
details on how the operations fit together.

## What ggaze remembers

Preferences and the command lists live in GSettings under
`org.buetow.ggaze`. The window remembers its size and maximized state.
The compact grid and keyboard hints settings also persist.
Fullscreen is temporary. The [video player](15-video.md) remembers
whether you muted sound and enabled Autoplay.
Thumbnails can be shared with other desktop
apps through the cache, normally `~/.cache/thumbnails/`.

Marks, undo steps and the last enhancement are temporary. If you want
to keep a selection beyond this session, move or copy the files.
Save edits you want to keep. The saved copies, moved photos and the
contents of each folder’s `.Trash` are real files on disk.

[Contents](README.md) · [← Copying, external programs and scripts](12-commands.md) · [Keyboard, mouse and touch →](14-keyboard.md)
