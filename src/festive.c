/* Optional seasonal decoration. All artwork is drawn with Cairo. */
#include "festive.h"

#define GROUP "Appearance"
#define DEFAULT_START_MONTH 12
#define DEFAULT_START_DAY 12
#define DEFAULT_STOP_MONTH 1
#define DEFAULT_STOP_DAY 12
#define FRAME_MS 40
/* The taller Windows title bar can accommodate a slightly larger snowman. */
#ifdef G_OS_WIN32
#define SNOWMAN_MAX_SCALE 1.2
#define SNOWMAN_HALF_WIDTH 18
#define PINES_HALF_WIDTH 27
#else
#define SNOWMAN_MAX_SCALE 1.0
#define SNOWMAN_HALF_WIDTH 15
#define PINES_HALF_WIDTH 22
#endif
#define DECORATION_EDGE_GAP 12
#define DECORATION_CONTENT_GAP 6

static int date_value(GKeyFile *prefs, const char *key, int fallback)
{
    g_autoptr(GError) error = NULL;
    int value = g_key_file_get_integer(prefs, GROUP, key, &error);
    return error ? fallback : value;
}

static gboolean valid_date(int month, int day)
{
    return month >= 1 && month <= 12 && day >= 1 && day <= 31 &&
           g_date_valid_dmy((GDateDay)day, (GDateMonth)month, 2000);
}

gboolean festive_season_on(GKeyFile *prefs, int month, int day)
{
    int start_month = date_value(prefs, "FestiveStartMonth", DEFAULT_START_MONTH);
    int start_day = date_value(prefs, "FestiveStartDay", DEFAULT_START_DAY);
    int stop_month = date_value(prefs, "FestiveStopMonth", DEFAULT_STOP_MONTH);
    int stop_day = date_value(prefs, "FestiveStopDay", DEFAULT_STOP_DAY);
    if (!valid_date(start_month, start_day)) {
        start_month = DEFAULT_START_MONTH;
        start_day = DEFAULT_START_DAY;
    }
    if (!valid_date(stop_month, stop_day)) {
        stop_month = DEFAULT_STOP_MONTH;
        stop_day = DEFAULT_STOP_DAY;
    }
    int start = start_month * 100 + start_day, stop = stop_month * 100 + stop_day;
    int today = month * 100 + day;
    return start <= stop ? today >= start && today <= stop : today >= start || today <= stop;
}

gboolean festive_enabled_on(GKeyFile *prefs, int month, int day)
{
    g_autoptr(GError) error = NULL;
    gboolean enabled = g_key_file_get_boolean(prefs, GROUP, "Festive", &error);
    return error ? festive_season_on(prefs, month, day) : enabled;
}

gboolean festive_enabled(GKeyFile *prefs)
{
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    return now && festive_enabled_on(prefs, g_date_time_get_month(now),
                                      g_date_time_get_day_of_month(now));
}

void festive_set_enabled(GKeyFile *prefs, gboolean enabled)
{
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    /* Choosing the seasonal default again returns to automatic scheduling. */
    if (now && enabled == festive_season_on(prefs, g_date_time_get_month(now),
                                            g_date_time_get_day_of_month(now)))
        g_key_file_remove_key(prefs, GROUP, "Festive", NULL);
    else
        g_key_file_set_boolean(prefs, GROUP, "Festive", enabled);
}

typedef struct {
    GtkWidget *header;
    gboolean enabled;
    guint timer;
    gint64 start;
    int snowman_x, pines_x;
} Snow;

static void stop_snow(Snow *snow)
{
    if (snow->timer) {
        g_source_remove(snow->timer);
        snow->timer = 0;
    }
}

static gboolean snow_visible(Snow *snow)
{
    if (!snow->enabled || !gtk_widget_get_mapped(snow->header))
        return FALSE;
    GtkWidget *window = gtk_widget_get_toplevel(snow->header);
    GdkWindow *surface = gtk_widget_get_window(window);
    return surface && !(gdk_window_get_state(surface) & GDK_WINDOW_STATE_ICONIFIED);
}

