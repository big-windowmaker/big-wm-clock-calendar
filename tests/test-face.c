/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Every layout keeps its drawing on the face, so the margin shows the Dock's
 * tile, with long texts, every style and indicator, 12- and 24-hour clocks
 * and with or without an event. With CC_FACE_PNG_DIR set, the faces are
 * also written there for a look. */
#include <locale.h>

#include "cc-face.h"

static cairo_surface_t *
render(CcLayout layout, const CcFaceInfo *in)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, CC_TILE, CC_TILE);
    cairo_t *cr = cairo_create(s);
    /* a face drawn over an old one clears it */
    cairo_set_source_rgb(cr, 1, 0, 1);
    cairo_paint(cr);
    cc_face_draw(cr, layout, in);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

/* Nothing on the margin: it stays transparent. */
static void
check_bounds(cairo_surface_t *s, const char *what)
{
    const unsigned char *d = cairo_image_surface_get_data(s);
    const int stride = cairo_image_surface_get_stride(s);
    for (int y = 0; y < CC_TILE; y++)
        for (int x = 0; x < CC_TILE; x++) {
            const gboolean in_face = x >= CC_FACE_X && y >= CC_FACE_X && x < CC_FACE_X + CC_FACE_SIZE &&
                                     y < CC_FACE_X + CC_FACE_SIZE;
            const guint32 px = *(const guint32 *)(d + y * stride + x * 4);
            if (!in_face && px != 0)
                g_error("%s: drawn on the margin at %d,%d", what, x, y);
        }
}

static void
test_layouts(void)
{
    const char *dir = g_getenv("CC_FACE_PNG_DIR");
    GDateTime *now = g_date_time_new_local(2026, 12, 11, 14, 32, 7);
    GDateTime *start = g_date_time_new_local(2026, 12, 11, 15, 0, 0);
    GDateTime *end = g_date_time_new_local(2026, 12, 11, 16, 0, 0);
    const char *titles[] = { NULL, "Reunião", "A very long event title that does not fit" };
    for (int style = 0; style < CC_STYLE_COUNT; style++) {
        for (int h24 = 0; h24 <= 1; h24++)
            for (int sign = CC_INDICATOR_NONE; sign <= CC_INDICATOR_NIGHT; sign++)
                for (guint t = 0; t < G_N_ELEMENTS(titles); t++)
                    for (int progress = 0; progress <= (titles[t] ? 1 : 0); progress++)
                        for (int l = 0; l < CC_LAYOUT_COUNT; l++) {
                            CcFaceInfo in = { .now = now, .h24 = h24, .seconds = sign == CC_INDICATOR_NONE,
                                              .style = style, .indicator = sign,
                                              .night = sign == CC_INDICATOR_NIGHT, .title = titles[t],
                                              .start = start, .end = end, .in_progress = progress, .more = 2,
                                              .total = 3 };
                            cairo_surface_t *s = render(l, &in);
                            char *what = g_strdup_printf("%s-%s-%s-%d-%u%s", cc_layout_name(l),
                                                         cc_style_name(style), h24 ? "24h" : "12h", sign, t,
                                                         progress ? "-now" : "");
                            check_bounds(s, what);
                            if (dir) {
                                char *png = g_strdup_printf("%s/%s.png", dir, what);
                                cairo_surface_write_to_png(s, png);
                                g_free(png);
                            }
                            g_free(what);
                            cairo_surface_destroy(s);
                        }
    }
    g_date_time_unref(now);
    g_date_time_unref(start);
    g_date_time_unref(end);
}

static void
test_names(void)
{
    for (int l = 0; l < CC_LAYOUT_COUNT; l++)
        g_assert_cmpint(cc_layout_from_name(cc_layout_name(l)), ==, l);
    g_assert_cmpint(cc_layout_from_name("nonsense"), ==, CC_LAYOUT_CLOCK);
    g_assert_cmpint(cc_layout_from_name(NULL), ==, CC_LAYOUT_CLOCK);
    for (int s = 0; s < CC_STYLE_COUNT; s++)
        g_assert_cmpint(cc_style_from_name(cc_style_name(s)), ==, s);
    g_assert_cmpint(cc_style_from_name("dark"), ==, CC_STYLE_CYAN);
    g_assert_cmpint(cc_style_from_name(NULL), ==, CC_STYLE_CYAN);
}

/* Minutes are rounded up (an event 59 min 59 s away is "in 1 h 00"),
 * computed by hand from 14:32:30. */
static void
test_countdown(void)
{
    GDateTime *now = g_date_time_new_local(2026, 12, 11, 14, 32, 30);
    struct {
        int h, m, s;
        const char *want;
    } cases[] = {
        { 14, 32, 30, "now" },       { 14, 32, 0, "now" },        { 14, 33, 0, "in 1 min" },
        { 15, 0, 0, "in 28 min" },   { 15, 32, 29, "in 1 h 00" }, { 15, 32, 31, "in 1 h 01" },
        { 16, 37, 30, "in 2 h 05" },
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        GDateTime *t = g_date_time_new_local(2026, 12, 11, cases[i].h, cases[i].m, cases[i].s);
        char *got = cc_face_countdown(now, t);
        g_assert_cmpstr(got, ==, cases[i].want);
        g_free(got);
        g_date_time_unref(t);
    }
    g_date_time_unref(now);
}

int
main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/face/layouts", test_layouts);
    g_test_add_func("/face/names", test_names);
    g_test_add_func("/face/countdown", test_countdown);
    return g_test_run();
}
