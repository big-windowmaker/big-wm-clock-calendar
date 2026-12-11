/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The dock-app's face: a raised paper square in the Window Maker grey, with
 * the time on a green LCD band, the day large, the month on a red band, and
 * the next event marked by a red dot. Five layouts share the same parts.
 *
 * Every rectangle sits on whole pixels and text is centered by its ink, so
 * digits of any font land on the same rows.
 */
#include "cc-face.h"

#include <glib/gi18n.h>
#include <pango/pangocairo.h>
#include <string.h>

#define MONO "DejaVu Sans Mono"
#define SANS "DejaVu Sans"
#define CONDENSED "DejaVu Sans Condensed"

typedef struct {
    double paper[3], hi[3], mid[3], low[3], ink[3], soft[3], rule[3];
    double lcd[3], lcd_ink[3], band[3], band_ink[3], red[3], red_ink[3], alert[3];
} Palette;

static const Palette light = {
    .paper = { 0.80, 0.80, 0.78 }, .hi = { 1, 1, 1 },          .mid = { 0.52, 0.52, 0.50 },
    .low = { 0.20, 0.20, 0.20 },   .ink = { 0.09, 0.09, 0.09 }, .soft = { 0.30, 0.30, 0.30 },
    .rule = { 0.50, 0.50, 0.48 },  .lcd = { 0.13, 0.15, 0.13 }, .lcd_ink = { 0.66, 0.93, 0.62 },
    .band = { 0.30, 0.30, 0.30 },  .band_ink = { 1, 1, 1 },     .red = { 0.62, 0.17, 0.14 },
    .red_ink = { 1, 1, 1 },        .alert = { 0.68, 0.14, 0.11 },
};

static const Palette dark = {
    .paper = { 0.27, 0.27, 0.28 }, .hi = { 0.52, 0.52, 0.54 },  .mid = { 0.16, 0.16, 0.17 },
    .low = { 0.05, 0.05, 0.05 },   .ink = { 0.93, 0.93, 0.92 }, .soft = { 0.76, 0.76, 0.75 },
    .rule = { 0.50, 0.50, 0.50 },  .lcd = { 0.07, 0.08, 0.07 }, .lcd_ink = { 0.66, 0.93, 0.62 },
    .band = { 0.14, 0.14, 0.15 },  .band_ink = { 0.93, 0.93, 0.92 }, .red = { 0.62, 0.17, 0.14 },
    .red_ink = { 1, 1, 1 },        .alert = { 0.96, 0.45, 0.40 },
};

static const char *const layout_names[CC_LAYOUT_COUNT] = { "calendar", "clock", "day", "agenda", "full" };

const char *
cc_layout_name(CcLayout layout)
{
    return layout < CC_LAYOUT_COUNT ? layout_names[layout] : layout_names[CC_LAYOUT_CLOCK];
}

CcLayout
cc_layout_from_name(const char *name)
{
    for (int i = 0; i < CC_LAYOUT_COUNT; i++)
        if (g_strcmp0(name, layout_names[i]) == 0)
            return i;
    return CC_LAYOUT_CLOCK;
}

static void
rgb(cairo_t *cr, const double *c)
{
    cairo_set_source_rgb(cr, c[0], c[1], c[2]);
}

static void
fill(cairo_t *cr, const double *c, int x, int y, int w, int h)
{
    rgb(cr, c);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

typedef struct {
    const char *family;
    PangoWeight weight;
    double px;     /* largest size */
    double min_px; /* smallest size before the text is cut with an ellipsis */
} Font;

/* Draws text centered in the box by its ink, shrunk to fit the width. */
static void
text(cairo_t *cr, const char *s, Font f, const double *c, int x, int y, int w, int h)
{
    if (!s || !*s)
        return;
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, f.family);
    pango_font_description_set_weight(fd, f.weight);
    pango_layout_set_text(l, s, -1);
    PangoRectangle ink;
    double px = f.px;
    for (;;) {
        pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
        pango_layout_set_font_description(l, fd);
        pango_layout_get_pixel_extents(l, &ink, NULL);
        if (ink.width <= w || px - 0.5 < f.min_px)
            break;
        px -= 0.5;
    }
    if (ink.width > w) {
        pango_layout_set_width(l, w * PANGO_SCALE);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        pango_layout_get_pixel_extents(l, &ink, NULL);
    }
    rgb(cr, c);
    cairo_move_to(cr, x + (w - ink.width) / 2 - ink.x, y + (h - ink.height) / 2 - ink.y);
    pango_cairo_show_layout(cr, l);
    pango_font_description_free(fd);
    g_object_unref(l);
}

