/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The calendars: one iCalendar file each (RFC 5545), held parsed in memory.
 * Occurrences come from libical's recurrence iterator, in the time zone of
 * each event's DTSTART; RDATE adds, EXDATE and RECURRENCE-ID overrides
 * remove. Times with a TZID or in UTC are exact instants; floating times
 * and dates are read in the local time zone, as RFC 5545 says.
 *
 * A change rewrites the calendar's file atomically and durably: it is the
 * only copy of the user's events. Writers (this program's windows, the
 * sync) hold an flock on <dir>/.lock and start from the file, never from an
 * older copy in memory.
 */
#include "cc-store.h"

#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <libical/ical.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>

G_DEFINE_QUARK(cc-store-error-quark, cc_store_error)

/* An endless daily rule over a century stays well under MAX_STEPS. The
 * budgets of one calendar in one query keep a downloaded calendar that asks
 * for more from hiding the events of the others. */
#define MAX_STEPS 100000
#define MAX_CALENDAR_STEPS 200000
#define MAX_CALENDAR_OCCURRENCES 20000

struct _CcStore {
    char *dir;
    GHashTable *calendars; /* id → icalcomponent (VCALENDAR) */
    GHashTable *damaged;   /* ids whose file has lines libical could not read */
    GHashTable *cut;       /* ids of the calendars a query showed in part, logged once */
};

/* ---- events -------------------------------------------------------------- */

CcEvent *
cc_event_new(void)
{
    CcEvent *e = g_new0(CcEvent, 1);
    e->alarms = g_array_new(FALSE, FALSE, sizeof(int));
    return e;
}

void
cc_event_free(CcEvent *e)
{
    if (!e)
        return;
    g_free(e->calendar), g_free(e->uid), g_free(e->rid), g_free(e->summary);
    g_free(e->location), g_free(e->description), g_free(e->url), g_free(e->rrule);
    g_clear_pointer(&e->start, g_date_time_unref);
    g_clear_pointer(&e->end, g_date_time_unref);
    g_array_unref(e->alarms);
    g_free(e);
}

CcEvent *
cc_event_copy(const CcEvent *s)
{
    CcEvent *e = cc_event_new();
    e->calendar = g_strdup(s->calendar), e->uid = g_strdup(s->uid), e->rid = g_strdup(s->rid);
    e->summary = g_strdup(s->summary), e->location = g_strdup(s->location);
    e->description = g_strdup(s->description), e->url = g_strdup(s->url), e->rrule = g_strdup(s->rrule);
    e->start = s->start ? g_date_time_ref(s->start) : NULL;
    e->end = s->end ? g_date_time_ref(s->end) : NULL;
    e->all_day = s->all_day;
    g_array_append_vals(e->alarms, s->alarms->data, s->alarms->len);
    return e;
}

char *
cc_event_key(const CcEvent *e)
{
    return e->rid ? g_strdup_printf("%s@%s", e->uid, e->rid) : g_strdup(e->uid);
}

/* ---- time ---------------------------------------------------------------- */

/* The local zone as libical knows it, for new events; NULL: floating. */
static icaltimezone *
local_zone(void)
{
    GTimeZone *tz = g_time_zone_new_local();
    const char *id = g_time_zone_get_identifier(tz);
    icaltimezone *z = id ? icaltimezone_get_builtin_timezone(id) : NULL;
    g_time_zone_unref(tz);
    return z;
}

/* An exact instant, or a floating time read in the local zone. */
static GDateTime *
to_local(icaltimetype t)
{
    if (t.is_date)
        return g_date_time_new_local(t.year, t.month, t.day, 0, 0, 0);
    if (!t.zone)
        return g_date_time_new_local(t.year, t.month, t.day, t.hour, t.minute, t.second);
    icaltimetype u = icaltime_convert_to_zone(t, icaltimezone_get_utc_timezone());
    return g_date_time_new_from_unix_local(icaltime_as_timet(u));
}

/* A local instant in the zone (or as a floating time, or a date) of `like`. */
static icaltimetype
from_local(GDateTime *t, icaltimetype like)
{
    if (like.is_date || !like.zone) {
        GDateTime *l = g_date_time_to_local(t);
        icaltimetype r = icaltime_null_time();
        r.year = g_date_time_get_year(l), r.month = g_date_time_get_month(l), r.day = g_date_time_get_day_of_month(l);
        if (like.is_date)
            r.is_date = 1;
        else
            r.hour = g_date_time_get_hour(l), r.minute = g_date_time_get_minute(l),
            r.second = g_date_time_get_second(l);
        g_date_time_unref(l);
        return r;
    }
    return icaltime_from_timet_with_zone(g_date_time_to_unix(t), 0, like.zone);
}

/* What identifies an occurrence's original start, as the rid. */
static char *
rid_of(icaltimetype t)
{
    if (t.is_date)
        return g_strdup_printf("%04d%02d%02d", t.year, t.month, t.day);
    GDateTime *l = to_local(t);
    char *s = g_strdup_printf("%" G_GINT64_FORMAT, g_date_time_to_unix(l));
    g_date_time_unref(l);
    return s;
}

/* An empty RECURRENCE-ID (a broken feed writes one) counts as none. */
static gboolean
is_override(icalcomponent *ev)
{
    return !icaltime_is_null_time(icalcomponent_get_recurrenceid(ev));
}

/* ---- reading ------------------------------------------------------------- */

static const char *
prop_text(icalcomponent *c, icalproperty_kind kind)
{
    icalproperty *p = icalcomponent_get_first_property(c, kind);
    const char *v = p ? icalproperty_get_value_as_string(p) : NULL;
    return v && *v ? v : NULL;
}

/* Text values come escaped from get_value_as_string; the typed getters
 * give them as they are. */
static char *
text_of(icalcomponent *c, icalproperty_kind kind)
{
    icalproperty *p = icalcomponent_get_first_property(c, kind);
    if (!p)
        return NULL;
    const char *v = NULL;
    switch (kind) {
    case ICAL_SUMMARY_PROPERTY:
        v = icalproperty_get_summary(p);
        break;
    case ICAL_LOCATION_PROPERTY:
        v = icalproperty_get_location(p);
        break;
    case ICAL_DESCRIPTION_PROPERTY:
        v = icalproperty_get_description(p);
        break;
    case ICAL_URL_PROPERTY:
        v = icalproperty_get_url(p);
        break;
    default:
        v = prop_text(c, kind);
        break;
    }
    return v && *v ? g_strdup(v) : NULL;
}

/* A reminder on the desktop some time before the start, the kind the
 * editor offers; *before: in seconds. The others (absolute, before the end,
 * by email) are kept as they are. */
static gboolean
own_alarm(icalcomponent *a, int *before)
{
    icalproperty *p = icalcomponent_get_first_property(a, ICAL_TRIGGER_PROPERTY);
    if (!p)
        return FALSE;
    icalparameter *rel = icalproperty_get_first_parameter(p, ICAL_RELATED_PARAMETER);
    if (rel && icalparameter_get_related(rel) == ICAL_RELATED_END)
        return FALSE;
    icalproperty *action = icalcomponent_get_first_property(a, ICAL_ACTION_PROPERTY);
    if (action && icalproperty_get_action(action) != ICAL_ACTION_DISPLAY &&
        icalproperty_get_action(action) != ICAL_ACTION_AUDIO)
        return FALSE;
    struct icaltriggertype tr = icalproperty_get_trigger(p);
    if (!icaltime_is_null_time(tr.time))
        return FALSE;
    /* days and weeks count too (as_seconds drops them) */
    *before = -icaldurationtype_as_utc_seconds(tr.duration);
    return TRUE;
}

