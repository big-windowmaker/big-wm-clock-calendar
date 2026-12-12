/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cc-agenda.h"

#define DUE_WINDOW (24 * 3600)

GDateTime *
cc_day_start(GDateTime *t)
{
    return g_date_time_new_local(g_date_time_get_year(t), g_date_time_get_month(t), g_date_time_get_day_of_month(t),
                                 0, 0, 0);
}

gboolean
cc_same_day(GDateTime *a, GDateTime *b)
{
    return g_date_time_get_year(a) == g_date_time_get_year(b) &&
           g_date_time_get_day_of_year(a) == g_date_time_get_day_of_year(b);
}

gboolean
cc_event_on_day(const CcEvent *e, GDateTime *day)
{
    GDateTime *next = g_date_time_add_days(day, 1);
    gboolean on = g_date_time_compare(e->start, next) < 0 &&
                  (g_date_time_compare(e->end, day) > 0 ||
                   (g_date_time_equal(e->start, e->end) && g_date_time_compare(e->start, day) >= 0));
    g_date_time_unref(next);
    return on;
}

const CcEvent *
cc_agenda_focus(GPtrArray *today, GDateTime *now, int *more)
{
    const CcEvent *running = NULL, *next = NULL, *all_day = NULL;
    for (guint i = 0; i < today->len; i++) {
        const CcEvent *e = today->pdata[i];
        if (e->all_day) {
            if (!all_day)
                all_day = e;
        } else if (g_date_time_compare(e->start, now) <= 0) {
            if (g_date_time_compare(e->end, now) > 0)
                running = e; /* sorted by start: the last one started wins */
        } else if (!next) {
            next = e;
        }
    }
    const CcEvent *focus = running ? running : next ? next : all_day;
    int n = 0;
    for (guint i = 0; i < today->len; i++) {
        const CcEvent *e = today->pdata[i];
        if (e != focus && !e->all_day && g_date_time_compare(e->start, now) > 0)
            n++;
    }
    *more = n;
    return focus;
}

static gboolean
over(const CcEvent *e, gint64 now)
{
    gint64 end = g_date_time_to_unix(e->end);
    gint64 start = g_date_time_to_unix(e->start);
    return now >= MAX(end, start + 60);
}

GArray *
cc_agenda_alarms_due(GPtrArray *events, GDateTime *now)
{
    GArray *due = g_array_new(FALSE, FALSE, sizeof(CcAlarm));
    gint64 t = g_date_time_to_unix(now);
    for (guint i = 0; i < events->len; i++) {
        const CcEvent *e = events->pdata[i];
        if (!e->alarms || over(e, t))
            continue;
        gint64 start = g_date_time_to_unix(e->start);
        for (guint k = 0; k < e->alarms->len; k++) {
            int offset = g_array_index(e->alarms, int, k);
            gint64 trigger = start - offset;
            if (trigger <= t && trigger > t - DUE_WINDOW) {
                CcAlarm a = { e, offset, trigger };
                g_array_append_val(due, a);
            }
        }
    }
    return due;
}

gint64
cc_agenda_next_trigger(GPtrArray *events, GDateTime *now)
{
    gint64 t = g_date_time_to_unix(now), best = G_MAXINT64;
    for (guint i = 0; i < events->len; i++) {
        const CcEvent *e = events->pdata[i];
        if (!e->alarms)
            continue;
        gint64 start = g_date_time_to_unix(e->start);
        for (guint k = 0; k < e->alarms->len; k++) {
            gint64 trigger = start - g_array_index(e->alarms, int, k);
            if (trigger > t && trigger < best)
                best = trigger;
        }
    }
    return best;
}

char *
cc_alarm_key(const CcAlarm *a)
{
    char *key = cc_event_key(a->event);
    char *s = g_strdup_printf("%s#%d@%" G_GINT64_FORMAT, key, a->offset, a->trigger);
    g_free(key);
    return s;
}
