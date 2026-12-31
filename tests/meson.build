# ggaze tests — two tracks (see docs/IMPLEMENTATION.md "Two test tracks").
#
#   unit        plain-C module tests, no display needed (>=80% line
#               coverage per module, gated in CI's coverage lane).
#   integration cross-module flows with real temp dirs and REAL GTK on a REAL
#               display. Nothing here is offscreen and GTK4 offers no headless
#               backend: each main() returns 77 (meson SKIP) when
#               gtk_init_check() fails. Both tracks' sources live directly in
#               tests/ -- the split is the suite tag below, not a
#               directory. See the
#               integration-track note further down for the X11/xvfb lane CI
#               actually runs, and why five suites are is_parallel : false.
#
# Run one track:   meson test -C build --suite unit
#                  meson test -C build --suite integration
# Coverage:        see AGENTS.md "Build / test / coverage":
#                  build-aux/coverage-gate.sh <cov-build-dir>   (needs gcovr)
#
# Fixture dirs are passed to tests via env vars:
#   GGAZE_FIXTURES_DIR  committed tests/fixtures/ (CI-portable baseline)
#   GGAZE_SAMPLE_DIR    local ./sample-images (not git-tracked; tests skip
#                       cleanly when absent so CI stays green)
#   GIO_USE_VFS=local   avoid gvfs daemon-VFS internal leaks under ASan
#
# One opt-out, never set by this file:
#   GGAZE_TEST_ALLOW_MISSING_PIXBUF_LOADERS=1
#                       test_loader_pixbuf FAILS when a gdk-pixbuf module
#                       gdk-pixbuf2 itself ships (png, gif, jpeg) is missing:
#                       on CI's fedora:40 and on any desktop that is a broken
#                       test machine, not an optional feature, and a silent
#                       skip once hid a dead FIFO test for weeks. On a box
#                       deliberately stripped of those modules, set this to
#                       skip the affected decodes instead. Optional modules
#                       (webp, tiff, ico, jxl) are always skipped when absent.

# Every suite that shows a grid writes thumbnails through thumbnail.c, which
# follows g_get_user_cache_dir(): without this the test runs filled the
# developer's real ~/.cache/thumbnails with entries for temp files (a
# thousand per full run, found there after the audit's runs). All the
# window-building environments below point the cache into the build tree;
# test_thumbnail sets a temp dir of its own on top.
ggaze_test_cache_dir = join_paths(meson.project_build_root(), 'tests',
   'xdg-cache')

fixtures_env = environment()
fixtures_env.set('XDG_CACHE_HOME', ggaze_test_cache_dir)
fixtures_env.set('GIO_USE_VFS', 'local')
fixtures_env.set('GGAZE_FIXTURES_DIR',
   join_paths(meson.project_source_root(), 'tests', 'fixtures'))
# The documents a test reads (the key table of docs/ui-and-interactions.md
# against the bindings, so4).
fixtures_env.set('GGAZE_DOCS_DIR',
   join_paths(meson.project_source_root(), 'docs'))
fixtures_env.set('GGAZE_SAMPLE_DIR',
   join_paths(meson.project_source_root(), 'sample-images'))
# Every test that constructs a GgazeWindow calls g_settings_new(); point it at
# the build-tree compiled schema and use the in-process memory backend so no
# test touches the user's dconf and the schema is found without installing.
fixtures_env.set('GSETTINGS_BACKEND', 'memory')
fixtures_env.set('GSETTINGS_SCHEMA_DIR', ggaze_gschema_dir)
# tu0: test_window.c and test_enhance_flow.c (both built on fixtures_env) now
# exercise real GtkPopovers (fontconfig/pango leak the first time a popover's
# labels are measured) and, when GEGL is enabled, GEGL's own worker-thread
# processing (gegl_jpg_load's gio_source_init leaks a small fixed buffer per
# jpeg_read_header call) -- both third-party, both already enumerated in
# lsan_suppressions.txt (the same file open_external_env/move_undo_env/
# runner_rescan_env already point ASan at for their own popover tests).
fixtures_env.set('LSAN_OPTIONS',
   'suppressions=' + join_paths(meson.project_source_root(), 'tests',
                               'lsan_suppressions.txt'))

# GSettings test environment: memory backend (in-process, no dconf) + the
# schema compiled into the build tree (data/gschemas.compiled). Used by the
# plain-C settings unit test and the integration test that changes settings.
gsettings_env = environment()
gsettings_env.set('XDG_CACHE_HOME', ggaze_test_cache_dir)
gsettings_env.set('GIO_USE_VFS', 'local')
gsettings_env.set('GGAZE_FIXTURES_DIR',
   join_paths(meson.project_source_root(), 'tests', 'fixtures'))
gsettings_env.set('GGAZE_SAMPLE_DIR',
   join_paths(meson.project_source_root(), 'sample-images'))
gsettings_env.set('GSETTINGS_BACKEND', 'memory')
gsettings_env.set('GSETTINGS_SCHEMA_DIR', ggaze_gschema_dir)

