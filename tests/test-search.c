/* Exercise the actual isolated search engine without opening a GTK window. */
#include "search-engine.h"

static Scan scan_range(const char *text, int first, int last, int action,
                       int left, int right, gboolean backward, gboolean wrap,
                       gboolean started, const char *pattern, const char *replacement)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GRegex) regex = compile_search(pattern, MODE_REGEX, TRUE, FALSE, FALSE, &error);
    g_assert_no_error(error);
    g_assert_nonnull(regex);
    Scan scan = {.text = g_strdup(text)};
    guint rows = SEARCH_RESULTS_LIMIT;
    gsize budget = SEARCH_MEMORY_LIMIT;
    selection_navigation(action, first, last, &left, &right, backward, started);
    g_assert_true(collect_matches(regex, &scan, first, last, action, left, right,
                                  -1, backward, wrap, replacement, TRUE, &rows, &budget, &error));
    g_assert_no_error(error);
    return scan;
}

static void selection_navigation_test(void)
{
    const char *text = "x x x x";
    Scan first = scan_range(text, 2, 5, FIND_NEXT, 2, 5, FALSE, FALSE, FALSE, "x", NULL);
    g_assert_cmpuint(first.matches->len, ==, 1);
    g_assert_cmpint(g_array_index(first.matches, Match, 0).start, ==, 2);
    scan_clear(&first);

    Scan backward = scan_range(text, 2, 5, FIND_NEXT, 2, 5, TRUE, FALSE, FALSE, "x", NULL);
    g_assert_cmpint(g_array_index(backward.matches, Match, 0).start, ==, 4);
    scan_clear(&backward);

    Scan next = scan_range("x x x x", 2, 5, FIND_NEXT, 2, 3, FALSE, FALSE, TRUE, "x", NULL);
    g_assert_cmpuint(next.matches->len, ==, 1);
    g_assert_cmpint(g_array_index(next.matches, Match, 0).start, ==, 4);
    scan_clear(&next);

    Scan end = scan_range(text, 2, 5, FIND_NEXT, 4, 5, FALSE, FALSE, TRUE, "x", NULL);
    g_assert_cmpuint(end.matches->len, ==, 0);
    scan_clear(&end);

    Scan wrapped = scan_range(text, 2, 5, FIND_NEXT, 4, 5, FALSE, TRUE, TRUE, "x", NULL);
    g_assert_cmpint(g_array_index(wrapped.matches, Match, 0).start, ==, 2);
    scan_clear(&wrapped);
}

static void selection_bulk_test(void)
{
    Scan all = scan_range("x x x x", 2, 5, FIND_ALL, 2, 5, FALSE, TRUE, FALSE, "x", NULL);
    g_assert_cmpuint(all.count, ==, 2);
    g_assert_cmpuint(all.matches->len, ==, 2);
    scan_clear(&all);
    Scan replace = scan_range("x x x x", 2, 5, REPLACE_ONE, 2, 3, FALSE, FALSE, TRUE, "x", "y");
    Match match = g_array_index(replace.matches, Match, 0);
    g_assert_cmpint(match.start, ==, 2);
    g_assert_cmpstr(match.replacement, ==, "y");
    scan_clear(&replace);
    Scan crossing = scan_range("abc abc", 1, 6, FIND_ALL, 1, 6, FALSE, TRUE, FALSE, "abc", NULL);
    g_assert_cmpuint(crossing.count, ==, 0);
    scan_clear(&crossing);
}

static void unicode_offsets(void)
{
    Scan scan = scan_range("é x x", 3, 6, FIND_ALL, 3, 6, FALSE, TRUE, FALSE, "x", NULL);
    g_assert_cmpuint(scan.matches->len, ==, 2);
    g_assert_cmpint(g_array_index(scan.matches, Match, 0).char_start, ==, 2);
    g_assert_cmpint(g_array_index(scan.matches, Match, 1).char_start, ==, 4);
    scan_clear(&scan);
}

static void partial_unicode_match(void)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GRegex) regex = compile_search("\\C", MODE_REGEX, TRUE, FALSE, FALSE, &error);
    g_assert_no_error(error);
    const int actions[] = {FIND_NEXT, REPLACE_ONE, REPLACE_ALL};
    for (guint i = 0; i < G_N_ELEMENTS(actions); ++i) {
        Scan scan = {.text = g_strdup("éx")};
        guint rows = SEARCH_RESULTS_LIMIT;
        gsize budget = SEARCH_MEMORY_LIMIT;
        g_assert_false(collect_matches(regex, &scan, 0, 3, actions[i], 0, 0,
            -1, FALSE, FALSE, i ? "y" : NULL, TRUE, &rows, &budget, &error));
        g_assert_error(error, G_REGEX_ERROR, G_REGEX_ERROR_MATCH);
        g_clear_error(&error);
        g_assert_null(scan.matches);
        g_assert_cmpstr(scan.text, ==, "éx");
        scan_clear(&scan);
    }
    /* A complete codepoint remains a valid regex match. */
    Scan good = scan_range("éx", 0, 3, REPLACE_ALL, 0, 3, FALSE, FALSE, FALSE, "é", "y");
    g_assert_cmpuint(good.matches->len, ==, 1);
    g_assert_cmpint(g_array_index(good.matches, Match, 0).char_end, ==, 1);
    scan_clear(&good);
}

