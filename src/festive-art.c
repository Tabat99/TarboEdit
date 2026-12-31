/* Compact, scalable Cairo motifs. No additional artwork or font assets. */
#include "festive-art.h"
#include <math.h>
#include <stdlib.h>

#define TAU (2.0 * G_PI)

static void rgb(cairo_t *cr, unsigned colour)
{
    cairo_set_source_rgb(cr, ((colour >> 16) & 255) / 255.0,
                        ((colour >> 8) & 255) / 255.0, (colour & 255) / 255.0);
}

static void circle(cairo_t *cr, double x, double y, double r, unsigned colour)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, 0, TAU);
    rgb(cr, colour);
    cairo_fill(cr);
}

static void rect(cairo_t *cr, double x, double y, double w, double h, unsigned colour)
{
    cairo_rectangle(cr, x, y, w, h);
    rgb(cr, colour);
    cairo_fill(cr);
}

static void ellipse(cairo_t *cr, double x, double y, double rx, double ry, unsigned colour)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, rx, ry);
    circle(cr, 0, 0, 1, colour);
    cairo_restore(cr);
}

static void star(cairo_t *cr, double x, double y, double r, unsigned colour, int points)
{
    for (int i = 0; i < points * 2; ++i) {
        double a = -G_PI / 2 + i * G_PI / points;
        double radius = i % 2 ? r * 0.43 : r;
        if (i)
            cairo_line_to(cr, x + cos(a) * radius, y + sin(a) * radius);
        else
            cairo_move_to(cr, x + cos(a) * radius, y + sin(a) * radius);
    }
    cairo_close_path(cr);
    rgb(cr, colour);
    cairo_fill(cr);
}

static void line(cairo_t *cr, double x, double y, double x2, double y2,
                 double width, unsigned colour)
{
    cairo_move_to(cr, x, y);
    cairo_line_to(cr, x2, y2);
    cairo_set_line_width(cr, width);
    rgb(cr, colour);
    cairo_stroke(cr);
}

static void maple(cairo_t *cr, double x, double y, double scale, unsigned colour)
{
    static const double points[][2] = {
        {0,-11},{2,-5},{5,-7},{4,-1},{8,-4},{8,-1},{11,-1},{7,4},
        {8,6},{1,5},{1,10},{-1,10},{-1,5},{-8,6},{-7,4},{-11,-1},
        {-8,-1},{-8,-4},{-4,-1},{-5,-7},{-2,-5}
    };
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, scale, scale);
    cairo_move_to(cr, points[0][0], points[0][1]);
    for (guint i = 1; i < G_N_ELEMENTS(points); ++i)
        cairo_line_to(cr, points[i][0], points[i][1]);
    cairo_close_path(cr);
    rgb(cr, colour);
    cairo_fill(cr);
    cairo_restore(cr);
}

/* Saltire and Union flag strokes are clipped to their own small field. */
static void saltire(cairo_t *cr, double w, double h, gboolean union_flag)
{
    rect(cr, 0, 0, w, h, 0x1768ad);
    line(cr, 0, 0, w, h, h * 0.22, 0xf5f6f8);
    line(cr, 0, h, w, 0, h * 0.22, 0xf5f6f8);
    if (union_flag) {
        line(cr, 0, 0, w, h, h * 0.07, 0xcf2737);
        line(cr, 0, h, w, 0, h * 0.07, 0xcf2737);
        rect(cr, w * 0.40, 0, w * 0.20, h, 0xffffff);
        rect(cr, 0, h * 0.33, w, h * 0.34, 0xffffff);
        rect(cr, w * 0.45, 0, w * 0.10, h, 0xcf2737);
        rect(cr, 0, h * 0.41, w, h * 0.18, 0xcf2737);
    }
}

static void dragon(cairo_t *cr)
{
    /* Stylised Welsh dragon in profile: tail, wing, claws and pointed snout. */
    unsigned red = 0xbc263b;
    cairo_move_to(cr, -9, 3);
    cairo_curve_to(cr, -7, -2, -5, 4, -2, 0);
    cairo_line_to(cr, -3, -8); cairo_line_to(cr, 2, -5);
    cairo_line_to(cr, 5, -8); cairo_line_to(cr, 4, -2);
    cairo_line_to(cr, 6, -5); cairo_line_to(cr, 10, -4);
    cairo_line_to(cr, 8, -2); cairo_line_to(cr, 5, -2);
    cairo_curve_to(cr, 7, 1, 3, 3, 2, 4);
    cairo_line_to(cr, 5, 7); cairo_line_to(cr, 2, 7);
    cairo_line_to(cr, 0, 4); cairo_line_to(cr, -3, 6);
    cairo_line_to(cr, -6, 6); cairo_line_to(cr, -3, 3);
    cairo_curve_to(cr, -4, 6, -8, 5, -9, 3);
    cairo_close_path(cr);
    rgb(cr, red); cairo_fill(cr);
    circle(cr, 7, -4, 0.65, 0xffe8a2);
}