static void
read_alarms(icalcomponent *ev, GArray *out)
{
    for (icalcomponent *a = icalcomponent_get_first_component(ev, ICAL_VALARM_COMPONENT); a;
         a = icalcomponent_get_next_component(ev, ICAL_VALARM_COMPONENT)) {
        int before;
        if (own_alarm(a, &before))
            g_array_append_val(out, before);
    }
}

static CcEvent *
make_event(const char *calendar, icalcomponent *ev, GDateTime *start, GDateTime *end, gboolean all_day,
           char *rid)
{
    CcEvent *e = cc_event_new();
    e->calendar = g_strdup(calendar);
    e->uid = g_strdup(icalcomponent_get_uid(ev));
    e->rid = rid;
    e->summary = text_of(ev, ICAL_SUMMARY_PROPERTY);
    e->location = text_of(ev, ICAL_LOCATION_PROPERTY);
    e->description = text_of(ev, ICAL_DESCRIPTION_PROPERTY);
    e->url = text_of(ev, ICAL_URL_PROPERTY);
    icalproperty *rule = icalcomponent_get_first_property(ev, ICAL_RRULE_PROPERTY);
    e->rrule = rule ? icalrecurrencetype_as_string_r(icalproperty_get_rrule(rule)) : NULL;
    e->start = start;
    e->end = end;
    e->all_day = all_day;
    read_alarms(ev, e->alarms);
    return e;
}

static gboolean
overlaps(GDateTime *s, GDateTime *e, GDateTime *from, GDateTime *to)
{
    if (g_date_time_compare(s, to) >= 0)
        return FALSE;
    if (g_date_time_equal(s, e))
        return g_date_time_compare(s, from) >= 0;
    return g_date_time_compare(e, from) > 0;
}

typedef struct {
    const char *calendar;
    GDateTime *from, *to;
    GPtrArray *out;
    GHashTable *overridden; /* "uid@rid" of the occurrences an override replaces */
    guint steps, occurrences; /* left for this calendar */
    GHashTable *cut;          /* the store's */
} Walk;

static gboolean
cancelled(icalcomponent *ev)
{
    return icalcomponent_get_status(ev) == ICAL_STATUS_CANCELLED;
}

/* The event's end: DTEND, or DTSTART + DURATION, or a day for a date and
 * nothing for a time (RFC 5545 3.6.1). */
static icaltimetype
end_of(icalcomponent *ev, icaltimetype start)
{
    icaltimetype e = icalcomponent_get_dtend(ev);
    if (!icaltime_is_null_time(e))
        return e;
    e = start;
    if (start.is_date)
        icaltime_adjust(&e, 1, 0, 0, 0);
    return e;
}

/* A rule by the hour or the minute every few of them: libical counts it in
 * elapsed time, and its set_start restarts it out of phase with DTSTART. */
static gboolean
sub_daily_interval(const struct icalrecurrencetype *rule)
{
    return rule->interval > 1 && (rule->freq == ICAL_HOURLY_RECURRENCE || rule->freq == ICAL_MINUTELY_RECURRENCE);
}

static gboolean
has_by_parts(const struct icalrecurrencetype *rule)
{
    for (int i = 0; i < ICAL_BY_NUM_PARTS; i++)
        if (rule->by[i].size > 0)
            return TRUE;
    return FALSE;
}

/* The first occurrence of a sub-daily interval rule at or before `target`:
 * `start` plus whole intervals of wall-clock time. */
static icaltimetype
aligned_start(const struct icalrecurrencetype *rule, icaltimetype start, icaltimetype target)
{
    gint64 step = (gint64)rule->interval * (rule->freq == ICAL_HOURLY_RECURRENCE ? 60 : 1);
    GDate a, b;
    g_date_clear(&a, 1), g_date_clear(&b, 1);
    g_date_set_dmy(&a, start.day, start.month, start.year);
    g_date_set_dmy(&b, target.day, target.month, target.year);
    gint64 minutes = (gint64)g_date_days_between(&a, &b) * 1440 + (target.hour - start.hour) * 60 +
                     (target.minute - start.minute);
    gint64 skip = minutes / step * step;
    icaltimetype at = start;
    icaltime_adjust(&at, (int)(skip / 1440), 0, (int)(skip % 1440), 0);
    return at;
}

static void
cut_short(Walk *w)
{
    if (g_hash_table_contains(w->cut, w->calendar))
        return;
    g_hash_table_add(w->cut, g_strdup(w->calendar));
    g_message("%s: too many occurrences to show them all; some are left out", w->calendar);
}

/* One occurrence starting at `occ` (in the zone of the series), lasting as
 * the series: whole days for dates, exact seconds for times. */
static void
emit(Walk *w, icalcomponent *ev, icaltimetype occ, icaltimetype dtstart, icaltimetype dtend, char *rid)
{
    GDateTime *s = to_local(occ), *e;
    if (occ.is_date) {
        GDate a, b;
        g_date_clear(&a, 1), g_date_clear(&b, 1);
        g_date_set_dmy(&a, dtstart.day, dtstart.month, dtstart.year);
        g_date_set_dmy(&b, dtend.day, dtend.month, dtend.year);
        e = g_date_time_add_days(s, MAX(g_date_days_between(&a, &b), 1));
    } else {
        GDateTime *ms = to_local(dtstart), *me = to_local(dtend);
        e = g_date_time_add(s, g_date_time_difference(me, ms));
        g_date_time_unref(ms), g_date_time_unref(me);
    }
    gboolean shown = overlaps(s, e, w->from, w->to);
    if (shown && w->occurrences == 0) {
        cut_short(w);
        shown = FALSE;
    }
    if (!shown) {
        g_date_time_unref(s), g_date_time_unref(e), g_free(rid);
        return;
    }
    w->occurrences--;
    g_ptr_array_add(w->out, make_event(w->calendar, ev, s, e, occ.is_date, rid));
}

static gboolean
in_list(GPtrArray *keys, const char *rid)
{
    for (guint i = 0; i < keys->len; i++)
        if (g_str_equal(keys->pdata[i], rid))
            return TRUE;
    return FALSE;
}

