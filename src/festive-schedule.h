/* Calendar and preference handling, independent of GTK and rendering. */
#ifndef TARBOEDIT_FESTIVE_SCHEDULE_H
#define TARBOEDIT_FESTIVE_SCHEDULE_H

#include <gio/gio.h>

typedef enum {
    FESTIVE_AUTOMATIC = 0, /* Also means no temporary override. */
    FESTIVE_OFF,
    FESTIVE_ST_GEORGE,
    FESTIVE_ST_DAVID,
    FESTIVE_ST_ANDREW,
    FESTIVE_US_INDEPENDENCE,
    FESTIVE_CANADA,
    FESTIVE_AUSTRALIA,
    FESTIVE_CHRISTMAS,
    FESTIVE_HALLOWEEN,
    FESTIVE_EASTER,
    FESTIVE_NEW_YEAR,
    FESTIVE_BONFIRE,
    FESTIVE_THEME_COUNT
} FestiveTheme;

/* Owned key file containing the compile-time configuration. */
GKeyFile *festive_config_load(void);
const char *festive_theme_id(FestiveTheme theme);
FestiveTheme festive_theme_from_id(const char *id);
char *festive_theme_name(GKeyFile *config, FestiveTheme theme);
gboolean festive_theme_available(GKeyFile *config, FestiveTheme theme);

/* The saved checkbox enables calendar scheduling, not a particular theme. */
gboolean festive_preference_enabled(GKeyFile *prefs);
void festive_set_enabled(GKeyFile *prefs, gboolean enabled);

/* Process-local, hidden command-line option; never forwarded as a preference.
 * The caller's enabled flag must remain alive through g_application_run(). */
void festive_register_testing_option(GApplication *application, gboolean *enabled);
FestiveTheme festive_theme_on(GKeyFile *config, GKeyFile *prefs, FestiveTheme test,
                              int year, int month, int day);
FestiveTheme festive_current_theme(GKeyFile *config, GKeyFile *prefs, FestiveTheme test);

#endif
