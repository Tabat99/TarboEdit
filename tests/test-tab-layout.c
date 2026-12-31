/* Headless regression tests for wrapped tabs and their viewport budget. */
#include "tab-layout.h"

static void single_and_exact_fit(void)
{
    TabLayout single = tab_layout_calculate(1, 400, 600, 100, 30, 2, 2);
    g_assert_cmpuint(single.columns, ==, 1);
    g_assert_cmpuint(single.rows, ==, 1);
    g_assert_cmpint(single.shown_height, ==, 30);

    /* Three 100-pixel minimum tabs plus two 2-pixel gaps fit exactly. */
    TabLayout exact = tab_layout_calculate(3, 304, 600, 100, 30, 2, 2);
    g_assert_cmpuint(exact.columns, ==, 3);
    g_assert_cmpuint(exact.rows, ==, 1);
    g_assert_cmpint(exact.shown_height, ==, 30);

    TabLayout wrapped = tab_layout_calculate(3, 303, 600, 100, 30, 2, 2);
    g_assert_cmpuint(wrapped.columns, ==, 2);
    g_assert_cmpuint(wrapped.rows, ==, 2);
    g_assert_cmpint(wrapped.shown_height, ==, 62);
}

static void overflow_and_resize(void)
{
    /* At most six 30-pixel rows with 2-pixel gaps fit the 200-pixel budget. */
    TabLayout overflow = tab_layout_calculate(20, 304, 600, 100, 30, 2, 2);
    g_assert_cmpuint(overflow.columns, ==, 3);
    g_assert_cmpuint(overflow.rows, ==, 7);
    g_assert_cmpuint(overflow.visible_rows, ==, 6);
    g_assert_cmpint(overflow.shown_height, ==, 190);

    TabLayout wider = tab_layout_calculate(20, 508, 600, 100, 30, 2, 2);
    g_assert_cmpuint(wider.columns, ==, 5);
    g_assert_cmpuint(wider.rows, ==, 4);
    g_assert_cmpuint(wider.visible_rows, ==, 6);
    g_assert_cmpint(wider.shown_height, ==, 126);

    /* A narrow, shallow window still allows one tab and one row. */
    TabLayout narrow = tab_layout_calculate(2, 50, 60, 100, 30, 2, 2);
    g_assert_cmpuint(narrow.columns, ==, 1);
    g_assert_cmpuint(narrow.rows, ==, 2);
    g_assert_cmpuint(narrow.visible_rows, ==, 1);
    g_assert_cmpint(narrow.shown_height, ==, 30);
}

static void empty_strip(void)
{
    TabLayout empty = tab_layout_calculate(0, 0, 0, 0, 0, 0, 0);
    g_assert_cmpuint(empty.columns, ==, 0);
    g_assert_cmpuint(empty.rows, ==, 0);
    g_assert_cmpuint(empty.visible_rows, ==, 0);
    g_assert_cmpint(empty.shown_height, ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/tab-layout/single-and-exact-fit", single_and_exact_fit);
    g_test_add_func("/tab-layout/overflow-and-resize", overflow_and_resize);
    g_test_add_func("/tab-layout/empty-strip", empty_strip);
    return g_test_run();
}
