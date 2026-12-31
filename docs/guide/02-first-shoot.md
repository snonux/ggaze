# 2. Your first shoot

[Contents](README.md) · [← Installing ggaze](01-installing.md) · [Finding pictures →](03-grid.md)

You’ve come back with a folder full of pictures. You’d like to see
which ones are sharp, pick three and copy the best one into a message.
Here's a first pass you can make without changing any files.

## Open a folder

Press `Shift+o` and choose the folder, or drop it on the ggaze window.
From a terminal, give ggaze the path.

```sh
ggaze ~/Pictures/Coast
```

![A folder of landscapes in the thumbnail grid, with the first picture selected](images/grid.webp)

The highlight tells you where you are. The title gives the filename
and its place in the folder. Try `+` if you want to see fewer, larger
pictures. In the grid `0` restores the usual thumbnail size.

## Look at one photo

Double-click a picture, or move to it with the arrows and press `Enter`.

![The first picture, Alpine Dusk, fitted to the window](images/large.webp)

- Use `←` and `→` to look at the neighbouring pictures.
- Press `0` to check the detail at 100%. Press it again to see the whole
  frame. You can also double-click.
- Press `i` for the exposure details and a histogram. Move on while the
  card is visible and it follows you.
- Press `t` to see your place in the grid. Press `t` again to come back.

Already know which photo you want? `o` opens a file picker. A single
file on the command line opens large, with its neighbours ready to browse.

```sh
ggaze ~/Pictures/Coast/01-alpine-dusk.jpg
```

If you drop several pictures, the **first** one chooses the folder and
the starting highlight. You get the grid of that folder, including its
other photos. The files you dropped together aren't marked automatically.

## Pick three

1. Press `v` on a photo you like. Move on with `→`.
2. Mark two more. Watch the count in the title.
3. Press `Ctrl+m` to look at just those three. Use `t` to see them
   side by side in the grid.
4. Press `v` if one doesn't belong. It leaves the review immediately.
   Press `Ctrl+m` again to see the rest of the folder.

You can leave the marks in place to [move the set](06-moving.md)
or [enhance several photos](10-batch.md). If you want to paste just
one picture into a message, clear the marks with `Esc`, open that photo
large and press `Ctrl+c`. With marks, **Copy** puts files on the clipboard.

## When you forget a key

Click the **?** in the header or press `?` or `F1`. Type a few
letters. Try `batch enhance jpeg` for a whole
sequence, including the keys that work inside the dialog.
Press `Ctrl++` if you need larger text, `Ctrl+-` for smaller text
and `Ctrl+0` to return to the default size.

![Keyboard help filtered to the batch JPEG controls](images/help-batch.webp)

Want to do something straight away? Right-click the picture or
press `F10`, type `loupe`, press
`↓` to focus the result and `Enter` to run it. Click a result if you
prefer. `Esc` closes either search.

![The F10 action menu narrowed to the square loupe](images/menu.webp)

## Finish for now

`Esc` takes one step back. It stops at the folder you opened.
`Backspace` is useful when you want to return to the grid with your
marks intact. `q` quits. You'll be asked about an unsaved edit.

Marks belong to this visit to the folder. For a selection you can come
back to tomorrow, [move your keepers](06-moving.md) before you leave.

[Contents](README.md) · [← Installing ggaze](01-installing.md) · [Finding pictures →](03-grid.md)
