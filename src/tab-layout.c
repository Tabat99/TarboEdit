/* GTK-independent tab wrapping and height budget calculations. */
#include "tab-layout.h"

/* Distribute the tabs across the fewest rows their minimum width allows. */
static guint tabs_per_row(guint count, int width, int minimum, int spacing)
{
    return MIN(count, (guint)MAX(1, (width + spacing) / (minimum + spacing)));
}

/* Calculate the same wrapped rows and viewport budget for a nonempty strip. */
TabLayout tab_layout_calculate(guint count, int width, int height, int minimum,
                               int row_height, int column_gap, int row_gap)
{
    TabLayout layout = {0};
    if (!count)
        return layout;
    layout.columns = tabs_per_row(count, width, minimum, column_gap);
    layout.rows = (count - 1) / layout.columns + 1;
    /* Leave at least two thirds of the window for editing when tabs overflow. */
    layout.visible_rows = MAX(1, (height / 3 + row_gap) / (row_height + row_gap));
    layout.shown_height = MIN(layout.rows, layout.visible_rows) * (row_height + row_gap) - row_gap;
    return layout;
}
