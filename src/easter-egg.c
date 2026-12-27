/*
 * A little surprise for Ctrl+Alt+Shift+F8. Everything is drawn over a
 * snapshot of the editor; the real view and its document are never changed.
 */
#include "easter-egg.h"
#include "easter-egg-sprites.h"
#include <string.h>

enum { MAX_SNAPSHOT_SIDE = 8192, MAX_SNAPSHOT_PIXELS = 16 * 1024 * 1024 };
#define FALL_END 1.8
#define CAT_ENTER_END (FALL_END + 1.80)
#define CAT_LOOK_START (CAT_ENTER_END + 0.45)
#define CAT_PAUSE_END (CAT_LOOK_START + 0.75)
#define CAT_EXIT_END (CAT_PAUSE_END + 0.75)
#define RAPTOR_ENTER (CAT_EXIT_END + 1.50)
#define RAPTOR_CROSS_TIME 1.75
#define RAPTOR_EXIT_END (RAPTOR_ENTER + RAPTOR_CROSS_TIME)
#define CHASE_START (RAPTOR_EXIT_END + 0.85)
#define RAPTOR_RETURN_END (CHASE_START + RAPTOR_CROSS_TIME)
#define REX_START (CHASE_START + 3.20)
#define REX_HALF_WALK_TIME 2.65
#define REX_MIDDLE (REX_START + REX_HALF_WALK_TIME)
#define REX_ROAR_START (REX_MIDDLE + 0.25)
#define REX_ROAR_END (REX_ROAR_START + 1.20)
#define REX_RESUME (REX_ROAR_END + 0.25)
#define REX_END (REX_RESUME + REX_HALF_WALK_TIME)
#define SHOW_END (REX_END + 2.0)
#define CAT_FONT_SIZE 8.0
/* Both cats have 61 columns, including the six additional tail cells. */
#define CAT_WIDTH_FRACTION (0.17 * 61.0 / 55.0)
#define CAT_HEIGHT_FRACTION 0.15
#define CAT_DISPLAY_SCALE 0.6
#define GROUND_FRACTION 0.80
#define REX_IMPACT_DURATION 0.17

typedef struct {
    Editor *editor;
    GtkWidget *area;
    cairo_surface_t *snapshot;
    int width, height;
    GdkRGBA background, foreground;
    guint tick;
    gint64 start;
    double elapsed;
} EasterEgg;

static double fraction(double elapsed, double begin, double end)
{
    return CLAMP((elapsed - begin) / (end - begin), 0.0, 1.0);
}

/* Open once, hold the full gape, then close along the same jaw arc.
 * The stationary feet and saddle do not move throughout the roar. */
static const char *rex_roar_pose(double elapsed)
{
    double p = fraction(elapsed, REX_ROAR_START, REX_ROAR_END);
    if (p < 0.10 || p >= 0.92)
        return rex_roar_opening;
    if (p < 0.22 || p >= 0.80)
        return rex_roar;
    return rex_roar_wide;
}

/* Reverse the artwork, including the direction of asymmetric characters. */
static char *mirrored_sprite(const char *art)
{
    g_auto(GStrv) lines = g_strsplit(art, "\n", -1);
    gsize columns = 0;
    for (guint i = 0; lines[i]; ++i)
        columns = MAX(columns, strlen(lines[i]));
    GString *result = g_string_new(NULL);
    const char *from = "/\\<>()[]{}";
    const char *to = "\\/><)(][}{";
    for (guint i = 0; lines[i]; ++i) {
        gsize length = strlen(lines[i]);
        for (gsize j = columns; j > 0; --j) {
            char ch = j <= length ? lines[i][j - 1] : ' ';
            const char *match = strchr(from, ch);
            g_string_append_c(result, match ? to[match - from] : ch);
        }
        if (lines[i + 1])
            g_string_append_c(result, '\n');
    }
    return g_string_free(result, FALSE);
}

typedef struct {
    double x, y, width, height;
} SpriteBounds;

