/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The dock-app's face, drawn as pixel art on a transparent tile, so the
 * Dock's own tile shows around and between its parts: wmclock's LCD and
 * calendar sheet, and plates of paper. Five layouts share these parts, in
 * three styles.
 *
 * Digits and icons are bitmaps on whole pixels. Words go through Pango,
 * since weekday and month names come in every script, centered by their ink
 * so any font lands on the same rows.
 */
#include "cc-face.h"

#include <glib/gi18n.h>
#include <pango/pangocairo.h>
#include <string.h>

#define SANS "DejaVu Sans"
#define CONDENSED "DejaVu Sans Condensed"

/* The LCD's bezel and the calendar sheet look the same in every style. */
static const guint32 WHITE = 0xffffff, BLACK = 0x000000, EDGE = 0x404040, LIGHT = 0xa8a8a8, SHEET_SOFT = 0x555555;

typedef struct {
    guint32 lcd, lcd_ink, lcd_night; /* the LCD's ground, its digits by day and at night */
    guint32 plate, plate_hi, plate_lo, ink, soft;
    guint32 head, head_hi, head_ink, title_ink; /* black plates: L2's date, L3's header */
    guint32 accent;                             /* the play mark and the time to go */
    guint32 icon, icon_body, icon_ink;          /* an icon's color, its inside and outline */
    guint32 day_ink;                            /* the day on the calendar sheet */
    guint32 chip, chip_edge, chip_ink;          /* L3's event time */
    guint32 alarm, event, sun, sunset, moon;    /* the LCD's indicators */
    guint32 lcd_bold; /* the LED strokes' second column, its share of the ink: 0 for none */
} Palette;

static const Palette palettes[CC_STYLE_COUNT] = {
    [CC_STYLE_CYAN] = {
        .lcd = 0x000909, .lcd_ink = 0x08f5fa, .lcd_night = 0x048b8d,
        .plate = 0xe6e1d6, .plate_hi = 0xf7f5ee, .plate_lo = 0xa9a397, .ink = 0x111111, .soft = 0x3a3936,
        .head = 0x0b0b0b, .head_hi = 0x34363a, .head_ink = 0xf4f4f4, .title_ink = 0xe6dab8,
        .accent = 0xd01810,
        .icon = 0xe31a12, .icon_body = 0xf2efe9, .icon_ink = 0x2b2422,
        .day_ink = 0x000000,
        .chip = 0x0a2d94, .chip_edge = 0x0a2d94, .chip_ink = 0xffffff,
        .alarm = 0xff4a3a, .event = 0xff4a3a, .sun = 0xf7c02a, .sunset = 0xf26a1e, .moon = 0xf4d75a,
    },
    [CC_STYLE_RED] = {
        .lcd = 0x080507, .lcd_ink = 0xef1210, .lcd_night = 0x870c0c,
        .plate = 0x0b0b0b, .plate_hi = 0x303033, .plate_lo = 0x000000, .ink = 0xe6e6e5, .soft = 0xc6c6c6,
        .head = 0x0b0b0b, .head_hi = 0x303033, .head_ink = 0xef1210, .title_ink = 0xef1210,
        .accent = 0xef1210,
        .icon = 0xef1210, .icon_body = 0xf2efe9, .icon_ink = 0x3a3a3a,
        .day_ink = 0xef1210,
        .chip = 0x0b0b0b, .chip_edge = 0xef1210, .chip_ink = 0xef1210,
        .alarm = 0xffc23a, .event = 0xffc23a, .sun = 0xf7c02a, .sunset = 0xf26a1e, .moon = 0xf4d75a,
    },
    /* dark on a light LCD: the indicators too */
    [CC_STYLE_MONO] = {
        .lcd = 0xa0a99c, .lcd_ink = 0x070706, .lcd_night = 0x4c5049,
        .plate = 0xe6e2d8, .plate_hi = 0xf7f5ef, .plate_lo = 0xa8a59d, .ink = 0x111111, .soft = 0x3a3a3a,
        .head = 0x0b0b0b, .head_hi = 0x343434, .head_ink = 0xf4f4f4, .title_ink = 0xf4f4f4,
        .accent = 0x111111,
        .icon = 0x6e6e6c, .icon_body = 0xd6d4cf, .icon_ink = 0x0c0c0c,
        .day_ink = 0x000000,
        .chip = 0x111111, .chip_edge = 0x111111, .chip_ink = 0xffffff,
        .alarm = 0x070706, .event = 0x070706, .sun = 0x070706, .sunset = 0x070706, .moon = 0x070706,
        .lcd_bold = 110, /* 1 px strokes read thin as dark on light */
    },
};

static const char *const layout_names[CC_LAYOUT_COUNT] = { "calendar", "clock", "day", "agenda", "full" };
static const char *const style_names[CC_STYLE_COUNT] = { "cyan", "red", "mono" };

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