static void flag(cairo_t *cr, FestiveTheme theme)
{
    const double w = 24, h = 15;
    cairo_save(cr);
    cairo_translate(cr, -12, -21);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_clip(cr);
    rect(cr, 0, 0, w, h, 0xfffdf7);
    switch (theme) {
    case FESTIVE_ST_GEORGE:
        rect(cr, w * 0.42, 0, w * 0.16, h, 0xcb233b);
        rect(cr, 0, h * 0.40, w, h * 0.20, 0xcb233b);
        break;
    case FESTIVE_ST_DAVID:
        rect(cr, 0, h / 2, w, h / 2, 0x248046);
        cairo_save(cr);
        cairo_translate(cr, w / 2, h / 2);
        cairo_scale(cr, 0.82, 0.82);
        dragon(cr);
        cairo_restore(cr);
        break;
    case FESTIVE_ST_ANDREW:
        saltire(cr, w, h, FALSE);
        break;
    case FESTIVE_US_INDEPENDENCE:
        for (int i = 0; i < 13; i += 2)
            rect(cr, 0, i * h / 13, w, h / 13, 0xc92e42);
        rect(cr, 0, 0, w * 0.43, h * 7 / 13, 0x253b77);
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 5; ++col)
                circle(cr, 1.1 + col * 2, 1.2 + row * 2.5, 0.43, 0xffffff);
        break;
    case FESTIVE_CANADA:
        rect(cr, 0, 0, 5.8, h, 0xce2840);
        rect(cr, w - 5.8, 0, 5.8, h, 0xce2840);
        maple(cr, w / 2, h / 2, 0.51, 0xce2840);
        break;
    case FESTIVE_AUSTRALIA:
        rect(cr, 0, 0, w, h, 0x18336e);
        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, w / 2, h / 2);
        cairo_clip(cr);
        saltire(cr, w / 2, h / 2, TRUE);
        cairo_restore(cr);
        star(cr, 6, 11.5, 2, 0xffffff, 7);
        star(cr, 19, 3, 1.25, 0xffffff, 7);
        star(cr, 16, 8, 1.3, 0xffffff, 7);
        star(cr, 22, 7, 1.2, 0xffffff, 7);
        star(cr, 19, 12.5, 1.25, 0xffffff, 7);
        star(cr, 20, 9, 0.8, 0xffffff, 5);
        break;
    default:
        break;
    }
    cairo_restore(cr);
    cairo_rectangle(cr, -12, -21, w, h);
    rgb(cr, 0x8995a5);
    cairo_set_line_width(cr, 0.55);
    cairo_stroke(cr);
    line(cr, -12.5, -22, -12.5, 0, 1.1, 0xa8a6a0);
    circle(cr, -12.5, -22, 1, 0xd8b873);
}

static void flower(cairo_t *cr, FestiveTheme theme)
{
    unsigned petals = theme == FESTIVE_ST_ANDREW ? 0xa76ed5 : 0xf5ca3e;
    for (int i = -1; i <= 1; ++i) {
        double x = i * 9, y = -13 - (i == 0 ? 5 : 0);
        line(cr, x, y, x * 0.6, 0, 1.3, 0x378455);
        cairo_save(cr);
        cairo_translate(cr, x * 0.7, -6);
        cairo_rotate(cr, i ? i * 0.65 : -0.6);
        ellipse(cr, 2, 0, 4.5, 1.55, 0x49935d);
        cairo_restore(cr);
        if (theme == FESTIVE_ST_ANDREW) {
            ellipse(cr, x, y + 3, 3.7, 4, 0x376e54);
            for (int q = -2; q <= 2; ++q)
                line(cr, x + q, y + 2, x + q * 1.7, y - 4 - (2 - abs(q)) * 0.7,
                     1.25, petals);
        } else {
            for (int q = 0; q < 6; ++q) {
                cairo_save(cr);
                cairo_translate(cr, x, y);
                cairo_rotate(cr, q * TAU / 6);
                ellipse(cr, 3.1, 0, 4.0, 2.65, petals);
                cairo_restore(cr);
            }
            circle(cr, x, y, 2.5, 0xe79123);
        }
    }
}

static void pumpkin(cairo_t *cr, guint64 ms)
{
    line(cr, 0, -18, 2, -24, 3, 0x547343);
    ellipse(cr, -6.5, -10, 7.2, 9.2, 0xb9571c);
    ellipse(cr, 6.5, -10, 7.2, 9.2, 0xb9571c);
    ellipse(cr, -3, -10, 7.2, 9.8, 0xe38029);
    ellipse(cr, 3, -10, 7.2, 9.8, 0xef8c2e);
    ellipse(cr, 0, -10, 5.3, 9.9, 0xf7a13a);
    double pulse = 0.5 + 0.5 * sin(ms / 600.0);
    for (int side = -1; side <= 1; side += 2) {
        cairo_move_to(cr, side * 2, -13);
        cairo_line_to(cr, side * 7, -15);
        cairo_line_to(cr, side * 6, -9);
        cairo_close_path(cr);
        rgb(cr, 0x63280e); cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 0.84, 0.27, 0.68 + pulse * 0.28); cairo_fill(cr);
    }
    cairo_move_to(cr, -8, -7);
    cairo_line_to(cr, -4, -5); cairo_line_to(cr, -2, -6);
    cairo_line_to(cr, 0, -3); cairo_line_to(cr, 2, -6);
    cairo_line_to(cr, 4, -5); cairo_line_to(cr, 8, -7);
    cairo_curve_to(cr, 5, 0, -5, 0, -8, -7);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 1, 0.85, 0.30, 0.72 + pulse * 0.25); cairo_fill_preserve(cr);
    rgb(cr, 0x9e4a1a); cairo_set_line_width(cr, 0.65); cairo_stroke(cr);
}

static void bat(cairo_t *cr, double flap, gboolean light)
{
    unsigned body = light ? 0x46324f : 0x9b84b7;
    for (int side = -1; side <= 1; side += 2) {
        cairo_save(cr);
        cairo_scale(cr, side, 1);
        cairo_move_to(cr, 1, -1);
        cairo_curve_to(cr, 4, -5 - flap * 3, 9, -6 - flap * 4, 12, -4 - flap * 4);
        cairo_curve_to(cr, 9, -1 - flap * 2, 10, 1, 8, 3);
        cairo_curve_to(cr, 6, -1, 4, 0, 3, 4);
        cairo_line_to(cr, 1, 2);
        cairo_close_path(cr);
        rgb(cr, body); cairo_fill(cr);
        cairo_restore(cr);
    }
    ellipse(cr, 0, 0, 2.2, 3.6, body);
    for (int side = -1; side <= 1; side += 2) {
        cairo_move_to(cr, side * 0.5, -2);
        cairo_line_to(cr, side * 2, -5);
        cairo_line_to(cr, side * 2, 0);
        cairo_close_path(cr);
        rgb(cr, body); cairo_fill(cr);
        circle(cr, side * 0.85, -1.2, 0.4, 0xf3b158);
    }
}