/* Every pose of a character uses the same grid and font sizing. */
static PangoLayout *sprite_layout(GtkWidget *area, const char *art, double size,
                                  double width_fraction, double height_fraction,
                                  int *w, int *h)
{
    PangoLayout *layout = gtk_widget_create_pango_layout(area, art);
    PangoFontDescription *font = pango_font_description_from_string("Monospace Bold");
    pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_get_pixel_size(layout, w, h);
    int width = gtk_widget_get_allocated_width(area);
    int height = gtk_widget_get_allocated_height(area);
    double scale = MIN(1.0, MIN(width * width_fraction / MAX(*w, 1), height * height_fraction / MAX(*h, 1)));
    pango_font_description_set_absolute_size(font, size * scale * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_font_description_free(font);
    pango_layout_get_pixel_size(layout, w, h);
    return layout;
}

static double fitted_scale(int width, int height, int w, int h, double scale, double length)
{
    return MIN(scale, MIN(MAX(width, 1) / MAX(w * length, 1.0),
                         MAX(height * GROUND_FRACTION - 2.0, 1.0) / MAX(h, 1)));
}

/* Ignore trailing blank character rows: their logical height is not the
 * foot position. The full grid was measured before trimming, so the sprite
 * retains its fixed width, scale and horizontal positioning. */
static int sprite_foot_bottom(PangoLayout *layout, const char *art)
{
    gsize len = strlen(art);
    while (len && g_ascii_isspace(art[len - 1]))
        --len;
    pango_layout_set_text(layout, art, (int)len);
    PangoRectangle ink;
    pango_layout_get_pixel_extents(layout, &ink, NULL);
    return ink.y + ink.height;
}

/* Keep the original airborne phases without putting the planted feet on
 * different ground planes. Lift is expressed in character-row units. */
static double sprite_air_lift(const char *const frames[], int frame,
                              gboolean running, double drawn_height)
{
    if (!running)
        return 0;
    if (frames == cat && (frame / CAT_TAIL_SAMPLES_PER_POSE) % 2 == 0)
        return drawn_height / 15.0 * 0.7;
    if (frames == raptor && (frame % 4 == 0 || frame % 4 == 3))
        return drawn_height / 20.0 * 0.5;
    return 0;
}

/* A short, damped camera jolt at the alternating footfalls (frames 0/6).
 * This shakes the drawn scene, never the real window or document. */
static void rex_impact(double phase, double step_rate, int height, double *dx, double *dy)
{
    double step = phase * 2.0;
    double age = (step - (int)step) / step_rate;
    static const double time[] = { 0.0, 0.025, 0.075, 0.12, REX_IMPACT_DURATION };
    static const double x[] = { 0.0, 1.5, -1.0, 0.4, 0.0 };
    static const double y[] = { 0.0, 3.0, -1.5, 0.7, 0.0 };
    *dx = *dy = 0;
    if (age >= REX_IMPACT_DURATION)
        return;
    double amplitude = MIN(1.0, height / 360.0);
    if ((int)step % 2)
        amplitude = -amplitude;
    for (guint i = 1; i < G_N_ELEMENTS(time); ++i) {
        if (age < time[i]) {
            double p = fraction(age, time[i - 1], time[i]);
            *dx = amplitude * (x[i - 1] + (x[i] - x[i - 1]) * p);
            /* Both feet produce the same downward impact. */
            *dy = (amplitude < 0 ? -amplitude : amplitude) *
                  (y[i - 1] + (y[i] - y[i - 1]) * p);
            return;
        }
    }
}

/* The running figures share a baseline and scale to small editor windows. */
static SpriteBounds draw_sprite(EasterEgg *egg, cairo_t *cr, const char *const frames[], int frame_count,
                                 const char *rest, double position, gboolean left, gboolean running,
                                 double size, double width_fraction, double height_fraction, double frames_per_second,
                                 double display_scale, double length_scale)
{
    gboolean rex_walk = frames == rex;
    int frame = running ? ((int)(egg->elapsed * frames_per_second) % frame_count) : 0;
    const char *art = !running && rest ? rest : frames[frame];
    g_autofree char *mirrored = left ? mirrored_sprite(art) : NULL;
    int w, h;
    g_autoptr(PangoLayout) layout = sprite_layout(egg->area, mirrored ? mirrored : art,
                                                  size, width_fraction, height_fraction, &w, &h);
    int width = gtk_widget_get_allocated_width(egg->area);
    int height = gtk_widget_get_allocated_height(egg->area);
    display_scale = fitted_scale(width, height, w, h, display_scale, length_scale);
    double drawn_width = w * display_scale * length_scale, drawn_height = h * display_scale;
    double dx = 0, dy = 0;
    if (running && rex_walk) {
        /* Match the stride to distance, not time: the planted foot travels
         * backwards by one stride as the body moves forwards. A full cycle
         * advances 240 units on the original 575-unit artwork grid. */
        double distance = position * (width + drawn_width);
        double phase = distance / MAX(drawn_width, 1.0) * (575.0 / 240.0);
        frame = (int)(phase * REX_WALK_FRAMES) % REX_WALK_FRAMES;
        art = frames[frame];
        double step_rate = (width + drawn_width) / MAX(drawn_width, 1.0) *
                           (575.0 / 240.0) / REX_HALF_WALK_TIME;
        rex_impact(phase, step_rate, height, &dx, &dy);
    }
    int foot_bottom = sprite_foot_bottom(layout, mirrored ? mirrored : art);
    double x = (width + drawn_width) * (left ? 1.0 - position : position) - drawn_width + dx;
    double y = height * GROUND_FRACTION - foot_bottom * display_scale -
               sprite_air_lift(frames, frame, running, drawn_height) + dy;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, display_scale * length_scale, display_scale);
    gdk_cairo_set_source_rgba(cr, &egg->foreground);
    cairo_move_to(cr, 0, 0);
    pango_cairo_show_layout(cr, layout);
    cairo_restore(cr);
    return (SpriteBounds){ x, y, drawn_width, drawn_height };
}