static void
walk_series(Walk *w, icalcomponent *ev, icaltimetype dtstart, icaltimetype dtend)
{
    const char *uid = icalcomponent_get_uid(ev);
    GPtrArray *excluded = g_ptr_array_new_with_free_func(g_free);
    for (icalproperty *p = icalcomponent_get_first_property(ev, ICAL_EXDATE_PROPERTY); p;
         p = icalcomponent_get_next_property(ev, ICAL_EXDATE_PROPERTY)) {
        icaltimetype x = icalproperty_get_exdate(p);
        /* EXDATE carries its own TZID; with none it shares DTSTART's */
        if (!x.zone && !x.is_date && !icalproperty_get_first_parameter(p, ICAL_TZID_PARAMETER))
            x.zone = dtstart.zone;
        if (x.is_date != dtstart.is_date) {
            x.is_date = dtstart.is_date;
            x.zone = dtstart.zone;
        }
        g_ptr_array_add(excluded, rid_of(x));
    }
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    /* the occurrences of the rule that can reach the window */
    icalproperty *rp = icalcomponent_get_first_property(ev, ICAL_RRULE_PROPERTY);
    struct icalrecurrencetype *rule = rp ? icalproperty_get_rrule(rp) : NULL;
    /* no calendar program offers a rule by the second: its first occurrence */
    if (rule && rule->freq == ICAL_SECONDLY_RECURRENCE)
        rule = NULL;
    /* the calendar's budget spent on other series: the first occurrence */
    if (rule && w->steps == 0) {
        cut_short(w);
        rule = NULL;
    }
    GPtrArray *starts = g_ptr_array_new_with_free_func(g_free);
    if (rule) {
        /* A sub-daily interval rule runs in UTC, where its elapsed time is
         * wall-clock time, so it can start aligned near the window. Not
         * with BY parts (local hours) or a local UNTIL, which keep to
         * DTSTART's zone: such a rule walks from DTSTART. For a zone known
         * only by its VTIMEZONE libical's own walk is wall-clock time. */
        gboolean sub_daily = sub_daily_interval(rule);
        gboolean local_until = !icaltime_is_null_time(rule->until) && !icaltime_is_utc(rule->until);
        gboolean in_utc = sub_daily && !has_by_parts(rule) && !(dtstart.zone && local_until);
        icaltimetype base = dtstart;
        if (in_utc && dtstart.zone)
            base = icaltime_convert_to_zone(dtstart, icaltimezone_get_utc_timezone());
        /* occurrences ending before `back` are not wanted; the jump near
         * the window is not for COUNT, which counts from DTSTART */
        GDateTime *ms = to_local(dtstart), *me = to_local(dtend);
        GDateTime *back = g_date_time_add(w->from, -g_date_time_difference(me, ms) - G_TIME_SPAN_DAY);
        icaltimetype jump = icaltime_null_time();
        if (rule->count == 0 && (!sub_daily || in_utc) && g_date_time_compare(back, ms) > 0)
            jump = from_local(back, base);
        g_date_time_unref(ms), g_date_time_unref(me);
        gboolean aligned = in_utc && !icaltime_is_null_time(jump);
        icalrecur_iterator *it = icalrecur_iterator_new(rule, aligned ? aligned_start(rule, base, jump) : base);
        if (it) {
            if (!aligned && !icaltime_is_null_time(jump))
                icalrecur_iterator_set_start(it, jump);
            gboolean ended = FALSE;
            for (int n = 0; n < MAX_STEPS && w->steps > 0; n++, w->steps--) {
                icaltimetype occ = icalrecur_iterator_next(it);
                ended = icaltime_is_null_time(occ);
                if (ended)
                    break;
                if (!occ.is_date)
                    occ.zone = base.zone;
                if (!occ.is_date && base.zone != dtstart.zone)
                    occ = icaltime_convert_to_zone(occ, (icaltimezone *)dtstart.zone);
                GDateTime *s = to_local(occ);
                ended = g_date_time_compare(s, w->to) >= 0;
                gboolean wanted = g_date_time_compare(s, back) >= 0;
                g_date_time_unref(s);
                if (ended)
                    break;
                if (!wanted)
                    continue;
                icaltimetype *copy = g_new(icaltimetype, 1);
                *copy = occ;
                g_ptr_array_add(starts, copy);
            }
            icalrecur_iterator_free(it);
            if (!ended)
                cut_short(w);
        }
        g_date_time_unref(back);
    } else {
        icaltimetype *copy = g_new(icaltimetype, 1);
        *copy = dtstart;
        g_ptr_array_add(starts, copy);
    }
    for (icalproperty *p = icalcomponent_get_first_property(ev, ICAL_RDATE_PROPERTY); p;
         p = icalcomponent_get_next_property(ev, ICAL_RDATE_PROPERTY)) {
        struct icaldatetimeperiodtype d = icalproperty_get_rdate(p);
        icaltimetype t = icaltime_is_null_time(d.time) ? d.period.start : d.time;
        if (icaltime_is_null_time(t))
            continue;
        if (!t.zone && !t.is_date && !icalproperty_get_first_parameter(p, ICAL_TZID_PARAMETER))
            t.zone = dtstart.zone;
        icaltimetype *copy = g_new(icaltimetype, 1);
        *copy = t;
        g_ptr_array_add(starts, copy);
    }
    for (guint i = 0; i < starts->len; i++) {
        icaltimetype occ = *(icaltimetype *)starts->pdata[i];
        char *rid = rid_of(occ);
        char *key = g_strdup_printf("%s@%s", uid, rid);
        gboolean skip = in_list(excluded, rid) || g_hash_table_contains(w->overridden, key) ||
                        !g_hash_table_add(seen, g_strdup(rid));
        g_free(key);
        if (skip) {
            g_free(rid);
            continue;
        }
        gboolean series = rule || icalcomponent_get_first_property(ev, ICAL_RDATE_PROPERTY);
        if (!series)
            g_clear_pointer(&rid, g_free);
        emit(w, ev, occ, dtstart, dtend, rid);
    }
    g_ptr_array_unref(starts);
    g_hash_table_unref(seen);
    g_ptr_array_unref(excluded);
}

static void
walk_calendar(Walk *w, icalcomponent *cal)
{
    /* first the overrides (RECURRENCE-ID): each replaces an occurrence */
    w->overridden = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
         ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT)) {
        if (!is_override(ev) || !icalcomponent_get_uid(ev))
            continue;
        char *rid = rid_of(icalcomponent_get_recurrenceid(ev));
        g_hash_table_add(w->overridden, g_strdup_printf("%s@%s", icalcomponent_get_uid(ev), rid));
        g_free(rid);
    }
    for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
         ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT)) {
        if (!icalcomponent_get_uid(ev) || cancelled(ev))
            continue;
        icaltimetype start = icalcomponent_get_dtstart(ev);
        if (icaltime_is_null_time(start))
            continue;
        icaltimetype end = end_of(ev, start);
        if (is_override(ev))
            emit(w, ev, start, start, end, rid_of(icalcomponent_get_recurrenceid(ev)));
        else
            walk_series(w, ev, start, end);
    }
    g_hash_table_unref(w->overridden);
}

static int
by_start(gconstpointer a, gconstpointer b)
{
    const CcEvent *x = *(CcEvent *const *)a, *y = *(CcEvent *const *)b;
    int c = g_date_time_compare(x->start, y->start);
    if (c)
        return c;
    if (x->all_day != y->all_day)
        return x->all_day ? -1 : 1;
    return g_utf8_collate(x->summary ? x->summary : "", y->summary ? y->summary : "");
}

GPtrArray *
cc_store_events(CcStore *store, GDateTime *from, GDateTime *to, CcCalendarFilter filter, gpointer data)
{
    Walk w = { .from = from,
               .to = to,
               .out = g_ptr_array_new_with_free_func((GDestroyNotify)cc_event_free),
               .cut = store->cut };
    GHashTableIter it;
    gpointer id, cal;
    g_hash_table_iter_init(&it, store->calendars);
    while (g_hash_table_iter_next(&it, &id, &cal)) {
        if (filter && !filter(id, data))
            continue;
        w.calendar = id;
        w.steps = MAX_CALENDAR_STEPS;
        w.occurrences = MAX_CALENDAR_OCCURRENCES;
        walk_calendar(&w, cal);
    }
    g_ptr_array_sort(w.out, by_start);
    return w.out;
}

/* The series an occurrence came from: its rule, for the editor. */
static icalcomponent *
find_master(icalcomponent *cal, const char *uid)
{
    for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
         ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT))
        if (g_strcmp0(icalcomponent_get_uid(ev), uid) == 0 &&
            !is_override(ev))
            return ev;
    return NULL;
}

/* ---- the store ----------------------------------------------------------- */

