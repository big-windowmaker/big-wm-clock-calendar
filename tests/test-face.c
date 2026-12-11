/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Every layout keeps its drawing on the face: the margin that shows the
 * Dock's tile and the bevel stay untouched, with long texts, both themes,
 * 12- and 24-hour clocks and with or without an event. With
 * CC_FACE_PNG_DIR set, the faces are also written there for a look. */
#include <locale.h>

#include "cc-face.h"

static guint32
pixel(cairo_surface_t *s, int x, int y)
{
    const unsigned char *d = cairo_image_surface_get_data(s);
    return *(const guint32 *)(d + y * cairo_image_surface_get_stride(s) + x * 4);
}

static cairo_surface_t *
render(CcLayout layout, const CcFaceInfo *in)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, CC_TILE, CC_TILE);
    cairo_t *cr = cairo_create(s);
    cc_face_draw(cr, layout, in);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

static gboolean
on_bevel(int x, int y)
{
    const int a = CC_FACE_X, b = CC_FACE_X + CC_FACE_SIZE - 1;
    return x == a || y == a || x == b || y == b || x == b - 1 || y == b - 1;
}

/* The margin is black, and the bevel is the same as on a reference face. */
static void
check_bounds(cairo_surface_t *s, cairo_surface_t *ref, const char *what)
{
    for (int y = 0; y < CC_TILE; y++)
        for (int x = 0; x < CC_TILE; x++) {
            gboolean in_face = x >= CC_FACE_X && y >= CC_FACE_X && x < CC_FACE_X + CC_FACE_SIZE &&
                               y < CC_FACE_X + CC_FACE_SIZE;
            if (!in_face && (pixel(s, x, y) & 0xffffff) != 0)
                g_error("%s: drawn on the margin at %d,%d", what, x, y);
            if (in_face && on_bevel(x, y) && pixel(s, x, y) != pixel(ref, x, y))
                g_error("%s: drawn over the bevel at %d,%d", what, x, y);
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
    for (int dark = 0; dark <= 1; dark++) {
        /* the bevel as the calendar layout draws it, its bands inside */
        CcFaceInfo plain = { .now = now, .h24 = TRUE, .dark = dark };
        cairo_surface_t *ref = render(CC_LAYOUT_CALENDAR, &plain);
        for (int h24 = 0; h24 <= 1; h24++)
            for (int sec = 0; sec <= 1; sec++)
                for (guint t = 0; t < G_N_ELEMENTS(titles); t++)
                    for (int progress = 0; progress <= (titles[t] ? 1 : 0); progress++)
                        for (int l = 0; l < CC_LAYOUT_COUNT; l++) {
                            CcFaceInfo in = { .now = now, .h24 = h24, .seconds = sec, .dark = dark,
                                              .title = titles[t], .start = start, .end = end,
                                              .in_progress = progress, .more = 2 };
                            cairo_surface_t *s = render(l, &in);
                            char *what = g_strdup_printf("%s-%s-%s%s-%u%s", cc_layout_name(l),
                                                         dark ? "dark" : "light", h24 ? "24h" : "12h",
                                                         sec ? "-sec" : "", t, progress ? "-now" : "");
                            check_bounds(s, ref, what);
                            if (dir) {
                                char *png = g_strdup_printf("%s/%s.png", dir, what);
                                cairo_surface_write_to_png(s, png);
                                g_free(png);
                            }
                            g_free(what);
                            cairo_surface_destroy(s);
                        }
        cairo_surface_destroy(ref);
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
