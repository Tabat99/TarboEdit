/* Headless calendar, preference and Cairo rendering regression tests. */
#include "festive-art.h"
#include <string.h>

static GKeyFile *load_config(void)
{
    const char *path = g_getenv("TARBOEDIT_TEST_FESTIVE_INI");
    g_assert_nonnull(path);
    GKeyFile *config = g_key_file_new();
    g_autoptr(GError) error = NULL;
    g_assert_true(g_key_file_load_from_file(config, path, G_KEY_FILE_NONE, &error));
    g_assert_no_error(error);
    return config;
}

static void dates(void)
{
    g_autoptr(GKeyFile) config = load_config();
    g_autoptr(GKeyFile) prefs = g_key_file_new();
    const struct { int y, m, d; FestiveTheme theme; } cases[] = {
        {2026, 1, 1, FESTIVE_NEW_YEAR}, {2026, 1, 2, FESTIVE_CHRISTMAS},
        {2026, 1, 12, FESTIVE_CHRISTMAS}, {2026, 1, 13, FESTIVE_OFF},
        {2026, 1, 26, FESTIVE_AUSTRALIA}, {2026, 3, 1, FESTIVE_ST_DAVID},
        {2026, 4, 2, FESTIVE_OFF}, {2026, 4, 3, FESTIVE_EASTER},
        {2026, 4, 5, FESTIVE_EASTER}, {2026, 4, 6, FESTIVE_EASTER},
        {2026, 4, 7, FESTIVE_OFF}, {2026, 4, 23, FESTIVE_ST_GEORGE},
        {2026, 7, 1, FESTIVE_CANADA}, {2026, 7, 4, FESTIVE_US_INDEPENDENCE},
        {2026, 10, 24, FESTIVE_OFF}, {2026, 10, 25, FESTIVE_HALLOWEEN},
        {2026, 10, 31, FESTIVE_HALLOWEEN}, {2026, 11, 1, FESTIVE_OFF},
        {2026, 11, 5, FESTIVE_BONFIRE}, {2026, 11, 30, FESTIVE_ST_ANDREW},
        {2026, 12, 11, FESTIVE_OFF}, {2026, 12, 12, FESTIVE_CHRISTMAS},
        {2026, 12, 30, FESTIVE_CHRISTMAS}, {2026, 12, 31, FESTIVE_NEW_YEAR},
        {2027, 3, 25, FESTIVE_OFF}, {2027, 3, 26, FESTIVE_EASTER},
        {2027, 3, 29, FESTIVE_EASTER}, {2027, 3, 30, FESTIVE_OFF},
        {2038, 4, 25, FESTIVE_EASTER}, {2026, 2, 29, FESTIVE_OFF},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); ++i)
        g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC,
            cases[i].y, cases[i].m, cases[i].d), ==, cases[i].theme);
    for (int i = FESTIVE_OFF + 1; i < FESTIVE_THEME_COUNT; ++i) {
        FestiveTheme theme = (FestiveTheme)i;
        g_assert_true(festive_theme_available(config, theme));
        g_autofree char *name = festive_theme_name(config, theme);
        g_assert_nonnull(name);
        g_assert_cmpuint(strlen(name), >, 0);
        g_assert_cmpint(festive_theme_from_id(festive_theme_id(theme)), ==, theme);
    }
}

static void settings_and_override(void)
{
    g_autoptr(GKeyFile) config = load_config();
    g_autoptr(GKeyFile) prefs = g_key_file_new();
    g_assert_true(festive_preference_enabled(prefs));
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 12, 25), ==, FESTIVE_CHRISTMAS);
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 6, 1), ==, FESTIVE_OFF);

    /* The old boolean and the former manual selector both migrate to on/off. */
    g_key_file_set_boolean(prefs, "Appearance", "Festive", FALSE);
    g_assert_false(festive_preference_enabled(prefs));
    g_key_file_set_boolean(prefs, "Appearance", "Festive", TRUE);
    g_assert_true(festive_preference_enabled(prefs));
    g_key_file_set_string(prefs, "Appearance", "FestiveTheme", "Disabled");
    g_assert_false(festive_preference_enabled(prefs));
    g_key_file_set_string(prefs, "Appearance", "FestiveTheme", "Automatic");
    g_assert_true(festive_preference_enabled(prefs));
    g_key_file_set_string(prefs, "Appearance", "FestiveTheme", "Halloween");
    g_assert_true(festive_preference_enabled(prefs));
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 12, 25), ==, FESTIVE_CHRISTMAS);

    festive_set_enabled(prefs, FALSE);
    g_assert_false(g_key_file_has_key(prefs, "Appearance", "FestiveTheme", NULL));
    g_assert_false(festive_preference_enabled(prefs));
    g_autofree char *before = g_key_file_to_data(prefs, NULL, NULL);
    for (int i = FESTIVE_OFF; i < FESTIVE_THEME_COUNT; ++i)
        g_assert_cmpint(festive_theme_on(config, prefs, (FestiveTheme)i, 2026, 12, 25), ==, (FestiveTheme)i);
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 12, 25), ==, FESTIVE_OFF);
    g_autofree char *after = g_key_file_to_data(prefs, NULL, NULL);
    g_assert_cmpstr(before, ==, after);
    festive_set_enabled(prefs, TRUE);
    g_assert_true(festive_preference_enabled(prefs));
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 12, 25), ==, FESTIVE_CHRISTMAS);
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_OFF, 2026, 12, 25), ==, FESTIVE_OFF);

    /* Verify the serialized state behaves identically after restarting. */
    g_autofree char *serialized = g_key_file_to_data(prefs, NULL, NULL);
    g_autoptr(GKeyFile) reload = g_key_file_new();
    g_assert_true(g_key_file_load_from_data(reload, serialized, strlen(serialized), G_KEY_FILE_NONE, NULL));
    g_assert_true(festive_preference_enabled(reload));
    g_assert_cmpint(festive_theme_on(config, reload, FESTIVE_AUTOMATIC, 2026, 12, 25), ==, FESTIVE_CHRISTMAS);
}