static gboolean snow_frame(gpointer data)
{
    Snow *snow = data;
    if (!snow_visible(snow)) {
        snow->timer = 0;
        return G_SOURCE_REMOVE;
    }
    gtk_widget_queue_draw(snow->header);
    return G_SOURCE_CONTINUE;
}

static void sync_snow(Snow *snow)
{
    if (snow_visible(snow)) {
        if (!snow->timer) {
            snow->start = g_get_monotonic_time();
            snow->timer = g_timeout_add(FRAME_MS, snow_frame, snow);
        }
    } else {
        stop_snow(snow);
    }
}

static void header_mapped(GtkWidget *widget, gpointer data)
{
    (void)widget;
    sync_snow(data);
}

static void header_unmapped(GtkWidget *widget, gpointer data)
{
    (void)widget;
    stop_snow(data);
}

static void header_destroyed(GtkWidget *widget, gpointer data)
{
    Snow *snow = data;
    snow->enabled = FALSE;
    header_unmapped(widget, data);
}

static gboolean window_state_changed(GtkWidget *window, GdkEventWindowState *event, gpointer data)
{
    (void)window;
    (void)event;
    GtkWidget *header = data;
    Snow *snow = g_object_get_data(G_OBJECT(header), "tarbo-festive-snow");
    if (snow)
        sync_snow(snow);
    return GDK_EVENT_PROPAGATE;
}

static void snow_free(gpointer data)
{
    Snow *snow = data;
    stop_snow(snow);
    g_free(snow);
}

/* Exclude actual title and button allocations from the flake pass, including
 * the header bar's internal children. The decoration cannot intercept input. */
typedef struct {
    GtkWidget *header;
    cairo_t *cr;
    int width, height;
    cairo_region_t *snowman_slots, *pines_slots;
    int title_left, title_right;
} SnowClip;

static void reserve_content(cairo_region_t *slots, int x, int width, int half_width)
{
    if (slots) {
        const int gap = half_width + DECORATION_CONTENT_GAP;
        cairo_rectangle_int_t reserved = {x - gap, 0, width + 2 * gap, 1};
        cairo_region_subtract_rectangle(slots, &reserved);
    }
}

