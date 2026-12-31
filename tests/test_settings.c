/* test_settings.c — plain-C unit tests for the GSettings wrapper.
 *
 * Uses the memory GSettings backend (GSETTINGS_BACKEND=memory, set in the
 * meson env) and the schema compiled into the build tree (GSETTINGS_SCHEMA_DIR
 * -> build/data). No display needed; no user dconf is touched. */
#include "settings.h"

#include <glib.h>
#include <math.h>

static Settings *
new_settings(void) {
   Settings *p_s = settings_new();
   g_assert_nonnull(p_s);
   /* Start each test from a clean slate: reset everything to defaults. */
   g_settings_reset(settings_get_gsettings(p_s), "sort");
   g_settings_reset(settings_get_gsettings(p_s), "wrap");
   g_settings_reset(settings_get_gsettings(p_s), "background");
   g_settings_reset(settings_get_gsettings(p_s), "scroll-behavior");
   g_settings_reset(settings_get_gsettings(p_s), "slideshow-delay");
   g_settings_reset(settings_get_gsettings(p_s), "thumbnail-size");
   g_settings_reset(settings_get_gsettings(p_s), "hide-trashed");
   g_settings_reset(settings_get_gsettings(p_s), "hide-raw-sidecars");
   g_settings_reset(settings_get_gsettings(p_s), "enhance-preview-thumbnails");
   g_settings_reset(settings_get_gsettings(p_s), "destinations");
   g_settings_reset(settings_get_gsettings(p_s), "editors");
   g_settings_reset(settings_get_gsettings(p_s), "scripts");
   g_settings_reset(settings_get_gsettings(p_s), "enhance-presets");
   return (p_s);
}

/* TRUE iff the schema's range for c_key admits p_value (floating; sunk
 * here). Asked of the schema itself: g_settings_set_*() with a value
 * outside the range warns, which the test harness treats as fatal. */
static gboolean
schema_accepts(Settings *p_s, const char *c_key, GVariant *p_value) {
   GSettingsSchema *p_schema = NULL;
   g_object_get(settings_get_gsettings(p_s), "settings-schema", &p_schema,
                NULL);
   GSettingsSchemaKey *p_key = g_settings_schema_get_key(p_schema, c_key);
   g_variant_ref_sink(p_value);
   gboolean b_ok = g_settings_schema_key_range_check(p_key, p_value);
   g_variant_unref(p_value);
   g_settings_schema_key_unref(p_key);
   g_settings_schema_unref(p_schema);
   return (b_ok);
}