/* The rider follows the saddle, but never inherits the dinosaur's scale
 * or horizontal stretch. It uses precisely the standalone cat's sizing. */
static int rider_frame(double elapsed)
{
    /* Hold the tail at its last walking pose during the roar, then resume
     * the same cycle without a jump in phase. */
    double moving_time = CLAMP(elapsed - REX_START, 0.0, REX_HALF_WALK_TIME) +
                         CLAMP(elapsed - REX_RESUME, 0.0, REX_HALF_WALK_TIME);
    return (int)(moving_time * 12.0) % CAT_RIDER_FRAMES;
}

static void draw_rider(EasterEgg *egg, cairo_t *cr, SpriteBounds body)
{
    const char *art = cat_rider[rider_frame(egg->elapsed)];
    int w, h;
    g_autoptr(PangoLayout) layout = sprite_layout(egg->area, art, CAT_FONT_SIZE,
                                                  CAT_WIDTH_FRACTION, CAT_HEIGHT_FRACTION, &w, &h);
    int width = gtk_widget_get_allocated_width(egg->area);
    int height = gtk_widget_get_allocated_height(egg->area);
    double scale = fitted_scale(width, height, w, h, CAT_DISPLAY_SCALE, 1.0);
    /* Centre the torso, not the extra tail space, over the saddle. */
    double x = body.x + body.width * (316.0 / 575.0) - w * scale * 0.593;
    int foot_bottom = sprite_foot_bottom(layout, art);
    double y = body.y + body.height * (61.0 / 245.0) - foot_bottom * scale;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, scale, scale);
    gdk_cairo_set_source_rgba(cr, &egg->foreground);
    cairo_move_to(cr, 0, 0);
    pango_cairo_show_layout(cr, layout);
    cairo_restore(cr);
}

/* Split only the visible snapshot into falling, rotating text fragments. */
static void draw_falling(EasterEgg *egg, cairo_t *cr)
{
    int columns = CLAMP(egg->width / 160, 1, 12);
    int rows = CLAMP(egg->height / 24, 1, 40);
    double w = (double)egg->width / columns, h = (double)egg->height / rows;
    cairo_scale(cr, (double)gtk_widget_get_allocated_width(egg->area) / egg->width,
                    (double)gtk_widget_get_allocated_height(egg->area) / egg->height);
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < columns; ++col) {
            double delay = 0.45 * (rows - 1 - row) / MAX(rows - 1, 1)
                         + 0.025 * ((row + col * 3) % 5);
            double p = fraction(egg->elapsed, delay, FALL_END);
            if (p >= 1.0)
                continue;
            double spin = ((row + col) % 2 ? 1 : -1) * p * 1.8;
            double drop = (egg->height + w + h) * p * p;
            double x = (col + 0.5) * w, y = (row + 0.5) * h;
            cairo_save(cr);
            cairo_translate(cr, x + spin * 10, y + drop);
            cairo_rotate(cr, spin);
            cairo_rectangle(cr, -w / 2, -h / 2, w, h);
            cairo_clip(cr);
            cairo_set_source_surface(cr, egg->snapshot, -x, -y);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    }
}