static void config_changes(void)
{
    g_autoptr(GKeyFile) config = load_config();
    g_autoptr(GKeyFile) prefs = g_key_file_new();
    g_key_file_set_boolean(config, "NewYear", "Enabled", FALSE);
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 12, 31), ==, FESTIVE_CHRISTMAS);
    g_key_file_set_string(config, "Christmas", "Start", "06-05");
    g_key_file_set_string(config, "Christmas", "End", "06-10");
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 6, 4), ==, FESTIVE_OFF);
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 6, 5), ==, FESTIVE_CHRISTMAS);
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 6, 10), ==, FESTIVE_CHRISTMAS);
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 6, 11), ==, FESTIVE_OFF);
    g_key_file_set_string(config, "Christmas", "Start", "02-31");
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 6, 5), ==, FESTIVE_OFF);
    g_key_file_set_string(config, "Easter", "Start", "EasterSunday+1000");
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_AUTOMATIC, 2026, 4, 5), ==, FESTIVE_OFF);
    g_key_file_set_boolean(config, "Halloween", "Enabled", FALSE);
    g_assert_false(festive_theme_available(config, FESTIVE_HALLOWEEN));
    g_assert_true(festive_preference_enabled(prefs));
    g_assert_cmpint(festive_theme_on(config, prefs, FESTIVE_HALLOWEEN, 2026, 10, 31), ==, FESTIVE_OFF);
}

/* Exercise the real GApplication option parser without needing a GTK display. */
typedef struct {
    gboolean testing;
    gboolean expected_testing;
    int opened;
    int activated;
} LaunchCheck;

static void launch_activated(GApplication *application, gpointer data)
{
    (void)application;
    LaunchCheck *check = data;
    g_assert_cmpint(check->testing, ==, check->expected_testing);
    ++check->activated;
}

static void launch_opened(GApplication *application, GFile **files, gint count,
                          const char *hint, gpointer data)
{
    (void)application;
    (void)files;
    (void)hint;
    LaunchCheck *check = data;
    g_assert_cmpint(check->testing, ==, check->expected_testing);
    check->opened += count;
}

static void check_launch(int argc, char **argv, gboolean testing, int opened)
{
    LaunchCheck check = {FALSE, testing, 0, 0};
    g_autoptr(GApplication) app = g_application_new(NULL,
        G_APPLICATION_NON_UNIQUE | G_APPLICATION_HANDLES_OPEN);
    festive_register_testing_option(app, &check.testing);
    g_signal_connect(app, "activate", G_CALLBACK(launch_activated), &check);
    g_signal_connect(app, "open", G_CALLBACK(launch_opened), &check);
    g_assert_cmpint(g_application_run(app, argc, argv), ==, 0);
    if (opened < 0) {
        /* GLib versions may also forward the option terminator as a file.
         * What matters here is that the literal flag never enables testing. */
        g_assert_cmpint(check.opened, >, 0);
        g_assert_cmpint(check.activated, ==, 0);
    } else {
        g_assert_cmpint(check.opened, ==, opened);
        g_assert_cmpint(check.activated, ==, opened ? 0 : 1);
    }
    g_assert_cmpint(check.testing, ==, testing);
}

static void testing_option(void)
{
    char *normal[] = {"tarboedit", NULL};
    char *test[] = {"tarboedit", "--festivetesting", NULL};
    char *with_file[] = {"tarboedit", "--festivetesting", "example.txt", NULL};
    char *literal_file[] = {"tarboedit", "--", "--festivetesting", NULL};

    check_launch(1, normal, FALSE, 0);
    check_launch(2, test, TRUE, 0);
    check_launch(3, with_file, TRUE, 1);
    check_launch(3, literal_file, FALSE, -1);
}