static void protect_content(GtkWidget *child, gpointer data)
{
    SnowClip *clip = data;
    if (!gtk_widget_get_mapped(child))
        return;
    if (GTK_IS_BUTTON(child) || GTK_IS_LABEL(child)) {
        int x, y;
        if (!gtk_widget_translate_coordinates(child, clip->header, 0, 0, &x, &y))
            return;
        int width = gtk_widget_get_allocated_width(child);
        /* Track the title separately from buttons; reserve clearance for both decorations. */
        if (GTK_IS_LABEL(child) && width > 0) {
            clip->title_left = MIN(clip->title_left, CLAMP(x, 0, clip->width));
            clip->title_right = MAX(clip->title_right, CLAMP(x + width, 0, clip->width));
        }
        reserve_content(clip->snowman_slots, x, width, SNOWMAN_HALF_WIDTH);
        reserve_content(clip->pines_slots, x, width, PINES_HALF_WIDTH);
        cairo_rectangle(clip->cr, 0, 0, clip->width, clip->height);
        cairo_rectangle(clip->cr, x - 1, y - 1, width + 2,
                        gtk_widget_get_allocated_height(child) + 2);
        cairo_set_fill_rule(clip->cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_clip(clip->cr);
        cairo_set_fill_rule(clip->cr, CAIRO_FILL_RULE_WINDING);
    } else if (GTK_IS_CONTAINER(child)) {
        gtk_container_forall(GTK_CONTAINER(child), protect_content, data);
    }
}

/* Pick uniformly from the available horizontal space, keeping the chosen
 * position until a resize or title/control change makes it unsuitable. */
static int choose_decoration_x(cairo_region_t *slots, int previous)
{
    if (!slots || cairo_region_status(slots) != CAIRO_STATUS_SUCCESS)
        return 0;
    if (previous && cairo_region_contains_point(slots, previous, 0))
        return previous;
    int count = cairo_region_num_rectangles(slots), total = 0;
    cairo_rectangle_int_t rect;
    for (int i = 0; i < count; ++i) {
        cairo_region_get_rectangle(slots, i, &rect);
        total += rect.width;
    }
    if (!total)
        return 0;
    int offset = g_random_int_range(0, total);
    for (int i = 0; i < count; ++i) {
        cairo_region_get_rectangle(slots, i, &rect);
        if (offset < rect.width)
            return rect.x + offset;
        offset -= rect.width;
    }
    return 0;
}

static cairo_region_t *decoration_slots(int w, int h, int half_width)
{
    const int edge = half_width + DECORATION_EDGE_GAP;
    cairo_rectangle_int_t bounds = {edge, 0, w - 2 * edge, 1};
    return h >= 22 && bounds.width > 0 ? cairo_region_create_rectangle(&bounds) : NULL;
}

/* Prefer a pair of positions on opposite sides of the actual title. If
 * neither pairing fits, retain just the snowman as in the original design. */
static void place_decorations(Snow *snow, SnowClip *clip)
{
    if (!clip->snowman_slots || !clip->pines_slots ||
        clip->title_left >= clip->title_right) {
        snow->snowman_x = choose_decoration_x(clip->snowman_slots, snow->snowman_x);
        snow->pines_x = 0;
        return;
    }

    /* Avoid extra region work during animation while both positions remain valid. */
    if (snow->snowman_x && snow->pines_x &&
        cairo_region_contains_point(clip->snowman_slots, snow->snowman_x, 0) &&
        cairo_region_contains_point(clip->pines_slots, snow->pines_x, 0) &&
        ((snow->snowman_x < clip->title_left && snow->pines_x >= clip->title_right) ||
         (snow->pines_x < clip->title_left && snow->snowman_x >= clip->title_right)))
        return;

    cairo_rectangle_int_t left = {0, 0, clip->title_left, 1};
    cairo_rectangle_int_t right = {clip->title_right, 0, clip->width - clip->title_right, 1};
    cairo_rectangle_int_t middle = {clip->title_left, 0, clip->title_right - clip->title_left, 1};
    cairo_region_t *left_pines = cairo_region_copy(clip->pines_slots);
    cairo_region_t *right_pines = cairo_region_copy(clip->pines_slots);
    cairo_region_intersect_rectangle(left_pines, &left);
    cairo_region_intersect_rectangle(right_pines, &right);

    cairo_region_t *paired = cairo_region_copy(clip->snowman_slots);
    cairo_region_subtract_rectangle(paired, &middle);
    if (cairo_region_is_empty(right_pines))
        cairo_region_subtract_rectangle(paired, &left);
    if (cairo_region_is_empty(left_pines))
        cairo_region_subtract_rectangle(paired, &right);

    int x = choose_decoration_x(paired, snow->snowman_x);
    snow->pines_x = x ? choose_decoration_x(x < clip->title_left ? right_pines : left_pines,
                                          snow->pines_x) : 0;
    snow->snowman_x = x ? x : choose_decoration_x(clip->snowman_slots, snow->snowman_x);

    cairo_region_destroy(paired);
    cairo_region_destroy(left_pines);
    cairo_region_destroy(right_pines);
}

static void draw_snowman(cairo_t *cr, int x, int h)
{
    double scale = MIN(SNOWMAN_MAX_SCALE, (h - 5.0) / 25.0);
    cairo_save(cr);
    cairo_translate(cr, x, h - 2);
    cairo_scale(cr, scale, scale);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);

    /* Two stick arms, each with a small branching twig. */
    cairo_set_source_rgb(cr, 0.48, 0.29, 0.15);
    cairo_set_line_width(cr, 1.35);
    for (int side = -1; side <= 1; side += 2) {
        cairo_move_to(cr, side * 6, -10);
        cairo_line_to(cr, side * 13, -16);
        cairo_move_to(cr, side * 10, -13.5);
        cairo_line_to(cr, side * 10, -17.5);
    }
    cairo_stroke(cr);

    /* Snowballs with a cool outline so they also read on a light title bar. */
    for (int i = 0; i < 2; ++i) {
        cairo_arc(cr, 0, i ? -18.4 : -8, i ? 5.8 : 8, 0, 6.283185307);
        cairo_set_source_rgb(cr, 0.98, 0.99, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.55, 0.72, 0.84);
        cairo_set_line_width(cr, 0.7);
        cairo_stroke(cr);
    }

    /* Coal eyes, a dotted smile and two buttons on the body. */
    cairo_set_source_rgb(cr, 0.13, 0.17, 0.21);
    cairo_arc(cr, -2.3, -20.3, 0.8, 0, 6.283185307); cairo_fill(cr);
    cairo_arc(cr,  2.3, -20.3, 0.8, 0, 6.283185307); cairo_fill(cr);
    for (int i = -2; i <= 2; ++i) {
        cairo_arc(cr, i * 1.25, -15.2 - i * i * 0.31, 0.55, 0, 6.283185307);
        cairo_fill(cr);
    }
    cairo_arc(cr, 0, -10, 0.9, 0, 6.283185307); cairo_fill(cr);
    cairo_arc(cr, 0, -5.5, 0.9, 0, 6.283185307); cairo_fill(cr);

    /* Pointed orange carrot nose. */
    cairo_move_to(cr, 0, -19);
    cairo_line_to(cr, 7, -17.5);
    cairo_line_to(cr, 0, -17);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0.95, 0.43, 0.10);
    cairo_fill(cr);
    cairo_restore(cr);
}