CcStore *
cc_store_new(const char *dir)
{
    CcStore *s = g_new0(CcStore, 1);
    s->dir = g_strdup(dir);
    s->calendars = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)icalcomponent_free);
    s->damaged = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    s->cut = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    return s;
}

void
cc_store_free(CcStore *s)
{
    if (!s)
        return;
    g_hash_table_unref(s->calendars);
    g_hash_table_unref(s->damaged);
    g_hash_table_unref(s->cut);
    g_free(s->dir);
    g_free(s);
}

const char *
cc_store_dir(CcStore *s)
{
    return s->dir;
}

char *
cc_store_path(CcStore *s, const char *calendar)
{
    char *name = g_strconcat(calendar, ".ics", NULL);
    char *p = g_build_filename(s->dir, name, NULL);
    g_free(name);
    return p;
}

gboolean
cc_store_id_valid(const char *id)
{
    if (!id || !*id || strlen(id) > 64)
        return FALSE;
    for (const char *p = id; *p; p++)
        if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_')
            return FALSE;
    return TRUE;
}

/* An iCalendar document as one VCALENDAR (the components of the others
 * moved into the first); NULL with an error. *damaged: lines libical could
 * not read, dropped from the result (it keeps them as X-LIC-ERROR). */
static icalcomponent *
parse(const char *text, const char *what, gboolean *damaged, GError **error)
{
    /* other clients write empty values (LOCATION:, X-…:), and an untitled
     * event's reminder an empty DESCRIPTION: without this libical flags
     * them as errors, which makes the whole file read-only (a setting of
     * the thread) */
    icalproperty_set_allow_empty_properties(true);
    icalcomponent *c = icalparser_parse_string(text);
    if (c && icalcomponent_isa(c) == ICAL_XROOT_COMPONENT) {
        icalcomponent *first = icalcomponent_get_first_component(c, ICAL_VCALENDAR_COMPONENT), *more;
        if (first) {
            icalcomponent_remove_component(c, first);
            while ((more = icalcomponent_get_first_component(c, ICAL_VCALENDAR_COMPONENT))) {
                icalcomponent *sub;
                while ((sub = icalcomponent_get_first_component(more, ICAL_ANY_COMPONENT))) {
                    icalcomponent_remove_component(more, sub);
                    icalcomponent_add_component(first, sub);
                }
                icalcomponent_remove_component(c, more);
                icalcomponent_free(more);
            }
            icalcomponent_free(c);
            c = first;
        }
    }
    if (!c || icalcomponent_isa(c) != ICAL_VCALENDAR_COMPONENT) {
        if (c)
            icalcomponent_free(c);
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_PARSE, _("%s: not an iCalendar file"), what);
        return NULL;
    }
    if (damaged)
        *damaged = icalcomponent_count_errors(c) > 0;
    icalcomponent_strip_errors(c);
    return c;
}

static icalcomponent *
empty_calendar(void)
{
    icalcomponent *c = icalcomponent_new(ICAL_VCALENDAR_COMPONENT);
    icalcomponent_add_property(c, icalproperty_new_version("2.0"));
    icalcomponent_add_property(c, icalproperty_new_prodid("-//Big WindowMaker//Clock and Calendar//EN"));
    return c;
}

gboolean
cc_store_load(CcStore *s, const char *calendar, GError **error)
{
    if (!cc_store_id_valid(calendar)) {
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: not a calendar name"), calendar);
        return FALSE;
    }
    char *path = cc_store_path(s, calendar), *text = NULL;
    gboolean damaged = FALSE;
    GError *e = NULL;
    icalcomponent *c;
    if (!g_file_get_contents(path, &text, NULL, &e)) {
        if (!g_error_matches(e, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_propagate_error(error, e);
            g_free(path);
            return FALSE;
        }
        g_clear_error(&e);
        c = empty_calendar();
    } else {
        c = parse(text, path, &damaged, error);
    }
    if (damaged)
        g_warning(_("%s: some lines could not be read; the calendar is read-only"), path);
    g_free(text);
    g_free(path);
    if (!c)
        return FALSE;
    g_hash_table_replace(s->calendars, g_strdup(calendar), c);
    if (damaged)
        g_hash_table_add(s->damaged, g_strdup(calendar));
    else
        g_hash_table_remove(s->damaged, calendar);
    return TRUE;
}

void
cc_store_load_all(CcStore *s)
{
    GDir *d = g_dir_open(s->dir, 0, NULL);
    if (!d)
        return;
    const char *name;
    while ((name = g_dir_read_name(d))) {
        if (!g_str_has_suffix(name, ".ics"))
            continue;
        char *id = g_strndup(name, strlen(name) - 4);
        GError *e = NULL;
        if (cc_store_id_valid(id) && !cc_store_load(s, id, &e)) {
            g_warning("%s", e->message);
            g_clear_error(&e);
        }
        g_free(id);
    }
    g_dir_close(d);
}

GPtrArray *
cc_store_calendars(CcStore *s)
{
    GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, s->calendars);
    while (g_hash_table_iter_next(&it, &id, NULL))
        g_ptr_array_add(ids, g_strdup(id));
    g_ptr_array_sort_values(ids, (GCompareFunc)g_strcmp0);
    return ids;
}

/* ---- writing ------------------------------------------------------------- */

static gboolean
save(CcStore *s, const char *calendar, icalcomponent *cal, GError **error)
{
    if (g_mkdir_with_parents(s->dir, 0700) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", s->dir, g_strerror(errno));
        return FALSE;
    }
    char *text = icalcomponent_as_ical_string_r(cal), *path = cc_store_path(s, calendar);
    gboolean ok = g_file_set_contents_full(path, text, -1,
                                           G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE, 0600, error);
    g_free(path);
    free(text);
    return ok;
}

int
cc_store_lock(CcStore *s, GError **error)
{
    if (g_mkdir_with_parents(s->dir, 0700) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", s->dir, g_strerror(errno));
        return -1;
    }
    char *path = g_build_filename(s->dir, ".lock", NULL);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    int err = errno;
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) {
        err = errno;
        close(fd);
        fd = -1;
    }
    if (fd < 0)
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(err), "%s: %s", path, g_strerror(err));
    g_free(path);
    return fd;
}

/* The calendar as its file holds it now; call with the writers' lock. A
 * file with lines libical could not read is not rewritten: they would be
 * lost. */
static icalcomponent *
calendar_for_change(CcStore *s, const char *calendar, GError **error)
{
    if (!cc_store_load(s, calendar, error))
        return NULL;
    if (g_hash_table_contains(s->damaged, calendar)) {
        char *path = cc_store_path(s, calendar);
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_READ_ONLY,
                    _("%s has lines this program cannot read; it is left unchanged"), path);
        g_free(path);
        return NULL;
    }
    return g_hash_table_lookup(s->calendars, calendar);
}

/* Adds the zone's VTIMEZONE once, so other programs read its TZID. */
static void
add_vtimezone(icalcomponent *cal, icaltimezone *z)
{
    if (!z || z == icaltimezone_get_utc_timezone())
        return;
    const char *tzid = icaltimezone_get_tzid(z);
    for (icalcomponent *t = icalcomponent_get_first_component(cal, ICAL_VTIMEZONE_COMPONENT); t;
         t = icalcomponent_get_next_component(cal, ICAL_VTIMEZONE_COMPONENT)) {
        icalproperty *p = icalcomponent_get_first_property(t, ICAL_TZID_PROPERTY);
        if (p && g_strcmp0(icalproperty_get_tzid(p), tzid) == 0)
            return;
    }
    icalcomponent *vtz = icaltimezone_get_component(z);
    if (vtz)
        icalcomponent_add_component(cal, icalcomponent_clone(vtz));
}