/* The raised paper: Window Maker's bevel, white over the top and left, a
 * grey and a dark line under the bottom and right. */
static void
paper(cairo_t *cr, const Palette *p)
{
    const int x = CC_FACE_X, s = CC_FACE_SIZE;
    fill(cr, p->paper, x, x, s, s);
    fill(cr, p->hi, x, x, s - 1, 1);
    fill(cr, p->hi, x, x, 1, s - 1);
    fill(cr, p->low, x, x + s - 1, s, 1);
    fill(cr, p->low, x + s - 1, x, 1, s);
    fill(cr, p->mid, x + 1, x + s - 2, s - 2, 1);
    fill(cr, p->mid, x + s - 2, x + 1, 1, s - 2);
}

/* The inside of the bevel. */
enum { IN_X = CC_FACE_X + 1, IN_W = CC_FACE_SIZE - 3 };

static char *
upper(const char *s)
{
    char *u = g_utf8_strup(s, -1);
    /* "sex." abbreviations: the dot only takes room on the face */
    size_t n = strlen(u);
    if (n > 1 && u[n - 1] == '.')
        u[n - 1] = '\0';
    return u;
}

static char *
weekday_short(GDateTime *t)
{
    char *s = g_date_time_format(t, "%a");
    char *u = upper(s);
    g_free(s);
    return u;
}

/* The full name up to a hyphen: Portuguese "sexta-feira" reads "SEXTA". */
static char *
weekday_long(GDateTime *t)
{
    char *s = g_date_time_format(t, "%A");
    char *dash = strchr(s, '-');
    if (dash)
        *dash = '\0';
    char *u = upper(s);
    g_free(s);
    return u;
}

static char *
month_short(GDateTime *t)
{
    char *s = g_date_time_format(t, "%b");
    char *u = upper(s);
    g_free(s);
    return u;
}

static char *
day_number(GDateTime *t)
{
    return g_strdup_printf("%d", g_date_time_get_day_of_month(t));
}

static char *
clock_text(GDateTime *t, gboolean h24, gboolean seconds)
{
    if (h24)
        return g_date_time_format(t, seconds ? "%H:%M:%S" : "%H:%M");
    char *s = g_date_time_format(t, seconds ? "%l:%M:%S" : "%l:%M");
    char *r = g_strdup(g_strstrip(s));
    g_free(s);
    return r;
}

char *
cc_face_countdown(GDateTime *now, GDateTime *then)
{
    GTimeSpan d = g_date_time_difference(then, now);
    int min = (int)((d + G_TIME_SPAN_MINUTE - 1) / G_TIME_SPAN_MINUTE);
    if (min <= 0)
        return g_strdup(C_("countdown", "now"));
    if (min < 60)
        /* TRANSLATORS: time until an event, on a 56 px face: keep it short */
        return g_strdup_printf(C_("countdown", "in %d min"), min);
    /* TRANSLATORS: time until an event in hours and minutes, eg. "in 1 h 05" */
    return g_strdup_printf(C_("countdown", "in %d h %02d"), min / 60, min % 60);
}

static void
lcd(cairo_t *cr, const Palette *p, const CcFaceInfo *in, int y, int h, double px)
{
    fill(cr, p->lcd, IN_X, y, IN_W, h);
    char *t = clock_text(in->now, in->h24, in->seconds);
    int w = IN_W - 4;
    if (!in->h24) {
        /* AM/PM small at the right, the time centered in what is left */
        char *ampm = g_date_time_format(in->now, "%p");
        if (ampm && *ampm) {
            w -= 11;
            text(cr, ampm, (Font){ CONDENSED, PANGO_WEIGHT_BOLD, 6.5, 5 }, p->lcd_ink, IN_X + 2 + w, y, 11, h);
        }
        g_free(ampm);
    }
    text(cr, t, (Font){ MONO, PANGO_WEIGHT_BOLD, in->seconds ? px - 3 : px, 7 }, p->lcd_ink, IN_X + 2, y, w, h);
    g_free(t);
}

static void
dot(cairo_t *cr, const double *c, double cx, double cy, double r)
{
    rgb(cr, c);
    cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
    cairo_fill(cr);
}