/* Draw three overlapping, snow-laden evergreen branch tiers from bottom to top. */
static void draw_pine(cairo_t *cr, double x, double size)
{
    cairo_save(cr);
    cairo_translate(cr, x, 0);
    cairo_scale(cr, size, size);
    cairo_rectangle(cr, -1.15, -5, 2.3, 5);
    cairo_set_source_rgb(cr, 0.39, 0.24, 0.13);
    cairo_fill(cr);

    for (int tier = 0; tier < 3; ++tier) {
        double base = -3.5 - 6.0 * tier;
        double tip = base - 9.2;
        double r = 8.0 - 2.1 * tier;
        cairo_move_to(cr, 0, tip);
        cairo_curve_to(cr, -r * 0.24, tip + 3, -r * 0.62, base - 3, -r, base);
        cairo_curve_to(cr, -r * 0.55, base - 0.6, -r * 0.38, base + 1.3, 0, base + 0.1);
        cairo_curve_to(cr, r * 0.38, base + 1.3, r * 0.55, base - 0.6, r, base);
        cairo_curve_to(cr, r * 0.62, base - 3, r * 0.24, tip + 3, 0, tip);
        cairo_close_path(cr);
        cairo_set_source_rgb(cr, 0.13, 0.38 + tier * 0.055, 0.27 + tier * 0.04);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.08, 0.26, 0.18);
        cairo_set_line_width(cr, 0.45);
        cairo_stroke(cr);

        /* Rounded, irregular snow caps follow the slope of each branch. */
        cairo_move_to(cr, 0, tip - 0.3);
        cairo_curve_to(cr, -r * 0.2, tip + 2.0, -r * 0.6, base - 3.3, -r * 0.85, base - 1.2);
        cairo_curve_to(cr, -r * 0.68, base - 0.45, -r * 0.46, base - 2.3, -r * 0.30, base - 2.0);
        cairo_curve_to(cr, -r * 0.10, base - 1.5, -r * 0.08, base - 3.1, r * 0.08, base - 2.8);
        cairo_curve_to(cr, r * 0.28, base - 2.1, r * 0.52, base - 2.9, r * 0.76, base - 1.3);
        cairo_curve_to(cr, r * 0.65, base - 3.2, r * 0.22, tip + 2.1, 0, tip - 0.3);
        cairo_close_path(cr);
        cairo_set_source_rgb(cr, 0.96, 0.985, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.60, 0.76, 0.84);
        cairo_set_line_width(cr, 0.4);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static void draw_pines(cairo_t *cr, int x, int h)
{
    double scale = MIN(SNOWMAN_MAX_SCALE, (h - 5.0) / 25.0);
    cairo_save(cr);
    cairo_translate(cr, x, h - 2);
    cairo_scale(cr, scale, scale);
    draw_pine(cr, -12, 0.72);
    draw_pine(cr, 13, 0.84);
    draw_pine(cr, 0, 1.0);
    cairo_restore(cr);
}

/* Small deterministic drifts; only decoration placement uses randomness. */
static gboolean draw_snow(GtkWidget *header, cairo_t *cr, gpointer data)
{
    Snow *snow = data;
    if (!snow->enabled)
        return GDK_EVENT_PROPAGATE;
    int w = gtk_widget_get_allocated_width(header), h = gtk_widget_get_allocated_height(header);
    if (w < 2 || h < 8)
        return GDK_EVENT_PROPAGATE;

    GdkRGBA bg = {0.12, 0.12, 0.12, 1.0};
    gtk_style_context_lookup_color(gtk_widget_get_style_context(header), "tarbo_header_bg", &bg);
    gboolean light = 0.2126 * bg.red + 0.7152 * bg.green + 0.0722 * bg.blue > 0.55;
    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_clip(cr);
    /* Soft, uneven settled snow, just a few pixels deep. */
    cairo_move_to(cr, 0, h - 2);
    int x = 0;
    for (int i = 0; x < w; ++i) {
        int length = 15 + (i * 13 % 21);
        double top = h - 2.0 - (i * 7 % 5) * 0.6;
        cairo_curve_to(cr, x + length * 0.25, top - 0.8,
                       x + length * 0.7, top - 0.6, x + length, h - 2.0);
        x += length;
    }
    cairo_line_to(cr, w + 24, h);
    cairo_line_to(cr, 0, h);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0.97, 0.99, 1.0, 0.93);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.44, 0.61, 0.75, light ? 0.7 : 0.35);
    cairo_set_line_width(cr, 0.65);
    cairo_stroke(cr);

    SnowClip clip = {header, cr, w, h,
        decoration_slots(w, h, SNOWMAN_HALF_WIDTH), decoration_slots(w, h, PINES_HALF_WIDTH),
        w, 0};
    gtk_container_forall(GTK_CONTAINER(header), protect_content, &clip);
    place_decorations(snow, &clip);
    if (clip.snowman_slots)
        cairo_region_destroy(clip.snowman_slots);
    if (clip.pines_slots)
        cairo_region_destroy(clip.pines_slots);
    guint64 ms = snow->start ? (guint64)((g_get_monotonic_time() - snow->start) / 1000) : 0;
    int count = CLAMP(w / 30, 5, 64);
    guint64 span = (guint64)(h + 8) * 10;
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int i = 0; i < count; ++i) {
        guint32 seed = (guint32)(i + 1) * 2654435761u;
        double phase = (double)((ms + seed % 5000u) % 5000u) / 2500.0;
        double x = (seed % 10000u) * (double)w / 10000.0 + (phase < 1 ? phase : 2 - phase) * 6 - 3;
        double y = ((ms * (8u + seed % 15u) / 100 + seed % span) % span) / 10.0 - 4;
        double r = 0.85 + (seed % 5u) * 0.22;
        cairo_set_source_rgba(cr, light ? 0.34 : 0.91, light ? 0.48 : 0.96, light ? 0.62 : 1.0,
                              0.46 + (seed % 4u) * 0.11);
        cairo_set_line_width(cr, 0.7);
        if (i % 3 == 0) {
            cairo_arc(cr, x, y, r * 0.58, 0, 6.283185307);
            cairo_fill(cr);
        } else {
            cairo_move_to(cr, x - r, y); cairo_line_to(cr, x + r, y);
            cairo_move_to(cr, x, y - r); cairo_line_to(cr, x, y + r);
            if (r > 1.2) {
                cairo_move_to(cr, x - r * 0.7, y - r * 0.7); cairo_line_to(cr, x + r * 0.7, y + r * 0.7);
                cairo_move_to(cr, x - r * 0.7, y + r * 0.7); cairo_line_to(cr, x + r * 0.7, y - r * 0.7);
            }
            cairo_stroke(cr);
        }
    }
    if (snow->snowman_x)
        draw_snowman(cr, snow->snowman_x, h);
    if (snow->pines_x)
        draw_pines(cr, snow->pines_x, h);
    cairo_restore(cr);
    return GDK_EVENT_PROPAGATE;
}