static void
test_scalars_roundtrip(void) {
   Settings *p_s = new_settings();
   /* Defaults from the schema. */
   g_assert_cmpint(settings_get_sort(p_s), ==, GGAZE_SORT_NAME);
   g_assert_cmpint(settings_get_background(p_s), ==, GGAZE_BG_DARK);
   g_assert_cmpint(settings_get_scroll_behavior(p_s), ==, GGAZE_SCROLL_ZOOM);
   g_assert_true(settings_get_wrap(p_s));
   g_assert_false(settings_get_compact_grid(p_s));
   settings_set_compact_grid(p_s, TRUE);
   g_assert_true(settings_get_compact_grid(p_s));
   g_assert_false(settings_get_hide_trashed(p_s));
   g_assert_true(settings_get_hide_raw(p_s));
   g_assert_true(settings_get_enhance_preview_thumbnails(p_s));
   g_assert_cmpfloat(settings_get_slideshow_delay(p_s), ==, 3.0);
   g_assert_cmpint(settings_get_thumbnail_size(p_s), ==, 128);

   /* Round-trip every scalar. */
   settings_set_sort(p_s, GGAZE_SORT_SIZE);
   g_assert_cmpint(settings_get_sort(p_s), ==, GGAZE_SORT_SIZE);
   settings_set_background(p_s, GGAZE_BG_CHECKER);
   g_assert_cmpint(settings_get_background(p_s), ==, GGAZE_BG_CHECKER);
   settings_set_scroll_behavior(p_s, GGAZE_SCROLL_NAVIGATE);
   g_assert_cmpint(settings_get_scroll_behavior(p_s), ==,
                   GGAZE_SCROLL_NAVIGATE);
   settings_set_wrap(p_s, FALSE);
   g_assert_false(settings_get_wrap(p_s));
   settings_set_hide_trashed(p_s, TRUE);
   g_assert_true(settings_get_hide_trashed(p_s));
   settings_set_hide_raw(p_s, FALSE);
   g_assert_false(settings_get_hide_raw(p_s));
   settings_set_enhance_preview_thumbnails(p_s, FALSE);
   g_assert_false(settings_get_enhance_preview_thumbnails(p_s));
   settings_set_slideshow_delay(p_s, 0.25);
   g_assert_cmpfloat(settings_get_slideshow_delay(p_s), ==, 0.25);
   settings_set_thumbnail_size(p_s, 256);
   g_assert_cmpint(settings_get_thumbnail_size(p_s), ==, 256);
   /* vo4: both are bounded, at the setter and in the schema (a <range>).
    * A delay of 1e12 s used to be stored as it came and overflowed the
    * slideshow timer's millisecond count; a thumbnail size of 5 or
    * 100000 px reached the grid. */
   settings_set_slideshow_delay(p_s, 1e12);
   g_assert_cmpfloat(settings_get_slideshow_delay(p_s), ==,
                     SETTINGS_SLIDESHOW_DELAY_MAX);
   settings_set_slideshow_delay(p_s, 0.0);
   g_assert_cmpfloat(settings_get_slideshow_delay(p_s), ==,
                     SETTINGS_SLIDESHOW_DELAY_MIN);
   settings_set_slideshow_delay(p_s, (gdouble)NAN);
   g_assert_cmpfloat(settings_get_slideshow_delay(p_s), ==,
                     SETTINGS_SLIDESHOW_DELAY_MIN);
   settings_set_thumbnail_size(p_s, 100000);
   g_assert_cmpint(settings_get_thumbnail_size(p_s), ==,
                   SETTINGS_THUMBNAIL_SIZE_MAX);
   settings_set_thumbnail_size(p_s, 5);
   g_assert_cmpint(settings_get_thumbnail_size(p_s), ==,
                   SETTINGS_THUMBNAIL_SIZE_MIN);
   /* The schema refuses what the wrapper would have clamped: another
    * writer (dconf, gsettings set) cannot store it either. */
   g_assert_false(
      schema_accepts(p_s, "slideshow-delay", g_variant_new_double(1e12)));
   g_assert_true(
      schema_accepts(p_s, "slideshow-delay", g_variant_new_double(2.5)));
   g_assert_false(
      schema_accepts(p_s, "thumbnail-size", g_variant_new_int32(5)));
   g_assert_true(
      schema_accepts(p_s, "thumbnail-size", g_variant_new_int32(256)));

   settings_delete(p_s);
}

static void
test_pair_valid(void) {
   g_assert_true(settings_pair_valid("Photos", "/home/p/Photos", TRUE));
   g_assert_true(settings_pair_valid("gimp", "gimp %f", FALSE));
   g_assert_false(settings_pair_valid("", "/x", TRUE));
   g_assert_false(settings_pair_valid("x", "", TRUE));
   g_assert_false(settings_pair_valid(NULL, "/x", TRUE));
   g_assert_false(settings_pair_valid("x", NULL, TRUE));
   /* Relative destinations explicitly name a child of the source folder. */
   g_assert_true(settings_pair_valid("Rel", "./Keep", TRUE));
   g_assert_true(settings_pair_valid("Rel", "./Edit/For print", TRUE));
   g_assert_false(settings_pair_valid("Rel", ".", TRUE));
   g_assert_false(settings_pair_valid("Rel", "./", TRUE));
   g_assert_false(settings_pair_valid("Rel", "./Keep/", TRUE));
   g_assert_false(settings_pair_valid("Rel", ".//Keep", TRUE));
   g_assert_false(settings_pair_valid("Rel", "./Keep//Print", TRUE));
   g_assert_false(settings_pair_valid("Rel", "./Keep/.", TRUE));
   g_assert_false(settings_pair_valid("Rel", "./Keep/../Print", TRUE));
   g_assert_false(settings_pair_valid("Rel", "./../Print", TRUE));
   g_assert_false(settings_pair_valid("Rel", "relative/path", TRUE));
   g_assert_true(settings_pair_valid("Rel", "relative/path", FALSE));
}