/* Exercise the same binary IPC used by the GTK coordinator. */
static void worker_roundtrip(void)
{
    g_autoptr(GError) error = NULL;
    Scan scan = {.text = g_strdup("é 123 456")};
    g_autofree char *replacement = regex_replacement("$1!");
    SearchRequest request = {.text = scan.text, .pattern = "(\\d+)", .replacement = replacement,
        .mode = MODE_REGEX, .action = REPLACE_ALL, .first = 0, .last = strlen(scan.text),
        .right = 0, .previous_zero = -1, .case_sensitive = TRUE, .wrap = TRUE,
        .rows = SEARCH_RESULTS_LIMIT, .budget = SEARCH_MEMORY_LIMIT};
    g_autoptr(GBytes) input = search_request_encode(&request);
    g_autoptr(GSubprocess) worker = search_worker_spawn(&error);
    g_assert_no_error(error);
    g_autoptr(GBytes) reply = NULL;
    g_assert_true(g_subprocess_communicate(worker, input, NULL, &reply, NULL, &error));
    g_assert_no_error(error);
    g_assert_true(g_subprocess_get_successful(worker));
    guint rows = request.rows;
    gsize budget = request.budget;
    g_assert_true(search_response_decode(reply, &scan, &rows, &budget, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(scan.count, ==, 2);
    g_assert_cmpuint(scan.matches->len, ==, 2);
    Match first = g_array_index(scan.matches, Match, 0);
    g_assert_cmpint(first.start, ==, 3);
    g_assert_cmpint(first.char_start, ==, 2);
    g_assert_cmpstr(first.replacement, ==, "123!");
    g_assert_cmpstr(g_array_index(scan.matches, Match, 1).replacement, ==, "456!");
    scan_clear(&scan);
}

static void worker_regex_error(void)
{
    g_autoptr(GError) error = NULL;
    Scan scan = {.text = g_strdup("aaaa!")};
    SearchRequest request = {.text = scan.text, .pattern = "(", .mode = MODE_REGEX,
        .action = FIND_ALL, .last = strlen(scan.text), .previous_zero = -1,
        .rows = SEARCH_RESULTS_LIMIT, .budget = SEARCH_MEMORY_LIMIT};
    g_autoptr(GBytes) input = search_request_encode(&request);
    g_autoptr(GBytes) reply = search_worker_execute(input, &error);
    g_assert_no_error(error);
    g_assert_nonnull(reply);
    guint rows = request.rows;
    gsize budget = request.budget;
    g_assert_false(search_response_decode(reply, &scan, &rows, &budget, &error));
    g_assert_nonnull(error);
    g_assert_null(scan.matches);
    scan_clear(&scan);
}

static void expensive_regex(void)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GRegex) regex = compile_search("(*NO_START_OPT)(a+)+b", MODE_REGEX, TRUE, FALSE, FALSE, &error);
    g_assert_no_error(error);
    Scan scan = {.text = g_strdup("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa!")};
    guint rows = SEARCH_RESULTS_LIMIT;
    gsize budget = SEARCH_MEMORY_LIMIT;
    g_assert_false(collect_matches(regex, &scan, 0, strlen(scan.text), FIND_ALL, 0, 0, -1,
                                  FALSE, TRUE, NULL, TRUE, &rows, &budget, &error));
    g_assert_nonnull(error);
    g_assert_null(scan.matches);
    scan_clear(&scan);
}

static void worker_cancel(void)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) worker = search_worker_spawn(&error);
    g_assert_no_error(error);
    /* The worker is waiting for a request on its input pipe. It must be
     * independently terminable without needing the regex engine to return. */
    g_subprocess_force_exit(worker);
    g_assert_true(g_subprocess_wait(worker, NULL, &error));
    g_assert_no_error(error);
    g_assert_false(g_subprocess_get_successful(worker));
}

static void expansion_budget(void)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GRegex) regex = compile_search("(a+)", MODE_REGEX, TRUE, FALSE, FALSE, &error);
    g_assert_no_error(error);
    Scan scan = {.text = g_strdup("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")};
    guint rows = SEARCH_RESULTS_LIMIT;
    gsize budget = 100;
    g_assert_false(collect_matches(regex, &scan, 0, strlen(scan.text), REPLACE_ALL, 0, 0, -1,
       FALSE, TRUE, "\\g<1>\\g<1>\\g<1>\\g<1>", TRUE, &rows, &budget, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_assert_null(scan.matches);
    scan_clear(&scan);
}

int main(int argc, char **argv)
{
    if (argc == 2 && g_str_equal(argv[1], SEARCH_WORKER_OPTION))
        return search_worker_main();
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/search/selection-navigation", selection_navigation_test);
    g_test_add_func("/search/selection-bulk", selection_bulk_test);
    g_test_add_func("/search/unicode-offsets", unicode_offsets);
    g_test_add_func("/search/partial-unicode-match", partial_unicode_match);
    g_test_add_func("/search/worker-roundtrip", worker_roundtrip);
    g_test_add_func("/search/worker-regex-error", worker_regex_error);
    g_test_add_func("/search/expensive-regex", expensive_regex);
    g_test_add_func("/search/worker-cancel", worker_cancel);
    g_test_add_func("/search/expansion-budget", expansion_budget);
    return g_test_run();
}