/* The event's start ("15:00"), or "today" for an all-day one. */
static char *
event_time(const CcFaceInfo *in)
{
    if (in->all_day)
        return g_strdup(C_("event", "all day"));
    GDateTime *t = in->in_progress && in->end ? in->end : in->start;
    char *s = clock_text(t, in->h24, FALSE);
    if (in->in_progress && in->end) {
        /* TRANSLATORS: an event in progress: the time it ends */
        char *r = g_strdup_printf(C_("event", "to %s"), s);
        g_free(s);
        return r;
    }
    return s;
}

/* A dot and the time of the event, or "no events". */
static void
next_line(cairo_t *cr, const Palette *p, const CcFaceInfo *in, int y, int h, double px)
{
    if (!in->title) {
        text(cr, C_("face", "no events"), (Font){ CONDENSED, PANGO_WEIGHT_NORMAL, px - 2, 6 }, p->soft, IN_X, y,
             IN_W, h);
        return;
    }
    char *t = event_time(in);
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_from_string(SANS " Bold");
    pango_layout_set_text(l, t, -1);
    PangoRectangle ink;
    int r = px >= 9.5 ? 3 : 2, gap = 3, total;
    /* the dot stays: the text shrinks first, down to 2 px smaller */
    for (double size = px;; size -= 0.5) {
        pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
        pango_layout_set_font_description(l, fd);
        pango_layout_get_pixel_extents(l, &ink, NULL);
        total = 2 * r + gap + ink.width;
        if (total <= IN_W - 2 || size - 0.5 < px - 2)
            break;
    }
    if (total > IN_W - 2) {
        g_object_unref(l);
        pango_font_description_free(fd);
        text(cr, t, (Font){ CONDENSED, PANGO_WEIGHT_BOLD, px, 6 }, p->ink, IN_X, y, IN_W, h);
        g_free(t);
        return;
    }
    int x0 = IN_X + (IN_W - total) / 2;
    dot(cr, in->in_progress ? p->alert : p->red, x0 + r, y + h / 2.0, r);
    rgb(cr, p->ink);
    cairo_move_to(cr, x0 + 2 * r + gap - ink.x, y + (h - ink.height) / 2 - ink.y);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
    pango_font_description_free(fd);
    g_free(t);
}

static void
draw_calendar(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    char *wd = weekday_long(in->now), *day = day_number(in->now), *mon = month_short(in->now);
    char *my = g_strdup_printf("%s %d", mon, g_date_time_get_year(in->now));
    text(cr, wd, (Font){ SANS, PANGO_WEIGHT_BOLD, 9.5, 7 }, p->ink, IN_X, 6, IN_W, 11);
    text(cr, day, (Font){ MONO, PANGO_WEIGHT_BOLD, 31, 20 }, p->ink, IN_X, 17, IN_W, 28);
    fill(cr, p->red, IN_X, 46, IN_W, 12);
    text(cr, my, (Font){ SANS, PANGO_WEIGHT_BOLD, 8.5, 6.5 }, p->red_ink, IN_X, 46, IN_W, 12);
    g_free(wd), g_free(day), g_free(mon), g_free(my);
}

static void
draw_clock(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    char *day = day_number(in->now), *wd = weekday_short(in->now), *mon = month_short(in->now);
    char *line = g_strdup_printf("%s %s %d", wd, mon, g_date_time_get_year(in->now));
    lcd(cr, p, in, IN_X, 17, 15);
    text(cr, day, (Font){ MONO, PANGO_WEIGHT_BOLD, 26, 18 }, p->ink, IN_X, 22, IN_W, 24);
    text(cr, line, (Font){ CONDENSED, PANGO_WEIGHT_BOLD, 8.5, 6.5 }, p->soft, IN_X, 46, IN_W, 11);
    g_free(day), g_free(wd), g_free(mon), g_free(line);
}

static char *
more_text(int more)
{
    /* TRANSLATORS: more events today after the one shown */
    return g_strdup_printf(g_dngettext(NULL, "+%d event", "+%d events", more), more);
}