static GPtrArray *
make_pairs(const char *const *c_specs, guint u_n) {
   GPtrArray *p = g_ptr_array_new_with_free_func(settings_pair_free);
   for (guint i = 0; i < u_n; i++) {
      SettingsPair *pr = g_new(SettingsPair, 1);
      pr->c_name       = g_strdup(c_specs[i * 2]);
      pr->c_value      = g_strdup(c_specs[i * 2 + 1]);
      g_ptr_array_add(p, pr);
   }
   return (p);
}

static void
check_pairs(const GPtrArray *p, const char *const *c_specs, guint u_n) {
   g_assert_cmpint(p->len, ==, u_n);
   for (guint i = 0; i < u_n; i++) {
      const SettingsPair *pr = g_ptr_array_index((GPtrArray *)p, i);
      g_assert_cmpstr(pr->c_name, ==, c_specs[i * 2]);
      g_assert_cmpstr(pr->c_value, ==, c_specs[i * 2 + 1]);
   }
}

static void
test_destinations_roundtrip(void) {
   Settings  *p_s = new_settings();
   GPtrArray *p   = settings_get_destinations(p_s);
   g_assert_cmpint(p->len, ==, 0);
   g_ptr_array_unref(p);

   const char *const specs[] = {"Photos", "/home/p/Photos", "Out", "./Picks"};
   GPtrArray        *in      = make_pairs(specs, 2);
   guint             u_ok    = settings_set_destinations(p_s, in);
   g_assert_cmpuint(u_ok, ==, 2);
   g_ptr_array_unref(in);

   p = settings_get_destinations(p_s);
   check_pairs(p, specs, 2);
   g_ptr_array_unref(p);
   settings_delete(p_s);
}

static void
test_destinations_reject_bad(void) {
   Settings *p_s = new_settings();
   /* mixed valid/invalid: empty name, bare path, empty value. */
   const char *const specs[] = {
      "",      "/home/p/Photos", /* bad: empty name */
      "Rel",   "relative",       /* bad: no ./ prefix */
      "Good",  "/tmp/g",         /* good */
      "Empty", "",               /* bad: empty value */
      "Also",  "/var/x",         /* good */
   };
   GPtrArray *in   = make_pairs(specs, 5);
   guint      u_ok = settings_set_destinations(p_s, in);
   g_assert_cmpuint(u_ok, ==, 2);
   g_ptr_array_unref(in);

   GPtrArray *p = settings_get_destinations(p_s);
   g_assert_cmpint(p->len, ==, 2);
   const SettingsPair *a = g_ptr_array_index(p, 0);
   g_assert_cmpstr(a->c_name, ==, "Good");
   const SettingsPair *b = g_ptr_array_index(p, 1);
   g_assert_cmpstr(b->c_name, ==, "Also");
   g_ptr_array_unref(p);
   settings_delete(p_s);
}

/* do4: the lists are validated when READ too. A value stored behind the
 * setters' back (gsettings set ..., dconf-editor) used to reach the engines
 * as it stood: a destination "rel/x" or "~/keep" is a path relative to the
 * process's working directory for the mover. */