static void
remove_all(icalcomponent *c, icalproperty_kind kind)
{
    icalproperty *p;
    while ((p = icalcomponent_get_first_property(c, kind))) {
        icalcomponent_remove_property(c, p);
        icalproperty_free(p);
    }
}

static void
set_text(icalcomponent *c, icalproperty_kind kind, const char *v)
{
    remove_all(c, kind);
    if (!v || !*v)
        return;
    icalproperty *p = NULL;
    switch (kind) {
    case ICAL_SUMMARY_PROPERTY:
        p = icalproperty_new_summary(v);
        break;
    case ICAL_LOCATION_PROPERTY:
        p = icalproperty_new_location(v);
        break;
    case ICAL_DESCRIPTION_PROPERTY:
        p = icalproperty_new_description(v);
        break;
    case ICAL_URL_PROPERTY:
        p = icalproperty_new_url(v);
        break;
    default:
        return;
    }
    icalcomponent_add_property(c, p);
}

static icaltimetype
draft_time(GDateTime *t, gboolean all_day, icaltimezone *z)
{
    if (all_day) {
        icaltimetype d = icaltime_null_time();
        d.year = g_date_time_get_year(t), d.month = g_date_time_get_month(t), d.day = g_date_time_get_day_of_month(t);
        d.is_date = 1;
        return d;
    }
    if (!z) {
        icaltimetype like = icaltime_null_time();
        return from_local(t, like);
    }
    return icaltime_from_timet_with_zone(g_date_time_to_unix(t), 0, z);
}

/* The draft's fields on the component: times in the zone the event was
 * written in (a floating one stays floating; a new event, or one that was
 * all day, takes the local zone), texts, the rule (series only) and the
 * reminders. */
static void
apply_draft(icalcomponent *cal, icalcomponent *ev, const CcEvent *d, gboolean series)
{
    icaltimetype was = icalcomponent_get_dtstart(ev);
    if (icaltime_is_null_time(was))
        was = icalcomponent_get_recurrenceid(ev); /* a new override: as its series */
    gboolean timed = !icaltime_is_null_time(was) && !was.is_date;
    icaltimezone *z = NULL;
    if (!d->all_day)
        z = timed ? (icaltimezone *)was.zone : local_zone();
    /* a TZID with neither a VTIMEZONE nor a match in the system's zones:
     * read as floating here, but kept for the programs that know it */
    char *unknown_tzid = NULL;
    icalproperty *old_start = icalcomponent_get_first_property(ev, ICAL_DTSTART_PROPERTY);
    if (!old_start)
        old_start = icalcomponent_get_first_property(ev, ICAL_RECURRENCEID_PROPERTY);
    icalparameter *tzid = old_start ? icalproperty_get_first_parameter(old_start, ICAL_TZID_PARAMETER) : NULL;
    if (!d->all_day && timed && !z && tzid)
        unknown_tzid = g_strdup(icalparameter_get_tzid(tzid));
    add_vtimezone(cal, z);
    remove_all(ev, ICAL_DTSTART_PROPERTY);
    remove_all(ev, ICAL_DTEND_PROPERTY);
    remove_all(ev, ICAL_DURATION_PROPERTY);
    icaltimetype s = draft_time(d->start, d->all_day, z);
    icaltimetype e = draft_time(d->end ? d->end : d->start, d->all_day, z);
    if (d->all_day && icaltime_compare(e, s) <= 0) {
        e = s;
        icaltime_adjust(&e, 1, 0, 0, 0);
    }
    icalcomponent_set_dtstart(ev, s);
    icalcomponent_set_dtend(ev, e);
    if (unknown_tzid) {
        icalproperty_add_parameter(icalcomponent_get_first_property(ev, ICAL_DTSTART_PROPERTY),
                                   icalparameter_new_tzid(unknown_tzid));
        icalproperty_add_parameter(icalcomponent_get_first_property(ev, ICAL_DTEND_PROPERTY),
                                   icalparameter_new_tzid(unknown_tzid));
        g_free(unknown_tzid);
    }
    set_text(ev, ICAL_SUMMARY_PROPERTY, d->summary);
    set_text(ev, ICAL_LOCATION_PROPERTY, d->location);
    set_text(ev, ICAL_DESCRIPTION_PROPERTY, d->description);
    set_text(ev, ICAL_URL_PROPERTY, d->url);
    if (series) {
        remove_all(ev, ICAL_RRULE_PROPERTY);
        if (d->rrule && *d->rrule) {
            struct icalrecurrencetype *r = icalrecurrencetype_new_from_string(d->rrule);
            if (r) {
                icalcomponent_add_property(ev, icalproperty_new_rrule(r));
                icalrecurrencetype_unref(r);
            }
        }
    }
    GArray *had = g_array_new(FALSE, FALSE, sizeof(int));
    read_alarms(ev, had);
    gboolean same = had->len == d->alarms->len &&
                    (had->len == 0 || memcmp(had->data, d->alarms->data, had->len * sizeof(int)) == 0);
    g_array_unref(had);
    if (same)
        return;
    GPtrArray *gone = g_ptr_array_new();
    for (icalcomponent *a = icalcomponent_get_first_component(ev, ICAL_VALARM_COMPONENT); a;
         a = icalcomponent_get_next_component(ev, ICAL_VALARM_COMPONENT)) {
        int before;
        if (own_alarm(a, &before))
            g_ptr_array_add(gone, a);
    }
    for (guint i = 0; i < gone->len; i++) {
        icalcomponent_remove_component(ev, gone->pdata[i]);
        icalcomponent_free(gone->pdata[i]);
    }
    g_ptr_array_unref(gone);
    for (guint i = 0; i < d->alarms->len; i++) {
        struct icaltriggertype tr = icaltriggertype_from_seconds(-g_array_index(d->alarms, int, i));
        icalcomponent *al = icalcomponent_new(ICAL_VALARM_COMPONENT);
        icalcomponent_add_property(al, icalproperty_new_action(ICAL_ACTION_DISPLAY));
        icalcomponent_add_property(al, icalproperty_new_trigger(tr));
        icalcomponent_add_property(al, icalproperty_new_description(d->summary ? d->summary : ""));
        icalcomponent_add_component(ev, al);
    }
}

/* DTSTAMP, LAST-MODIFIED and SEQUENCE, as CalDAV servers and other
 * clients expect after a change. */
static void
touch(icalcomponent *ev, gboolean bump)
{
    icaltimetype now = icaltime_from_timet_with_zone(g_get_real_time() / G_USEC_PER_SEC, 0, icaltimezone_get_utc_timezone());
    remove_all(ev, ICAL_DTSTAMP_PROPERTY);
    remove_all(ev, ICAL_LASTMODIFIED_PROPERTY);
    icalcomponent_add_property(ev, icalproperty_new_dtstamp(now));
    icalcomponent_add_property(ev, icalproperty_new_lastmodified(now));
    if (bump) {
        icalproperty *p = icalcomponent_get_first_property(ev, ICAL_SEQUENCE_PROPERTY);
        int seq = p ? icalproperty_get_sequence(p) + 1 : 1;
        remove_all(ev, ICAL_SEQUENCE_PROPERTY);
        icalcomponent_add_property(ev, icalproperty_new_sequence(seq));
    }
}

static char *
new_uid(void)
{
    char *uuid = g_uuid_string_random(), *uid = g_strconcat(uuid, "@big-wm-clock-calendar", NULL);
    g_free(uuid);
    return uid;
}

