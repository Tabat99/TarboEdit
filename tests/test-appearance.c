/* Headless regression tests for the extracted appearance stylesheet. */
#include "appearance.h"
#include "session.h"
#include <glib/gstdio.h>
#include <string.h>

/* The stylesheet builder does not invoke coordinator services. Keep these
 * link-time stubs explicit so an accidental UI dependency fails the tests. */
void editor_show_error(Editor *editor, const char *title, const char *detail)
{
    (void)editor;
    (void)title;
    (void)detail;
    g_assert_not_reached();
}

gboolean editor_save_preferences(Editor *editor)
{
    (void)editor;
    g_assert_not_reached();
    return FALSE;
}

void editor_schedule_session_checkpoint(Editor *editor)
{
    (void)editor;
    g_assert_not_reached();
}

static void assert_loadable_css(const char *css)
{
    g_autoptr(GtkCssProvider) provider = gtk_css_provider_new();
    g_autoptr(GError) error = NULL;
    g_assert_true(gtk_css_provider_load_from_data(provider, css, -1, &error));
    g_assert_no_error(error);
}

static void theme_and_outline(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-appearance-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autoptr(Preferences) preferences = preferences_new(dir);
    GKeyFile *keys = preferences_key_file(preferences);

    for (gboolean dark = FALSE; dark <= TRUE; ++dark) {
        for (gboolean visible = FALSE; visible <= TRUE; ++visible) {
            g_key_file_set_boolean(keys, "Appearance", "EditorOutline", visible);
            g_autofree char *css = appearance_build_css(preferences, dark);
            g_assert_nonnull(css);
            assert_loadable_css(css);
#ifdef G_OS_WIN32
            g_assert_nonnull(strstr(css, "headerbar.tarbo-header { min-height: 34px;"));
            g_assert_nonnull(strstr(css, "button.titlebutton { min-height: 22px; min-width: 22px; }"));
            g_assert_nonnull(strstr(css, "button.titlebutton image { -gtk-icon-transform: scale(1.2); }"));
#else
            g_assert_nonnull(strstr(css, "headerbar.tarbo-header { min-height: 26px;"));
            g_assert_null(strstr(css, "-gtk-icon-transform: scale(1.2);"));
#endif
            g_assert_nonnull(strstr(css, dark ? "@define-color tarbo_surface #23272e;" :
                                               "@define-color tarbo_surface #f5f6f8;"));
            g_assert_nonnull(strstr(css, visible ? "border: 1px solid alpha(@tarbo_editor_frame, 0.45);" :
                                                 "border: 0 none; border-radius: 0;"));
        }
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void outline_colours(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-appearance-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autoptr(Preferences) preferences = preferences_new(dir);
    GKeyFile *keys = preferences_key_file(preferences);

    /* A valid configured RGB value is retained; malformed values fall
     * back to the same safe light/dark defaults as the original editor. */
    g_key_file_set_string(keys, "Appearance", "EditorOutlineDark", "123456");
    g_key_file_set_string(keys, "Appearance", "EditorOutlineLight", "invalid");
    g_autofree char *dark = appearance_build_css(preferences, TRUE);
    g_autofree char *light = appearance_build_css(preferences, FALSE);
    g_assert_nonnull(strstr(dark, "@define-color tarbo_editor_frame #123456;"));
    g_assert_nonnull(strstr(light, "@define-color tarbo_editor_frame #aeb8c7;"));
    assert_loadable_css(dark);
    assert_loadable_css(light);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* A custom language scheme inherits from Follow appearance, which in turn
 * inherits the base palette. Ensure both gutters and current-line numbers
 * use those resolved colours in either appearance. */
static void inherited_gutter_colours(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-gutter-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);

    const struct {
        const char *mode, *editor_bg, *editor_fg, *gutter_bg, *gutter_fg, *current_bg, *current_fg;
        const char *gutter_css, *current_css, *edge_css;
    } cases[] = {
        {"dark", "#262626", "#dedede", "#1a1a1a", "#969696", "#242424", "#ffffff",
         "background-color: rgb(26,26,26); color: rgb(150,150,150);",
         "background-color: rgb(36,36,36); color: rgb(255,255,255);",
         "background-color: rgb(38,38,38); border-color: rgb(38,38,38);"},
        {"light", "#dedede", "#262626", "#eeeeec", "#303030", "#f8f7f6", "#161616",
         "background-color: rgb(238,238,236); color: rgb(48,48,48);",
         "background-color: rgb(248,247,246); color: rgb(22,22,22);",
         "background-color: rgb(222,222,222); border-color: rgb(222,222,222);"},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); ++i) {
        g_autofree char *base = g_strdup(i == 0 ? "tarbo-dark-grey" : "classic");
        g_autofree char *appearance = g_strdup_printf("tarbo-appearance-%s", cases[i].mode);
        g_autofree char *profile = g_strdup_printf("tarbo-profile-test-%s", cases[i].mode);
        g_autofree char *base_filename = g_strconcat(base, ".xml", NULL);
        g_autofree char *appearance_filename = g_strconcat(appearance, ".xml", NULL);
        g_autofree char *profile_filename = g_strconcat(profile, ".xml", NULL);
        g_autofree char *base_path = g_build_filename(dir, base_filename, NULL);
        g_autofree char *appearance_path = g_build_filename(dir, appearance_filename, NULL);
        g_autofree char *profile_path = g_build_filename(dir, profile_filename, NULL);
        g_autofree char *base_xml = g_strdup_printf(
            "<style-scheme id=\"%s\" name=\"Base\" version=\"1.0\">"
            "<style name=\"line-numbers\" background=\"%s\" foreground=\"%s\"/>"
            "<style name=\"current-line-number\" background=\"%s\" foreground=\"%s\"/>"
            "</style-scheme>", base, cases[i].gutter_bg, cases[i].gutter_fg,
            cases[i].current_bg, cases[i].current_fg);
        g_autofree char *appearance_xml = g_strdup_printf(
            "<style-scheme id=\"%s\" name=\"Appearance\" version=\"1.0\" parent-scheme=\"%s\">"
            "<style name=\"text\" background=\"%s\" foreground=\"%s\"/>"
            "</style-scheme>", appearance, base, cases[i].editor_bg, cases[i].editor_fg);
        g_autofree char *profile_xml = g_strdup_printf(
            "<style-scheme id=\"%s\" name=\"Profile\" version=\"1.0\" parent-scheme=\"%s\">"
            "<style name=\"def:comment\" foreground=\"#638776\"/>"
            "</style-scheme>", profile, appearance);
        g_assert_true(g_file_set_contents(base_path, base_xml, -1, &error));
        g_assert_no_error(error);
        g_assert_true(g_file_set_contents(appearance_path, appearance_xml, -1, &error));
        g_assert_no_error(error);
        g_assert_true(g_file_set_contents(profile_path, profile_xml, -1, &error));
        g_assert_no_error(error);

        GtkSourceStyleSchemeManager *manager = gtk_source_style_scheme_manager_new();
        gtk_source_style_scheme_manager_prepend_search_path(manager, dir);
        GtkSourceStyleScheme *scheme = gtk_source_style_scheme_manager_get_scheme(manager, profile);
        g_assert_nonnull(scheme);

        GdkRGBA background, foreground;
        g_assert_true(gdk_rgba_parse(&background, cases[i].editor_bg));
        g_assert_true(gdk_rgba_parse(&foreground, cases[i].editor_fg));
        g_autofree char *css = appearance_build_scheme_edges_css(manager, scheme, &background, &foreground);
        assert_loadable_css(css);
        g_assert_nonnull(strstr(css, "textview.tarbo-document border.left"));
        g_assert_nonnull(strstr(css, cases[i].gutter_css));
        g_assert_nonnull(strstr(css, cases[i].current_css));
        g_assert_nonnull(strstr(css, cases[i].edge_css));

        g_object_unref(manager);
        g_assert_cmpint(g_remove(profile_path), ==, 0);
        g_assert_cmpint(g_remove(appearance_path), ==, 0);
        g_assert_cmpint(g_remove(base_path), ==, 0);
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void gutter_colour_fallback(void)
{
    GdkRGBA background, foreground;
    g_assert_true(gdk_rgba_parse(&background, "#262626"));
    g_assert_true(gdk_rgba_parse(&foreground, "#dedede"));
    g_autofree char *css = appearance_build_scheme_edges_css(NULL, NULL, &background, &foreground);
    assert_loadable_css(css);
    g_assert_nonnull(strstr(css, "background-color: rgb(38,38,38); color: rgb(222,222,222);"));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/appearance/theme-and-outline", theme_and_outline);
    g_test_add_func("/appearance/outline-colours", outline_colours);
    g_test_add_func("/appearance/inherited-gutter-colours", inherited_gutter_colours);
    g_test_add_func("/appearance/gutter-colour-fallback", gutter_colour_fallback);
    return g_test_run();
}