static void
test_lists_drop_invalid_on_read(void) {
   Settings *p_s  = new_settings();
   GVariant *p_in = g_variant_new_parsed(
      "[('ok', '/tmp/x'), ('bad', 'rel/x'), ('tilde', '~/keep'), ('', '/y'),"
      " ('empty', '')]");
   g_assert_true(
      g_settings_set_value(settings_get_gsettings(p_s), "destinations", p_in));
   GPtrArray *p = settings_get_destinations(p_s);
   g_assert_cmpuint(p->len, ==, 1);
   g_assert_cmpstr(((const SettingsPair *)g_ptr_array_index(p, 0))->c_name, ==,
                   "ok");
   g_ptr_array_unref(p);

   /* A command list has no path rule: only empty halves are dropped. */
   p_in = g_variant_new_parsed("[('gimp', 'gimp %f'), ('', 'x'), ('y', '')]");
   g_assert_true(
      g_settings_set_value(settings_get_gsettings(p_s), "editors", p_in));
   p = settings_get_editors(p_s);
   g_assert_cmpuint(p->len, ==, 1);
   g_assert_cmpstr(((const SettingsPair *)g_ptr_array_index(p, 0))->c_value, ==,
                   "gimp %f");
   g_ptr_array_unref(p);
   settings_delete(p_s);
}

static void
test_editors_scripts_presets(void) {
   Settings *p_s = new_settings();
   /* editors/scripts/presets accept arbitrary non-empty commands (no path
    * requirement), and round-trip order. */
   const char *const ed[]  = {"gimp", "gimp %f", "identify", "identify %f"};
   GPtrArray        *in_ed = make_pairs(ed, 2);
   g_assert_cmpuint(settings_set_editors(p_s, in_ed), ==, 2);
   g_ptr_array_unref(in_ed);
   GPtrArray *p_ed = settings_get_editors(p_s);
   check_pairs(p_ed, ed, 2);
   g_ptr_array_unref(p_ed);

   const char *const sc[]  = {"resize", "convert %f -resize 50%% %f.out"};
   GPtrArray        *in_sc = make_pairs(sc, 1);
   g_assert_cmpuint(settings_set_scripts(p_s, in_sc), ==, 1);
   g_ptr_array_unref(in_sc);
   GPtrArray *p_sc = settings_get_scripts(p_s);
   check_pairs(p_sc, sc, 1);
   g_ptr_array_unref(p_sc);

   const char *const pr[]  = {"Warm", "gegl:exposure exposure=0.5"};
   GPtrArray        *in_pr = make_pairs(pr, 1);
   g_assert_cmpuint(settings_set_enhance_presets(p_s, in_pr), ==, 1);
   g_ptr_array_unref(in_pr);
   GPtrArray *p_pr = settings_get_enhance_presets(p_s);
   check_pairs(p_pr, pr, 1);
   g_ptr_array_unref(p_pr);

   /* Clearing: NULL empties the list and returns 0. */
   g_assert_cmpuint(settings_set_editors(p_s, NULL), ==, 0);
   GPtrArray *empty = settings_get_editors(p_s);
   g_assert_cmpint(empty->len, ==, 0);
   g_ptr_array_unref(empty);
   settings_delete(p_s);
}

static void
test_get_gsettings_nonnull(void) {
   Settings *p_s = new_settings();
   g_assert_nonnull(settings_get_gsettings(p_s));
   g_assert_true(G_IS_SETTINGS(settings_get_gsettings(p_s)));
   settings_delete(p_s);
}

int
main(int argc, char **argv) {
   g_test_init(&argc, &argv, NULL);
   g_test_add_func("/settings/scalars_roundtrip", test_scalars_roundtrip);
   g_test_add_func("/settings/pair_valid", test_pair_valid);
   g_test_add_func("/settings/destinations_roundtrip",
                   test_destinations_roundtrip);
   g_test_add_func("/settings/destinations_reject_bad",
                   test_destinations_reject_bad);
   g_test_add_func("/settings/lists_drop_invalid_on_read",
                   test_lists_drop_invalid_on_read);
   g_test_add_func("/settings/editors_scripts_presets",
                   test_editors_scripts_presets);
   g_test_add_func("/settings/get_gsettings", test_get_gsettings_nonnull);
   return (g_test_run());
}
