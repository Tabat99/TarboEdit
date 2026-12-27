/* Bound custom language profiles before handing regexes and XML to GTK. */
#ifndef TARBOEDIT_PROFILE_SAFETY_H
#define TARBOEDIT_PROFILE_SAFETY_H
#include <gio/gio.h>

#define PROFILE_RULE_LIMIT 128u
#define PROFILE_TOKEN_LIMIT 8192u
#define PROFILE_TOKEN_LIST_LIMIT 2048u
#define PROFILE_XML_LIMIT (4u * 1024 * 1024)
#define PROFILE_TOTAL_XML_LIMIT (32u * 1024 * 1024)
#define PROFILE_INSTALLED_LIMIT 128u
#define PROFILE_SCAN_LIMIT 256u

gboolean profile_number_pattern_valid(const char *pattern, GError **error);
gboolean profile_structure_valid(GKeyFile *profile, GError **error);
gboolean profile_limits_valid(GKeyFile *profile, GError **error);
#endif