char *
cc_store_add(CcStore *s, const char *calendar, const CcEvent *d, GError **error)
{
    g_autofd int lock = cc_store_lock(s, error);
    if (lock < 0)
        return NULL;
    icalcomponent *cal = calendar_for_change(s, calendar, error);
    if (!cal)
        return NULL;
    char *uid = new_uid();
    icalcomponent *ev = icalcomponent_new(ICAL_VEVENT_COMPONENT);
    icalcomponent_set_uid(ev, uid);
    apply_draft(cal, ev, d, TRUE);
    touch(ev, FALSE);
    icalcomponent_add_component(cal, ev);
    if (!save(s, calendar, cal, error)) {
        icalcomponent_remove_component(cal, ev);
        icalcomponent_free(ev);
        g_free(uid);
        return NULL;
    }
    return uid;
}

/* The TZID of the series' DTSTART on `p`, a time of one occurrence: with
 * none the time is floating, a time in every zone. */
static void
add_series_tzid(icalproperty *p, icalcomponent *master, icaltimetype t)
{
    icalproperty *start = icalcomponent_get_first_property(master, ICAL_DTSTART_PROPERTY);
    icalparameter *tzid = start ? icalproperty_get_first_parameter(start, ICAL_TZID_PARAMETER) : NULL;
    if (!t.is_date && tzid && !icalproperty_get_first_parameter(p, ICAL_TZID_PARAMETER))
        icalproperty_add_parameter(p, icalparameter_clone(tzid));
}

/* The RECURRENCE-ID of an occurrence, in the form of the series' DTSTART. */
static icaltimetype
occurrence_time(icalcomponent *master, const char *rid)
{
    icaltimetype st = icalcomponent_get_dtstart(master);
    if (st.is_date) {
        icaltimetype d = icaltime_null_time();
        if (sscanf(rid, "%4d%2d%2d", &d.year, &d.month, &d.day) == 3)
            d.is_date = 1;
        return d;
    }
    gint64 unix_s = g_ascii_strtoll(rid, NULL, 10);
    if (!st.zone) {
        GDateTime *l = g_date_time_new_from_unix_local(unix_s);
        icaltimetype like = icaltime_null_time();
        icaltimetype r = from_local(l, like);
        g_date_time_unref(l);
        return r;
    }
    return icaltime_from_timet_with_zone(unix_s, 0, st.zone);
}

static icalcomponent *
find_override(icalcomponent *cal, const char *uid, const char *rid)
{
    for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
         ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT)) {
        if (g_strcmp0(icalcomponent_get_uid(ev), uid) != 0 || !is_override(ev))
            continue;
        char *r = rid_of(icalcomponent_get_recurrenceid(ev));
        gboolean same = g_strcmp0(r, rid) == 0;
        g_free(r);
        if (same)
            return ev;
    }
    return NULL;
}

/* Saves, or puts the calendar back as it was. */
static gboolean
commit(CcStore *s, const char *calendar, icalcomponent *cal, icalcomponent *before, GError **error)
{
    if (save(s, calendar, cal, error)) {
        icalcomponent_free(before);
        return TRUE;
    }
    g_hash_table_replace(s->calendars, g_strdup(calendar), before);
    return FALSE;
}

static void
shift_time(icaltimetype *t, int days, int seconds)
{
    if (t->is_date)
        icaltime_adjust(t, days, 0, 0, 0);
    else
        icaltime_adjust(t, 0, 0, 0, seconds);
}

/* A change of the whole series made on one of its occurrences: the series
 * moves by as much as that occurrence did, its exceptions (overrides and
 * EXDATEs) with it. Returns the draft for the master. */
static CcEvent *
series_draft(icalcomponent *cal, icalcomponent *master, const CcEvent *old, const CcEvent *d)
{
    CcEvent *n = cc_event_copy(d);
    GDateTime *first = to_local(icalcomponent_get_dtstart(master));
    GTimeSpan length = g_date_time_difference(d->end ? d->end : d->start, d->start);
    g_date_time_unref(n->start);
    g_clear_pointer(&n->end, g_date_time_unref);
    if (old->all_day != d->all_day) {
        /* all day from then on, or at a time: the series' first day */
        n->start = d->all_day ? g_date_time_new_local(g_date_time_get_year(first), g_date_time_get_month(first),
                                                      g_date_time_get_day_of_month(first), 0, 0, 0)
                              : g_date_time_new_local(g_date_time_get_year(first), g_date_time_get_month(first),
                                                      g_date_time_get_day_of_month(first),
                                                      g_date_time_get_hour(d->start),
                                                      g_date_time_get_minute(d->start), 0);
        n->end = g_date_time_add(n->start, length);
        g_date_time_unref(first);
        return n;
    }
    GDate a, b;
    g_date_clear(&a, 1);
    g_date_clear(&b, 1);
    g_date_set_dmy(&a, g_date_time_get_day_of_month(old->start), g_date_time_get_month(old->start),
                   g_date_time_get_year(old->start));
    g_date_set_dmy(&b, g_date_time_get_day_of_month(d->start), g_date_time_get_month(d->start),
                   g_date_time_get_year(d->start));
    int days = g_date_days_between(&a, &b);
    int seconds = (int)(g_date_time_difference(d->start, old->start) / G_TIME_SPAN_SECOND);
    n->start = d->all_day ? g_date_time_add_days(first, days) : g_date_time_add_seconds(first, seconds);
    n->end = g_date_time_add(n->start, length);
    g_date_time_unref(first);
    if (days == 0 && seconds == 0)
        return n;
    const char *uid = icalcomponent_get_uid(master);
    for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
         ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT)) {
        if (ev == master || g_strcmp0(icalcomponent_get_uid(ev), uid) != 0)
            continue;
        icaltimetype rid = icalcomponent_get_recurrenceid(ev);
        if (icaltime_is_null_time(rid))
            continue;
        shift_time(&rid, days, seconds);
        /* in place, as the EXDATEs below: a TZID libical cannot resolve stays */
        icalproperty_set_recurrenceid(icalcomponent_get_first_property(ev, ICAL_RECURRENCEID_PROPERTY), rid);
    }
    for (icalproperty *p = icalcomponent_get_first_property(master, ICAL_EXDATE_PROPERTY); p;
         p = icalcomponent_get_next_property(master, ICAL_EXDATE_PROPERTY)) {
        icaltimetype x = icalproperty_get_exdate(p);
        shift_time(&x, days, seconds);
        icalproperty_set_exdate(p, x);
    }
    return n;
}

gboolean
cc_store_update(CcStore *s, const CcEvent *old, const CcEvent *d, CcScope scope, GError **error)
{
    g_autofd int lock = cc_store_lock(s, error);
    if (lock < 0)
        return FALSE;
    icalcomponent *cal = calendar_for_change(s, old->calendar, error);
    if (!cal)
        return FALSE;
    icalcomponent *before = icalcomponent_clone(cal);
    icalcomponent *master = find_master(cal, old->uid);
    CcEvent *whole = NULL;
    if (old->rid && scope == CC_SCOPE_ALL && master)
        d = whole = series_draft(cal, master, old, d);
    icalcomponent *target;
    if (old->rid && scope == CC_SCOPE_THIS) {
        target = find_override(cal, old->uid, old->rid);
        if (!target && master) {
            target = icalcomponent_new(ICAL_VEVENT_COMPONENT);
            icalcomponent_set_uid(target, old->uid);
            icaltimetype rid = occurrence_time(master, old->rid);
            icalcomponent_set_recurrenceid(target, rid);
            add_series_tzid(icalcomponent_get_first_property(target, ICAL_RECURRENCEID_PROPERTY), master, rid);
            icalcomponent_add_component(cal, target);
        }
    } else {
        target = master ? master : find_override(cal, old->uid, old->rid);
    }
    if (!target) {
        icalcomponent_free(before);
        cc_event_free(whole);
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: the event is gone"), old->uid);
        return FALSE;
    }
    apply_draft(cal, target, d, target == master);
    touch(target, TRUE);
    cc_event_free(whole);
    return commit(s, old->calendar, cal, before, error);
}