const char *
cc_style_name(CcStyle style)
{
    return style < CC_STYLE_COUNT ? style_names[style] : style_names[CC_STYLE_CYAN];
}

CcStyle
cc_style_from_name(const char *name)
{
    for (int i = 0; i < CC_STYLE_COUNT; i++)
        if (g_strcmp0(name, style_names[i]) == 0)
            return i;
    return CC_STYLE_CYAN;
}

/* ---- pixels ---------------------------------------------------------------- */

static void
rgb(cairo_t *cr, guint32 c)
{
    cairo_set_source_rgb(cr, (c >> 16 & 0xff) / 255.0, (c >> 8 & 0xff) / 255.0, (c & 0xff) / 255.0);
}

static void
fill(cairo_t *cr, guint32 c, int x, int y, int w, int h)
{
    rgb(cr, c);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

/* a weighted by w of 255, b by the rest */
static guint32
mix(guint32 a, guint32 b, guint32 w)
{
    guint32 c = 0;
    for (int shift = 0; shift < 24; shift += 8)
        c |= (((a >> shift & 0xff) * w + (b >> shift & 0xff) * (255 - w)) / 255) << shift;
    return c;
}

/* Rows of '#' (the first color), '+' (the second) and 'o' (the third); '.'
 * is left as is. */
typedef struct {
    int h;
    const char *rows[14];
} Bitmap;

static int
bitmap_width(const Bitmap *b)
{
    return (int)strlen(b->rows[0]);
}

static void
bitmap(cairo_t *cr, const Bitmap *b, int x, int y, int scale, guint32 c, guint32 c2, guint32 c3)
{
    static const char marks[] = "#+o";
    const guint32 colors[] = { c, c2, c3 };
    for (int pass = 0; pass < 3; pass++) {
        for (int r = 0; r < b->h; r++)
            for (int i = 0; b->rows[r][i];) {
                if (b->rows[r][i] != marks[pass]) {
                    i++;
                    continue;
                }
                int j = i;
                while (b->rows[r][j] == marks[pass])
                    j++;
                cairo_rectangle(cr, x + i * scale, y + r * scale, (j - i) * scale, scale);
                i = j;
            }
        rgb(cr, colors[pass]);
        cairo_fill(cr);
    }
}

/* The LED digits, colon and AM/PM, and the calendar's digits are wmclock's
 * (led.xpm and date.xpm, Copyright (C) 1999 Jim Knoble, GPL-2.0-or-later):
 * lit '#', half lit '+'; the date's ink '#', two thirds '+', a third 'o'. */
static const Bitmap led_digits[10] = {
    { 11, { "....####.", "...#....#", "..+#...+#", "..#+...#+", "..#....#.", "..#...#..", ".#....#..", "+#...+#..",
            "#+...#+..", "#....#...", ".####...." } },
    { 11, { ".......+.", ".......#.", "......+#.", "......#+.", "......#..", "......#..", ".....#...", "....+#...",
            "....#+...", "....#....", "....+...." } },
    { 11, { "...+####.", "........#", ".......+#", ".......#+", ".......#.", "..#####..", ".#.......", "+#.......",
            "#+.......", "#........", ".####+..." } },
    { 11, { "...+####.", "........#", ".......+#", ".......#+", ".......#.", "..+####..", "......#..", ".....+#..",
            ".....#+..", ".....#...", "+####...." } },
    { 11, { "...+....+", "...#....#", "..+#...+#", "..#+...#+", "..#....#.", "..+####..", "......#..", ".....+#..",
            ".....#+..", ".....#...", ".....+..." } },
    { 11, { "....####+", "...#.....", "..+#.....", "..#+.....", "..#......", "..+###+..", "......#..", ".....+#..",
            ".....#+..", ".....#...", "+####...." } },
    { 11, { "....####+", "...#.....", "..+#.....", "..#+.....", "..#......", "..####+..", ".#....#..", "+#...+#..",
            "#+...#+..", "#....#...", ".####...." } },
    { 11, { "...+####.", "........#", ".......+#", ".......#+", ".......#.", ".......#.", "......#..", ".....+#..",
            ".....#+..", ".....#...", ".....+..." } },
    { 11, { "....####.", "...#....#", "..+#...+#", "..#+...#+", "..#....#.", "..#####..", ".#....#..", "+#...+#..",
            "#+...#+..", "#....#...", ".####...." } },
    { 11, { "....####.", "...#....#", "..+#...+#", "..#+...#+", "..#....#.", "..+####..", "......#..", ".....+#..",
            ".....#+..", ".....#...", "+####...." } },
};
static const Bitmap led_colon = { 11, { "...", "...", "...", "..#", "..#", "...", "...", "#..", "#..", "...", "..." } };
static const Bitmap led_am = { 6, { "...#...#...#", "..+#...##.##", "..#.#..#.#.#", ".#..#.+#..+#", ".####.#+..#+",
                                    "#...#.#...#." } };
static const Bitmap led_pm = { 6, { ".###..#...#", ".#..#.##.##", ".#..#.#.#.#", "+###.+#..+#", "#+...#+..#+",
                                    "#....#...#." } };
enum { LED_W = 9, LED_H = 11 };

static const Bitmap date_digits[10] = {
    { 13, { "..####...", ".##oo##..", ".#o..o#..", "o#....#o.", "##....##.", "##....##.", "##....##.", "##....##.",
            "##....##.", "o#....#o.", ".#o..o#..", ".##oo##..", "..####..." } },
    { 13, { "....##...", "...+##...", "..####...", "....##...", "....##...", "....##...", "....##...", "....##...",
            "....##...", "....##...", "....##...", "...o##o..", "..######." } },
    { 13, { "...o##o..", "..#####o.", ".##..o##.", ".#....##.", "......##.", "......##.", ".....o#o.", ".....##..",
            "....##...", "...##....", "..##...o.", ".o#oooo#.", ".#######." } },
    { 13, { "..####o..", ".##..##o.", ".#....##.", ".....o#o.", "....o##..", "...###...", "...####..", ".....##o.",
            "......##.", "......##.", ".....o#o.", ".#o.o##..", ".####o..." } },
    { 13, { ".....##..", "....o##..", "...o###..", "...####..", "..o#.##..", ".o#o.##..", ".##..##..", "o#...##..",
            "#oooo##o.", "########.", ".....##..", ".....##..", ".....##.." } },
    { 13, { "..######.", ".o#####..", ".o#......", ".##......", ".####o...", ".ooo###..", ".....##o.", "......##.",
            "......##.", "......##.", ".o...o#o.", ".#ooo##..", ".####o..." } },
    { 13, { "....o###.", "..o###...", ".o##.....", ".##......", "o##......", "######o..", "##...##o.", "##....##.",
            "##....##.", "##....##.", "##o...#o.", ".###o##..", "..####..." } },
    { 13, { "..######.", ".#######.", ".#...o#o.", ".....##..", "....o#o..", "....##...", "....#o...", "...o#....",
            "...##....", "...#o....", "..o#.....", "..##.....", "..##....." } },
    { 13, { "..o##o...", ".o#..#o..", ".##..##..", ".##..##..", ".o##.#o..", "..####...", "..####...", ".##.###..",
            "o#o..##o.", "##....##.", "o#....#o.", ".##oo##..", "..o##o..." } },
    { 13, { "..###o...", ".##o###..", "o#o..##o.", "##....##.", "##....##.", "##....##.", "o##...##.", ".#######.",
            "..o#o##o.", "....o##..", "...o##o..", ".o###....", "###o....." } },
};
enum { DATE_W = 9, DATE_H = 13 };

static const Bitmap icon_bell = { 8, { "...#...", "..###..", ".#####.", ".#####.", ".#####.", ".#####.",
                                       "#######", "...#..." } };
static const Bitmap icon_dot = { 7, { "..###..", ".#####.", "#######", "#######", "#######", ".#####.",
                                      "..###.." } };
static const Bitmap icon_moon = { 8, { "..###..", ".##....", "##.....", "##.....", "##.....", "##....#",
                                       ".##..##", "..####." } };
/* the sun on the horizon under an arrow up or down */
static const Bitmap icon_sunrise = { 9, { "...#...", "..###..", ".#.#.#.", "...#...", ".......", "..###..",
                                          ".#####.", "#######", "+++++++" } };
static const Bitmap icon_sunset = { 9, { "...#...", "...#...", ".#.#.#.", "..###..", "...#...", "..###..",
                                         ".#####.", "#######", "+++++++" } };
/* outline '#', color '+', inside 'o' */
static const Bitmap icon_calendar = { 7, { ".#...#.", "+++++++", "+++++++", "#ooooo#", "#o#o#o#", "#ooooo#",
                                           "#######" } };
static const Bitmap icon_list = { 7, { "########", "#+o###o#", "#oooooo#", "#+o###o#", "#oooooo#", "#+o###o#",
                                       "########" } };
static const Bitmap icon_watch = { 8, { "..###..", "...#...", ".#####.", "#oo#++#", "#oo#++#", "#ooooo#",
                                        "#ooooo#", ".#####." } };
static const Bitmap icon_play = { 7, { "#...", "##..", "###.", "####", "###.", "##..", "#..." } };
static const Bitmap icon_left = { 5, { "..#", ".##", "###", ".##", "..#" } };
static const Bitmap icon_right = { 5, { "#..", "##.", "###", "##.", "#.." } };

/* ---- words ------------------------------------------------------------------ */

typedef struct {
    const char *family;
    PangoWeight weight;
    double px;     /* largest size */
    double min_px; /* smallest size before the text is cut with an ellipsis */
    gboolean sharp; /* not antialiased: the sheet's letters, crisp as wmclock's */
} Font;

/* s in f, shrunk until its ink fits w×h, then cut with an ellipsis. */
static PangoLayout *
fit(cairo_t *cr, const char *s, Font f, int w, int h, PangoRectangle *ink)
{
    PangoLayout *l = pango_cairo_create_layout(cr);
    if (f.sharp) {
        cairo_font_options_t *fo = cairo_font_options_create();
        cairo_get_font_options(cr, fo);
        cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_NONE);
        pango_cairo_context_set_font_options(pango_layout_get_context(l), fo);
        cairo_font_options_destroy(fo);
        pango_layout_context_changed(l);
    }
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, f.family);
    pango_font_description_set_weight(fd, f.weight);
    pango_layout_set_text(l, s, -1);
    for (double px = f.px;; px -= 0.5) {
        pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
        pango_layout_set_font_description(l, fd);
        pango_layout_get_pixel_extents(l, ink, NULL);
        if ((ink->width <= w && ink->height <= h) || px - 0.5 < f.min_px)
            break;
    }
    if (ink->width > w) {
        pango_layout_set_width(l, w * PANGO_SCALE);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        pango_layout_get_pixel_extents(l, ink, NULL);
    }
    pango_font_description_free(fd);
    return l;
}

