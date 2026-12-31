# 4. Looking closely

[Contents](README.md) · [← Finding pictures](03-grid.md) · [Choosing the keepers →](05-marks.md)

In a burst of nearly identical pictures you might want to see the
whole composition, check one small detail and then look at the camera
settings. You can do all three without leaving the picture.

## Scan a burst

Hold `l` to skim forward or `h` to go back. You can also use the arrow
buttons in the header. If you have already browsed this part of the grid,
you may see the thumbnail briefly while the full photo loads. Release the
key and wait for loading to finish before judging focus at 100% or copying
the picture. With no marks, `y` copies what you see, even a preview.

## Fit or actual size

An image opens fitted to the window. Press `0` to see it at 100%, or
double-click the photo. The sun takes up more of the window now.

![Alpine Dusk at 100 percent, with the sides beyond the window](images/zoom.webp)

Drag to bring an edge into view. `↑` and `↓` pan vertically. Use
`Shift+←` and `Shift+→` to pan sideways. **Plain left and right change
photos**, even while you're zoomed in.

Edits keep your zoom and pan. Press `0` from any manual zoom to fit
the photo again. The next press takes you to 100%.

Use `+` and `-` for smaller changes. The keys zoom around the centre.
The wheel zooms around the pointer when the desktop supplies a pointer
position, otherwise around the centre. If a wheel turn changes photos
instead, check [Scroll behavior](13-settings.md#general).

## The magnifying glass

Press `z` to open a square loupe. It starts at 4×. Click the ridge
where it crosses the sun, then drag along the skyline. You can also
move the square with `Alt+h`, `Alt+j`, `Alt+k` and `Alt+l`.

![The square loupe enlarging the ridge where it crosses the sun](images/loupe.webp)

Try changing one thing at a time.

| What you want to see | Keyboard | Mouse |
|---|---|---|
| A closer look at the same spot | `+` or `=` | Wheel up |
| Less magnification | `-` | Wheel down |
| More of the ridge at the same magnification | `Alt+]` | `Ctrl` + wheel up |
| A smaller square | `Alt+[` | `Ctrl` + wheel down |

You can also hold `Shift` instead of `Ctrl` to resize with the wheel.
The photo behind the square stays put. While the loupe is open the
wheel controls it even if you normally use the wheel to change photos.
Hold `Space` without moving the pointer to inspect the original through
the same square. Move the pointer during the comparison to switch
temporarily to the [split view](08-editing.md#before-and-after).

The number in the corner shows the magnification, from 2× to 16×.
The square starts at 232 pixels wide. Each resize step changes the
width by 16 pixels, with limits of 96 and 640 pixels and the space
available in the window. Your size and zoom stay with this window.

Press `z` or `Esc` to put the loupe away. Starting a crop or
straightening the picture also closes it.

## Camera details and the histogram

Press `i`. For about five seconds a card sits over the top left of
the picture. Press `i` again to put it away sooner.

![The info card, with image dimensions, format, size, colour space and a histogram](images/info.webp)

The details depend on the file. A camera original can show the camera,
lens, focal length, aperture, shutter speed, ISO, date and orientation.
ggaze applies the recorded orientation as it opens the picture. The
landscapes in this book have only a few example fields.

**Reading the plot.** Dark pixels go on the left, light ones on the
right. The red, green and blue bars show those channels. The grey curve
shows brightness. A night scene naturally has a lot of pixels on the
left. If you've just brightened it and a channel piles up at the far
right, look closely at the bright parts before saving.

Step through a burst with `→` while the card is up. The card follows
the picture. In the grid, or before the new picture has loaded, you
may see the details without the plot. With an active edit, the plot
follows the preview. Hold `Space` and it follows the original.

## Fullscreen and a slideshow

`f` or `F11` hides the header in either view. In large view, a middle
click also goes in and out of fullscreen.

![The fitted mountain scene in fullscreen without the header](images/fullscreen.webp)

Right-click the picture or press `F10` to get the menu back without
leaving fullscreen. You can also move the pointer to the top right
of the picture to reveal the fullscreen toggle beside the menu button.
Click the toggle, choose **Fullscreen** again or press `f` or `F11` to
return to a window.

`Esc`, `Backspace` and `Alt+Up` leave fullscreen on. You can close a
tool, stop a slideshow, return to the grid, open a folder and play a
clip without switching back to a window.

![The action menu open over the fullscreen picture](images/fullscreen-menu.webp)

Need a reminder while the header is hidden? Press `F1` or `?`.
Help opens over the same photo and stops a running slideshow. Try
typing `loupe`, then use `Ctrl++` to enlarge the text. Press `Esc`
or click **Close** to return to the photo, still in fullscreen.

![Searching for loupe controls over the fullscreen photo](images/fullscreen-help.webp)

To show someone just your favourites, mark them, turn on `Ctrl+m`
and press `F5` or `Shift+s`. The slideshow opens large and changes
pictures every three seconds by default. Change the interval in
Preferences. Use the same key again or press `Esc` to stop. Browsing
to another photo yourself stops the show too.

Finish any edits before playing the show. Starting with an unsaved
edit brings up the save question. **Stop the show before editing.**
Once it's running, the next timed advance discards any unsaved edit
without asking.

## Animated pictures

Animated GIFs and WebPs play in large view when the decoder supplies
frames. You can fit, zoom and pan them. Going back to the grid pauses
playback. The grid, histogram, clipboard and editing tools all use the
first frame. Saving an edit produces a still picture.

If a picture stays still, check the desktop’s **Reduced motion**
setting. Larger animations also fall back to their first frame to
limit memory use. For example, an animation over 1,000 frames will
stay still.

[Contents](README.md) · [← Finding pictures](03-grid.md) · [Choosing the keepers →](05-marks.md)