/* One occurrence out of its series: its override gone, an EXDATE added. */
static void
exclude_occurrence(icalcomponent *cal, icalcomponent *master, const CcEvent *e)
{
    icalcomponent *o = find_override(cal, e->uid, e->rid);
    if (o) {
        icalcomponent_remove_component(cal, o);
        icalcomponent_free(o);
    }
    icaltimetype t = occurrence_time(master, e->rid);
    icalproperty *x = icalproperty_new_exdate(t);
    add_series_tzid(x, master, t);
    icalcomponent_add_property(master, x);
    touch(master, TRUE);
}

gboolean
cc_store_remove(CcStore *s, const CcEvent *e, CcScope scope, GError **error)
{
    g_autofd int lock = cc_store_lock(s, error);
    if (lock < 0)
        return FALSE;
    icalcomponent *cal = calendar_for_change(s, e->calendar, error);
    if (!cal)
        return FALSE;
    icalcomponent *before = icalcomponent_clone(cal);
    icalcomponent *master = find_master(cal, e->uid);
    if (e->rid && scope == CC_SCOPE_THIS && master) {
        exclude_occurrence(cal, master, e);
    } else if (e->rid && scope == CC_SCOPE_THIS) {
        /* an occurrence without its series (an invitation to some of them) */
        icalcomponent *o = find_override(cal, e->uid, e->rid);
        if (!o) {
            icalcomponent_free(before);
            g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: the event is gone"), e->uid);
            return FALSE;
        }
        icalcomponent_remove_component(cal, o);
        icalcomponent_free(o);
    } else {
        /* the series and its overrides */
        GPtrArray *gone = g_ptr_array_new();
        for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
             ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT))
            if (g_strcmp0(icalcomponent_get_uid(ev), e->uid) == 0)
                g_ptr_array_add(gone, ev);
        if (gone->len == 0) {
            g_ptr_array_unref(gone);
            icalcomponent_free(before);
            g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: the event is gone"), e->uid);
            return FALSE;
        }
        for (guint i = 0; i < gone->len; i++) {
            icalcomponent_remove_component(cal, gone->pdata[i]);
            icalcomponent_free(gone->pdata[i]);
        }
        g_ptr_array_unref(gone);
    }
    return commit(s, e->calendar, cal, before, error);
}

static void
add_zone_of(icalparameter *p, void *data)
{
    icalcomponent **cals = data; /* from, to */
    const char *tzid = icalparameter_get_tzid(p);
    icaltimezone *z = tzid ? icalcomponent_get_timezone(cals[0], tzid) : NULL;
    if (z && !icalcomponent_get_timezone(cals[1], tzid))
        icalcomponent_add_component(cals[1], icalcomponent_clone(icaltimezone_get_component(z)));
}

gboolean
cc_store_move(CcStore *s, const CcEvent *old, const char *to, const CcEvent *d, CcScope scope, GError **error)
{
    g_autofd int lock = cc_store_lock(s, error);
    if (lock < 0)
        return FALSE;
    icalcomponent *dst = calendar_for_change(s, to, error);
    icalcomponent *src = dst ? calendar_for_change(s, old->calendar, error) : NULL;
    if (!src)
        return FALSE;
    icalcomponent *src_before = icalcomponent_clone(src), *dst_before = icalcomponent_clone(dst);
    icalcomponent *master = find_master(src, old->uid), *target = NULL;
    CcEvent *whole = NULL;
    if (old->rid && scope == CC_SCOPE_THIS && master) {
        /* the occurrence becomes an event of its own there */
        CcEvent *one = cc_event_copy(d);
        g_clear_pointer(&one->rrule, g_free);
        char *uid = new_uid();
        target = icalcomponent_new(ICAL_VEVENT_COMPONENT);
        icalcomponent_set_uid(target, uid);
        icalcomponent_add_component(dst, target);
        apply_draft(dst, target, one, TRUE);
        touch(target, FALSE);
        exclude_occurrence(src, master, old);
        cc_event_free(one);
        g_free(uid);
    } else {
        /* the series as it is (overrides, exceptions, what the editor does
         * not show), its zones with it, then the draft on it */
        if (old->rid && master)
            d = whole = series_draft(src, master, old, d);
        GPtrArray *moving = g_ptr_array_new();
        for (icalcomponent *ev = icalcomponent_get_first_component(src, ICAL_VEVENT_COMPONENT); ev;
             ev = icalcomponent_get_next_component(src, ICAL_VEVENT_COMPONENT))
            if (g_strcmp0(icalcomponent_get_uid(ev), old->uid) == 0)
                g_ptr_array_add(moving, ev);
        icalcomponent *cals[] = { src, dst };
        for (guint i = 0; i < moving->len; i++) {
            icalcomponent *ev = moving->pdata[i];
            icalcomponent_foreach_tzid(ev, add_zone_of, cals);
            icalcomponent_remove_component(src, ev);
            icalcomponent_add_component(dst, ev);
        }
        g_ptr_array_unref(moving);
        target = master ? master : find_override(dst, old->uid, old->rid);
        if (target) {
            apply_draft(dst, target, d, target == master);
            touch(target, TRUE);
        }
    }
    cc_event_free(whole);
    if (!target) {
        g_hash_table_replace(s->calendars, g_strdup(old->calendar), src_before);
        g_hash_table_replace(s->calendars, g_strdup(to), dst_before);
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: the event is gone"), old->uid);
        return FALSE;
    }
    /* there first: a failure in between leaves it in both, never in neither */
    if (!save(s, to, dst, error)) {
        g_hash_table_replace(s->calendars, g_strdup(old->calendar), src_before);
        g_hash_table_replace(s->calendars, g_strdup(to), dst_before);
        return FALSE;
    }
    if (!save(s, old->calendar, src, error)) {
        g_hash_table_replace(s->calendars, g_strdup(old->calendar), src_before);
        if (save(s, to, dst_before, NULL))
            g_hash_table_replace(s->calendars, g_strdup(to), dst_before);
        else
            icalcomponent_free(dst_before);
        return FALSE;
    }
    icalcomponent_free(src_before);
    icalcomponent_free(dst_before);
    return TRUE;
}

/* The uids a calendar holds. */
static GHashTable *
uids_of(icalcomponent *cal)
{
    GHashTable *u = g_hash_table_new(g_str_hash, g_str_equal);
    for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
         ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT))
        if (icalcomponent_get_uid(ev))
            g_hash_table_add(u, (gpointer)icalcomponent_get_uid(ev));
    return u;
}

/* Copies events of the .ics file at path into the calendar, with the zones
 * they name: those whose uid the calendar lacks, or, with `replace`, the
 * event of that uid in place of the calendar's. The count, or -1. */
