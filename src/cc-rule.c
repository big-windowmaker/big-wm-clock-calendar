/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cc-rule.h"

#include <glib/gi18n.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const freqs[] = {
    [CC_REPEAT_DAILY] = "DAILY",
    [CC_REPEAT_WEEKLY] = "WEEKLY",
    [CC_REPEAT_WEEKDAYS] = "WEEKLY",
    [CC_REPEAT_MONTHLY] = "MONTHLY",
    [CC_REPEAT_YEARLY] = "YEARLY",
};

#define WEEKDAYS "MO,TU,WE,TH,FR"

const char *
cc_repeat_name(CcRepeat repeat)
{
    static const char *const names[] = {
        [CC_REPEAT_NONE] = N_("Does not repeat"),
        [CC_REPEAT_DAILY] = N_("Every day"),
        [CC_REPEAT_WEEKLY] = N_("Every week"),
        [CC_REPEAT_WEEKDAYS] = N_("Every weekday (Monday to Friday)"),
        [CC_REPEAT_MONTHLY] = N_("Every month"),
        [CC_REPEAT_YEARLY] = N_("Every year"),
    };
    return repeat < G_N_ELEMENTS(names) ? _(names[repeat]) : NULL;
}

/* UNTIL: a date, or a UTC instant (RFC 5545 3.3.10), as a local day. */
static gboolean
parse_until(const char *v, GDate *out)
{
    int y, m, d, hh = 0, mm = 0, ss = 0;
    size_t n = strlen(v);
    if (n == 8 && sscanf(v, "%4d%2d%2d", &y, &m, &d) == 3) {
        if (!g_date_valid_dmy(d, m, y))
            return FALSE;
        g_date_set_dmy(out, d, m, y);
        return TRUE;
    }
    if (!(n == 16 && v[15] == 'Z') && n != 15)
        return FALSE;
    if (sscanf(v, "%4d%2d%2dT%2d%2d%2d", &y, &m, &d, &hh, &mm, &ss) != 6 || !g_date_valid_dmy(d, m, y))
        return FALSE;
    GDateTime *t = v[15] == 'Z' ? g_date_time_new_utc(y, m, d, hh, mm, ss) : g_date_time_new_local(y, m, d, hh, mm, ss);
    if (!t)
        return FALSE;
    GDateTime *l = g_date_time_to_local(t);
    g_date_set_dmy(out, g_date_time_get_day_of_month(l), g_date_time_get_month(l), g_date_time_get_year(l));
    g_date_time_unref(l);
    g_date_time_unref(t);
    return TRUE;
}

void
cc_rule_parse(const char *rrule, CcRule *r)
{
    *r = (CcRule){ .repeat = CC_REPEAT_NONE, .end = CC_END_NEVER };
    g_date_clear(&r->until, 1);
    if (!rrule || !*rrule)
        return;
    char **parts = g_strsplit(rrule, ";", -1);
    const char *freq = NULL, *byday = NULL;
    gboolean ok = TRUE;
    for (char **p = parts; *p && ok; p++) {
        char *eq = strchr(*p, '=');
        if (!eq) {
            ok = FALSE;
            break;
        }
        *eq = '\0';
        const char *k = *p, *v = eq + 1;
        if (g_str_equal(k, "FREQ"))
            freq = v;
        else if (g_str_equal(k, "BYDAY"))
            byday = v;
        else if (g_str_equal(k, "INTERVAL"))
            ok = g_str_equal(v, "1");
        else if (g_str_equal(k, "COUNT")) {
            r->count = atoi(v);
            r->end = CC_END_COUNT;
            ok = r->count > 0;
        } else if (g_str_equal(k, "UNTIL")) {
            r->end = CC_END_UNTIL;
            ok = parse_until(v, &r->until);
        } else if (!g_str_equal(k, "WKST")) {
            ok = FALSE;
        }
    }
    r->repeat = CC_REPEAT_CUSTOM;
    if (ok && freq && !byday) {
        for (int i = CC_REPEAT_DAILY; i <= CC_REPEAT_YEARLY; i++)
            if (i != CC_REPEAT_WEEKDAYS && g_str_equal(freq, freqs[i]))
                r->repeat = i;
    } else if (ok && freq && g_str_equal(freq, "WEEKLY") && g_str_equal(byday, WEEKDAYS)) {
        r->repeat = CC_REPEAT_WEEKDAYS;
    }
    if (r->repeat == CC_REPEAT_CUSTOM) {
        r->end = CC_END_NEVER;
        r->count = 0;
        g_date_clear(&r->until, 1);
    }
    g_strfreev(parts);
}

char *
cc_rule_build(const CcRule *r, gboolean all_day)
{
    if (r->repeat == CC_REPEAT_NONE || r->repeat == CC_REPEAT_CUSTOM)
        return NULL;
    GString *s = g_string_new("FREQ=");
    g_string_append(s, freqs[r->repeat]);
    if (r->repeat == CC_REPEAT_WEEKDAYS)
        g_string_append(s, ";BYDAY=" WEEKDAYS);
    if (r->end == CC_END_COUNT && r->count > 0) {
        g_string_append_printf(s, ";COUNT=%d", r->count);
    } else if (r->end == CC_END_UNTIL && g_date_valid(&r->until)) {
        int y = g_date_get_year(&r->until), m = g_date_get_month(&r->until), d = g_date_get_day(&r->until);
        if (all_day) {
            g_string_append_printf(s, ";UNTIL=%04d%02d%02d", y, m, d);
        } else {
            GDateTime *l = g_date_time_new_local(y, m, d, 23, 59, 59);
            GDateTime *u = g_date_time_to_utc(l);
            char *t = g_date_time_format(u, "%Y%m%dT%H%M%SZ");
            g_string_append_printf(s, ";UNTIL=%s", t);
            g_free(t);
            g_date_time_unref(u);
            g_date_time_unref(l);
        }
    }
    return g_string_free(s, FALSE);
}

gboolean
cc_parse_time(const char *text, int *hour, int *minute)
{
    char *t = g_ascii_strdown(text, -1);
    g_strstrip(t);
    int h = -1, m = 0;
    const char *p = t;
    char digits[5] = { 0 };
    int n = 0;
    while (g_ascii_isdigit(*p) && n < 4)
        digits[n++] = *p++;
    if (n == 0 || g_ascii_isdigit(*p)) {
        g_free(t);
        return FALSE;
    }
    if (*p == ':' || *p == 'h' || *p == '.') {
        if (n > 2) {
            g_free(t);
            return FALSE;
        }
        h = atoi(digits);
        p++;
        if (g_ascii_isdigit(p[0]) && g_ascii_isdigit(p[1])) {
            m = (p[0] - '0') * 10 + (p[1] - '0');
            p += 2;
        } else if (*p && *p != ' ' && *p != 'a' && *p != 'p') {
            g_free(t);
            return FALSE;
        }
    } else if (n <= 2) {
        h = atoi(digits);
    } else {
        m = atoi(digits + n - 2);
        digits[n - 2] = '\0';
        h = atoi(digits);
    }
    while (*p == ' ')
        p++;
    gboolean ok = h >= 0 && m >= 0 && m < 60;
    if (g_str_equal(p, "am") || g_str_equal(p, "a") || g_str_equal(p, "pm") || g_str_equal(p, "p")) {
        ok = ok && h >= 1 && h <= 12;
        h = h % 12 + (*p == 'p' ? 12 : 0);
    } else {
        ok = ok && *p == '\0' && h < 24;
    }
    g_free(t);
    if (ok) {
        *hour = h;
        *minute = m;
    }
    return ok;
}
