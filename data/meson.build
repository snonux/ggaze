# ggaze data: .desktop entry + GSettings schema + AppStream metainfo + man page
# + app icon. `meson install` lays out the app, compiles the schema, and
# refreshes the desktop database.

# The desktop entry claims the types this build can open, one per extension
# the navigator lists (src/navigator.c IMAGE_EXTS), plus folders. For JPEG XL,
# without the jxl feature
# the loader refuses it outright rather than hand it to GdkPixbuf
# (src/loader/loader.c _refuse_unbuilt_format), so such a build must not
# offer itself for it. AVIF / HEIF fall back to GdkPixbuf's own loaders.
ggaze_mimetypes = [
   'image/jpeg', 'image/png', 'image/gif', 'image/webp', 'image/tiff',
   'image/bmp', 'image/svg+xml', 'image/vnd.microsoft.icon',
   'image/avif', 'image/heif', 'image/heic',
]
if have_video
   ggaze_mimetypes += ['video/mp4', 'video/x-m4v', 'video/quicktime',
      'video/webm', 'video/x-matroska', 'video/x-msvideo']
endif
if raw_dep.found()
   ggaze_mimetypes += ['image/x-fuji-raf', 'image/x-adobe-dng']
endif
if jxl_dep.found()
   ggaze_mimetypes += ['image/jxl']
endif
ggaze_mimetypes += ['inode/directory']

desktop_conf = configuration_data()
desktop_conf.set('GGAZE_MIMETYPES', ';'.join(ggaze_mimetypes) + ';')
ggaze_desktop = configure_file(
   input : 'org.buetow.ggaze.desktop.in',
   output : 'org.buetow.ggaze.desktop',
   configuration : desktop_conf,
   install : true,
   install_dir : join_paths(get_option('datadir'), 'applications'),
)

# The entry must stay a valid desktop file whatever the feature set (the
# tool is in desktop-file-utils, which the install step needs anyway).
desktop_file_validate = find_program('desktop-file-validate', required : false)
if desktop_file_validate.found()
   test('desktop_entry', desktop_file_validate,
      args : [ggaze_desktop],
      suite : 'unit')
endif

install_data('org.buetow.ggaze.metainfo.xml',
   install_dir : join_paths(get_option('datadir'), 'metainfo'))

install_data('org.buetow.ggaze.gschema.xml',
   install_dir : join_paths(get_option('datadir'), 'glib-2.0', 'schemas'))

install_data('icons/hicolor/scalable/apps/ggaze.svg',
   install_dir : join_paths(get_option('datadir'), 'icons/hicolor/scalable/apps'))

# The man page is made from its template at build time: the KEYBINDINGS
# section comes out of the key table the binary binds its keys from
# (shortcuts_dump_roff via build-aux/man-keys.c), so it cannot drift from
# the program -- the hand-kept page had lost a dozen keys. (A build-time
# run of a built program: a cross build needs an exe wrapper for it.)
man_keys = executable('ggaze-man-keys',
   ['../build-aux/man-keys.c', ggaze_conf_h],
   include_directories : [inc, src_inc],
   dependencies : ggaze_deps,
   link_with : ggaze_lib,
   install : false)
ggaze_man = custom_target('ggaze.1',
   input : 'ggaze.1.in',
   output : 'ggaze.1',
   command : [man_keys, '@INPUT@'],
   capture : true,
   install : true,
   install_dir : join_paths(get_option('mandir'), 'man1'))

gnome = import('gnome')
gnome.post_install(
   glib_compile_schemas : true,
   update_desktop_database : true,
   gtk_update_icon_cache : true,
)

# Compile the schema into the build tree so unit/integration tests can load it
# via GSETTINGS_SCHEMA_DIR without installing (and GSETTINGS_BACKEND=memory
# keeps writes in-process so tests never touch the user's dconf).
glib_compile_schemas = find_program('glib-compile-schemas')
ggaze_gschemas = custom_target(
   'ggaze-gschemas.compiled',
   input  : files('org.buetow.ggaze.gschema.xml'),
   output : 'gschemas.compiled',
   command: [glib_compile_schemas, '--targetdir', '@OUTDIR@',
             meson.current_source_dir()],
   build_by_default : true,
)
# Directory containing the compiled gschemas.compiled (consumed by tests).
ggaze_gschema_dir = meson.current_build_dir()