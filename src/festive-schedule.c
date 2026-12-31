#include "festive-schedule.h"
#include <stdlib.h>
#include <string.h>

#define GROUP "Appearance"
#define RESOURCE "/org/tarboedit/TarboEdit/festive.ini"

static const char *const ids[FESTIVE_THEME_COUNT] = {
    [FESTIVE_AUTOMATIC] = "Automatic", [FESTIVE_OFF] = "Disabled",
    [FESTIVE_ST_GEORGE] = "StGeorge", [FESTIVE_ST_DAVID] = "StDavid",
    [FESTIVE_ST_ANDREW] = "StAndrew", [FESTIVE_US_INDEPENDENCE] = "IndependenceDay",
    [FESTIVE_CANADA] = "CanadaDay", [FESTIVE_AUSTRALIA] = "AustraliaDay",
    [FESTIVE_CHRISTMAS] = "Christmas", [FESTIVE_HALLOWEEN] = "Halloween",
    [FESTIVE_EASTER] = "Easter", [FESTIVE_NEW_YEAR] = "NewYear",
    [FESTIVE_BONFIRE] = "BonfireNight"
};

GKeyFile *festive_config_load(void)
{
    GKeyFile *config = g_key_file_new();
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = g_resources_lookup_data(RESOURCE, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
    if (bytes) {
        gsize length;
        const char *data = g_bytes_get_data(bytes, &length);
        if (g_key_file_load_from_data(config, data, length, G_KEY_FILE_NONE, &error))
            return config;
    }
    g_warning("Could not load festive configuration: %s", error ? error->message : "invalid INI");
    g_key_file_unref(config);
    return g_key_file_new();
}

const char *festive_theme_id(FestiveTheme theme)
{
    return theme >= FESTIVE_AUTOMATIC && theme < FESTIVE_THEME_COUNT ?
        ids[theme] : ids[FESTIVE_AUTOMATIC];
}

FestiveTheme festive_theme_from_id(const char *id)
{
    for (int i = 0; i < FESTIVE_THEME_COUNT; ++i)
        if (g_strcmp0(id, ids[i]) == 0)
            return (FestiveTheme)i;
    return FESTIVE_AUTOMATIC;
}

char *festive_theme_name(GKeyFile *config, FestiveTheme theme)
{
    const char *id = festive_theme_id(theme);
    char *name = theme > FESTIVE_OFF && theme < FESTIVE_THEME_COUNT ?
        g_key_file_get_string(config, id, "Name", NULL) : NULL;
    if (name && *name)
        return name;
    g_free(name);
    return g_strdup(id);
}

gboolean festive_theme_available(GKeyFile *config, FestiveTheme theme)
{
    if (theme == FESTIVE_AUTOMATIC || theme == FESTIVE_OFF)
        return TRUE;
    return theme > FESTIVE_OFF && theme < FESTIVE_THEME_COUNT &&
        g_key_file_get_boolean(config, festive_theme_id(theme), "Enabled", NULL);
}

gboolean festive_preference_enabled(GKeyFile *prefs)
{
    /* Migrate the previous theme selector: Disabled stays off; Automatic
     * and all manual themes become calendar-based on. Missing defaults on. */
    g_autofree char *id = g_key_file_get_string(prefs, GROUP, "FestiveTheme", NULL);
    if (id)
        return festive_theme_from_id(id) != FESTIVE_OFF;
    g_autoptr(GError) error = NULL;
    gboolean enabled = g_key_file_get_boolean(prefs, GROUP, "Festive", &error);
    return error ? TRUE : enabled;
}

void festive_set_enabled(GKeyFile *prefs, gboolean enabled)
{
    g_key_file_set_boolean(prefs, GROUP, "Festive", enabled);
    g_key_file_remove_key(prefs, GROUP, "FestiveTheme", NULL);
}

void festive_register_testing_option(GApplication *application, gboolean *enabled)
{
    const GOptionEntry entries[] = {
        {"festivetesting", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_NONE, enabled,
         "Enable the session-only festive theme test shortcut", NULL},
        {NULL, 0, 0, 0, NULL, NULL, NULL}
    };
    /* Non-NULL arg_data means GLib stores the result in this process only.
     * An invocation that opens files in another instance cannot enable it. */
    g_application_add_main_option_entries(application, entries);
}

/* Gregorian computus (Meeus/Jones/Butcher), valid for Gregorian years. */
static void easter_sunday(int year, int *month, int *day)
{
    int a = year % 19, b = year / 100, c = year % 100;
    int h = (19 * a + b - b / 4 - (b - (b + 8) / 25 + 1) / 3 + 15) % 30;
    int l = (32 + 2 * (b % 4) + 2 * (c / 4) - h - c % 4) % 7;
    int m = (a + 11 * h + 22 * l) / 451;
    int n = h + l - 7 * m + 114;
    *month = n / 31;
    *day = n % 31 + 1;
}

static gboolean valid_date(int year, int month, int day)
{
    return year >= 1583 && year <= 9999 && month >= 1 && month <= 12 &&
           day >= 1 && day <= 31 && g_date_valid_dmy(day, month, year);
}

static int digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : -1;
}