static int
merge_file(CcStore *s, const char *calendar, const char *path, const char *replace, GError **error)
{
    char *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, error))
        return -1;
    gboolean damaged = FALSE;
    icalcomponent *in = parse(text, path, &damaged, error);
    g_free(text);
    if (!in)
        return -1;
    if (damaged)
        g_warning(_("%s: some lines could not be read and were left out"), path);
    g_autofd int lock = cc_store_lock(s, error);
    if (lock < 0)
        return -1;
    icalcomponent *cal = calendar_for_change(s, calendar, error);
    if (!cal) {
        icalcomponent_free(in);
        return -1;
    }
    icalcomponent *before = icalcomponent_clone(cal);
    GHashTable *have = uids_of(cal);
    GPtrArray *add = g_ptr_array_new();
    for (icalcomponent *ev = icalcomponent_get_first_component(in, ICAL_VEVENT_COMPONENT); ev;
         ev = icalcomponent_get_next_component(in, ICAL_VEVENT_COMPONENT)) {
        if (!icalcomponent_get_uid(ev)) {
            /* RFC 5545 requires one; a file from an old program may lack it */
            char *uid = new_uid();
            icalcomponent_set_uid(ev, uid);
            g_free(uid);
        }
        const char *uid = icalcomponent_get_uid(ev);
        if (replace ? g_str_equal(uid, replace) : !g_hash_table_contains(have, uid))
            g_ptr_array_add(add, ev);
    }
    g_hash_table_unref(have);
    if (replace && add->len) {
        GPtrArray *gone = g_ptr_array_new();
        for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
             ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT))
            if (g_strcmp0(icalcomponent_get_uid(ev), replace) == 0)
                g_ptr_array_add(gone, ev);
        for (guint i = 0; i < gone->len; i++) {
            icalcomponent_remove_component(cal, gone->pdata[i]);
            icalcomponent_free(gone->pdata[i]);
        }
        g_ptr_array_unref(gone);
        /* a change made now, for the servers and clients that compare them */
        for (guint i = 0; i < add->len; i++)
            touch(add->pdata[i], FALSE);
    }
    int n = 0;
    for (guint i = 0; i < add->len; i++) {
        icalcomponent_remove_component(in, add->pdata[i]);
        icalcomponent_add_component(cal, add->pdata[i]);
        n++;
    }
    g_ptr_array_unref(add);
    /* the zones the new events name */
    icalcomponent *tz;
    while ((tz = icalcomponent_get_first_component(in, ICAL_VTIMEZONE_COMPONENT))) {
        icalcomponent_remove_component(in, tz);
        icalproperty *p = icalcomponent_get_first_property(tz, ICAL_TZID_PROPERTY);
        gboolean known = FALSE;
        for (icalcomponent *t = icalcomponent_get_first_component(cal, ICAL_VTIMEZONE_COMPONENT); p && t;
             t = icalcomponent_get_next_component(cal, ICAL_VTIMEZONE_COMPONENT)) {
            icalproperty *q = icalcomponent_get_first_property(t, ICAL_TZID_PROPERTY);
            known = known || (q && g_strcmp0(icalproperty_get_tzid(q), icalproperty_get_tzid(p)) == 0);
        }
        if (known || !p || n == 0)
            icalcomponent_free(tz);
        else
            icalcomponent_add_component(cal, tz);
    }
    icalcomponent_free(in);
    if (n == 0) {
        icalcomponent_free(before);
        return 0;
    }
    /* the zones moved in after the events: resolve their TZIDs again */
    char *str = icalcomponent_as_ical_string_r(cal);
    icalcomponent *again = parse(str, calendar, NULL, NULL);
    free(str);
    if (again) {
        g_hash_table_replace(s->calendars, g_strdup(calendar), again);
        cal = again;
    }
    if (!commit(s, calendar, cal, before, error))
        return -1;
    return n;
}

int
cc_store_import(CcStore *s, const char *calendar, const char *path, GError **error)
{
    return merge_file(s, calendar, path, NULL, error);
}

gboolean
cc_store_take(CcStore *s, const char *calendar, const char *path, const char *uid, GError **error)
{
    int n = merge_file(s, calendar, path, uid, error);
    if (n == 0)
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: the event is gone"), uid);
    return n > 0;
}

/* The event as written: a series at its first occurrence. */
static CcEvent *
written_event(const char *calendar, icalcomponent *ev)
{
    icaltimetype start = icalcomponent_get_dtstart(ev);
    char *rid = is_override(ev) ? rid_of(icalcomponent_get_recurrenceid(ev)) : NULL;
    return make_event(calendar, ev, to_local(start), to_local(end_of(ev, start)), start.is_date, rid);
}

GPtrArray *
cc_store_series(CcStore *s, const char *calendar)
{
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)cc_event_free);
    icalcomponent *cal = g_hash_table_lookup(s->calendars, calendar);
    GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
    /* the series and single events, then occurrences kept without their series */
    for (int overrides = 0; cal && overrides < 2; overrides++) {
        for (icalcomponent *ev = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); ev;
             ev = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT)) {
            const char *uid = icalcomponent_get_uid(ev);
            if (!uid || is_override(ev) != overrides || g_hash_table_contains(seen, uid) ||
                icaltime_is_null_time(icalcomponent_get_dtstart(ev)))
                continue;
            g_hash_table_add(seen, (gpointer)uid);
            g_ptr_array_add(out, written_event(calendar, ev));
        }
    }
    g_hash_table_unref(seen);
    g_ptr_array_sort(out, by_start);
    return out;
}

gboolean
cc_store_replace(CcStore *s, const char *calendar, const char *ics, gsize length, gboolean durable, GError **error)
{
    if (!cc_store_id_valid(calendar)) {
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: not a calendar name"), calendar);
        return FALSE;
    }
    char *text = g_strndup(ics, length);
    gboolean damaged = FALSE;
    icalcomponent *c = parse(text, calendar, &damaged, error);
    g_free(text);
    if (!c)
        return FALSE;
    if (g_mkdir_with_parents(s->dir, 0700) != 0) {
        icalcomponent_free(c);
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", s->dir, g_strerror(errno));
        return FALSE;
    }
    char *path = cc_store_path(s, calendar);
    GFileSetContentsFlags flags = G_FILE_SET_CONTENTS_CONSISTENT | (durable ? G_FILE_SET_CONTENTS_DURABLE : 0);
    gboolean ok = g_file_set_contents_full(path, ics, length, flags, 0600, error);
    g_free(path);
    if (ok) {
        g_hash_table_replace(s->calendars, g_strdup(calendar), c);
        if (damaged)
            g_hash_table_add(s->damaged, g_strdup(calendar));
        else
            g_hash_table_remove(s->damaged, calendar);
    } else {
        icalcomponent_free(c);
    }
    return ok;
}

gboolean
cc_store_export(CcStore *s, const char *calendar, const char *path, GError **error)
{
    icalcomponent *cal = g_hash_table_lookup(s->calendars, calendar);
    if (!cal) {
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND, _("%s: no such calendar"), calendar);
        return FALSE;
    }
    char *text = icalcomponent_as_ical_string_r(cal);
    /* an export of data still on disk: atomic, not durable */
    gboolean ok = g_file_set_contents_full(path, text, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0644, error);
    free(text);
    return ok;
}

char *
cc_store_rule(CcStore *s, const CcEvent *e)
{
    icalcomponent *cal = g_hash_table_lookup(s->calendars, e->calendar);
    icalcomponent *m = cal ? find_master(cal, e->uid) : NULL;
    icalproperty *p = m ? icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY) : NULL;
    return p ? icalrecurrencetype_as_string_r(icalproperty_get_rrule(p)) : NULL;
}