void festive_header_set(GtkWidget *header, gboolean enabled)
{
    Snow *snow = g_object_get_data(G_OBJECT(header), "tarbo-festive-snow");
    if (!snow) {
        if (!enabled)
            return;
        snow = g_new0(Snow, 1);
        snow->header = header;
        g_object_set_data_full(G_OBJECT(header), "tarbo-festive-snow", snow, snow_free);
        g_signal_connect_after(header, "draw", G_CALLBACK(draw_snow), snow);
        g_signal_connect_after(header, "map", G_CALLBACK(header_mapped), snow);
        g_signal_connect(header, "unmap", G_CALLBACK(header_unmapped), snow);
        g_signal_connect(header, "destroy", G_CALLBACK(header_destroyed), snow);
        GtkWidget *window = gtk_widget_get_toplevel(header);
        g_signal_connect_object(window, "window-state-event", G_CALLBACK(window_state_changed), header, 0);
    }
    if (snow->enabled != enabled) {
        snow->enabled = enabled;
        snow->snowman_x = snow->pines_x = 0;
        sync_snow(snow);
        gtk_widget_queue_draw(header);
    }
}

/* The existing transparent cat is 113x61; the overlay gives its hat room
 * above the ears without editing the original asset. */
static gboolean draw_hat(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    (void)widget;
    (void)data;
    cairo_save(cr);
    /* Sit the tilted brim over the near (left) ear, leaving the other ear visible. */
    cairo_translate(cr, 80, 32);
    cairo_rotate(cr, -0.37);
    cairo_scale(cr, 0.86, 0.86);
    cairo_translate(cr, -92, -22);
    cairo_move_to(cr, 78, 21);
    cairo_curve_to(cr, 79, 12, 82, 3, 91, 4);
    cairo_curve_to(cr, 85, 1, 74, 3, 65, 11);
    cairo_curve_to(cr, 72, 10, 76, 10, 78, 13);
    cairo_curve_to(cr, 91, 5, 102, 8, 105, 19);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0.74, 0.055, 0.11);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.46, 0.035, 0.06);
    cairo_set_line_width(cr, 0.75);
    cairo_stroke(cr);
    /* A brighter curve on the fabric and a soft fur brim. */
    cairo_move_to(cr, 82, 17);
    cairo_curve_to(cr, 83, 9, 89, 7, 95, 10);
    cairo_set_source_rgba(cr, 1.0, 0.38, 0.38, 0.55);
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);
    cairo_move_to(cr, 78, 20);
    cairo_curve_to(cr, 85, 17, 96, 16, 105, 17);
    cairo_curve_to(cr, 108, 17, 109, 23, 105, 24);
    cairo_curve_to(cr, 96, 22, 85, 25, 79, 26);
    cairo_curve_to(cr, 75, 26, 74, 22, 78, 20);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 0.98, 0.98, 1.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.67, 0.74, 0.80);
    cairo_set_line_width(cr, 0.65);
    cairo_stroke(cr);
    cairo_arc(cr, 65, 12, 4.1, 0, 6.283185307);
    cairo_set_source_rgb(cr, 0.98, 0.98, 1.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 0.67, 0.74, 0.80);
    cairo_stroke(cr);
    cairo_restore(cr);
    return GDK_EVENT_PROPAGATE;
}

GtkWidget *festive_cat_overlay(GtkWidget *cat)
{
    GtkWidget *overlay = gtk_overlay_new();
    gtk_widget_set_margin_top(cat, 15);
    gtk_container_add(GTK_CONTAINER(overlay), cat);
    GtkWidget *hat = gtk_drawing_area_new();
    gtk_widget_set_halign(hat, GTK_ALIGN_FILL);
    gtk_widget_set_valign(hat, GTK_ALIGN_FILL);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), hat);
    gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(overlay), hat, TRUE);
    g_signal_connect_after(hat, "draw", G_CALLBACK(draw_hat), NULL);
    return overlay;
}