/* Accept only an exact MM-DD or EasterSunday[+-N]. Return zero if invalid. */
static int calendar_date(const char *text, int year)
{
    if (!text)
        return 0;
    int month, day;
    if (strlen(text) == 5 && text[2] == '-' &&
        digit(text[0]) >= 0 && digit(text[1]) >= 0 &&
        digit(text[3]) >= 0 && digit(text[4]) >= 0) {
        month = digit(text[0]) * 10 + digit(text[1]);
        day = digit(text[3]) * 10 + digit(text[4]);
    } else if (g_str_has_prefix(text, "EasterSunday")) {
        const char *suffix = text + strlen("EasterSunday");
        long offset = 0;
        if (*suffix) {
            if ((*suffix != '+' && *suffix != '-') || digit(suffix[1]) < 0)
                return 0;
            char *end;
            offset = strtol(suffix, &end, 10);
            if (*end || offset < -60 || offset > 60)
                return 0;
        }
        easter_sunday(year, &month, &day);
        g_autoptr(GDateTime) base = g_date_time_new_utc(year, month, day, 0, 0, 0);
        g_autoptr(GDateTime) date = base ? g_date_time_add_days(base, (gint)offset) : NULL;
        if (!date || g_date_time_get_year(date) != year)
            return 0;
        month = g_date_time_get_month(date);
        day = g_date_time_get_day_of_month(date);
    } else {
        return 0;
    }
    return valid_date(year, month, day) ? month * 100 + day : 0;
}

static FestiveTheme scheduled_theme(GKeyFile *config, int year, int month, int day)
{
    if (!valid_date(year, month, day))
        return FESTIVE_OFF;
    FestiveTheme best = FESTIVE_OFF;
    int best_priority = G_MININT;
    int today = month * 100 + day;
    for (int i = FESTIVE_OFF + 1; i < FESTIVE_THEME_COUNT; ++i) {
        FestiveTheme theme = (FestiveTheme)i;
        if (!festive_theme_available(config, theme))
            continue;
        const char *id = festive_theme_id(theme);
        g_autofree char *start_text = g_key_file_get_string(config, id, "Start", NULL);
        g_autofree char *end_text = g_key_file_get_string(config, id, "End", NULL);
        int start = calendar_date(start_text, year), end = calendar_date(end_text, year);
        if (!start || !end)
            continue;
        gboolean active = start <= end ? today >= start && today <= end :
                                           today >= start || today <= end;
        int priority = g_key_file_get_integer(config, id, "Priority", NULL);
        if (active && (best == FESTIVE_OFF || priority > best_priority)) {
            best = theme;
            best_priority = priority;
        }
    }
    return best;
}

FestiveTheme festive_theme_on(GKeyFile *config, GKeyFile *prefs, FestiveTheme test,
                              int year, int month, int day)
{
    if (test != FESTIVE_AUTOMATIC && festive_theme_available(config, test))
        return test;
    return festive_preference_enabled(prefs) ? scheduled_theme(config, year, month, day) : FESTIVE_OFF;
}

FestiveTheme festive_current_theme(GKeyFile *config, GKeyFile *prefs, FestiveTheme test)
{
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    if (!now)
        return FESTIVE_OFF;
    return festive_theme_on(config, prefs, test, g_date_time_get_year(now),
                            g_date_time_get_month(now), g_date_time_get_day_of_month(now));
}