static void draw_themes(void)
{
    for (int i = FESTIVE_OFF + 1; i < FESTIVE_THEME_COUNT; ++i) {
        if (i == FESTIVE_CHRISTMAS)
            continue; /* Existing Christmas renderer is part of the GTK title bar. */
        for (int h = 26; h <= 34; h += 8) {
            for (int light = 0; light <= 1; ++light) {
                cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 500, h);
                cairo_t *cr = cairo_create(surface);
                festive_art_draw(cr, (FestiveTheme)i, 500, h, 100, 400, h == 34 ? 1.2 : 1.0, 0, light);
                cairo_surface_flush(surface);
                g_assert_cmpint(cairo_status(cr), ==, CAIRO_STATUS_SUCCESS);
                g_assert_cmpint(cairo_surface_status(surface), ==, CAIRO_STATUS_SUCCESS);
                unsigned char *pixels = cairo_image_surface_get_data(surface);
                int stride = cairo_image_surface_get_stride(surface);
                guint painted = 0;
                for (int y = 0; y < h; ++y)
                    for (int x = 75; x < 125; ++x) {
                        guint32 pixel;
                        memcpy(&pixel, pixels + y * stride + x * 4, sizeof(pixel));
                        painted += (pixel >> 24) != 0;
                    }
                g_assert_cmpuint(painted, >, 20);
                festive_art_draw(cr, (FestiveTheme)i, 500, h, 100, 400, h == 34 ? 1.2 : 1.0, 1500, light);
                g_assert_cmpint(cairo_status(cr), ==, CAIRO_STATUS_SUCCESS);
                cairo_destroy(cr);
                cairo_surface_destroy(surface);
            }
        }
    }
}

/* Compare the complete renderer with and without its secondary motif. This
 * isolates the scene from identical drifting background particles. */
static void wide_motif_bounds(void)
{
    const FestiveTheme themes[] = {FESTIVE_ST_GEORGE, FESTIVE_AUSTRALIA};
    const int heights[] = {22, 26, 34, 48};
    const guint64 frames[] = {0, 400, 800, 1600, 3600, 3890, 4200, 4790, 5390};
    const int width = 320, centre = 160;
    for (guint t = 0; t < G_N_ELEMENTS(themes); ++t) {
        FestiveTheme theme = themes[t];
        for (guint h = 0; h < G_N_ELEMENTS(heights); ++h) {
            int height = heights[h];
            for (int light = 0; light < 2; ++light) {
                double max_scale = height >= 34 ? 1.2 : 1.0;
                int half_width = festive_art_secondary_half_width(theme, height, max_scale);
                g_assert_cmpint(half_width, >, 10);
                guint64 previous_signature = 0;
                gboolean changed = FALSE;
                for (guint f = 0; f < G_N_ELEMENTS(frames); ++f) {
                    cairo_surface_t *base = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
                    cairo_surface_t *scene = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
                    cairo_t *a = cairo_create(base), *b = cairo_create(scene);
                    festive_art_draw(a, theme, width, height, 0, 0, max_scale, frames[f], light);
                    festive_art_draw(b, theme, width, height, 0, centre, max_scale, frames[f], light);
                    g_assert_cmpint(cairo_status(a), ==, CAIRO_STATUS_SUCCESS);
                    g_assert_cmpint(cairo_status(b), ==, CAIRO_STATUS_SUCCESS);
                    cairo_surface_flush(base);
                    cairo_surface_flush(scene);
                    unsigned char *ap = cairo_image_surface_get_data(base);
                    unsigned char *bp = cairo_image_surface_get_data(scene);
                    int as = cairo_image_surface_get_stride(base);
                    int bs = cairo_image_surface_get_stride(scene);
                    guint pixels = 0;
                    guint64 signature = 14695981039346656037ULL;
                    for (int y = 0; y < height; ++y)
                        for (int x = 0; x < width; ++x) {
                            guint32 before, after;
                            memcpy(&before, ap + y * as + x * 4, sizeof(before));
                            memcpy(&after, bp + y * bs + x * 4, sizeof(after));
                            if (before != after) {
                                g_assert_cmpint(x, >=, centre - half_width);
                                g_assert_cmpint(x, <=, centre + half_width);
                                g_assert_cmpint(y, >, 0);
                                ++pixels;
                                signature = (signature ^ ((guint64)after + x + y * width)) * 1099511628211ULL;
                            }
                        }
                    g_assert_cmpuint(pixels, >, 20);
                    if (f && signature != previous_signature)
                        changed = TRUE;
                    previous_signature = signature;
                    cairo_destroy(a);
                    cairo_destroy(b);
                    cairo_surface_destroy(base);
                    cairo_surface_destroy(scene);
                }
                g_assert_true(changed);
            }
        }
    }
    /* Unchanged themes use their original fixed reservation. */
    g_assert_cmpint(festive_art_secondary_half_width(FESTIVE_CHRISTMAS, 34, 1.2), ==, 0);
    g_assert_cmpint(festive_art_secondary_half_width(FESTIVE_ST_DAVID, 34, 1.2), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/festive/dates", dates);
    g_test_add_func("/festive/settings-and-override", settings_and_override);
    g_test_add_func("/festive/config-changes", config_changes);
    g_test_add_func("/festive/testing-option", testing_option);
    g_test_add_func("/festive/draw-themes", draw_themes);
    g_test_add_func("/festive/wide-motif-bounds", wide_motif_bounds);
    return g_test_run();
}