# Shared test helpers (AGENTS.md: "Shared helpers go in tests/helpers/").
# Grid-cell activation, alert-dialog driving and the large-view readiness
# waits (GGTEST_WAIT_FOR_TEXTURE / GGTEST_WAIT_FOR_VIEW: the viewer shows the
# FULL decode of a known size, not the JPEG preview, and for a presented
# window inside a settled allocation -- 2d2) are used by more than one
# suite, so they live here instead of being copy-pasted per binary;
# mem_file.c (a GFile served from memory, for cancelling INSIDE a read) is
# the loader suites' stream-path driver; open_counter.c (an inotify count
# of the opens of one file) is how test_loader_pixbuf proves gdk-pixbuf was
# not consulted and test_thumbnail that a pre-cancelled request opened
# nothing; temp_dir.c (recursive temp-folder teardown that ASSERTS the
# rmdir) is how the suites working on fixture copies prove they left
# nothing behind (gd2 review); wait_until.c (poll a condition under a
# monotonic deadline, plus the GGAZE_TEST_TIMEOUT_SCALE / sanitizer
# scaling of every wait budget) is how a test waits for another thread's
# work without a fixed-duration sleep that a loaded lane outlives (1w0,
# hd2); file_stamp.c (read a file's mtime-to-the-ns/size/inode stamp and
# set its mtime back, failing clearly on a whole-second filesystem) is how
# test_texturecache and test_enhance_flow drive the texture cache's stamp
# into a hit or a miss (fd2); pixbuf_modules.c (is a gdk-pixbuf module
# installed at all) is how test_loader_pixbuf and test_viewer skip a
# fixture only an optional module decodes (gg2: fedora:40 has no webp one);
# icc_build.c (ICC profiles built from (signature, data) tags, gen.py's
# _icc_from_tags in C) is how test_icc and test_enhancer_icc build the
# exact profile a case needs -- 'para' curves of any type, 'curv' tables of
# any length -- instead of patching a fixture's (xb2 review 4);
# png_build.c (a valid 1-bit PNG of any declared size in a few KB, with
# tEXt chunks) is how test_thumbnail plants a cache entry that carries a
# real entry's Thumb::* keys and declares more than its bucket (cp4).
test_helpers_inc = include_directories('helpers')
test_helpers_lib = static_library(
   'ggaze_test_helpers',
   ['helpers/gtk_helpers.c', 'helpers/mem_file.c', 'helpers/open_counter.c',
    'helpers/temp_dir.c', 'helpers/wait_until.c', 'helpers/file_stamp.c',
    'helpers/pixbuf_modules.c', 'helpers/icc_build.c', 'helpers/png_build.c',
    ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   install : false,
)

# --- unit track ---
test_bootstrap = executable(
   'test_bootstrap',
   ['test_bootstrap.c', ggaze_conf_h],
   include_directories : inc,
   dependencies : [glib_dep],
   install : false,
)
test('bootstrap', test_bootstrap, suite : 'unit')

# The AGENTS.md module map must list every source file (0p4): it is the one
# module list, and nothing kept it complete before -- src/fileops.c was
# missing from it for two months.
test('module_map',
   find_program('../build-aux/check-module-map.sh'),
   args : [meson.project_source_root()],
   suite : 'unit')

# `return (x);` is a project rule clang-format cannot check (3p4): twenty
# sites had survived a style sweep meant to fix them.
test('return_parens',
   find_program('../build-aux/check-return-parens.sh'),
   args : [meson.project_source_root()],
   suite : 'unit')

# test_app runs the ggaze binary as a subprocess; meson passes its path.
test_app = executable(
   'test_app',
   ['test_app.c', ggaze_conf_h],
   include_directories : inc,
   dependencies : [glib_dep, gio_dep],
   install : false,
)
test('app', test_app,
   suite : 'unit',
   args : [ggaze_exe.full_path()],
   depends : ggaze_exe,
)

# test_detect, test_loader_pixbuf and test_thumbnail share
# tests/helpers/tiny_images.h (the smallest real 1x1 file per format, as
# inline bytes) via test_helpers_inc; test_loader_pixbuf and
# test_thumbnail also link the helpers library (mem_file.c, open_counter.c,
# wait_until.c).
#
# The unit binaries that g_test_skip() one of their cases (test_detect's
# /proc/self/mem failed read, test_enhancer's and test_thumbnail's
# as-root cases) are registered with protocol : 'tap': with the default
# exitcode protocol a skipped case is invisible -- the binary exits 0 and
# meson prints a plain OK -- while over TAP (GLib's default output since
# 2.62) meson parses the per-case "ok N ... # SKIP" lines: the result
# line reports the passed count only ("35 subtests passed" where 36 are
# registered -- a skipped case is neither passed nor failed, so it shows
# up nowhere in that line), the testlog names the skipped case with its
# reason, and the whole test reads SKIP when every case skips. That the
# summary line carries no skipped count is how meson's TAP reporting
# works, not something ours could change.
test_detect = executable(
   'test_detect',
   ['test_detect.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [glib_dep],
   link_with : ggaze_lib,
   install : false,
)
test('detect', test_detect, suite : 'unit', env : fixtures_env,
   protocol : 'tap')

# animation (yb2): the plain-C half of animated GIF/WebP playback -- the
# decoder-free frame probe, the playback budget, the delay clamp, the frame
# store and the texture <-> frames channel -- over the animated fixtures and
# hand-built containers, plus pixbuf_util's frame walk (one owned texture
# per frame). Needs gdk-pixbuf for the decode half only. TAP, like the
# other unit suites whose cases are worth seeing one by one.
test_animation = executable(
   'test_animation',
   ['test_animation.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep],
   link_with : ggaze_lib,
   install : false,
)
test('animation', test_animation, suite : 'unit', env : fixtures_env,
   protocol : 'tap')

# animation_playback (yb2 review): the playback schedule -- anchor, due
# times, average rate, stall resync, the file's play count, hold-for-ever
# frames -- over a fake clock. Plain C; GDK only to make stand-in frame
# textures, no display.
test_animation_playback = executable(
   'test_animation_playback',
   ['test_animation_playback.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [gtk4_dep, glib_dep],
   link_with : ggaze_lib,
   install : false,
)
test('animation_playback', test_animation_playback, suite : 'unit',
   protocol : 'tap')

test_loader_pixbuf = executable(
   'test_loader_pixbuf',
   ['test_loader_pixbuf.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('loader_pixbuf', test_loader_pixbuf, suite : 'unit', env : fixtures_env)

if libjpeg_dep.found()
   # The helpers: jpeg_layouts.h (the crafted marker layouts of rn4) and
   # wait_until.c's budget scale for the "refused within ..." assertions.
   test_loader_jpeg = executable(
      'test_loader_jpeg',
      ['test_loader_jpeg.c', ggaze_conf_h],
      include_directories : [inc, src_inc, test_helpers_inc],
      dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep],
      link_with : [ggaze_lib, test_helpers_lib],
      install : false,
   )
   test('loader_jpeg', test_loader_jpeg, suite : 'unit', env : fixtures_env)
endif

if avif_dep.found()
   test_loader_avif = executable(
      'test_loader_avif',
      ['test_loader_avif.c', ggaze_conf_h],
      include_directories : [inc, src_inc],
      dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep,
         avif_dep],
      link_with : ggaze_lib,
      install : false,
   )
   test('loader_avif', test_loader_avif, suite : 'unit', env : fixtures_env)
endif

if jxl_dep.found()
   test_loader_jxl = executable(
      'test_loader_jxl',
      ['test_loader_jxl.c', ggaze_conf_h],
      include_directories : [inc, src_inc],
      dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep,
         jxl_dep],
      link_with : ggaze_lib,
      install : false,
   )
   test('loader_jxl', test_loader_jxl, suite : 'unit', env : fixtures_env)
endif

if heif_dep.found()
   test_loader_heif = executable(
      'test_loader_heif',
      ['test_loader_heif.c', ggaze_conf_h],
      include_directories : [inc, src_inc],
      dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep,
         heif_dep],
      link_with : ggaze_lib,
      install : false,
   )
   test('loader_heif', test_loader_heif, suite : 'unit', env : fixtures_env)
endif

test_navigator = executable(
   'test_navigator',
   ['test_navigator.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('navigator', test_navigator, suite : 'unit', env : fixtures_env)

test_folderpreview = executable(
   'test_folderpreview',
   ['test_folderpreview.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('folderpreview', test_folderpreview, suite : 'unit', env : fixtures_env)

test_undo = executable(
   'test_undo',
   ['test_undo.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : ggaze_lib,
   install : false,
)
test('undo', test_undo, suite : 'unit', env : fixtures_env)

# Links the helpers for temp_dir.c only (the archive pulls in just that
# object, which needs gio): the Empty Trash cases build symlinked .Trash
# folders, and its teardown unlinks a link instead of following it.
test_trash = executable(
   'test_trash',
   ['test_trash.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('trash', test_trash, suite : 'unit', env : fixtures_env)

# wb2: the crop/straighten/rotate geometry is plain C (no GTK, no GEGL), so
# these run in every lane, the minimal one included.
test_croprect = executable(
   'test_croprect',
   ['test_croprect.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, m_dep],
   link_with : ggaze_lib,
   install : false,
)
test('croprect', test_croprect, suite : 'unit', env : fixtures_env)

# 6i2: the key table's modes (panel / crop / straighten) and the hint bars
# it generates are pure lookups and string building (gdk_keyval_* need no
# display), so they run in every lane, the minimal one included.
test_keymodes = executable(
   'test_keymodes',
   ['test_keymodes.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : ggaze_deps,
   link_with : ggaze_lib,
   install : false,
)
test('keymodes', test_keymodes, suite : 'unit', env : fixtures_env)

# zb2: the zoom / touch-gesture math is plain C (no GTK), so it runs in
# every lane, the minimal one included.
test_gesture_math = executable(
   'test_gesture_math',
   ['test_gesture_math.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, m_dep],
   link_with : ggaze_lib,
   install : false,
)
test('gesture_math', test_gesture_math, suite : 'unit', env : fixtures_env)

test_transform = executable(
   'test_transform',
   ['test_transform.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, m_dep],
   link_with : ggaze_lib,
   install : false,
)
test('transform', test_transform, suite : 'unit', env : fixtures_env)

# 8l2: the scaled-down live preview's arithmetic (source scale from the
# view, thumbnail scale, which GEGL properties are pixel lengths) is plain
# C (no GTK, no GEGL), so it runs in every lane, the minimal one included.
test_preview_scale = executable(
   'test_preview_scale',
   ['test_preview_scale.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, m_dep],
   link_with : ggaze_lib,
   install : false,
)
test('preview_scale', test_preview_scale, suite : 'unit', env : fixtures_env)

# 8l2: the image size a scaled-down preview texture stands for, over
# GdkMemoryTextures (no display), in every lane: the viewer reads it.
test_logical_size = executable(
   'test_logical_size',
   ['test_logical_size.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [gtk4_dep, glib_dep],
   link_with : ggaze_lib,
   install : false,
)
test('logical_size', test_logical_size, suite : 'unit', env : fixtures_env)

# 7i2: the edit panel's undo / redo history is plain C over the edit
# snapshot (no GTK, no GEGL), so it runs in every lane, the minimal one
# included.
test_edit_history = executable(
   'test_edit_history',
   ['test_edit_history.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, m_dep],
   link_with : ggaze_lib,
   install : false,
)
test('edit_history', test_edit_history, suite : 'unit', env : fixtures_env)

# 8i2: the tunable-number placeholder of an enhance preset is plain C (no
# GTK, no GEGL): Preferences validates with it in every build, so it runs
# in every lane, the minimal one included.
test_preset_strength = executable(
   'test_preset_strength',
   ['test_preset_strength.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, gio_dep, m_dep],
   link_with : ggaze_lib,
   install : false,
)
test('preset_strength', test_preset_strength, suite : 'unit',
   env : fixtures_env)

test_thumbnail = executable(
   'test_thumbnail',
   ['test_thumbnail.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
# timeout : 120, not meson's default 30: test_delete_completes_queued_requests
# waits for the pool's in-flight decodes under a 20 s budget (hd2), which
# ggtest_wait_scale() triples on the sanitizer lane. The budget has to
# expire BEFORE meson gives up, so a request that really never completes
# fails the test's named assertion ("only 23 of 24 ... completed") and not
# the harness, whose TIMEOUT names nothing. The suite itself finishes in a
# few seconds; the ceiling is only what a hang costs.
test('thumbnail', test_thumbnail, suite : 'unit', env : fixtures_env,
   protocol : 'tap', timeout : 120)

test_info = executable(
   'test_info',
   ['test_info.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : ggaze_deps,
   link_with : ggaze_lib,
   install : false,
)
test('info', test_info, suite : 'unit', env : fixtures_env)

# icc (xb2): the embedded-ICC-profile reader behind the info card's colour
# space line and the enhancer's profile-preserving export. Plain C over GIO
# streams -- no GEGL, no display -- so it runs in every lane, the minimal
# one included, over the committed swapped/badicc/srgb-icc fixtures and
# hand-built containers.
test_icc = executable(
   'test_icc',
   ['test_icc.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [glib_dep, gio_dep, m_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('icc', test_icc, suite : 'unit', env : fixtures_env)

# intact (xb2): the check that vouches for a PNG / JPEG before GEGL's
# loaders see it (they spin on a truncated file and turn corrupt PNG data
# into a silent black buffer). Plain C over GIO streams, no display; built
# only with GEGL, like intact.c itself (meson.build), so the minimal lane
# neither compiles nor tests code it cannot reach.
if gegl_dep.found()
   test_intact = executable(
      'test_intact',
      ['test_intact.c', ggaze_conf_h],
      include_directories : [inc, src_inc],
      dependencies : [glib_dep, gio_dep],
      link_with : ggaze_lib,
      install : false,
   )
   test('intact', test_intact, suite : 'unit', env : fixtures_env)
endif

# histogram: the plain-C RGB/luminance binner behind the info card's plot,
# driven over hand-built pixel buffers and GdkMemoryTextures (no display).
test_histogram = executable(
   'test_histogram',
   ['test_histogram.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [gtk4_dep, glib_dep],
   link_with : ggaze_lib,
   install : false,
)
test('histogram', test_histogram, suite : 'unit', env : fixtures_env)

test_mover = executable(
   'test_mover', ['test_mover.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : ggaze_lib, install : false,
)
test('mover', test_mover, suite : 'unit', env : fixtures_env)

test_settings = executable(
   'test_settings', ['test_settings.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : ggaze_lib, install : false,
)
test('settings', test_settings, suite : 'unit', env : gsettings_env,
   depends : ggaze_gschemas)

test_opener = executable(
   'test_opener', ['test_opener.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : ggaze_lib, install : false,
)
test('opener', test_opener, suite : 'unit', env : fixtures_env)

test_runner = executable(
   'test_runner', ['test_runner.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : ggaze_lib, install : false,
)
test('runner', test_runner, suite : 'unit', env : fixtures_env)

if gegl_dep.found()
   test_enhancer = executable(
      'test_enhancer', ['test_enhancer.c', ggaze_conf_h],
      include_directories : [inc, src_inc],
      dependencies : [glib_dep, gegl_dep, gtk4_dep],
      link_with : ggaze_lib, install : false,
   )
   enhancer_env = environment()
   enhancer_env.set('GIO_USE_VFS', 'local')
   enhancer_env.set('GGAZE_FIXTURES_DIR',
      join_paths(meson.project_source_root(), 'tests', 'fixtures'))
   enhancer_env.set('LSAN_OPTIONS',
      'suppressions=' + join_paths(meson.project_source_root(), 'tests',
                                  'lsan_suppressions.txt'))
   test('enhancer', test_enhancer, suite : 'unit', env : enhancer_env,
      protocol : 'tap')

   # enhancer_preview (8l2): the live preview's scaled-down source and its
   # render -- export pixels at full size, the logical size, no second
   # decode, pixel lengths scaled, managed sources, the cards, the seams.
   test_enhancer_preview = executable(
      'test_enhancer_preview', ['test_enhancer_preview.c', ggaze_conf_h],
      include_directories : [inc, src_inc],
      dependencies : [glib_dep, gegl_dep, gtk4_dep, gdkpixbuf_dep],
      link_with : ggaze_lib, install : false,
   )
   test('enhancer_preview', test_enhancer_preview, suite : 'unit',
      env : enhancer_env, protocol : 'tap')

   # enhancer_icc (xb2): colour management on the enhance path (decision
   # #45) -- managed decodes, the loader's verdict for every broken file,
   # the profile-keeping export, the missing-op fallbacks (the enhancer's
   # test seam), a non-local file (tests/helpers/mem_file.c) and, when
   # ./sample-images is there, every profiled camera file (a full read of
   # each: the longer timeout).
   test_enhancer_icc = executable(
      'test_enhancer_icc', ['test_enhancer_icc.c', ggaze_conf_h],
      include_directories : [inc, src_inc, test_helpers_inc],
      dependencies : [glib_dep, gegl_dep, gtk4_dep],
      link_with : [ggaze_lib, test_helpers_lib], install : false,
   )
   enhancer_icc_env = enhancer_env
   enhancer_icc_env.set('GGAZE_SAMPLE_DIR',
      join_paths(meson.project_source_root(), 'sample-images'))
   test('enhancer_icc', test_enhancer_icc, suite : 'unit',
      env : enhancer_icc_env, protocol : 'tap', timeout : 180)
endif

test_texturecache = executable(
   'test_texturecache',
   ['test_texturecache.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('texturecache', test_texturecache, suite : 'unit', env : fixtures_env)

# viewload: the large-view load pipeline (texture LRU, one active load,
# prefetch, last-write-wins, failure reporting) driven headless with a fake
# host over a temp folder of fixtures.
test_viewload = executable(
   'test_viewload',
   ['test_viewload.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [gdkpixbuf_dep, gtk4_dep, glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('viewload', test_viewload, suite : 'unit', env : fixtures_env)

# Opt-in timing tool. Never read a user's photo directory in a test run.
executable('bench_browse',
   ['bench_browse.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : ggaze_deps,
   link_with : ggaze_lib,
   build_by_default : false,
   install : false)

# fileops: the trash / delete / move / undo policy over temp folders with a
# fake report sink (no display). Links the helpers for wait_until.c (plain
# GLib): the drain-tick case waits for the main loop to apply the worker's
# results, as the running app does, instead of flushing.
test_fileops = executable(
   'test_fileops',
   ['test_fileops.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('fileops', test_fileops, suite : 'unit', env : fixtures_env)

# temp_dir: self-test of the shared teardown helper -- a symlink to a folder
# outside the tree is unlinked, never followed (gd2 review). Links only
# test_helpers_lib; the archive pulls in just temp_dir.o, which needs gio.
test_temp_dir = executable(
   'test_temp_dir',
   ['test_temp_dir.c', ggaze_conf_h],
   include_directories : [inc, test_helpers_inc],
   dependencies : [glib_dep, gio_dep],
   link_with : test_helpers_lib,
   install : false,
)
test('temp_dir', test_temp_dir, suite : 'unit')

# --- integration track (needs a display; CI uses xvfb-run) ---
#
# Lane determinism (1w0) -- why these tests are NOT pinned to a backend.
#
# The integration suites used to pass or fail depending on whether a display
# happened to be reachable, which made every "all four lanes green" claim
# unfalsifiable. Two separate causes, both fixed, neither by pinning a
# backend:
#
#  1. Displayless runs reported OK while running nothing. gtk_init_check()
#     failed, the suite exited 0 with an empty "1..0" TAP plan, and meson
#     counted it as a pass. Each main() now returns 77 instead, so meson
#     prints SKIP and the lane numbers say what actually executed. A lane
#     with 21 SKIPs is not the same result as a lane with 21 OKs, and it no
#     longer looks like one.
#
#  2. With a display, GTK's GDK backend leaked third-party memory that no
#     suppression covered, so the ASan lanes aborted. tests/lsan_suppressions
#     .txt now covers both the Wayland and the X11/EGL paths; its "GDK display
#     backends" block is the canonical write-up, including the two ways those
#     entries can look dead when they are not. Read it before editing it.
#
#  3. Load, not display: the dialog waits in tests/helpers/gtk_helpers.c spent
#     a fixed number of poll iterations rather than wall-clock time, so a full
#     parallel ASan lane could fail a wait that passed with the suite run
#     alone. Fixed there; see ggtest_wait_for_dialog(). Verify with FULL lane
#     runs, never a single suite -- running one suite alone is exactly what
#     kept this invisible.
#
# Pinning GDK_BACKEND was considered and rejected. This GTK build offers
# broadway, wayland and x11 (`pkg-config --variable=targets gtk4`) and none of
# them is headless: broadway needs a broadwayd daemon and x11 needs an X
# server, so forcing one cannot make behaviour identical everywhere -- on a
# host without that server it would turn every integration suite into a silent
# skip, trading a red lane for lost coverage. It would not even remove the
# need for the suppressions: X11 leaks ~92 KB of Mesa/EGL state deterministically
# at display-open time, and the Wayland wl_proxy leak is racy *within* a single
# backend (a GTK-only probe with no ggaze code leaks it on ~4 runs in 10), so
# no choice of backend is leak-free. Suppressions are load-bearing either way.
#
# The presenting suites are left presenting for real. test_grid_select_gate's
# present_and_lay_out() exists to get true laid-out coordinates out of
# gtk_widget_compute_bounds(), and test_settings_ui asserts on the root window
# adw_dialog_present() creates; a backend that never lays out would gut both.
#
# The xvfb (X11) lane, and why popover suites are special (5w0).
#
# CI really does run this track under xvfb-run (.woodpecker/ci.yml, last step:
# `xvfb-run -a meson test -C build --suite integration`, on fedora:40 where no
# Wayland socket exists), so the X11 GDK backend is the backend CI uses. An
# earlier note here blamed the three aborts on xvfb's missing DRI3. That was
# wrong -- DRI3 is a renderer concern and forcing GSK_RENDERER=cairo/gl/ngl/
# vulkan changed nothing. Two unrelated causes, both now fixed:
#
#  1. No focus widget on a never-presented toplevel. gtk_popover_show() ends
#     with gtk_widget_child_focus() for an autohide popover, and
#     gtk_popover_focus()'s autohide arm (gtk/gtkpopover.c:1119-1127 -- NOT
#     the "Empty popover" branch at :1106-1110, which returns FALSE without
#     touching focus) passes a NULL gtk_root_get_focus() to
#     gtk_widget_is_ancestor(). Fixed in the suites via ggtest_focus_viewer();
#     the mechanism is written up in full in tests/helpers/gtk_helpers.h.
#
#  2. X11 seat-grab contention, handled below with is_parallel : false.
#
# REPRODUCING THE X11 LANE LOCALLY IS A TRAP. On a Wayland desktop,
# `xvfb-run -a meson test ...` does NOT test the X11 backend: GDK still finds
# the Wayland socket and the whole lane silently runs on Wayland (21/21 green,
# proving nothing about CI). Unsetting WAYLAND_DISPLAY is not enough either --
# libwayland falls back to $XDG_RUNTIME_DIR/wayland-0. Both are needed:
#
#   env -u WAYLAND_DISPLAY XDG_RUNTIME_DIR=$(mktemp -d) \
#     xvfb-run -a meson test -C build --suite integration
#
# A LIVE COMPOSITOR IS NOT A NEUTRAL DISPLAY EITHER (8w0). The mirror image of
# that trap: the session display has a window manager, and a window manager can
# close a window a test is asserting on. GTK turns such a close into a negative
# dialog response -- gtkmain.c GDK_DELETE -> gtk_window_emit_close_request ->
# gtk/deprecated/gtkdialog.c gtk_dialog_close_request ->
# gtk_dialog_response(GTK_RESPONSE_DELETE_EVENT) -> gtkalertdialog.c
# response_cb -- and what that reports depends on the dialog: with a cancel
# button configured, as the `D` >1-mark delete confirm configures one, it comes
# back as that button's index, i.e. a plain "Cancel was pressed" with NOTHING
# logged, since it is neither a dismissal (GTK_DIALOG_ERROR_DISMISSED needs no
# cancel button, task 2w0) nor a cancellation. That silence is what left this
# task with nothing to look at, and it is why the GEGL-only Save prompt now
# sets no cancel button (see _save_prompt_show): a WM close there arrives as
# DISMISSED and gets a g_message. Escape reaches the same signal via
# gtk_window_close(), so a close and an Escape stay indistinguishable either
# way -- the split that was won is "a button was pressed" vs "nobody pressed
# anything".
#
# Measured at 9aeb902 with 8 concurrent copies of test_enhance_flow against one
# display: on the session's Wayland compositor, 1 run in 32 failed exactly that
# way (a Save prompt asserted present by its "Cancel" button, its "Discard"
# button gone a few lines later); on Xvfb, which runs no window manager at all,
# the same binary produced 0 failures in 30 runs at 6-way concurrency and the
# two subtests 8w0 was filed against produced 0 in 120.
#
# What is immune is the RECIPE, not the lane: no run under the xvfb command
# above can reach that state, because there is no window manager on that
# display and no user typing into it. A plain `meson test -C build` on a live
# session is NOT immune -- neither mechanism (a WM closing the dialog, a stray
# key on a focused dialog) needs a second process, so serialising the suite
# (is_parallel : false since 5w0, and --repeat runs a non-parallel test strictly
# one at a time: mesonbuild/mtest.py _run_tests awaits every outstanding future
# before AND after such a runner) lowers the odds without conferring immunity.
# Click or type during enhance_flow's ~75 s and you can hit it. So soak
# -- and run day to day -- with the xvfb command above, not with the session
# display.

# --- suites that need exclusive use of the display's seat grab (5w0) -------
#
# A GtkPopover with autohide (all four of ggaze's `e`/`!`/`m`/`a` popups) is a
# GdkPopup, and on X11 gdk_x11_surface_present_popup() takes a gdk_seat_grab()
# for it. An X seat grab is display-global: only ONE client can hold it. When
# it fails, gdk_seat_default_grab() hides the popup surface it just mapped
# (gdk/gdkseatdefault.c: `if (status != GDK_GRAB_SUCCESS && !was_visible)
# gdk_surface_hide (surface)`), which arrives as notify::mapped on the popup
# surface, and GtkPopover turns that into gtk_widget_set_visible (FALSE) ->
# "closed" -> ggaze's own _open_ext_destroy()/_run_script_destroy()/
# _move_destroy() unparent the popover. The suite then finds NULL a couple of
# milliseconds after firing the action.
#
# CI runs every integration binary in parallel against ONE xvfb display, so
# these suites were racing each other for that single grab. Measured on this
# tree: 6 concurrent copies of /open_external/popup_structure on one Xvfb
# failed 60 times out of 72; the same lane with --num-processes 1 was green.
# The grab is taken by gdk_x11_surface_present_popup(), so the race is X11-only
# to begin with -- and on Wayland there was additionally nothing to contend
# for, because every popover subtest but a few builds a toplevel it never
# presents and a popup whose parent surface is unrealized never presents there
# either (see gtk_helpers.h). Those few are /open_external/popup_really_maps
# (cw0) and the close/focus subtests after it (gg2), which do present; they
# live in a suite that is is_parallel : false below, so they cannot
# reintroduce contention. Either way, only the X11 lane
# ever showed the race.
#
# is_parallel : false says exactly what is true -- these tests need exclusive
# use of a display-global resource. It is not a timing workaround and no
# assertion was weakened to accommodate it. The listed suites are every suite
# that pops an autohide popover, INCLUDING test_window (its `a` subtest opens
# the GEGL preset popover) and test_enhance_flow (its move-continuation
# subtest fires win.move): a suite that merely *takes* the grab still breaks
# whichever suite is asserting on a popover at that moment, so being a
# grabber is enough to require serialisation, not just being an asserter.
#
# Cost: the track goes from ~75 s to ~100 s wall-clock. Re-check that trade if
# more popover suites appear -- serialising a long suite (enhance_flow is 70 s
# on its own) is what dominates it.
#
# SCOPE OF THE GUARANTEE: is_parallel : false serialises tests WITHIN ONE
# `meson test` INVOCATION, and that is all it can do (dw0). Meson has no
# cross-process lock on the display; two invocations racing each other for the
# same X seat grab are exactly the contention this setting exists to prevent,
# and neither one can see the other. CI is safe because .woodpecker/ci.yml runs
# one invocation per lane, each under its own `xvfb-run -a`, i.e. its own
# display. A DEVELOPER IS NOT: AGENTS.md lists `meson test -C build` and
# `meson test -C build-asan` as separate commands, so running two lanes at once
# against one display reintroduces the race in full.
#
# Measured on this tree, one Xvfb display shared by two concurrent
# invocations -- `meson test -C build-minimal --suite integration` and
# `meson test -C build-min-asan --suite integration`. TWO separate runs of
# that setup, and they did not fail the same way:
#
#   run 1: build-minimal Ok 20 / Fail 0, build-min-asan Ok 19 / Fail 1
#     integration - ggaze:move_undo  FAIL  killed by signal 6 SIGABRT
#     not ok /move/popup_structure - ERROR:../tests/test_move_undo.c:644:
#            test_move_popup_structure: 'p_pop' should not be NULL
#
#   run 2: build-minimal Ok 19 / Fail 1, build-min-asan Ok 20 / Fail 0
#     integration - ggaze:progress_lww  FAIL  killed by signal 11 SIGSEGV,
#            no output at all
#
# Opposite lanes, different suites, different signals. Contention is
# nonetheless the cause: the control -- the same manual Xvfb, that lane alone
# -- was 20/20.
#
# DO NOT READ A MECHANISM INTO EITHER ONE. It is tempting to explain run 1 as
# "the popover was unparented out from under the assertion because the other
# lane held the grab", and that story cannot be general: test_progress_lww.c
# contains no popover and never calls gtk_window_present, and progress_lww is
# not even one of the is_parallel : false suites, so whatever damaged it was
# not the seat grab this section is about. Two samples with nothing in common
# but the shared display do not identify a failure mode; treat them as two
# observed instances, not a signature.
#
# What generalises is the shape, and it is the reason for this note: what a
# developer SEES is a fatal signal and either a NULL widget or no output at
# all, which reads like a product crash rather than two test runs fighting
# over a display. The fix is a display each, not a meson setting: give the
# second lane its own `xvfb-run -a`, or just run the lanes one after another.
# gegl_dep is needed for the gegl_init() call in main() (see test_window.c):
# the `a` subtest now reaches GEGL on a worker thread, so this bare window
# must initialise the operation registry the way GgazeApp does in production.
# Conditional because the minimal lanes build without GEGL, where the subtest
# takes its #else branch and never touches the library.
test_window = executable(
   'test_window',
   ['test_window.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps + (gegl_dep.found() ? [gegl_dep] : []),
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
# is_parallel : false -- see "suites that need exclusive use of the
# display's seat grab" above (its `a` subtest opens the preset popover).
#
# It only takes that grab in the GEGL lanes, though (dw0). The `a` subtest is
# test_enhance_a_is_safe_with_and_without_gegl, and its popover only opens
# under #if GGAZE_HAVE_GEGL; in build-minimal and build-min-asan there is no
# p_enhancer, so win.enhance returns early, no popover opens and nothing
# contends for the seat grab. The serialisation therefore buys nothing in
# those two lanes and costs them 2.3 s.
#
# Left unconditional deliberately. Meson would need the flag varied by
# get_option('gegl'), which is a `feature` defaulting to auto -- so the
# condition would have to be resolved the same way the C code resolves it, in
# a second place, to save 2.3 s in two lanes. A wrong answer there is a
# reintroduced flake in the GEGL lanes; the right answer is worth 2.3 s. Do
# not "optimise" this without re-reading this paragraph.
#
# Links the helpers since jn4: its Empty Trash subtest answers the real
# confirm dialog (gtk_helpers.c) and takes a folder with a .Trash down
# (temp_dir.c).
test('window', test_window, suite : 'integration', env : fixtures_env,
   is_parallel : false)

# Links the helpers for GGTEST_WAIT_FOR_VIEW (gtk_helpers.h "large-view
# readiness"): the subtests read a scale that is only meaningful off the
# full decode inside a settled allocation (2d2).
#
# timeout : 90, not meson's default 30: that wait's ceiling is 10 s, scaled
# x3 under ASan (wait_until.c), i.e. 30 s -- exactly meson's default. A view
# that never gets ready must fail on the wait's own g_error, which names the
# call site and what the viewer showed, and not on meson killing the binary
# first with nothing but "TIMEOUT"; 90 s leaves room for the wait plus the
# rest of the suite on a loaded sanitizer lane.
test_viewer = executable(
   'test_viewer',
   ['test_viewer.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('viewer', test_viewer, suite : 'integration', env : fixtures_env,
   timeout : 90)

# zb2: pinch / swipe / two-finger tap on a presented window, driven through
# the viewer's gesture bodies and the controllers' own signals (GTK4 cannot
# synthesise touch). The GEGL halves (dirty gate, crop tool) are in
# test_enhance_flow.
test_gestures = executable(
   'test_gestures',
   ['test_gestures.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('gestures', test_gestures, suite : 'integration', env : fixtures_env,
   timeout : 90)

# info_overlay: the InfoOverlay driven directly on a bare GtkOverlay (no
# GgazeWindow), for the paths the window suites cannot reach -- a plot-only
# refresh landing after a status line took the card, texture_changed(NULL),
# the 5 s auto-hide timer (one real wait, hence the timeout), dispose -- and
# the GgazeHistogramView draw path in a presented window (Xvfb in CI).
test_info_overlay = executable(
   'test_info_overlay',
   ['test_info_overlay.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('info_overlay', test_info_overlay, suite : 'integration',
   env : fixtures_env, timeout : 60)

test_open_and_show = executable(
   'test_open_and_show',
   ['test_open_and_show.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('open_and_show', test_open_and_show,
   suite : 'integration',
   env : fixtures_env)

test_walk_folder = executable(
   'test_walk_folder',
   ['test_walk_folder.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('walk_folder', test_walk_folder, suite : 'integration', env : fixtures_env)

test_responsive_nav = executable(
   'test_responsive_nav',
   ['test_responsive_nav.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('responsive_nav', test_responsive_nav,
   suite : 'integration',
   env : fixtures_env)

test_grid_cull = executable(
   'test_grid_cull',
   ['test_grid_cull.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('grid_cull', test_grid_cull, suite : 'integration', env : fixtures_env)

test_progressive_jpeg = executable(
   'test_progressive_jpeg',
   ['test_progressive_jpeg.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('progressive_jpeg', test_progressive_jpeg,
   suite : 'integration', env : fixtures_env)

if libjpeg_dep.found()
   test_progress_lww = executable(
      'test_progress_lww',
      ['test_progress_lww.c', ggaze_conf_h],
      include_directories : [inc, src_inc, test_helpers_inc],
      dependencies : ggaze_deps,
      link_with : [ggaze_lib, test_helpers_lib],
      install : false,
   )
   test('progress_lww', test_progress_lww,
      suite : 'integration', env : fixtures_env)
endif

test_full_lifecycle = executable(
   'test_full_lifecycle', ['test_full_lifecycle.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
test('full_lifecycle', test_full_lifecycle,
   suite : 'integration', env : fixtures_env)

test_shortcut = executable(
   'test_shortcut', ['test_shortcut.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps + (gegl_dep.found() ? [gegl_dep] : []),
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
# F10 maps an autohide popover and needs the X11 seat grab.
test('shortcut', test_shortcut,
   suite : 'integration', env : fixtures_env, is_parallel : false)

test_clipboard = executable(
   'test_clipboard', ['test_clipboard.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
test('clipboard', test_clipboard,
   suite : 'integration', env : fixtures_env)

test_copy = executable(
   'test_copy', ['test_copy.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
test('copy', test_copy, suite : 'integration', env : fixtures_env)

test_marks = executable(
   'test_marks', ['test_marks.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
test('marks', test_marks, suite : 'integration', env : fixtures_env)

test_delete_safety = executable(
   'test_delete_safety', ['test_delete_safety.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
# aw0 added four subtests that drive the REAL confirm dialog (raise it, close
# the window under it, dispose under it, answer it), each of which opens a
# window, decodes an image and drains the main loop for an async
# GtkAlertDialog: ~1.3-2 s apiece, taking the suite from ~3 s to 8.9 s
# measured on the ASan lane (8.0 s plain). That is still inside meson's
# default 30 s, but at only ~3.4x it is thinner than this suite ever needed
# before, so the budget is stated explicitly -- 60 s is ~6.7x on the measured
# figure, generous for a loaded CI box and tight enough that a dialog which
# never appears is caught in a minute rather than five. Re-measure when
# subtests are added: the margin shrinks with every one.
test('delete_safety', test_delete_safety,
   suite : 'integration', env : fixtures_env, timeout : 60)

test_delete_nav = executable(
   'test_delete_nav', ['test_delete_nav.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
test('delete_nav', test_delete_nav,
   suite : 'integration', env : fixtures_env)

test_grid_cancel = executable(
   'test_grid_cancel',
   ['test_grid_cancel.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('grid_cancel', test_grid_cancel,
   suite : 'integration', env : fixtures_env, timeout : 60)

test_grid_select_gate = executable(
   'test_grid_select_gate',
   ['test_grid_select_gate.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib],
   install : false,
)
test('grid_select_gate', test_grid_select_gate,
   suite : 'integration', env : fixtures_env)

# gegl_dep (GEGL lanes only), as test_window: main() calls gegl_init() the
# way GgazeApp does, because the preset entry dialog's check dry-builds a
# GEGL chain (4o4, /settings/prefs_preset_graph_is_checked).
test_settings_ui = executable(
   'test_settings_ui', ['test_settings_ui.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps + (gegl_dep.found() ? [gegl_dep] : []),
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
test('settings_ui', test_settings_ui,
   suite : 'integration', env : fixtures_env, depends : ggaze_gschemas)

test_open_external = executable(
   'test_open_external', ['test_open_external.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
open_external_env = environment()
open_external_env.set('XDG_CACHE_HOME', ggaze_test_cache_dir)
open_external_env.set('GIO_USE_VFS', 'local')
open_external_env.set('GGAZE_FIXTURES_DIR',
   join_paths(meson.project_source_root(), 'tests', 'fixtures'))
open_external_env.set('GGAZE_SAMPLE_DIR',
   join_paths(meson.project_source_root(), 'sample-images'))
open_external_env.set('GSETTINGS_BACKEND', 'memory')
open_external_env.set('GSETTINGS_SCHEMA_DIR', ggaze_gschema_dir)
open_external_env.set('LSAN_OPTIONS',
   'suppressions=' + join_paths(meson.project_source_root(), 'tests',
                               'lsan_suppressions.txt'))
test('open_external', test_open_external,
   suite : 'integration', env : open_external_env,
   depends : ggaze_gschemas, is_parallel : false)

test_move_undo = executable(
   'test_move_undo', ['test_move_undo.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
move_undo_env = environment()
move_undo_env.set('XDG_CACHE_HOME', ggaze_test_cache_dir)
move_undo_env.set('GIO_USE_VFS', 'local')
move_undo_env.set('GGAZE_FIXTURES_DIR',
   join_paths(meson.project_source_root(), 'tests', 'fixtures'))
move_undo_env.set('GGAZE_SAMPLE_DIR',
   join_paths(meson.project_source_root(), 'sample-images'))
move_undo_env.set('GSETTINGS_BACKEND', 'memory')
move_undo_env.set('GSETTINGS_SCHEMA_DIR', ggaze_gschema_dir)
move_undo_env.set('LSAN_OPTIONS',
   'suppressions=' + join_paths(meson.project_source_root(), 'tests',
                               'lsan_suppressions.txt'))
test('move_undo', test_move_undo,
   suite : 'integration', env : move_undo_env,
   depends : ggaze_gschemas, is_parallel : false)

test_runner_rescan = executable(
   'test_runner_rescan', ['test_runner_rescan.c', ggaze_conf_h],
   include_directories : [inc, src_inc, test_helpers_inc],
   dependencies : ggaze_deps,
   link_with : [ggaze_lib, test_helpers_lib], install : false,
)
runner_rescan_env = environment()
runner_rescan_env.set('XDG_CACHE_HOME', ggaze_test_cache_dir)
runner_rescan_env.set('GIO_USE_VFS', 'local')
runner_rescan_env.set('GGAZE_FIXTURES_DIR',
   join_paths(meson.project_source_root(), 'tests', 'fixtures'))
runner_rescan_env.set('GGAZE_SAMPLE_DIR',
   join_paths(meson.project_source_root(), 'sample-images'))
runner_rescan_env.set('GSETTINGS_BACKEND', 'memory')
runner_rescan_env.set('GSETTINGS_SCHEMA_DIR', ggaze_gschema_dir)
runner_rescan_env.set('LSAN_OPTIONS',
   'suppressions=' + join_paths(meson.project_source_root(), 'tests',
                               'lsan_suppressions.txt'))
test('runner_rescan', test_runner_rescan,
   suite : 'integration', env : runner_rescan_env,
   depends : ggaze_gschemas, is_parallel : false)

# tu0: enhance-flow integration coverage, gated the same way as the
# test_enhancer unit test above -- built (and run) only when GEGL is
# actually enabled, so the minimal lane skips it cleanly by never building
# it at all.
if gegl_dep.found()
   test_enhance_flow = executable(
      'test_enhance_flow',
      ['test_enhance_flow.c', ggaze_conf_h],
      include_directories : [inc, src_inc, test_helpers_inc],
      dependencies : ggaze_deps + [gegl_dep],
      link_with : [ggaze_lib, test_helpers_lib],
      install : false,
   )
   # Drives the real Save/Discard/Cancel prompt, and its move-continuation
   # subtest configures move destinations through GSettings, so it needs the
   # compiled schema like test_move_undo/test_settings_ui do. Each subtest
   # opens a window, decodes an image, runs a GEGL chain and then drains the
   # main loop for the async dialog, so ~1.5 s apiece is the floor; the
   # round-4 subtests that wait out the folder monitor's 250 ms debounce cost
   # ~3.5 s each. The default 30 s budget stopped being enough at ~20
   # subtests. Slowest measured run: 71.7 s (ASan lane, 39 subtests; the
   # plain lane needs 69.5 s for the same set), so 180 s is ~2.5x headroom --
   # generous enough for a loaded CI box, tight enough that a real hang is
   # caught in three minutes rather than five. Re-measure this when the
   # subtest count grows: the margin shrinks with every one added. wb2 added
   # 15 tool subtests, its review rounds 26 more (second
   # round: discard hooks, foreign keys, the drag guard; third round: the
   # exact-render guard, refused horizon drags, every discard path, a crop
   # kept outside the view; fourth round: a refused drag BEGIN, the overlay
   # under a touch, `c` over an outside crop, a same-file rewrite; fifth
   # round: a same-file reload refreshes the original's identity, a rewrite
   # under a preset re-renders, the crop tool follows a rewrite with no
   # input; sixth round: an open of a first-sorted file ends the tool and
   # the saved transform, Save-then-open, a render of another size before
   # the decode, an open's rescan baseline; seventh round: a failed reload
   # under the crop tool -- 94 in all): measured 136-144 s in the plain
   # lane and 151 s in the ASan lane on a box shared with another test
   # loop, so the 360 s budget is ~2.4x headroom over the slower ASan lane.
   test('enhance_flow', test_enhance_flow,
      suite : 'integration', env : fixtures_env, depends : ggaze_gschemas,
      timeout : 360, is_parallel : false)
endif

test_loader_raw = executable('test_loader_raw', ['test_loader_raw.c', ggaze_conf_h],
   include_directories : [inc, src_inc], dependencies : ggaze_deps,
   link_with : ggaze_lib, install : false)
test('loader_raw', test_loader_raw, suite : 'unit', env : fixtures_env,
   protocol : 'tap', timeout : 90)

if have_video
   foreach name : ['video_stream', 'video_view', 'video']
      video_test = executable('test_' + name,
         ['test_' + name + '.c', ggaze_conf_h],
         include_directories : [inc, src_inc, test_helpers_inc],
         dependencies : ggaze_deps + [gst_app, gst_video] + (gegl_dep.found() ? [gegl_dep] : []),
         link_with : [ggaze_lib, test_helpers_lib],
         install : false)
      test(name, video_test, suite : name == 'video_stream' ? 'unit' : 'integration',
         env : fixtures_env, depends : ggaze_gschemas, timeout : 60)
   endforeach
endif