static void web(cairo_t *cr, gboolean light)
{
    unsigned silk = light ? 0x657386 : 0xc2cbd9;
    cairo_save(cr);
    cairo_translate(cr, 0, -12);
    cairo_set_line_width(cr, 0.65);
    for (int i = 0; i < 8; ++i) {
        double a = i * TAU / 8;
        line(cr, 0, 0, cos(a) * 15, sin(a) * 11, 0.7, silk);
    }
    for (int tier = 1; tier <= 3; ++tier) {
        for (int i = 0; i < 8; ++i) {
            double a = i * TAU / 8, b = (i + 1) * TAU / 8, r = tier / 3.0;
            double x = cos(a) * 15 * r, y = sin(a) * 11 * r;
            double xx = cos(b) * 15 * r, yy = sin(b) * 11 * r;
            cairo_move_to(cr, x, y);
            cairo_curve_to(cr, x * 0.65, y * 0.65, xx * 0.65, yy * 0.65, xx, yy);
        }
        rgb(cr, silk); cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static void eggs(cairo_t *cr)
{
    const unsigned colours[] = {0xa9d49b, 0xee9bb3, 0x9ab8e4};
    for (int i = 0; i < 3; ++i) {
        cairo_save(cr);
        cairo_translate(cr, (i - 1) * 11, -8 - (i == 1 ? 3 : 0));
        cairo_rotate(cr, (i - 1) * 0.24);
        ellipse(cr, 0, 0, 6, 8.5, colours[i]);
        cairo_save(cr);
        cairo_scale(cr, 6, 8.5);
        cairo_arc(cr, 0, 0, 1, 0, TAU);
        cairo_restore(cr);
        cairo_clip(cr);
        for (int j = -2; j <= 2; ++j) {
            circle(cr, j * 2.6, -1.5, 1, 0xfff8db);
            circle(cr, j * 2.6 + 1.3, 2.5, 0.8, 0xffffff);
        }
        line(cr, -6, -4, 6, -4, 1.1, 0xfdf3df);
        cairo_restore(cr);
    }
}

static void rabbit(cairo_t *cr)
{
    unsigned fur = 0xc9ab91;
    ellipse(cr, -4, -7.5, 8.0, 7.5, fur);
    circle(cr, -11, -5, 3.8, 0xf5e3d7);
    circle(cr, 4, -13, 6.2, fur);
    for (int i = 0; i < 2; ++i) {
        cairo_save(cr);
        cairo_translate(cr, 2 + i * 5, -21);
        cairo_rotate(cr, i ? 0.22 : -0.16);
        ellipse(cr, 0, 0, 2.7, 7, fur);
        ellipse(cr, 0, 0, 1.2, 4.8, 0xe4b2b6);
        cairo_restore(cr);
    }
    circle(cr, 6, -14, 1, 0x343135);
    circle(cr, 10, -12, 0.85, 0x955d66);
    ellipse(cr, 2, -1.5, 5, 1.7, 0xdcc3aa);
}

static void firework(cairo_t *cr, double x, double y, double r, double phase, unsigned colour)
{
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int j = 0; j < 12; ++j) {
        double a = j * TAU / 12;
        double d = r * phase * (0.8 + (j % 3) * 0.10);
        line(cr, x + cos(a) * d * 0.70, y + sin(a) * d * 0.70,
             x + cos(a) * d, y + sin(a) * d, 0.9, colour);
    }
    circle(cr, x, y, 0.65, 0xffe8ac);
}

static void bonfire(cairo_t *cr, guint64 ms)
{
    line(cr, -11, -1.5, 9, -5, 4, 0x79503b);
    line(cr, 11, -1.5, -9, -5, 4, 0x97664a);
    double sway = sin(ms / 200.0) * 2.5;
    cairo_move_to(cr, -9, -5);
    cairo_curve_to(cr, -16, -13, -3, -16, -5 + sway, -25);
    cairo_curve_to(cr, 2, -21, 1, -14, 4, -16);
    cairo_curve_to(cr, 6, -18, 6 + sway, -22, 7 + sway, -23);
    cairo_curve_to(cr, 5, -16, 15, -11, 8, -5);
    cairo_close_path(cr);
    rgb(cr, 0xe66c25); cairo_fill(cr);
    cairo_move_to(cr, -4, -5);
    cairo_curve_to(cr, -9, -10, 0, -13, sway, -18);
    cairo_curve_to(cr, 2, -12, 8, -10, 4, -5);
    cairo_close_path(cr);
    rgb(cr, 0xffcf51); cairo_fill(cr);
}

static void party_popper(cairo_t *cr, guint64 ms)
{
    cairo_move_to(cr, -10, 0); cairo_line_to(cr, -4, -17); cairo_line_to(cr, 9, -7);
    cairo_close_path(cr);
    rgb(cr, 0xc7a055); cairo_fill_preserve(cr);
    rgb(cr, 0x80673c); cairo_set_line_width(cr, 0.75); cairo_stroke(cr);
    line(cr, -8, -5, 4, -10, 1.3, 0xf8e6ad);
    star(cr, 7, -21, 4, 0xf5cf58, 5);
    star(cr, 14, -14, 3, 0xd18de0, 5);
    firework(cr, -1, -23, 7, 0.55 + 0.4 * sin(ms / 500.0), 0x7dc9df);
}

/* A filled silhouette with a fine, contrast-preserving outline. */
static void outlined(cairo_t *cr, unsigned fill, unsigned edge, double width)
{
    cairo_close_path(cr);
    rgb(cr, fill);
    cairo_fill_preserve(cr);
    rgb(cr, edge);
    cairo_set_line_width(cr, width);
    cairo_stroke(cr);
}

/* Single grounded dragon, wings folded and tail settling. No injury detail. */
static void fallen_dragon(cairo_t *cr, guint64 ms)
{
    const unsigned edge = 0x29463a;
    double sway = ms < 1600 ? sin(ms / 125.0) * (1.0 - ms / 1600.0) * 1.1 : 0.0;
    /* Tapering curled tail. */
    cairo_move_to(cr, 21, -4);
    cairo_curve_to(cr, 29, -2, 33, -8 + sway, 38, -5 + sway);
    cairo_curve_to(cr, 41, -3 + sway, 38, -0.5, 35, -1);
    cairo_curve_to(cr, 38, -4 + sway, 34, -4 + sway, 29, -1);
    cairo_curve_to(cr, 25, 0, 22, 0, 18, -2);
    outlined(cr, 0x6e9064, edge, 0.65);
    /* The far wing, with a low membrane that follows its folded joints. */
    cairo_move_to(cr, 16, -6);
    cairo_curve_to(cr, 14, -11, 13, -14, 10, -17);
    cairo_curve_to(cr, 17, -16, 21, -14, 25, -15);
    cairo_curve_to(cr, 23, -12, 24, -11, 28, -9);
    cairo_curve_to(cr, 24, -10, 22, -8, 23, -6);
    outlined(cr, 0x8da47b, edge, 0.75);
    line(cr, 17, -7, 10, -17, 0.55, 0x42634c);
    line(cr, 17, -7, 25, -15, 0.55, 0x42634c);
    /* Grounded body and long lowered neck. */
    cairo_move_to(cr, 7, -2);
    cairo_curve_to(cr, 11, -6, 15, -7, 18, -8);
    cairo_curve_to(cr, 23, -11, 29, -8, 29, -4);
    cairo_curve_to(cr, 30, 0, 21, 0, 17, -1);
    cairo_curve_to(cr, 13, -1, 10, 0, 6, -0.5);
    outlined(cr, 0x71996d, edge, 0.65);
    /* Flattened head, horn, lower jaw and closed eye. */
    cairo_move_to(cr, 3, -2);
    cairo_line_to(cr, 1.5, -3.8);
    cairo_curve_to(cr, 3, -5, 5, -5.2, 6, -6.2);
    cairo_line_to(cr, 5, -8.9);
    cairo_line_to(cr, 8.4, -6.7);
    cairo_line_to(cr, 10.7, -8.2);
    cairo_line_to(cr, 10.3, -5.2);
    cairo_curve_to(cr, 10, -1.8, 6, -1, 3, -2);
    outlined(cr, 0x9bb485, edge, 0.65);
    line(cr, 4, -2.7, 7.5, -2.8, 0.55, edge);
    line(cr, 6, -4.4, 7.2, -4.8, 0.7, edge);
    /* Near folded wing. */
    cairo_move_to(cr, 17, -4);
    cairo_curve_to(cr, 16, -7, 20, -12, 24, -13.5);
    cairo_line_to(cr, 29, -15);
    cairo_curve_to(cr, 27, -11, 27, -10, 30, -8.5);
    cairo_curve_to(cr, 26, -9, 24, -7, 25, -5.5);
    cairo_curve_to(cr, 21, -6, 19, -4, 17, -4);
    outlined(cr, 0xa7b886, edge, 0.65);
    line(cr, 18, -4.5, 29, -15, 0.55, 0x52754f);
    line(cr, 18, -4.5, 30, -8.5, 0.55, 0x52754f);
    /* Folded claw. */
    line(cr, 21, -3, 18, -0.9, 1.7, 0x416749);
    line(cr, 18, -0.9, 15.4, -0.8, 1.0, 0x9ab483);
}

/* Horse and rider share a grounded medieval silhouette; the lance meets the
 * fallen dragon's shoulder, while the horse's head makes a small idle nod. */
static void mounted_knight(cairo_t *cr, guint64 ms)
{
    const unsigned dark = 0x44372f, far = 0x74543f, coat = 0xc2996c;
    const unsigned steel = 0xc8d5dc, steel_edge = 0x465b67, shade = 0x7c919d;
    double idle = sin(ms / 1050.0);
    /* Far legs and hooves, slightly staggered from the near side. */
    line(cr, -29, -10, -26, -4, 2.3, far);
    line(cr, -26, -4, -29, -0.7, 1.75, far);
    line(cr, -29.8, -0.5, -27.6, -0.5, 1.35, dark);
    line(cr, -13, -11, -10, -4, 2.0, far);
    line(cr, -10, -4, -8, -0.7, 1.55, far);
    line(cr, -9, -0.5, -6.8, -0.5, 1.3, dark);
    /* Long hanging tail behind rump. */
    cairo_move_to(cr, -32, -15);
    cairo_curve_to(cr, -37, -16, -38, -10, -36.5, -7);
    cairo_curve_to(cr, -36, -4, -38, -3, -39, -3);
    cairo_curve_to(cr, -34, -2, -32, -6, -33.5, -9);
    cairo_curve_to(cr, -35, -11, -33, -13, -31, -12);
    outlined(cr, 0x53443a, dark, 0.65);
    /* Body, strong rump, inclined shoulder and base of neck. */
    cairo_move_to(cr, -34, -12);
    cairo_curve_to(cr, -35, -18, -27, -19, -23, -16.2);
    cairo_curve_to(cr, -19, -15.2, -15, -16.6, -12.5, -17.5);
    cairo_line_to(cr, -8.5, -20.8);
    cairo_curve_to(cr, -5.1, -21.7, -4, -17.5, -5.3, -14);
    cairo_curve_to(cr, -7, -11, -10, -10, -13, -9);
    cairo_curve_to(cr, -19, -8, -27, -8.6, -30, -8);
    cairo_curve_to(cr, -32.5, -7.8, -34.5, -10, -34, -12);
    outlined(cr, coat, dark, 0.8);
    /* Near legs with hock, knee and distinctly shaped hooves. */
    cairo_move_to(cr, -31, -12);
    cairo_curve_to(cr, -26.5, -11, -25, -8, -28, -5.5);
    cairo_line_to(cr, -30, -3);
    cairo_line_to(cr, -29, -0.7);
    cairo_line_to(cr, -32, -0.7);
    cairo_line_to(cr, -32.2, -3.2);
    cairo_line_to(cr, -31, -6.5);
    cairo_curve_to(cr, -34, -9, -34, -11, -31, -12);
    outlined(cr, coat, dark, 0.65);
    line(cr, -32, -0.6, -29.1, -0.6, 1.3, dark);
    cairo_move_to(cr, -11, -13);
    cairo_curve_to(cr, -8, -12, -7.8, -9, -9, -6);
    cairo_line_to(cr, -9.7, -1);
    cairo_line_to(cr, -12.4, -1);
    cairo_line_to(cr, -11.7, -6);
    cairo_line_to(cr, -13, -9.5);
    outlined(cr, coat, dark, 0.65);
    line(cr, -12.3, -0.6, -9.5, -0.6, 1.3, dark);
    /* Neck and head nod about the shoulder. */
    cairo_save(cr);
    cairo_translate(cr, -10, -15);
    cairo_rotate(cr, idle * 0.045);
    cairo_move_to(cr, -3, -0.5);
    cairo_curve_to(cr, -3, -4, -1, -8, 2, -10);
    cairo_line_to(cr, 2, -13);
    cairo_line_to(cr, 4.3, -10.5);
    cairo_line_to(cr, 5.7, -12.5);
    cairo_line_to(cr, 6.3, -9.5);
    cairo_curve_to(cr, 7.5, -8.8, 8, -6.4, 10, -5.5);
    cairo_line_to(cr, 11.2, -3.1);
    cairo_curve_to(cr, 10.8, -1.5, 8.9, -1, 7.3, -2.1);
    cairo_line_to(cr, 4.4, -4.6);
    cairo_curve_to(cr, 4.7, -1.5, 3.4, 1, 0, 1.3);
    outlined(cr, coat, dark, 0.7);
    cairo_move_to(cr, -3, -5);
    cairo_curve_to(cr, -2, -9, 0, -11, 2, -10);
    cairo_line_to(cr, 3.5, -9);
    cairo_curve_to(cr, 0, -8.5, 0, -4, -2, -2);
    outlined(cr, 0x53443a, dark, 0.45);
    circle(cr, 6, -7, 0.8, dark);
    circle(cr, 9.5, -3.3, 0.5, dark);
    line(cr, 7, -4.6, 9.1, -2.1, 0.7, 0x8c3537);
    cairo_restore(cr);
    /* White saddle cloth with the red English cross. */
    cairo_move_to(cr, -27.8, -17.6);
    cairo_line_to(cr, -15.5, -17);
    cairo_line_to(cr, -16.7, -10.4);
    cairo_curve_to(cr, -20.4, -9.2, -24.7, -10, -27.1, -10.7);
    outlined(cr, 0xf0f0e7, 0x82644e, 0.55);
    line(cr, -22.2, -17.2, -22.2, -10.5, 1.5, 0xb72d3b);
    line(cr, -27.3, -13.8, -16.8, -13.8, 1.45, 0xb72d3b);
    line(cr, -25, -17.6, -16.5, -17.5, 1.45, dark);
    /* Seated armoured rider: knee, boot, breastplate, helmet and visor. */
    line(cr, -22, -19, -17.7, -15.7, 3.1, steel_edge);
    line(cr, -17.7, -15.7, -19.5, -11.4, 2.5, steel_edge);
    line(cr, -22, -19, -17.7, -15.7, 2.1, steel);
    line(cr, -17.7, -15.7, -19.5, -11.4, 1.55, shade);
    line(cr, -19.5, -11.4, -16.7, -11.5, 1.6, steel);
    cairo_move_to(cr, -25.5, -19);
    cairo_curve_to(cr, -26.5, -23, -24, -26.3, -21.2, -26.1);
    cairo_curve_to(cr, -18.6, -26, -18, -23, -17.7, -20);
    cairo_curve_to(cr, -19.3, -18, -22.8, -18.1, -25.5, -19);
    outlined(cr, steel, steel_edge, 0.75);
    line(cr, -23.2, -24.7, -24.2, -20.5, 0.65, 0xf4f8f8);
    cairo_move_to(cr, -24.8, -26.3);
    cairo_curve_to(cr, -26.2, -29, -23.7, -31.1, -21.2, -30.5);
    cairo_curve_to(cr, -19.2, -30.5, -18.2, -28.9, -18.3, -26.7);
    cairo_line_to(cr, -18.9, -25.4);
    cairo_line_to(cr, -23, -25.3);
    outlined(cr, steel, steel_edge, 0.75);
    line(cr, -21.9, -28.3, -18.9, -28.3, 0.9, steel_edge);
    line(cr, -20.8, -26.8, -18.9, -27, 0.55, shade);
    /* Plume trails in a small breeze, without changing the rider's pose. */
    cairo_move_to(cr, -22, -30.8);
    cairo_curve_to(cr, -25, -33, -28, -30 + idle * 0.6, -30.5, -30.9 + idle);
    cairo_curve_to(cr, -27.5, -29.4 + idle, -25.5, -29.6, -23.1, -29.7);
    outlined(cr, 0xcf3849, 0x762a38, 0.45);
    /* Arm, gauntlet and the long lance held across the scene. */
    line(cr, -20.5, -24.3, -17.6, -22, 3.0, steel_edge);
    line(cr, -20.5, -24.3, -17.6, -22, 1.9, steel);
    line(cr, -17.6, -22, -14.1, -21.4, 2.2, shade);
    line(cr, -17.6, -22, -14.1, -21.4, 1.25, steel);
    line(cr, -14.1, -21.4, -2, -19.4, 0.65, dark); /* reins */
    /* Lance tip reaches the dragon, not the horse. */
    line(cr, -27, -27.2, 18.6, -6.4, 1.6, 0x594332);
    line(cr, -27, -27.2, 18.6, -6.4, 0.85, 0xe4c49a);
    cairo_move_to(cr, 18, -7.5);
    cairo_line_to(cr, 22.5, -4.7);
    cairo_line_to(cr, 17, -5.7);
    outlined(cr, 0xe8edf0, steel_edge, 0.5);
    circle(cr, -14.2, -21.4, 1.5, steel_edge);
    circle(cr, -14.3, -21.6, 1.0, steel);
}

static void george_scene(cairo_t *cr, guint64 ms)
{
    fallen_dragon(cr, ms);
    mounted_knight(cr, ms);
}

/* A stationary, five-star Southern Cross. Each star twinkles independently. */
static void southern_cross(cairo_t *cr, guint64 ms, gboolean light)
{
    static const double stars[][3] = {
        {-23,-30,1.65},{-30,-21,1.45},{-16,-22.5,1.45},
        {-22,-13,1.85},{-19,-19,0.95}
    };
    for (guint i = 0; i < G_N_ELEMENTS(stars); ++i) {
        double pulse = 0.82 + 0.18 * sin(ms / (430.0 + i * 80) + i);
        star(cr, stars[i][0], stars[i][1], stars[i][2] * pulse,
             light ? 0x526fa6 : 0xd9edff, i == 4 ? 5 : 7);
    }
}

/* The animal is built around the haunch, not a human-like upright stance.
 * During each bound the body pitches forward, the legs tuck then extend,
 * and the long tail changes angle in the opposite direction. */
static void kangaroo(cairo_t *cr, guint64 ms, gboolean light)
{
    southern_cross(cr, ms, light);
    const unsigned coat = 0xc38c57, belly = 0xe6bd8f, far = 0x91623d, edge = 0x63472f;
    guint64 interval = ms % 5400;
    double phase = interval >= 3600 ? (interval - 3600) % 600 / 600.0 : 0;
    double lift = sin(phase * G_PI);
    double tuck = sin(phase * TAU);
    cairo_save(cr);
    cairo_translate(cr, 2 + 2.1 * lift, -4.3 * lift);
    cairo_rotate(cr, 0.11 * lift);
    /* Far hind leg, long lower shank and narrow foot. */
    cairo_move_to(cr, 0, -15);
    cairo_curve_to(cr, 5, -14, 8, -10, 4, -7);
    cairo_line_to(cr, 0.5 - tuck * 2, -3.5 - lift);
    cairo_line_to(cr, 9 - tuck * 2, -3 - lift);
    cairo_curve_to(cr, 11 - tuck * 2, -2.5 - lift, 11 - tuck * 2, -1.9 - lift, 8 - tuck * 2, -1.8 - lift);
    cairo_line_to(cr, -1.5 - tuck * 2, -1.8 - lift);
    cairo_line_to(cr, 1.5, -7.5);
    cairo_curve_to(cr, -2, -9, -3, -13.5, 0, -15);
    outlined(cr, far, edge, 0.65);
    /* Thick-rooted, naturally tapered tail held behind as counterbalance. */
    cairo_move_to(cr, -3.8, -15);
    cairo_curve_to(cr, -10, -13, -13, -8, -19, -6.5 - lift * 1.8);
    cairo_curve_to(cr, -25, -4.8 - lift * 2.5, -31, -5 - lift * 3, -32, -3.4 - lift * 4);
    cairo_curve_to(cr, -25, -3.1 - lift * 3, -20, -3 - lift * 2, -15, -4.2 - lift);
    cairo_curve_to(cr, -10, -5.5, -6, -8, 0, -9);
    outlined(cr, coat, edge, 0.65);
    /* Long sloping back and tapered neck, rising from powerful hindquarters. */
    cairo_move_to(cr, -6, -12);
    cairo_curve_to(cr, -7, -17, -3.5, -20, 0.5, -22.5);
    cairo_curve_to(cr, 3.5, -24.5, 4, -27.5, 7.5, -28.5);
    cairo_curve_to(cr, 10.8, -29.3, 13, -27.4, 12.8, -24);
    cairo_curve_to(cr, 11, -21.5, 10, -19.7, 10, -17);
    cairo_curve_to(cr, 10.5, -12, 4, -9.5, 0.5, -8);
    cairo_curve_to(cr, -3, -6.7, -7, -8.4, -6, -12);
    outlined(cr, coat, edge, 0.75);
    cairo_move_to(cr, 8.5, -25);
    cairo_curve_to(cr, 10, -21, 11.5, -17.5, 8.2, -13);
    cairo_curve_to(cr, 6.5, -10.4, 4.3, -10, 2, -9);
    cairo_curve_to(cr, 4.5, -13.5, 5, -20, 8.5, -25);
    outlined(cr, belly, coat, 0.45);
    /* Small forearms are carried in front rather than used as walking legs. */
    line(cr, 9, -20.5, 13, -16.7, 1.9, far);
    line(cr, 13, -16.7, 15.7, -17.3, 1.3, far);
    line(cr, 8.2, -20, 11.2, -15.9, 2.2, coat);
    line(cr, 11.2, -15.9, 15.2, -16.6, 1.45, coat);
    line(cr, 14.6, -16.6, 16.1, -16.8, 0.8, edge);
    /* Near haunch and articulated hind leg; the long foot lifts during a hop. */
    cairo_move_to(cr, -3.8, -15);
    cairo_curve_to(cr, 1, -17, 6.5, -13, 6.5, -9.5);
    cairo_curve_to(cr, 6.2, -7.7, 3.1, -6.2, 1.5, -5.5);
    cairo_line_to(cr, -1.5 + tuck * 2, -2.2 - lift * 1.6);
    cairo_line_to(cr, 8.8 + tuck * 2, -1.8 - lift * 1.6);
    cairo_curve_to(cr, 11.2 + tuck * 2, -1.3 - lift * 1.6, 11 + tuck * 2, -0.3 - lift * 1.6,
                   8.8 + tuck * 2, -0.5 - lift * 1.6);
    cairo_line_to(cr, -3.8 + tuck * 2, -0.5 - lift * 1.6);
    cairo_line_to(cr, -2.5, -5.8);
    cairo_curve_to(cr, -7, -8.6, -7.6, -13.5, -3.8, -15);
    outlined(cr, coat, edge, 0.7);
    /* Long ears, small head, elongated muzzle and dark nose. */
    cairo_save(cr);
    cairo_translate(cr, 9.5, -26.5);
    cairo_rotate(cr, 0.10 * tuck);
    cairo_move_to(cr, -2, -1);
    cairo_curve_to(cr, -4.2, -4.7, -4.3, -8, -2.9, -9.1);
    cairo_curve_to(cr, -1.1, -9.4, 0.1, -4.8, 0.6, -2.4);
    cairo_line_to(cr, 1.2, -1);
    outlined(cr, coat, edge, 0.6);
    cairo_move_to(cr, 1, -1);
    cairo_curve_to(cr, 0, -5.5, 1, -9.3, 2.9, -9.1);
    cairo_curve_to(cr, 4.6, -8.4, 3.4, -3.7, 3.1, -1);
    outlined(cr, coat, edge, 0.6);
    line(cr, -2.6, -7.8, -0.3, -2.6, 0.7, belly);
    line(cr, 2.8, -7.8, 2.3, -2.4, 0.7, belly);
    cairo_move_to(cr, -2.5, -1.8);
    cairo_curve_to(cr, 0.9, -4, 4.8, -2.8, 5.7, -0.2);
    cairo_curve_to(cr, 6.6, 1, 9.9, 1.7, 10.2, 3.2);
    cairo_curve_to(cr, 10.1, 4.6, 6.4, 4.5, 4.1, 3.6);
    cairo_curve_to(cr, 2, 4.2, -1.8, 2.8, -2.5, -1.8);
    outlined(cr, coat, edge, 0.7);
    ellipse(cr, 7.1, 3.35, 2.8, 0.9, belly);
    circle(cr, 9.8, 3.0, 0.95, edge);
    circle(cr, 3.8, -0.1, 0.85, edge);
    circle(cr, 3.55, -0.35, 0.27, 0xf6e3d0);
    cairo_restore(cr);
    cairo_restore(cr);
}

/* These two landscape motifs need greater horizontal clearance than the
 * standard second slot. Keep their artwork and allocation scale identical. */
static double wide_motif_scale(FestiveTheme theme, int height, double max_scale)
{
    return MIN(max_scale, (height - 4.0) / (theme == FESTIVE_AUSTRALIA ? 42.0 : 34.0));
}

int festive_art_secondary_half_width(FestiveTheme theme, int height, double max_scale)
{
    if (theme != FESTIVE_ST_GEORGE && theme != FESTIVE_AUSTRALIA)
        return 0;
    double extent = theme == FESTIVE_ST_GEORGE ? 42.0 : 38.0;
    return (int)ceil(extent * MAX(0.0, wide_motif_scale(theme, height, max_scale))) + 1;
}

/* Fill the safe slots at a height-dependent scale. */
static void motif(cairo_t *cr, FestiveTheme theme, gboolean second, int x, int h,
                  double max_scale, guint64 ms, gboolean light)
{
    if (!x)
        return;
    gboolean wide = second && (theme == FESTIVE_ST_GEORGE || theme == FESTIVE_AUSTRALIA);
    double scale = wide ? wide_motif_scale(theme, h, max_scale) :
                          MIN(max_scale, (h - 5.0) / 29.0);
    cairo_save(cr);
    cairo_translate(cr, x, h - 2);
    cairo_scale(cr, scale, scale);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (theme >= FESTIVE_ST_GEORGE && theme <= FESTIVE_AUSTRALIA) {
        if (!second)
            flag(cr, theme);
        else if (theme == FESTIVE_ST_GEORGE)
            george_scene(cr, ms);
        else if (theme == FESTIVE_AUSTRALIA)
            kangaroo(cr, ms, light);
        else if (theme == FESTIVE_CANADA) {
            maple(cr, -10, -8, 0.6, 0xe0743c);
            maple(cr, 8, -10, 0.75, 0xc92d46);
            maple(cr, -1, -19, 0.65, 0xf1af47);
        } else if (theme == FESTIVE_US_INDEPENDENCE) {
            firework(cr, -7, -11, 10, 0.55 + 0.4 * sin(ms / 380.0), 0xf37083);
            firework(cr, 8, -17, 9, 0.65 + 0.3 * cos(ms / 460.0), 0x8cbff5);
        } else
            flower(cr, theme);
    } else if (theme == FESTIVE_HALLOWEEN) {
        if (second) web(cr, light); else pumpkin(cr, ms);
    } else if (theme == FESTIVE_EASTER) {
        if (second) eggs(cr); else rabbit(cr);
    } else if (theme == FESTIVE_NEW_YEAR) {
        if (second) {
            firework(cr, -7, -12, 10, 0.55 + 0.4 * sin(ms / 420.0), 0xe7b855);
            firework(cr, 8, -17, 9, 0.65 + 0.3 * cos(ms / 500.0), 0x91cfee);
        } else party_popper(cr, ms);
    } else if (theme == FESTIVE_BONFIRE) {
        if (second) firework(cr, 0, -13, 14, 0.6 + 0.35 * sin(ms / 400.0), 0xf0b25b);
        else bonfire(cr, ms);
    }
    cairo_restore(cr);
}

/* Light, sparse movement across the available title bar. The caller masks
 * all real title text and window controls before drawing. */
void festive_art_draw(cairo_t *cr, FestiveTheme theme, int width, int height,
                      int first_x, int second_x, double max_scale, guint64 ms,
                      gboolean light)
{
    int count = CLAMP(width / 100, 3, 14);
    for (int i = 0; i < count; ++i) {
        guint32 seed = (guint32)(i + 1) * 2654435761u;
        double p = ((ms + seed % 5000u) % 5000u) / 5000.0;
        double x = (seed % 10000u) * width / 10000.0 + sin(p * TAU) * 6;
        double y = 2 + p * (height - 4);
        if (theme == FESTIVE_HALLOWEEN) {
            if (i >= 3)
                continue;
            cairo_save(cr);
            cairo_translate(cr, width + 18.0 - (double)((ms / 32 + seed % (width + 36)) % (width + 36)),
                            9 + sin(p * TAU) * 3 + (i % 2) * height * 0.30);
            cairo_scale(cr, 0.46, 0.46);
            bat(cr, sin(ms / 95.0 + i), light);
            cairo_restore(cr);
        } else if (theme == FESTIVE_CANADA) {
            cairo_save(cr);
            cairo_translate(cr, x, y);
            cairo_rotate(cr, p * TAU);
            maple(cr, 0, 0, 0.18, i % 2 ? 0xb95733 : 0xe18e42);
            cairo_restore(cr);
        } else if (theme == FESTIVE_BONFIRE) {
            /* Rising rather than falling embers. */
            circle(cr, x, height - y, 0.8 + seed % 3u * 0.25, light ? 0xb34e1b : 0xffbe56);
        } else if (theme == FESTIVE_ST_GEORGE) {
            cairo_save(cr);
            cairo_translate(cr, x, y);
            cairo_rotate(cr, p * TAU);
            unsigned colour = i % 2 ? 0xcb3548 : (light ? 0x9ca8b1 : 0xf4f4ef);
            rect(cr, -0.6, -2.1, 1.2, 4.2, colour);
            rect(cr, -2.1, -0.6, 4.2, 1.2, colour);
            cairo_restore(cr);
        } else if (theme == FESTIVE_AUSTRALIA) {
            /* The Southern Cross is drawn as a constellation beside the roo. */
            continue;
        } else if (theme == FESTIVE_NEW_YEAR || theme == FESTIVE_US_INDEPENDENCE) {
            star(cr, x, y, 1.25 + (seed % 3u) * 0.4,
                 i % 3 == 0 ? 0xe55b66 : i % 3 == 1 ? 0xe6b950 : (light ? 0x4b7abb : 0x99c9f3), 5);
        } else {
            unsigned colour = theme == FESTIVE_ST_ANDREW ? 0xb69ad9 : theme == FESTIVE_ST_DAVID ? 0xe8bc4d : 0xd1a5bb;
            cairo_save(cr);
            cairo_translate(cr, x, y);
            cairo_rotate(cr, p * TAU);
            ellipse(cr, 0, 0, 1.8, 0.9, colour);
            cairo_restore(cr);
        }
    }
    motif(cr, theme, FALSE, first_x, height, max_scale, ms, light);
    motif(cr, theme, TRUE, second_x, height, max_scale, ms, light);
}

/* About cat accessories. The same near-ear anchor as the Santa hat. */
void festive_art_cat(cairo_t *cr, FestiveTheme theme)
{
    cairo_save(cr);
    cairo_translate(cr, 80, 31);
    cairo_rotate(cr, -0.32);
    if (theme == FESTIVE_HALLOWEEN) {
        ellipse(cr, 0, 0, 19, 4.2, 0x362b47);
        cairo_move_to(cr, -11, -1);
        cairo_curve_to(cr, -7, -10, -8, -18, -4, -28);
        cairo_curve_to(cr, 1, -24, 3, -13, 12, -1);
        cairo_close_path(cr);
        rgb(cr, 0x463252); cairo_fill_preserve(cr);
        rgb(cr, 0x251b32); cairo_set_line_width(cr, 0.9); cairo_stroke(cr);
        line(cr, -9, -3, 10, -3, 3.6, 0xd58b45);
        rect(cr, -1.5, -5, 4.5, 4.2, 0xffdc87);
        rect(cr, -0.5, -4.2, 2.5, 2.4, 0x463252);
    } else if (theme == FESTIVE_EASTER) {
        for (int i = 0; i < 2; ++i) {
            cairo_save(cr);
            cairo_translate(cr, -7 + i * 9, -12);
            cairo_rotate(cr, i ? 0.12 : -0.18);
            ellipse(cr, 0, 0, 4, 13, 0xf2dbd4);
            ellipse(cr, 0, 0, 2.0, 9.7, 0xd99dab);
            cairo_restore(cr);
        }
        ellipse(cr, -2, -1, 12, 3.0, 0xe5c9bf);
    }
    cairo_restore(cr);
}