static void
draw_day(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    char *wd = weekday_short(in->now), *mon = month_short(in->now);
    char *top = g_strdup_printf("%s %d", wd, g_date_time_get_day_of_month(in->now));
    char *my = g_strdup_printf("%s %d", mon, g_date_time_get_year(in->now));
    text(cr, top, (Font){ SANS, PANGO_WEIGHT_BOLD, 12.5, 8 }, p->ink, IN_X, 6, IN_W, 13);
    text(cr, my, (Font){ SANS, PANGO_WEIGHT_NORMAL, 8.5, 6.5 }, p->soft, IN_X, 19, IN_W, 10);
    fill(cr, p->rule, IN_X + 3, 31, IN_W - 6, 1);
    next_line(cr, p, in, 33, 12, 10.5);
    if (in->title && in->more > 0) {
        char *m = more_text(in->more);
        text(cr, m, (Font){ CONDENSED, PANGO_WEIGHT_NORMAL, 8, 6 }, p->soft, IN_X, 46, IN_W, 11);
        g_free(m);
    }
    g_free(wd), g_free(mon), g_free(top), g_free(my);
}

static void
draw_agenda(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    fill(cr, p->band, IN_X, IN_X, IN_W, 11);
    const char *head = in->in_progress ? C_("face", "NOW") : C_("face", "AGENDA");
    text(cr, head, (Font){ SANS, PANGO_WEIGHT_BOLD, 7.5, 6 }, p->band_ink, IN_X, IN_X, IN_W, 11);
    if (!in->title) {
        text(cr, "—", (Font){ MONO, PANGO_WEIGHT_BOLD, 15, 10 }, p->soft, IN_X, 17, IN_W, 16);
        text(cr, C_("face", "no events"), (Font){ CONDENSED, PANGO_WEIGHT_NORMAL, 8.5, 6 }, p->soft, IN_X, 36, IN_W,
             12);
        return;
    }
    char *t = in->all_day ? g_strdup(C_("event", "all day")) : clock_text(in->start, in->h24, FALSE);
    text(cr, t, (Font){ MONO, PANGO_WEIGHT_BOLD, in->all_day ? 11 : 16, 9 }, p->ink, IN_X, 17, IN_W, 16);
    const char *title = in->discreet ? C_("face", "Event") : in->title;
    text(cr, title, (Font){ CONDENSED, PANGO_WEIGHT_NORMAL, 9.5, 7.5 }, p->ink, IN_X + 1, 34, IN_W - 2, 11);
    char *when = NULL;
    if (in->in_progress && in->end)
        when = event_time(in);
    else if (!in->all_day)
        when = cc_face_countdown(in->now, in->start);
    if (when)
        text(cr, when, (Font){ CONDENSED, PANGO_WEIGHT_BOLD, 8.5, 6.5 }, p->alert, IN_X, 46, IN_W, 11);
    g_free(when);
    g_free(t);
}

static void
draw_full(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    char *wd = weekday_short(in->now), *mon = month_short(in->now);
    char *top = g_strdup_printf("%s %d", wd, g_date_time_get_day_of_month(in->now));
    char *my = g_strdup_printf("%s %d", mon, g_date_time_get_year(in->now));
    lcd(cr, p, in, IN_X, 16, 14);
    text(cr, top, (Font){ SANS, PANGO_WEIGHT_BOLD, 11, 8 }, p->ink, IN_X, 22, IN_W, 12);
    text(cr, my, (Font){ SANS, PANGO_WEIGHT_NORMAL, 8, 6.5 }, p->soft, IN_X, 34, IN_W, 9);
    next_line(cr, p, in, 45, 12, 9.5);
    g_free(wd), g_free(mon), g_free(top), g_free(my);
}

void
cc_face_draw(cairo_t *cr, CcLayout layout, const CcFaceInfo *in)
{
    const Palette *p = in->dark ? &dark : &light;
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgb(cr, 0, 0, 0); /* outside the shape: never shown */
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
    cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_ON);
    cairo_set_font_options(cr, fo);
    cairo_font_options_destroy(fo);
    paper(cr, p);
    switch (layout) {
    case CC_LAYOUT_CALENDAR:
        draw_calendar(cr, p, in);
        break;
    case CC_LAYOUT_DAY:
        draw_day(cr, p, in);
        break;
    case CC_LAYOUT_AGENDA:
        draw_agenda(cr, p, in);
        break;
    case CC_LAYOUT_FULL:
        draw_full(cr, p, in);
        break;
    case CC_LAYOUT_CLOCK:
    default:
        draw_clock(cr, p, in);
        break;
    }
    cairo_restore(cr);
}
