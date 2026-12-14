/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cc-sun.h"

#include <math.h>
#include <string.h>

/* An ISO 6709 angle as tzdata writes it: a sign, the degrees in `digits`
 * digits, minutes, and maybe seconds ("-2332", "-04637", "+0113807"). */
static gboolean
parse_angle(const char *s, size_t len, int digits, double *out)
{
    if (len != (size_t)digits + 3 && len != (size_t)digits + 5)
        return FALSE;
    if (s[0] != '+' && s[0] != '-')
        return FALSE;
    int parts[3] = { 0 }, widths[3] = { digits, 2, 2 };
    const char *p = s + 1;
    for (int i = 0; p < s + len; i++) {
        for (int n = 0; n < widths[i]; n++, p++) {
            if (!g_ascii_isdigit(*p))
                return FALSE;
            parts[i] = parts[i] * 10 + (*p - '0');
        }
    }
    double v = parts[0] + parts[1] / 60.0 + parts[2] / 3600.0;
    *out = s[0] == '-' ? -v : v;
    return TRUE;
}

static gboolean
find_in(const char *path, const char *zone, double *latitude, double *longitude)
{
    char *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, NULL))
        return FALSE;
    gboolean found = FALSE;
    char **lines = g_strsplit(text, "\n", -1);
    for (char **l = lines; *l && !found; l++) {
        if (**l == '#')
            continue;
        char **fields = g_strsplit(*l, "\t", 4);
        if (g_strv_length(fields) >= 3 && g_str_equal(fields[2], zone)) {
            const char *c = fields[1];
            const char *split = strpbrk(c + 1, "+-");
            found = split && parse_angle(c, split - c, 2, latitude) &&
                    parse_angle(split, strlen(split), 3, longitude);
        }
        g_strfreev(fields);
    }
    g_strfreev(lines);
    g_free(text);
    return found;
}

gboolean
cc_sun_zone_position(const char *dir, const char *zone, double *latitude, double *longitude)
{
    /* zone.tab also lists the zones zone1970.tab merged into another
     * ("Europe/Oslo"), with their own city */
    static const char *const tables[] = { "zone.tab", "zone1970.tab" };
    for (guint i = 0; i < G_N_ELEMENTS(tables); i++) {
        char *path = g_build_filename(dir, tables[i], NULL);
        gboolean found = find_in(path, zone, latitude, longitude);
        g_free(path);
        if (found)
            return TRUE;
    }
    return FALSE;
}

/* NOAA's "General Solar Position Calculations": the equation of time and
 * the declination at noon, and the hour angle of the sun 0.833° under the
 * horizon (refraction and its radius). The fit ignores the leap-year cycle:
 * near an equinox, far from the equator, it is minutes off. */
CcSunDay
cc_sun_times(GDateTime *day, double latitude, double longitude, gint64 *rise, gint64 *set)
{
    const int year = g_date_time_get_year(day);
    const double g = 2 * G_PI / (g_date_is_leap_year(year) ? 366 : 365) * (g_date_time_get_day_of_year(day) - 1);
    const double eqtime = 229.18 * (0.000075 + 0.001868 * cos(g) - 0.032077 * sin(g) - 0.014615 * cos(2 * g) -
                                    0.040849 * sin(2 * g));
    const double decl = 0.006918 - 0.399912 * cos(g) + 0.070257 * sin(g) - 0.006758 * cos(2 * g) +
                        0.000907 * sin(2 * g) - 0.002697 * cos(3 * g) + 0.00148 * sin(3 * g);
    const double phi = latitude * G_PI / 180;
    const double c = cos(90.833 * G_PI / 180) / (cos(phi) * cos(decl)) - tan(phi) * tan(decl);
    if (c < -1)
        return CC_SUN_UP;
    if (c > 1)
        return CC_SUN_DOWN;
    const double ha = acos(c) * 180 / G_PI;
    GDateTime *midnight =
        g_date_time_new_utc(year, g_date_time_get_month(day), g_date_time_get_day_of_month(day), 0, 0, 0);
    const gint64 base = g_date_time_to_unix(midnight);
    g_date_time_unref(midnight);
    *rise = base + llround((720 - 4 * (longitude + ha) - eqtime) * 60);
    *set = base + llround((720 - 4 * (longitude - ha) - eqtime) * 60);
    return CC_SUN_RISES;
}
