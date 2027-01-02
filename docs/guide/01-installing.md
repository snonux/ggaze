# 1. Installing ggaze

[Contents](README.md) · [Your first shoot →](02-first-shoot.md)

If ggaze is already on your computer, [open a folder](02-first-shoot.md).
You can follow the whole guide with a handful of JPEGs. Use copies for
the chapters on editing, moving and deleting files. Save replaces the
photo you are editing. Save As keeps both versions.

## On Fedora

Open a terminal and go to the directory where you keep source code. If
you already have a checkout, go straight to its `ggaze` directory.

```sh
git clone https://github.com/snonux/ggaze.git
cd ggaze
./packaging/install-fedora.sh
```

The installer uses Fedora’s package manager for the build dependencies.
It then builds ggaze and installs the program, icon, desktop entry,
settings and manual under `~/.local`. You can start **ggaze** from
Activities or run it in a terminal.

```sh
ggaze --version
ggaze --help
man ggaze
```

If the shell can't find ggaze, try `~/.local/bin/ggaze --version`. If
that works, add `~/.local/bin` to your shell’s `PATH`.

## Trying it before installing

Already have the [build dependencies](../../README.md#dependencies-fedora)?
From the checkout, run

```sh
./run-ggaze ~/Pictures
```

The script builds the viewer and points it at the settings in the build
directory. With no argument, the script opens the current directory.
The installed `ggaze` command on its own opens an empty window.

## Which features do I have?

Search Help for `video`. If you find **Play or pause**, you can
[review clips and save frames](15-video.md). The optional video build
uses GStreamer. The Fedora installer includes the base and good plugin
sets. Some camera codecs need additional decoders.

Press `?` and search for `crop`. If you see the crop tool, your build
has **GEGL**, the image editor. Search for `camera raw` to check for
**LibRaw**. To develop a batch of RAWs to JPEG you need both.

- JPEG, PNG and GIF are good starting points. Other formats depend on
  the installed decoders. JPEG XL, AVIF and HEIF have optional dedicated
  decoders. Some HEIC files also need an HEVC decoder.
- The optional JPEG decoder can show a quick first image while a big
  JPEG is loading. Let the detail settle before judging sharpness.
- On a viewing-only build you can still mark, filter, move, undo file
  operations and open a photo in another editor.

If you installed dependencies yourself, `make install` builds and
installs whatever the system supports. To require the editor and camera
support, run this from the checkout.

```sh
make install MESON_OPTS="-Dgegl=enabled -Draw=enabled"
```

## Updating and removing

From the same checkout, use the row for the way you installed ggaze.
The update command pulls changes, rebuilds and reinstalls. To remove
ggaze, use the build directory that recorded the last installation.

| Installed with | Update | Remove |
|---|---|---|
| Fedora script | `make update BUILDDIR=build-install` | `make uninstall BUILDDIR=build-install` |
| `make install` | `make update` | `make uninstall` |

Quit the old viewer with `q` before starting the new one. Otherwise,
a second launch can hand a photo to the window you already have open.

Uninstalling removes the installed application files. The pictures
you saved and the folders you created belong to you. See
[what ggaze remembers](13-settings.md#what-ggaze-remembers) for settings.

[Contents](README.md) · [Your first shoot →](02-first-shoot.md)
