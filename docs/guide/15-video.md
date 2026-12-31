# 15. Picking a frame from a video

[Contents](README.md) · [← Keyboard, mouse and touch](14-keyboard.md)

You’ve come back with seven photos and a short pan across the dunes.
The camera went past the best view a little too quickly. Let’s find
that moment, save it as a photo and keep the original clip.

## Find the clip

Open the folder with `Shift+o`. Look for a play triangle and a time in
the corner of a thumbnail. The third item below is a twelve-second
video. The two photos on either side have no time badge.

![The selected dunes clip with a play triangle and a duration of 0:12 among seven photos](images/video-grid.webp)

Double-click the clip or press `Enter`. The first time you do this,
ggaze opens it paused and muted. The play button for the clip is
**below the picture**. The play button marked `F5` in the header starts
a slideshow of the folder.

## Find a moment

Click the lower play button or press `Space`. Press it again to pause.
Drag the timeline to a promising spot. Here I’ve pressed `j` to jump
five seconds ahead and `[` to slow the next pass to 0.75×.

![The clip paused at five seconds with its timeline, frame buttons, speed, Autoplay and Save frame controls](images/video-player.webp)

| To do this | With the mouse | With the keyboard |
|---|---|---|
| Play or pause | Play button beside the timeline | `Space` |
| Jump back or ahead five seconds | −5s or +5s | `k` or `j` |
| Jump back or ahead thirty seconds | −30s or +30s | `Shift+k` or `Shift+j` |
| Pause and step back or ahead | Frame buttons beside the jump buttons | `,` or `.` |
| Slow down or speed up | − or + beside the speed | `[` or `]` |
| Return to normal speed | Click the speed itself | `\` (backslash) |
| Mute or unmute | Speaker beside the timeline | `Shift+m` |
| Start new clips automatically | Autoplay | `p` |
| Save the displayed frame | Save frame | `Ctrl+s` |

Speed ranges from 0.25× to 2×. The speaker and Autoplay choices carry
over to the next clip and the next session. Frame steps use the reported
frame rate. On a variable-rate recording the distance between steps can
differ from the spacing of the recorded frames.

Hover over a button for its key. Press `F1` and search for `video` to
see these controls together. While a clip is open, `,` steps back one
frame. Use `Ctrl+,` to open Preferences.

## Save a still

Pause, then tap `.` until the scene looks right. Click **Save frame**
or press `Ctrl+s`. The JPEG goes beside the clip at the decoded frame
size. You can leave the window small. The buttons and timeline won’t
appear in the picture.

Press `t` for the grid. Our new `03-pan-frame.jpg` is next to
`03-pan.webm`. Saving again makes `03-pan-frame-1.jpg` if that name is
free. The clip and earlier pictures stay intact.

![The saved colour JPEG beside the twelve-second video in the grid](images/video-frame.webp)

Open the JPEG to [enhance it](08-editing.md) or [crop it](09-framing.md).
To copy the clip itself, clear the marks and press `y`. With marks,
`y` copies the marked files.

## Sort a mixed shoot

Use the header arrows or `h` and `l` to change **files**. Leaving a clip
stops playback. Press `v` to mark a photo or clip and `Ctrl+m` to review
only the marked files. You can [move them together](06-moving.md)
with `m` or a direct destination such as `Alt+1`. The usual trash
and undo keys, `d` and `u`, work here too. Check the mark count before
moving or trashing anything.

## If a clip will not play

Video is optional. If `F1` has no Video section, see
[Which features do I have?](01-installing.md#which-features-do-i-have).
A video build looks for local MP4, M4V, MOV, WebM, MKV and AVI files.
Two MP4 files can use different codecs. Playback and the grid preview
depend on the GStreamer plugins installed on your computer. You can
press `e` to [open a clip in another player](12-commands.md).

[Contents](README.md) · [← Keyboard, mouse and touch](14-keyboard.md)
