#include "profile-safety.h"
#include <string.h>

static void number_patterns(void)
{
    const char *valid[] = {
        "", "\\b[0-9]+(?:\\.[0-9]+)?\\b",
        "(?<![\\p{L}\\p{N}_])(?:\\#(?:\\$[0-9a-f]+|[0-9]+)|\\$[0-9a-f]+|[0-9]+(?:\\.(?!\\.)[0-9]+)?(?:e[+-]?[0-9]+)?)(?![\\p{L}\\p{N}_])",
        "(?<![\\p{L}\\p{N}_$%])(?:\\$[0-9a-f]+|%[01]+|[0-9]+)(?![\\p{L}\\p{N}_])",
        "[[:digit:]]{1,12}", "(?i)\\b0x[0-9a-f]+\\b|\\b[0-9]+(?:\\.[0-9]+)?\\b"
    };
    const char *invalid[] = {"(a+)+$", "(a|aa)*b", "(?=a)", "\\b", "a|", "a?", "a+a+a+", "a+a?a+", "a+(?:b?c+)",
        "(a)\\1", "(?R)", "(*LIMIT_MATCH=1000000)a", "a{100000}", "(?=a+)a", "\\C"};
    for (guint i = 0; i < G_N_ELEMENTS(valid); ++i) {
        g_autoptr(GError) error = NULL;
        gboolean ok = profile_number_pattern_valid(valid[i], &error);
        g_assert_no_error(error);
        g_assert_true(ok);
    }
    for (guint i = 0; i < G_N_ELEMENTS(invalid); ++i) {
        g_autoptr(GError) error = NULL;
        g_assert_false(profile_number_pattern_valid(invalid[i], &error));
        g_assert_nonnull(error);
    }
}

static void profile_limits(void)
{
    g_autoptr(GKeyFile) profile = g_key_file_new();
    g_autoptr(GError) error = NULL;
    g_key_file_set_string(profile, "Language", "Name", "Sample");
    g_key_file_set_string(profile, "Language", "NumberPattern", "\\b[0-9]+\\b");
    g_key_file_set_string(profile, "Language", "Keywords", "if then else");
    g_assert_true(profile_limits_valid(profile, &error));
    g_assert_no_error(error);
    g_autoptr(GString) tokens = g_string_new(NULL);
    for (guint i = 0; i <= PROFILE_TOKEN_LIST_LIMIT; ++i)
        g_string_append(tokens, "word ");
    g_key_file_set_string(profile, "Language", "Keywords", tokens->str);
    g_assert_false(profile_limits_valid(profile, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);
    g_key_file_set_string(profile, "Language", "Keywords", "if");
    for (guint i = 0; i <= PROFILE_RULE_LIMIT; ++i) {
        g_autofree char *name = g_strdup_printf("Keyword %u", i);
        g_key_file_set_string(profile, name, "Tokens", "word");
    }
    g_assert_false(profile_limits_valid(profile, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/profile-safety/number-patterns", number_patterns);
    g_test_add_func("/profile-safety/resource-limits", profile_limits);
    return g_test_run();
}
