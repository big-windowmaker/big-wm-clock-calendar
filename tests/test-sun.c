/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sunrise and sunset against api.sunrise-sunset.org (an independent
 * computation, fetched for these places and dates), and the zone tables
 * read the way tzdata writes them. */
#include <glib/gstdio.h>

#include "cc-sun.h"

static gint64
utc(int y, int mo, int d, int h, int mi, int s)
{
    GDateTime *t = g_date_time_new_utc(y, mo, d, h, mi, s);
    gint64 u = g_date_time_to_unix(t);
    g_date_time_unref(t);
    return u;
}

static void
test_times(void)
{
    struct {
        double lat, lon;
        int y, mo, d;
        CcSunDay sun;
        gint64 rise, set;
    } cases[] = {
        { -23.5333, -46.6167, 2026, 12, 11, CC_SUN_RISES, utc(2026, 12, 11, 8, 12, 57), utc(2026, 12, 11, 21, 46, 33) },
        { -23.5333, -46.6167, 2026, 6, 21, CC_SUN_RISES, utc(2026, 6, 21, 9, 47, 45), utc(2026, 6, 21, 20, 28, 53) },
        { 59.9167, 10.75, 2026, 3, 20, CC_SUN_RISES, utc(2026, 3, 20, 5, 18, 2), utc(2026, 3, 20, 17, 30, 53) },
        { 69.65, 18.96, 2026, 12, 21, CC_SUN_DOWN, 0, 0 }, /* polar night in Tromsø */
        { 69.65, 18.96, 2026, 6, 21, CC_SUN_UP, 0, 0 },    /* midnight sun */
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        GDateTime *day = g_date_time_new_utc(cases[i].y, cases[i].mo, cases[i].d, 12, 0, 0);
        gint64 rise = 0, set = 0;
        CcSunDay sun = cc_sun_times(day, cases[i].lat, cases[i].lon, &rise, &set);
        g_date_time_unref(day);
        g_assert_cmpint(sun, ==, cases[i].sun);
        if (sun != CC_SUN_RISES)
            continue;
        /* cc_sun_times promises five minutes */
        g_assert_cmpint(ABS(rise - cases[i].rise), <=, 300);
        g_assert_cmpint(ABS(set - cases[i].set), <=, 300);
    }
}

static void
test_zone(void)
{
    char *dir = g_dir_make_tmp("cc-sun-XXXXXX", NULL);
    char *tab = g_build_filename(dir, "zone.tab", NULL), *tab1970 = g_build_filename(dir, "zone1970.tab", NULL);
    g_assert_true(g_file_set_contents(tab, "# comment\tx\tEurope/Oslo\n"
                                           "NO\t+5955+01045\tEurope/Oslo\n"
                                           "BR\t-2332-04637\tAmerica/Sao_Paulo\tsoutheast\n"
                                           "XX\tbad\tBad/Zone\n",
                                      -1, NULL));
    g_assert_true(g_file_set_contents(tab1970, "AQ\t-690022+0393524\tAntarctica/Syowa\tSyowa\n", -1, NULL));
    struct {
        const char *zone;
        gboolean found;
        double lat, lon;
    } cases[] = {
        { "Europe/Oslo", TRUE, 59 + 55 / 60.0, 10 + 45 / 60.0 },
        { "America/Sao_Paulo", TRUE, -(23 + 32 / 60.0), -(46 + 37 / 60.0) },
        { "Antarctica/Syowa", TRUE, -(69 + 0 / 60.0 + 22 / 3600.0), 39 + 35 / 60.0 + 24 / 3600.0 },
        { "Bad/Zone", FALSE, 0, 0 },
        { "UTC", FALSE, 0, 0 },
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        double lat = 0, lon = 0;
        g_assert_cmpint(cc_sun_zone_position(dir, cases[i].zone, &lat, &lon), ==, cases[i].found);
        if (cases[i].found) {
            g_assert_cmpfloat_with_epsilon(lat, cases[i].lat, 1e-9);
            g_assert_cmpfloat_with_epsilon(lon, cases[i].lon, 1e-9);
        }
    }
    g_remove(tab), g_remove(tab1970), g_rmdir(dir);
    g_free(tab), g_free(tab1970), g_free(dir);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sun/times", test_times);
    g_test_add_func("/sun/zone", test_zone);
    return g_test_run();
}