/* l with its ink from column x, centered on rows y to y + h on a whole row. */
static void
show(cairo_t *cr, PangoLayout *l, const PangoRectangle *ink, guint32 c, int x, int y, int h)
{
    const int top = y + (h - ink->height) / 2;
    rgb(cr, c);
    cairo_move_to(cr, x - ink->x, top - ink->y);
    pango_cairo_show_layout(cr, l);
}

/* Text centered in the box and kept inside it. */
static void
text(cairo_t *cr, const char *s, Font f, guint32 c, int x, int y, int w, int h)
{
    if (!s || !*s)
        return;
    PangoRectangle ink;
    PangoLayout *l = fit(cr, s, f, w, h, &ink);
    cairo_save(cr);
    cairo_rectangle(cr, x, y, w, h);
    cairo_clip(cr);
    show(cr, l, &ink, c, x + (w - ink.width) / 2, y, h);
    cairo_restore(cr);
    g_object_unref(l);
}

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
format_upper(GDateTime *t, const char *format)
{
    char *s = g_date_time_format(t, format);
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

/* "SEX 11" */
static char *
weekday_day(GDateTime *t)
{
    char *wd = format_upper(t, "%a");
    char *s = g_strdup_printf("%s %d", wd, g_date_time_get_day_of_month(t));
    g_free(wd);
    return s;
}

/* "DEZ 2026" */
static char *
month_year(GDateTime *t)
{
    char *mon = format_upper(t, "%b");
    char *s = g_strdup_printf("%s %d", mon, g_date_time_get_year(t));
    g_free(mon);
    return s;
}

static char *
clock_text(GDateTime *t, gboolean h24)
{
    if (h24)
        return g_date_time_format(t, "%H:%M");
    return g_date_time_format(t, "%-l:%M");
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

/* ---- parts -------------------------------------------------------------------- */

/* The face spans FX to FX + FS - 1 both ways. */
enum { FX = CC_FACE_X, FS = CC_FACE_SIZE, LCD_H = 18 };

/* A plate across the face with rounded corners, lit along its top row and
 * shaded along its bottom one. */
static void
plate(cairo_t *cr, guint32 c, guint32 hi, guint32 lo, int x, int y, int w, int h)
{
    fill(cr, c, x, y + 1, w, h - 2);
    fill(cr, hi, x + 1, y, w - 2, 1);
    fill(cr, lo, x + 1, y + h - 1, w - 2, 1);
}

static void
paper(cairo_t *cr, const Palette *p, int y, int h)
{
    plate(cr, p->plate, p->plate_hi, p->plate_lo, FX, y, FS, h);
}

static void
head(cairo_t *cr, const Palette *p, int y, int h)
{
    plate(cr, p->head, p->head_hi, p->head, FX, y, FS, h);
}

static void
icon(cairo_t *cr, const Palette *p, const Bitmap *b, int x, int y)
{
    bitmap(cr, b, x, y, 1, p->icon_ink, p->icon, p->icon_body);
}

/* wmclock's calendar: a sheet of paper x, y, w × h curling up at its bottom
 * left corner, on a pad 3 px thick that casts a shadow right and down. It
 * takes 3 px left of x, 7 right of the sheet and 5 below it. */
static void
sheet(cairo_t *cr, int x, int y, int w, int h)
{
    const int r = x + w, b = y + h;
    fill(cr, WHITE, x, y, w, h);
    fill(cr, WHITE, x - 1, b - 5, 1, 5);
    fill(cr, WHITE, x - 2, b - 2, 1, 2);
    fill(cr, WHITE, x - 3, b - 1, 1, 1);
    fill(cr, EDGE, r - 1, b - 3, 1, 3);
    fill(cr, EDGE, r - 2, b - 1, 1, 1);
    /* the pad's side and its shadow, cut at 45° at the top */
    for (int i = 0; i < 3; i++) {
        fill(cr, BLACK, r, y + 1 + i, i + 1, 1);
        fill(cr, EDGE, r + 3, y + 4 + i, i + 1, 1);
    }
    fill(cr, BLACK, r, y + 4, 3, h);
    fill(cr, EDGE, r + 3, y + 7, 4, h - 3);
    fill(cr, EDGE, x, b, w, 1);
    fill(cr, LIGHT, x, b + 1, w, 1);
    fill(cr, BLACK, x, b + 2, w + 3, 1);
    fill(cr, BLACK, x + 1, b + 3, w + 2, 1);
    fill(cr, EDGE, x + 2, b + 4, w + 5, 1);
}

/* The day in the calendar's digits, centered on x to x + w - 1. */
static void
day_draw(cairo_t *cr, int day, int x, int y, int w, int scale, guint32 ink)
{
    const guint32 c2 = mix(ink, WHITE, 170), c3 = mix(ink, WHITE, 85);
    int cx = x + (w - (day >= 10 ? 2 : 1) * DATE_W * scale) / 2;
    if (day >= 10) {
        bitmap(cr, &date_digits[day / 10], cx, y, scale, ink, c2, c3);
        cx += DATE_W * scale;
    }
    bitmap(cr, &date_digits[day % 10], cx, y, scale, ink, c2, c3);
}

static const Bitmap *
indicator_icon(const Palette *p, CcIndicator indicator, guint32 *color)
{
    switch (indicator) {
    case CC_INDICATOR_ALARM:
        *color = p->alarm;
        return &icon_bell;
    case CC_INDICATOR_EVENT:
        *color = p->event;
        return &icon_dot;
    case CC_INDICATOR_SUNRISE:
        *color = p->sun;
        return &icon_sunrise;
    case CC_INDICATOR_SUNSET:
        *color = p->sunset;
        return &icon_sunset;
    case CC_INDICATOR_NIGHT:
        *color = p->moon;
        return &icon_moon;
    case CC_INDICATOR_NONE:
    default:
        return NULL;
    }
}

/* An LED glyph, its strokes widened by a fainter column on their right
 * where the style asks: DARKEN keeps the darker ink where the two meet,
 * which holds while the ink is darker than the LCD. */
static void
led(cairo_t *cr, const Palette *p, const Bitmap *b, int x, int y, guint32 ink, guint32 dim)
{
    bitmap(cr, b, x, y, 1, ink, dim, dim);
    if (!p->lcd_bold)
        return;
    const guint32 shade = mix(ink, p->lcd, p->lcd_bold), shade_dim = mix(shade, p->lcd, 128);
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_DARKEN);
    bitmap(cr, b, x + 1, y, 1, shade, shade_dim, shade_dim);
    cairo_restore(cr);
}

/* The time in LED digits, the indicator on its left and AM/PM on its right,
 * centered in x, y, w × h; the gaps close where they do not fit. */
static void
lcd_time(cairo_t *cr, const Palette *p, const CcFaceInfo *in, int x, int y, int w, int h)
{
    int hour = g_date_time_get_hour(in->now);
    const int min = g_date_time_get_minute(in->now);
    const Bitmap *ampm = NULL;
    if (!in->h24) {
        ampm = hour >= 12 ? &led_pm : &led_am;
        hour = hour % 12 ? hour % 12 : 12;
    }
    const guint32 ink = in->night ? p->lcd_night : p->lcd_ink, dim = mix(ink, p->lcd, 128);
    guint32 sign_color = ink;
    const Bitmap *sign = indicator_icon(p, in->indicator, &sign_color);

    /* a 12-hour clock's first digit is a thin 1 or blank: the next one starts
     * 3 px after it */
    const int lead = in->h24 ? LED_W : 3, colon = bitmap_width(&led_colon);
    const int fixed = lead + 3 * LED_W + colon + (sign ? bitmap_width(sign) : 0) + (ampm ? 1 + bitmap_width(ampm) : 0);
    int gap = 1, sign_gap = sign ? 2 : 0;
    if (fixed + 2 * gap + sign_gap > w)
        gap = 0;
    if (fixed + 2 * gap + sign_gap > w && sign)
        sign_gap = 1;
    int cx = x + (w - (fixed + 2 * gap + sign_gap)) / 2;
    const int dy = y + (h - LED_H) / 2;
    if (sign) {
        bitmap(cr, sign, cx, y + (h - sign->h) / 2, 1, sign_color, ink, ink);
        cx += bitmap_width(sign) + sign_gap;
    }
    if (in->h24)
        led(cr, p, &led_digits[hour / 10], cx, dy, ink, dim);
    else if (hour >= 10)
        /* the 1 has 4 blank columns on its left */
        led(cr, p, &led_digits[1], cx - 4, dy, ink, dim);
    cx += lead;
    led(cr, p, &led_digits[hour % 10], cx, dy, ink, dim);
    cx += LED_W + gap;
    if (!in->seconds || g_date_time_get_second(in->now) % 2 == 0)
        led(cr, p, &led_colon, cx, dy, ink, dim);
    cx += colon + gap;
    led(cr, p, &led_digits[min / 10], cx, dy, ink, dim);
    cx += LED_W;
    led(cr, p, &led_digits[min % 10], cx, dy, ink, dim);
    if (ampm)
        led(cr, p, ampm, cx + LED_W + 1, dy + LED_H - ampm->h, ink, dim);
}

/* wmclock's LCD across the face on rows y to y + LCD_H - 1, sunk into the
 * tile: its bezel dark above and on the left, light below and on the right. */
static void
lcd(cairo_t *cr, const Palette *p, const CcFaceInfo *in, int y)
{
    const int x = FX, w = FS, h = LCD_H;
    fill(cr, EDGE, x, y, w - 1, 1);
    fill(cr, EDGE, x, y, 1, h - 1);
    fill(cr, WHITE, x + 1, y + h - 1, w - 1, 1);
    fill(cr, WHITE, x + w - 1, y + 1, 1, h - 1);
    fill(cr, LIGHT, x + w - 1, y, 1, 1);
    fill(cr, LIGHT, x, y + h - 1, 1, 1);
    fill(cr, p->lcd, x + 1, y + 1, w - 2, h - 2);
    lcd_time(cr, p, in, x + 1, y + 1, w - 2, h - 2);
}

/* The event's start ("15:00"), its end when in progress ("to 16:00"), or
 * "all day". */
static char *
event_time(const CcFaceInfo *in)
{
    if (in->all_day)
        return g_strdup(C_("event", "all day"));
    if (in->in_progress && in->end) {
        char *s = clock_text(in->end, in->h24);
        /* TRANSLATORS: an event in progress: the time it ends */
        char *r = g_strdup_printf(C_("event", "to %s"), s);
        g_free(s);
        return r;
    }
    return clock_text(in->start, in->h24);
}

/* A play mark and the event's time with a calendar before or after them,
 * centered on x to x + w - 1; or "no events". */
static void
event_row(cairo_t *cr, const Palette *p, const CcFaceInfo *in, int x, int y, int w, int h, double px,
          gboolean calendar_first)
{
    if (!in->title) {
        text(cr, C_("face", "no events"), (Font){ CONDENSED, PANGO_WEIGHT_BOLD, px - 2, 6 }, p->soft, x + 1, y,
             w - 2, h);
        return;
    }
    char *t = event_time(in);
    const int cal = bitmap_width(&icon_calendar), play = bitmap_width(&icon_play), gap = 3;
    PangoRectangle ink;
    PangoLayout *l = fit(cr, t, (Font){ CONDENSED, PANGO_WEIGHT_BOLD, px, 6.5 }, w - 4 - cal - play - 2 * gap, h, &ink);
    int cx = x + (w - (cal + play + 2 * gap + ink.width)) / 2;
    const int cal_y = y + (h - icon_calendar.h) / 2;
    if (calendar_first) {
        icon(cr, p, &icon_calendar, cx, cal_y);
        cx += cal + gap;
    }
    bitmap(cr, &icon_play, cx, y + (h - icon_play.h) / 2, 1, p->accent, p->accent, p->accent);
    cx += play + gap - 1;
    show(cr, l, &ink, p->ink, cx, y, h);
    cx += ink.width + gap;
    if (!calendar_first)
        icon(cr, p, &icon_calendar, cx, cal_y);
    g_object_unref(l);
    g_free(t);
}

/* An icon and a text after it, centered across the face; short instead of s
 * where s fits only more than 2 px below f's size, too small to read. */
static void
icon_text(cairo_t *cr, const Palette *p, const Bitmap *b, const char *s, const char *short_s, Font f, guint32 c,
          int y, int h)
{
    const int iw = bitmap_width(b) + 2;
    PangoRectangle ink;
    Font large = f;
    if (short_s)
        large.min_px = MAX(f.min_px, f.px - 2);
    PangoLayout *l = fit(cr, s, large, FS - 4 - iw, h, &ink);
    if (short_s && (pango_layout_is_ellipsized(l) || ink.width > FS - 4 - iw || ink.height > h)) {
        g_object_unref(l);
        l = fit(cr, short_s, f, FS - 4 - iw, h, &ink);
    }
    const int cx = FX + (FS - (iw + ink.width)) / 2;
    icon(cr, p, b, cx, y + (h - b->h) / 2);
    show(cr, l, &ink, c, cx + iw, y, h);
    g_object_unref(l);
}

/* ---- layouts ------------------------------------------------------------------ */

/* L1: wmclock: the LCD over the calendar sheet with the weekday, the day and
 * the month, where wmclock puts them. */
static void
draw_clock(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    lcd(cr, p, in, FX);
    char *wd = format_upper(in->now, "%a"), *mon = format_upper(in->now, "%b");
    const int x = FX + 11, w = 33;
    sheet(cr, x, FX + LCD_H + 1, w, 32);
    const Font f = { SANS, PANGO_WEIGHT_NORMAL, 7.5, 6, TRUE };
    text(cr, wd, f, BLACK, x + 1, 24, w - 2, 7);
    day_draw(cr, g_date_time_get_day_of_month(in->now), x, 33, w, 1, p->day_ink);
    text(cr, mon, f, BLACK, x + 1, 47, w - 2, 8);
    g_free(wd), g_free(mon);
}

static char *
more_text(int more)
{
    /* TRANSLATORS: more events today after the one shown */
    return g_strdup_printf(g_dngettext(NULL, "+%d event", "+%d events", more), more);
}

/* L2: the date, the next event, and today's count. */
static void
draw_day(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    char *top = weekday_day(in->now), *my = month_year(in->now);
    head(cr, p, FX, 13);
    text(cr, top, (Font){ SANS, PANGO_WEIGHT_BOLD, 11, 7 }, p->head_ink, FX + 1, FX + 1, FS - 2, 11);
    paper(cr, p, 18, 10);
    text(cr, my, (Font){ SANS, PANGO_WEIGHT_BOLD, 9, 6 }, p->ink, FX + 1, 19, FS - 2, 8);
    paper(cr, p, 29, 18);
    if (in->title && in->more > 0) {
        event_row(cr, p, in, FX, 30, FS, 9, 10, TRUE);
        char *m = more_text(in->more);
        text(cr, m, (Font){ SANS, PANGO_WEIGHT_BOLD, 8, 6 }, p->soft, FX + 1, 39, FS - 2, 7);
        g_free(m);
    } else {
        event_row(cr, p, in, FX, 30, FS, 16, 10, TRUE);
    }
    paper(cr, p, 48, 12);
    /* TRANSLATORS: how many events there are today */
    char *total = g_strdup_printf(C_("face", "Total: %d"), in->total);
    icon_text(cr, p, &icon_list, total, NULL, (Font){ SANS, PANGO_WEIGHT_BOLD, 8.5, 6 }, p->ink, 49, 10);
    g_free(total), g_free(top), g_free(my);
}

/* "28d 03h 17m", or without the minutes; "now" once then has passed. */
static char *
time_to_go(GDateTime *now, GDateTime *then, gboolean minutes)
{
    const gint64 min = (g_date_time_difference(then, now) + G_TIME_SPAN_MINUTE - 1) / G_TIME_SPAN_MINUTE;
    if (min <= 0)
        return g_strdup(C_("countdown", "now"));
    const int days = (int)(min / (24 * 60)), hours = (int)(min / 60 % 24), mins = (int)(min % 60);
    if (days && minutes)
        /* TRANSLATORS: time to go in days, hours and minutes on the 56 px
         * face, eg. "28d 03h 17m": one letter per unit */
        return g_strdup_printf(C_("countdown", "%dd %02dh %02dm"), days, hours, mins);
    if (days)
        /* TRANSLATORS: time to go in days and hours, eg. "28d 03h" */
        return g_strdup_printf(C_("countdown", "%dd %02dh"), days, hours);
    if (hours)
        /* TRANSLATORS: time to go in hours and minutes, eg. "3h 17m" */
        return g_strdup_printf(C_("countdown", "%dh %02dm"), hours, mins);
    /* TRANSLATORS: time to go in minutes, eg. "17m" */
    return g_strdup_printf(C_("countdown", "%dm"), mins);
}

/* L3: the next event's date, its time on a chip beside its title, and the
 * time to go. */
static void
draw_agenda(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    head(cr, p, FX, 13);
    bitmap(cr, &icon_left, FX + 2, FX + 4, 1, p->title_ink, p->title_ink, p->title_ink);
    bitmap(cr, &icon_right, FX + FS - 5, FX + 4, 1, p->title_ink, p->title_ink, p->title_ink);
    const char *label = in->in_progress ? C_("face", "NOW") : C_("face", "AGENDA");
    text(cr, label, (Font){ SANS, PANGO_WEIGHT_BOLD, 8.5, 6 }, p->title_ink, FX + 6, FX + 1, FS - 12, 11);

    /* the year and the minutes only where they fit */
    GDateTime *day = in->title ? in->start : in->now;
    const Font row = { CONDENSED, PANGO_WEIGHT_BOLD, 9.5, 5.5 };
    char *date = format_upper(day, "%-d %b %Y"), *short_date = format_upper(day, "%-d %b");
    paper(cr, p, 18, 13);
    icon_text(cr, p, &icon_calendar, date, short_date, row, p->ink, 19, 11);
    g_free(date), g_free(short_date);

    if (!in->title) {
        paper(cr, p, 32, 28);
        text(cr, C_("face", "no events"), (Font){ CONDENSED, PANGO_WEIGHT_BOLD, 9, 6 }, p->soft, FX + 1, 33,
             FS - 2, 26);
        return;
    }
    paper(cr, p, 32, 14);
    char *t = in->all_day ? g_strdup(C_("event", "all day")) : clock_text(in->start, in->h24);
    PangoRectangle ink;
    PangoLayout *tl = fit(cr, t, (Font){ CONDENSED, PANGO_WEIGHT_BOLD, 7, 5.5 }, FS / 2, 8, &ink);
    const int chip = ink.width + 4;
    plate(cr, p->chip_edge, p->chip_edge, p->chip_edge, FX + 1, 33, chip, 12);
    plate(cr, p->chip, p->chip, p->chip, FX + 2, 34, chip - 2, 10);
    show(cr, tl, &ink, p->chip_ink, FX + 3, 34, 10);
    g_object_unref(tl);
    g_free(t);
    const char *title = in->discreet ? C_("face", "Event") : in->title;
    text(cr, title, (Font){ CONDENSED, PANGO_WEIGHT_BOLD, 9.5, 6 }, p->ink, FX + chip + 2, 33, FS - chip - 3, 12);

    /* to its end while in progress; "now" for an all-day event under way */
    GDateTime *then = in->in_progress && in->end ? in->end : in->start;
    char *left = time_to_go(in->now, then, TRUE), *short_left = time_to_go(in->now, then, FALSE);
    paper(cr, p, 47, 13);
    icon_text(cr, p, &icon_watch, left, short_left, row, p->accent, 48, 11);
    g_free(left), g_free(short_left);
}

/* L4: the LCD over a calendar sheet with the date and the next event. */
static void
draw_full(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    lcd(cr, p, in, FX);
    char *top = weekday_day(in->now), *my = month_year(in->now);
    const int x = FX + 3, w = FS - 10;
    sheet(cr, x, FX + LCD_H + 1, w, 32);
    text(cr, top, (Font){ SANS, PANGO_WEIGHT_NORMAL, 9, 7, TRUE }, BLACK, x + 1, 24, w - 2, 8);
    text(cr, my, (Font){ SANS, PANGO_WEIGHT_NORMAL, 8.5, 6, TRUE }, BLACK, x + 1, 33, w - 2, 7);
    Palette on_sheet = *p;
    on_sheet.ink = BLACK;
    on_sheet.soft = SHEET_SOFT;
    event_row(cr, &on_sheet, in, x, 42, w, 10, 9.5, FALSE);
    g_free(top), g_free(my);
}

/* L5: wmclock's calendar sheet across the face: the weekday, the day large,
 * the month and the year. */
static void
draw_calendar(cairo_t *cr, const Palette *p, const CcFaceInfo *in)
{
    char *wd = weekday_long(in->now), *my = month_year(in->now);
    const int x = FX + 3, w = FS - 10;
    sheet(cr, x, FX, w, FS - 5);
    text(cr, wd, (Font){ SANS, PANGO_WEIGHT_NORMAL, 10, 7, TRUE }, BLACK, x + 1, 6, w - 2, 9);
    day_draw(cr, g_date_time_get_day_of_month(in->now), x, 17, w, 2, p->day_ink);
    text(cr, my, (Font){ SANS, PANGO_WEIGHT_NORMAL, 9, 6, TRUE }, BLACK, x + 1, 45, w - 2, 8);
    g_free(wd), g_free(my);
}

void
cc_face_draw(cairo_t *cr, CcLayout layout, const CcFaceInfo *in)
{
    const Palette *p = &palettes[in->style < CC_STYLE_COUNT ? in->style : CC_STYLE_CYAN];
    cairo_save(cr);
    /* clear: the Dock's tile shows wherever nothing is drawn */
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_FULL);
    cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_ON);
    cairo_set_font_options(cr, fo);
    cairo_font_options_destroy(fo);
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