static gboolean draw_animation(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    (void)widget;
    EasterEgg *egg = data;
    if (!egg->snapshot)
        return GDK_EVENT_PROPAGATE;
    double t = egg->elapsed;
    gdk_cairo_set_source_rgba(cr, &egg->background);
    cairo_paint(cr);
    if (t < FALL_END) {
        cairo_save(cr);
        draw_falling(egg, cr);
        cairo_restore(cr);
    } else if (t < CAT_EXIT_END) {
        double p = t < CAT_ENTER_END ? 0.5 * fraction(t, FALL_END, CAT_ENTER_END) :
                   t < CAT_PAUSE_END ? 0.5 : 0.5 + 0.5 * fraction(t, CAT_PAUSE_END, CAT_EXIT_END);
        gboolean trotting = t < CAT_ENTER_END;
        const char *pose = t < CAT_LOOK_START ? cat_stand : cat_look_back;
        draw_sprite(egg, cr, trotting ? cat_trot : cat, CAT_MOTION_FRAMES, pose, p, TRUE,
                    trotting || t >= CAT_PAUSE_END, CAT_FONT_SIZE, CAT_WIDTH_FRACTION, CAT_HEIGHT_FRACTION,
                    (trotting ? 8 : 16) * CAT_TAIL_SAMPLES_PER_POSE, CAT_DISPLAY_SCALE, 1.0);
    } else if (t >= RAPTOR_ENTER && t < RAPTOR_EXIT_END) {
        draw_sprite(egg, cr, raptor, RAPTOR_RUN_FRAMES, NULL, fraction(t, RAPTOR_ENTER, RAPTOR_EXIT_END),
                    TRUE, TRUE, 9, 0.29, 0.25, 16, 1.0, 1.0);
    } else if (t >= CHASE_START && t < REX_END) {
        if (t < RAPTOR_RETURN_END)
            draw_sprite(egg, cr, raptor, RAPTOR_RUN_FRAMES, NULL, fraction(t, CHASE_START, RAPTOR_RETURN_END),
                        FALSE, TRUE, 9, 0.29, 0.25, 16, 1.0, 1.0);
        if (t >= REX_START) {
            /* Stop with the body at mid-screen, brace, roar with open jaws,
             * then walk the remaining half without changing sprite size. */
            double p = t < REX_MIDDLE ? 0.5 * fraction(t, REX_START, REX_MIDDLE) :
                       t < REX_RESUME ? 0.5 : 0.5 + 0.5 * fraction(t, REX_RESUME, REX_END);
            gboolean running = t < REX_MIDDLE || t >= REX_RESUME;
            const char *pose = rex_brace;
            if (t >= REX_ROAR_START && t < REX_ROAR_END)
                pose = rex_roar_pose(t);
            SpriteBounds body = draw_sprite(egg, cr, rex, REX_WALK_FRAMES, pose, p,
                                            FALSE, running, 12, 0.49, 0.46, 0, 1.3 * 1.3, 1.10);
            draw_rider(egg, cr, body);
        }
    }
    return GDK_EVENT_STOP;
}

static void stop_animation(EasterEgg *egg)
{
    if (egg->tick) {
        gtk_widget_remove_tick_callback(egg->area, egg->tick);
        egg->tick = 0;
    }
    gtk_widget_hide(egg->area);
    g_clear_pointer(&egg->snapshot, cairo_surface_destroy);
}

/* Frame-clock timing is independent of redraw speed and never blocks GTK. */
static gboolean advance_animation(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    EasterEgg *egg = data;
    gint64 now = gdk_frame_clock_get_frame_time(clock);
    if (!egg->start)
        egg->start = now;
    egg->elapsed = (double)(now - egg->start) / G_USEC_PER_SEC;
    if (egg->elapsed >= SHOW_END) {
        egg->tick = 0;
        stop_animation(egg);
        return G_SOURCE_REMOVE;
    }
    gtk_widget_queue_draw(widget);
    return G_SOURCE_CONTINUE;
}

