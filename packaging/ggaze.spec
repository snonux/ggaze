Name:    ggaze
Version: 0.7.0
Release: 1%{?dist}
Summary: Fast native image viewer for culling camera shoots

License: GPL-3.0-or-later
URL:     https://codeberg.org/snonux/ggaze
# The release tags are v-prefixed (v0.7.0).
Source0: %{url}/archive/v%{version}.tar.gz

BuildRequires: meson ninja-build gcc
# update-desktop-database, which data/meson.build's gnome.post_install()
# looks up at configure time:
BuildRequires: desktop-file-utils
BuildRequires: gtk4-devel glib2-devel libadwaita-devel gdk-pixbuf2-devel
BuildRequires: libexif-devel libjpeg-turbo-devel
# Optional (built if available):
BuildRequires: gegl04-devel babl-devel lcms2-devel
BuildRequires: gstreamer1-devel gstreamer1-plugins-base-devel
BuildRequires: gstreamer1-plugins-base gstreamer1-plugins-good
BuildRequires: LibRaw-devel libjxl-devel libheif-devel
# BuildRequires: libavif-devel  # uncomment when available

Requires: gstreamer1-plugins-base gstreamer1-plugins-good
Requires: gtk4 glib2 libadwaita gdk-pixbuf2 libexif libjpeg-turbo

%description
ggaze (GTK Gaze) is a small, fast, native image viewer for Fedora Linux.
It opens a folder of pictures, shows a thumbnail grid, and lets you flip
through the shoot with vi-style keys, check EXIF, trash rejects, and move
on. No library, no database, no sidecars.

%prep
%setup -q

%build
%meson -Dvideo=enabled -Draw=enabled -Dgegl=auto -Djxl=auto -Davif=auto -Dheif=auto
%meson_build

%install
%meson_install

%check
%meson_test

%files
%{_bindir}/ggaze
%{_datadir}/applications/org.buetow.ggaze.desktop
%{_datadir}/icons/hicolor/scalable/apps/ggaze.svg
%{_datadir}/glib-2.0/schemas/org.buetow.ggaze.gschema.xml
%{_datadir}/metainfo/org.buetow.ggaze.metainfo.xml
%{_mandir}/man1/ggaze.1*
%license LICENSE

%changelog
* Sat Jan 02 2027 ggaze contributors <paul@buetow.org> - 0.7.0-1
- Save edits in place by default and use Save As for separate copies.

* Fri Jan 01 2027 ggaze contributors <paul@buetow.org> - 0.6.4-1
- Press x again to restore the edits you just reverted.

* Fri Jan 01 2027 ggaze contributors <paul@buetow.org> - 0.6.3-1
- Update release metadata. Application behavior is unchanged from 0.6.2.

* Fri Jan 01 2027 ggaze contributors <paul@buetow.org> - 0.6.2-1
- Return keyboard focus to the highlighted thumbnail during vi navigation.

* Fri Jan 01 2027 ggaze contributors <paul@buetow.org> - 0.6.1-1
- Add compact thumbnails, adjustable loupe, split comparison and scalable help.
- Keep Shift selections with v and toggle keyboard hints with F3.

* Thu Dec 31 2026 ggaze contributors <paul@buetow.org> - 0.6.0-1
- Add optional GStreamer playback, video thumbnails and JPEG frame capture.

* Thu Dec 31 2026 ggaze contributors <paul@buetow.org> - 0.5.0-1
- Speed up JPEG thumbnails, folder sorting and rapid browsing. Bound cached pixel memory.

* Thu Dec 31 2026 ggaze contributors <paul@buetow.org> - 0.4.1-1
- Open the menu by right-clicking, including in fullscreen
- Compare edits and use crop and straighten controls with the mouse
- Find gestures and keys in Help and clear all marks with Ctrl+Shift+A

* Thu Dec 31 2026 ggaze contributors <paul@buetow.org> - 0.4.0-1
- Review marked photos and move selections directly into relative subfolders
- Enhance JPEGs in batches or repeat the last saved presets on another photo
- Speed up large selections and refresh previews after external changes
- Expand keyboard help and show configured destinations in the menu

* Sun Dec 27 2026 ggaze contributors <paul@buetow.org> - 0.3.1-1
- Protect unsaved edits when filtering or hiding RAW sidecars
- Fix Shift selections after clearing marks, cancelling moves or selecting folders
- Speed up filtered counts and bulk selection and display non-UTF-8 names safely

* Sun Dec 27 2026 ggaze contributors <paul@buetow.org> - 0.3.0-1
- Develop DNG and RAF photos with LibRaw and export JPEGs individually or in batches
- Show paired RAW files when opened directly and correct the sort label

* Sun Dec 27 2026 ggaze contributors <paul@buetow.org> - 0.2.4-1
- Add a movable loupe, keep zoom while comparing and prioritize visible thumbnails
- Show dialog and button shortcuts, fix list reordering and make Escape go back

* Sun Dec 27 2026 ggaze contributors <paul@buetow.org> - 0.2.3-1
- Fuzzy search in keyboard help and the F10 menu
- Return keyboard focus to the selected photo after a menu closes

* Thu Dec 10 2026 ggaze contributors <paul@buetow.org> - 0.2.2-1
- Folder cells preview an image inside the folder, or deeper in a sub-folder
- / filters the open folder by image name

* Thu Oct 15 2026 ggaze contributors <paul@buetow.org> - 0.2.1-1
- Browse sub-folders and keep the grid stable while culling
- Page-wise grid navigation and Shift+cursor or H/J/K/L selection
- Contextual Backspace preserves marks and edits when leaving large view

* Sat Sep 26 2026 ggaze contributors <paul@buetow.org> - 0.2.0-1
- Edit panel: presets with adjustable strength, crop, straighten, rotate,
  undo/redo, key-hint bar; user presets in the panel
- Fast display-resolution edit preview; full-resolution export
- ICC colour management on the GEGL enhance/export path
- Animated GIF/WebP playback, touch gestures (pinch, swipe, two-finger tap)
- CI builds on fedora:40; make install / make update

* Sun Jul 12 2026 ggaze contributors <paul@buetow.org> - 0.1.0-1
- Initial RPM package