static void start_animation(EasterEgg *egg)
{
    Document *doc = current_document(egg->editor);
    GtkWidget *content = GTK_WIDGET(egg->editor->notebook);
    if (!doc || !gtk_widget_get_mapped(content))
        return;
    egg->width = gtk_widget_get_allocated_width(content);
    egg->height = gtk_widget_get_allocated_height(content);
    /* Bound the one-time, in-memory snapshot, even on very large displays. */
    if (egg->width < 2 || egg->height < 2 || egg->width > MAX_SNAPSHOT_SIDE ||
        egg->height > MAX_SNAPSHOT_SIDE || (gint64)egg->width * egg->height > MAX_SNAPSHOT_PIXELS)
        return;
    egg->snapshot = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, egg->width, egg->height);
    if (cairo_surface_status(egg->snapshot) != CAIRO_STATUS_SUCCESS) {
        g_clear_pointer(&egg->snapshot, cairo_surface_destroy);
        return;
    }

    GtkStyleContext *context = gtk_widget_get_style_context(GTK_WIDGET(doc->view));
    GtkSourceStyleScheme *scheme = gtk_source_buffer_get_style_scheme(doc->buffer);
    GtkSourceStyle *style = scheme ? gtk_source_style_scheme_get_style(scheme, "text") : NULL;
    g_autofree char *bg = NULL, *fg = NULL;
    gboolean bg_set = FALSE, fg_set = FALSE;
    if (style)
        g_object_get(style, "background", &bg, "background-set", &bg_set,
                     "foreground", &fg, "foreground-set", &fg_set, NULL);
    if ((!bg_set || !bg || !gdk_rgba_parse(&egg->background, bg)) &&
        !gtk_style_context_lookup_color(context, "theme_base_color", &egg->background))
        gdk_rgba_parse(&egg->background, "#222222");
    if (!fg_set || !fg || !gdk_rgba_parse(&egg->foreground, fg))
        gtk_style_context_get_color(context, GTK_STATE_FLAG_NORMAL, &egg->foreground);
    egg->background.alpha = egg->foreground.alpha = 1.0;
    cairo_t *cr = cairo_create(egg->snapshot);
    gdk_cairo_set_source_rgba(cr, &egg->background);
    cairo_paint(cr);
    gtk_widget_draw(content, cr);
    cairo_status_t status = cairo_status(cr);
    cairo_destroy(cr);
    if (status != CAIRO_STATUS_SUCCESS) {
        g_clear_pointer(&egg->snapshot, cairo_surface_destroy);
        return;
    }

    egg->elapsed = 0;
    egg->start = 0;
    gtk_widget_show(egg->area);
    egg->tick = gtk_widget_add_tick_callback(egg->area, advance_animation, egg, NULL);
    gtk_widget_queue_draw(egg->area);
}

static gboolean egg_key(GtkWidget *widget, GdkEventKey *event, GtkWidget *area)
{
    (void)widget;
    EasterEgg *egg = g_object_get_data(G_OBJECT(area), "tarbo-easter-egg");
    GdkModifierType modifiers = event->state & gtk_accelerator_get_default_mod_mask();
    if (egg->snapshot) {
        if (event->keyval == GDK_KEY_Escape)
            stop_animation(egg);
        return GDK_EVENT_STOP; /* Do not type into the hidden document. */
    }
    if (event->keyval == GDK_KEY_F8 &&
        modifiers == (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SHIFT_MASK)) {
        start_animation(egg);
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

static gboolean egg_clicked(GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    (void)widget;
    (void)event;
    stop_animation(data);
    return GDK_EVENT_STOP;
}

static void tab_changed(GtkNotebook *notebook, GtkWidget *page, guint index, GtkWidget *area)
{
    (void)notebook;
    (void)page;
    (void)index;
    EasterEgg *egg = g_object_get_data(G_OBJECT(area), "tarbo-easter-egg");
    if (egg->snapshot)
        stop_animation(egg);
}

static void free_animation(gpointer data)
{
    EasterEgg *egg = data;
    g_clear_pointer(&egg->snapshot, cairo_surface_destroy);
    g_free(egg);
}

void easter_egg_attach(Editor *editor, GtkOverlay *overlay)
{
    EasterEgg *egg = g_new0(EasterEgg, 1);
    egg->editor = editor;
    egg->area = gtk_drawing_area_new();
    gtk_widget_set_no_show_all(egg->area, TRUE);
    gtk_widget_set_halign(egg->area, GTK_ALIGN_FILL);
    gtk_widget_set_valign(egg->area, GTK_ALIGN_FILL);
    gtk_widget_add_events(egg->area, GDK_BUTTON_PRESS_MASK);
    gtk_overlay_add_overlay(overlay, egg->area);
    g_object_set_data_full(G_OBJECT(egg->area), "tarbo-easter-egg", egg, free_animation);
    g_signal_connect(egg->area, "draw", G_CALLBACK(draw_animation), egg);
    g_signal_connect(egg->area, "button-press-event", G_CALLBACK(egg_clicked), egg);
    g_signal_connect_object(editor->window, "key-press-event", G_CALLBACK(egg_key), egg->area, 0);
    g_signal_connect_object(editor->notebook, "switch-page", G_CALLBACK(tab_changed), egg->area, G_CONNECT_AFTER);
}
