/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Occurrences and changes of iCalendar files. Expected times are computed by
 * hand in America/Sao_Paulo (UTC-3, no daylight saving since 2019) from
 * RFC 5545 and the US rule (daylight saving from the second Sunday of
 * March, 2026-03-08). */
#include <glib/gstdio.h>
#include <libical/ical.h>
#include <string.h>
#include <sys/stat.h>

#include "cc-store.h"

#define HEAD "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\n"
#define TAIL "END:VCALENDAR\r\n"

static char *
tmpdir(void)
{
    return g_dir_make_tmp("cc-store-XXXXXX", NULL);
}

static void
rmtree(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    const char *n;
    while (d && (n = g_dir_read_name(d))) {
        char *p = g_build_filename(dir, n, NULL);
        g_remove(p);
        g_free(p);
    }
    if (d)
        g_dir_close(d);
    g_rmdir(dir);
}

static CcStore *
store_with(const char *dir, const char *id, const char *ics)
{
    char *name = g_strconcat(id, ".ics", NULL);
    char *path = g_build_filename(dir, name, NULL);
    g_assert_true(g_file_set_contents(path, ics, -1, NULL));
    CcStore *s = cc_store_new(dir);
    cc_store_load_all(s);
    g_free(name);
    g_free(path);
    return s;
}

static GDateTime *
at(int y, int m, int d, int h, int min)
{
    return g_date_time_new_local(y, m, d, h, min, 0);
}

static GPtrArray *
events(CcStore *s, int y1, int m1, int d1, int y2, int m2, int d2)
{
    GDateTime *from = at(y1, m1, d1, 0, 0), *to = at(y2, m2, d2, 0, 0);
    GPtrArray *a = cc_store_events(s, from, to, NULL, NULL);
    g_date_time_unref(from);
    g_date_time_unref(to);
    return a;
}

static char *
file_text(const char *dir, const char *id)
{
    char *name = g_strconcat(id, ".ics", NULL), *path = g_build_filename(dir, name, NULL), *text = NULL;
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    g_free(name);
    g_free(path);
    return text;
}

/* "2026-03-05 11:00", the start in local time */
static char *
start_text(const CcEvent *e)
{
    return g_date_time_format(e->start, "%Y-%m-%d %H:%M");
}

static void
assert_starts(GPtrArray *a, const char *const *want)
{
    guint n = g_strv_length((char **)want);
    GString *got = g_string_new(NULL);
    for (guint i = 0; i < a->len; i++) {
        char *t = start_text(a->pdata[i]);
        g_string_append_printf(got, "%s%s", i ? ", " : "", t);
        g_free(t);
    }
    if (a->len != n)
        g_error("got %u occurrences (%s), want %u", a->len, got->str, n);
    for (guint i = 0; i < n; i++) {
        char *t = start_text(a->pdata[i]);
        if (g_strcmp0(t, want[i]) != 0)
            g_error("occurrence %u: got %s, want %s (all: %s)", i, t, want[i], got->str);
        g_free(t);
    }
    g_string_free(got, TRUE);
}

static void
test_zones(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "z",
                            HEAD "BEGIN:VEVENT\r\nUID:ny\r\nDTSTART;TZID=America/New_York:20260305T090000\r\n"
                                 "DTEND;TZID=America/New_York:20260305T100000\r\nRRULE:FREQ=WEEKLY;COUNT=3\r\n"
                                 "SUMMARY:NY\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-P1D\r\nEND:VALARM\r\n"
                                 "BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nEND:VALARM\r\n"
                                 "BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER;RELATED=END:PT0S\r\nEND:VALARM\r\n"
                                 "END:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:float\r\nDTSTART:20260311T150000\r\nSUMMARY:Floating\r\n"
                                 "END:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:utc\r\nDTSTART:20260312T180000Z\r\nDTEND:20260312T190000Z\r\n"
                                 "SUMMARY:UTC\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 3, 1, 2026, 4, 1);
    /* 09:00 EST = 14:00 UTC = 11:00 BRT; after 03-08, 09:00 EDT = 10:00 BRT */
    assert_starts(a, (const char *[]){ "2026-03-05 11:00", "2026-03-11 15:00", "2026-03-12 10:00",
                                       "2026-03-12 15:00", "2026-03-19 10:00", NULL });
    CcEvent *ny = a->pdata[0];
    g_assert_cmpint(g_date_time_difference(ny->end, ny->start), ==, G_TIME_SPAN_HOUR);
    g_assert_cmpstr(ny->rrule, ==, "FREQ=WEEKLY;COUNT=3");
    g_assert_nonnull(ny->rid);
    /* a day and 15 minutes before; the one tied to the end is not offered */
    g_assert_cmpuint(ny->alarms->len, ==, 2);
    g_assert_cmpint(g_array_index(ny->alarms, int, 0), ==, 86400);
    g_assert_cmpint(g_array_index(ny->alarms, int, 1), ==, 900);
    CcEvent *fl = a->pdata[1];
    g_assert_null(fl->rid);
    g_assert_true(g_date_time_equal(fl->start, fl->end)); /* no DTEND: an instant */
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

static void
test_all_day(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "d",
                            HEAD "BEGIN:VEVENT\r\nUID:xmas\r\nDTSTART;VALUE=DATE:20261225\r\nSUMMARY:Natal\r\n"
                                 "RRULE:FREQ=YEARLY\r\nEND:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:leap\r\nDTSTART;VALUE=DATE:20280229\r\n"
                                 "DTEND;VALUE=DATE:20280301\r\nRRULE:FREQ=YEARLY\r\nSUMMARY:Leap\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 25, 2026, 12, 26);
    g_assert_cmpuint(a->len, ==, 1);
    CcEvent *e = a->pdata[0];
    g_assert_true(e->all_day);
    g_assert_cmpstr(e->rid, ==, "20261225");
    GDateTime *next = at(2026, 12, 26, 0, 0);
    g_assert_true(g_date_time_equal(e->end, next)); /* a date with no DTEND lasts one day */
    g_date_time_unref(next);
    g_ptr_array_unref(a);
    a = events(s, 2026, 12, 26, 2026, 12, 27);
    g_assert_cmpuint(a->len, ==, 0);
    g_ptr_array_unref(a);
    /* the 29th of February only in leap years (RFC 5545: invalid dates are
     * ignored); Christmas each year */
    a = events(s, 2028, 1, 1, 2033, 1, 1);
    assert_starts(a, (const char *[]){ "2028-02-29 00:00", "2028-12-25 00:00", "2029-12-25 00:00",
                                       "2030-12-25 00:00", "2031-12-25 00:00", "2032-02-29 00:00",
                                       "2032-12-25 00:00", NULL });
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

static void
test_exceptions(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(
        dir, "x",
        HEAD "BEGIN:VEVENT\r\nUID:daily\r\nDTSTART;TZID=America/Sao_Paulo:20261207T090000\r\n"
             "DTEND;TZID=America/Sao_Paulo:20261207T093000\r\nRRULE:FREQ=DAILY;UNTIL=20261211T120000Z\r\n"
             "EXDATE;TZID=America/Sao_Paulo:20261208T090000\r\nSUMMARY:Daily\r\nEND:VEVENT\r\n"
             "BEGIN:VEVENT\r\nUID:daily\r\nRECURRENCE-ID;TZID=America/Sao_Paulo:20261209T090000\r\n"
             "DTSTART;TZID=America/Sao_Paulo:20261209T170000\r\nDTEND;TZID=America/Sao_Paulo:20261209T173000\r\n"
             "SUMMARY:Moved\r\nEND:VEVENT\r\n"
             "BEGIN:VEVENT\r\nUID:daily\r\nRECURRENCE-ID;TZID=America/Sao_Paulo:20261210T090000\r\n"
             "DTSTART;TZID=America/Sao_Paulo:20261210T090000\r\nSTATUS:CANCELLED\r\nEND:VEVENT\r\n"
             "BEGIN:VEVENT\r\nUID:night\r\nDTSTART;TZID=America/Sao_Paulo:20261212T230000\r\n"
             "DTEND;TZID=America/Sao_Paulo:20261213T010000\r\nSUMMARY:Night\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 7, 2026, 12, 12);
    /* 07, 08 excluded, 09 moved to 17:00, 10 cancelled, 11 (UNTIL 09:00 local) */
    assert_starts(a, (const char *[]){ "2026-12-07 09:00", "2026-12-09 17:00", "2026-12-11 09:00", NULL });
    g_assert_cmpstr(((CcEvent *)a->pdata[1])->summary, ==, "Moved");
    g_ptr_array_unref(a);
    /* across midnight: on both days */
    a = events(s, 2026, 12, 13, 2026, 12, 14);
    assert_starts(a, (const char *[]){ "2026-12-12 23:00", NULL });
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* A weekly three-day event is found by a window that starts on its second day. */
static void
test_running(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "r",
                            HEAD "BEGIN:VEVENT\r\nUID:trip\r\nDTSTART;VALUE=DATE:20261101\r\n"
                                 "DTEND;VALUE=DATE:20261104\r\nRRULE:FREQ=WEEKLY\r\nSUMMARY:Trip\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 7, 2026, 12, 8);
    assert_starts(a, (const char *[]){ "2026-12-06 00:00", NULL });
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: persisted format: what is written is read back the same, by a
 * new store from the file, and the file is private. */
static void
test_changes(void)
{
    char *dir = tmpdir();
    CcStore *s = cc_store_new(dir);
    CcEvent *d = cc_event_new();
    d->summary = g_strdup("Reunião, semanal; com \"aspas\"\nem duas linhas");
    d->location = g_strdup("Sala 2");
    d->url = g_strdup("https://meet.example/abc");
    d->start = at(2026, 12, 14, 15, 0);
    d->end = at(2026, 12, 14, 16, 0);
    d->rrule = g_strdup("FREQ=WEEKLY;COUNT=4");
    int alarms[] = { 600, 0, 86400 };
    g_array_append_vals(d->alarms, alarms, 3);
    GError *err = NULL;
    char *uid = cc_store_add(s, "local", d, &err);
    g_assert_no_error(err);
    g_assert_nonnull(uid);
    char *path = g_build_filename(dir, "local.ics", NULL);
    GStatBuf st;
    g_assert_cmpint(g_stat(path, &st), ==, 0);
    g_assert_cmpint(st.st_mode & 0777, ==, 0600);
    cc_store_free(s);

    s = cc_store_new(dir);
    cc_store_load_all(s);
    GPtrArray *a = events(s, 2026, 12, 1, 2027, 1, 31);
    assert_starts(a, (const char *[]){ "2026-12-14 15:00", "2026-12-21 15:00", "2026-12-28 15:00",
                                       "2027-01-04 15:00", NULL });
    CcEvent *e = a->pdata[1];
    g_assert_cmpstr(e->uid, ==, uid);
    g_assert_cmpstr(e->summary, ==, d->summary);
    g_assert_cmpstr(e->location, ==, "Sala 2");
    g_assert_cmpstr(e->url, ==, d->url);
    g_assert_cmpuint(e->alarms->len, ==, 3);
    for (int i = 0; i < 3; i++)
        g_assert_cmpint(g_array_index(e->alarms, int, i), ==, alarms[i]);

    /* this occurrence only: moved an hour, the others stay */
    CcEvent *moved = cc_event_copy(e);
    g_date_time_unref(moved->start), g_date_time_unref(moved->end);
    moved->start = at(2026, 12, 21, 16, 0);
    moved->end = at(2026, 12, 21, 17, 0);
    g_free(moved->summary);
    moved->summary = g_strdup("Só esta");
    g_assert_true(cc_store_update(s, e, moved, CC_SCOPE_THIS, &err));
    g_assert_no_error(err);
    CcEvent *third = cc_event_copy(a->pdata[2]);
    g_ptr_array_unref(a);
    /* and one removed */
    g_assert_true(cc_store_remove(s, third, CC_SCOPE_THIS, &err));
    g_assert_no_error(err);
    cc_store_free(s);

    s = cc_store_new(dir);
    cc_store_load_all(s);
    a = events(s, 2026, 12, 1, 2027, 1, 31);
    assert_starts(a, (const char *[]){ "2026-12-14 15:00", "2026-12-21 16:00", "2027-01-04 15:00", NULL });
    g_assert_cmpstr(((CcEvent *)a->pdata[1])->summary, ==, "Só esta");
    char *rule = cc_store_rule(s, a->pdata[1]);
    g_assert_cmpstr(rule, ==, "FREQ=WEEKLY;COUNT=4");
    g_free(rule);
    /* the whole series, with its override */
    g_assert_true(cc_store_remove(s, a->pdata[0], CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    g_ptr_array_unref(a);
    a = events(s, 2026, 12, 1, 2027, 1, 31);
    g_assert_cmpuint(a->len, ==, 0);
    g_ptr_array_unref(a);

    cc_event_free(third);
    cc_event_free(moved);
    cc_event_free(d);
    g_free(uid);
    g_free(path);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

static CcEvent *
moved_copy(const CcEvent *e, GDateTime *start, GDateTime *end)
{
    CcEvent *m = cc_event_copy(e);
    g_date_time_unref(m->start);
    g_date_time_unref(m->end);
    m->start = start;
    m->end = end;
    return m;
}

/* The whole series changed from a later occurrence: it moves by as much,
 * from its first occurrence, with its exceptions. */
static void
test_series_move(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(
        dir, "w",
        HEAD "BEGIN:VEVENT\r\nUID:weekly\r\nDTSTART;TZID=America/Sao_Paulo:20261204T150000\r\n"
             "DTEND;TZID=America/Sao_Paulo:20261204T160000\r\nRRULE:FREQ=WEEKLY\r\n"
             "EXDATE;TZID=America/Sao_Paulo:20261225T150000\r\nSUMMARY:Weekly\r\nEND:VEVENT\r\n"
             "BEGIN:VEVENT\r\nUID:weekly\r\nRECURRENCE-ID;TZID=America/Sao_Paulo:20261218T150000\r\n"
             "DTSTART;TZID=America/Sao_Paulo:20261218T170000\r\nDTEND;TZID=America/Sao_Paulo:20261218T180000\r\n"
             "SUMMARY:Moved\r\nEND:VEVENT\r\n"
             "BEGIN:VEVENT\r\nUID:birthday\r\nDTSTART;VALUE=DATE:20251211\r\nRRULE:FREQ=YEARLY\r\n"
             "SUMMARY:Birthday\r\nEND:VEVENT\r\n" TAIL);
    GError *err = NULL;
    GPtrArray *a = events(s, 2026, 12, 11, 2026, 12, 12);
    g_assert_cmpuint(a->len, ==, 2); /* the birthday (all day, first) and the 15:00 */
    CcEvent *m = moved_copy(a->pdata[1], at(2026, 12, 11, 16, 0), at(2026, 12, 11, 17, 0));
    g_assert_true(cc_store_update(s, a->pdata[1], m, CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    cc_event_free(m);
    GDateTime *d12 = at(2026, 12, 12, 0, 0), *d13 = at(2026, 12, 13, 0, 0);
    m = moved_copy(a->pdata[0], d12, d13);
    g_assert_true(cc_store_update(s, a->pdata[0], m, CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    cc_event_free(m);
    g_ptr_array_unref(a);
    cc_store_free(s);

    s = cc_store_new(dir);
    cc_store_load_all(s);
    a = events(s, 2026, 12, 1, 2027, 1, 9);
    /* 12-04 and 12-11 at 16:00; 12-18 keeps its own 17:00; 12-25 still
     * excluded; the birthday on the 12th */
    assert_starts(a, (const char *[]){ "2026-12-04 16:00", "2026-12-11 16:00", "2026-12-12 00:00",
                                       "2026-12-18 17:00", "2027-01-01 16:00", "2027-01-08 16:00", NULL });
    g_assert_cmpstr(((CcEvent *)a->pdata[3])->summary, ==, "Moved");
    g_ptr_array_unref(a);
    a = events(s, 2025, 1, 1, 2026, 1, 1);
    assert_starts(a, (const char *[]){ "2025-12-12 00:00", NULL });
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: persisted data: a series moved to another calendar keeps its
 * first occurrence, its overrides, its exceptions and what the editor does
 * not show; one occurrence moved leaves the rest of the series. */
static void
test_move(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(
        dir, "w",
        HEAD "BEGIN:VEVENT\r\nUID:weekly\r\nDTSTART;TZID=America/Sao_Paulo:20261204T150000\r\n"
             "DTEND;TZID=America/Sao_Paulo:20261204T160000\r\nRRULE:FREQ=WEEKLY;COUNT=6\r\n"
             "EXDATE;TZID=America/Sao_Paulo:20261225T150000\r\nCATEGORIES:Work\r\nSUMMARY:Weekly\r\nEND:VEVENT\r\n"
             "BEGIN:VEVENT\r\nUID:weekly\r\nRECURRENCE-ID;TZID=America/Sao_Paulo:20261218T150000\r\n"
             "DTSTART;TZID=America/Sao_Paulo:20261218T170000\r\nDTEND;TZID=America/Sao_Paulo:20261218T180000\r\n"
             "SUMMARY:Moved\r\nEND:VEVENT\r\n" TAIL);
    GError *err = NULL;
    /* one occurrence (01-08) to "other" */
    GPtrArray *a = events(s, 2027, 1, 8, 2027, 1, 9);
    g_assert_cmpuint(a->len, ==, 1);
    g_assert_true(cc_store_move(s, a->pdata[0], "other", a->pdata[0], CC_SCOPE_THIS, &err));
    g_assert_no_error(err);
    g_ptr_array_unref(a);
    /* the series from its second occurrence (12-11), nothing else changed */
    a = events(s, 2026, 12, 11, 2026, 12, 12);
    g_assert_true(cc_store_move(s, a->pdata[0], "other", a->pdata[0], CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    g_ptr_array_unref(a);
    cc_store_free(s);

    s = cc_store_new(dir);
    cc_store_load_all(s);
    a = events(s, 2026, 12, 1, 2027, 2, 1);
    assert_starts(a, (const char *[]){ "2026-12-04 15:00", "2026-12-11 15:00", "2026-12-18 17:00",
                                       "2027-01-01 15:00", "2027-01-08 15:00", NULL });
    for (guint i = 0; i < a->len; i++)
        g_assert_cmpstr(((CcEvent *)a->pdata[i])->calendar, ==, "other");
    g_assert_cmpstr(((CcEvent *)a->pdata[2])->summary, ==, "Moved");
    g_assert_null(((CcEvent *)a->pdata[4])->rid); /* an event of its own */
    g_ptr_array_unref(a);
    char *path = g_build_filename(dir, "other.ics", NULL), *text = NULL;
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    if (!g_strrstr(text, "CATEGORIES:Work"))
        g_error("the series lost a property:\n%s", text);
    g_free(text);
    g_free(path);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* A change of the whole series keeps the zone it was written in: 09:00 in
 * Berlin is 05:00 here in December (UTC+1) and 04:00 in July (UTC+2). */
static void
test_series_zone(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "b",
                            HEAD "BEGIN:VEVENT\r\nUID:berlin\r\nDTSTART;TZID=Europe/Berlin:20261204T090000\r\n"
                                 "DTEND;TZID=Europe/Berlin:20261204T100000\r\nRRULE:FREQ=WEEKLY\r\n"
                                 "SUMMARY:Call\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 11, 2026, 12, 12);
    g_assert_cmpuint(a->len, ==, 1);
    CcEvent *e = a->pdata[0];
    CcEvent *m = moved_copy(e, g_date_time_ref(e->start), g_date_time_ref(e->end));
    g_free(m->summary);
    m->summary = g_strdup("Weekly call");
    GError *err = NULL;
    g_assert_true(cc_store_update(s, e, m, CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    cc_event_free(m);
    g_ptr_array_unref(a);
    cc_store_free(s);

    s = cc_store_new(dir);
    cc_store_load_all(s);
    a = events(s, 2027, 7, 2, 2027, 7, 3);
    assert_starts(a, (const char *[]){ "2027-07-02 04:00", NULL });
    g_assert_cmpstr(((CcEvent *)a->pdata[0])->summary, ==, "Weekly call");
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: persisted data: an untitled event with a reminder and empty
 * values another client wrote leave the calendar writable. */
static void
test_empty_values(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "e",
                            HEAD "BEGIN:VEVENT\r\nUID:x\r\nDTSTART:20261215T100000Z\r\nLOCATION:\r\n"
                                 "X-OTHER:\r\nSUMMARY:X\r\nEND:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:y\r\nDTSTART:20261215T110000Z\r\nDTEND:\r\n"
                                 "RECURRENCE-ID:\r\nSUMMARY:Y\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 15, 2026, 12, 16);
    assert_starts(a, (const char *[]){ "2026-12-15 07:00", "2026-12-15 08:00", NULL });
    g_ptr_array_unref(a);
    for (int i = 0; i < 2; i++) {
        CcEvent *d = cc_event_new();
        d->summary = g_strdup("");
        d->start = at(2026, 12, 15, 12, 0);
        d->end = at(2026, 12, 15, 13, 0);
        int alarm = 900;
        g_array_append_val(d->alarms, alarm);
        GError *err = NULL;
        char *uid = cc_store_add(s, "e", d, &err);
        g_assert_no_error(err);
        g_free(uid);
        cc_event_free(d);
    }
    char *text = file_text(dir, "e");
    g_assert_nonnull(strstr(text, "X-OTHER:"));
    g_free(text);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: persisted data: lines libical cannot read are never written back
 * without them; the calendar stays readable and refuses changes. */
static void
test_unreadable_lines(void)
{
    char *dir = tmpdir();
    const char *ics = HEAD "BEGIN:VEVENT\r\nUID:a\r\nDTSTART:20261215T100000\r\nDTEND:garbage\r\n"
                           "SUMMARY:A\r\nEND:VEVENT\r\n" TAIL;
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*h.ics: some lines could not be read*");
    CcStore *s = store_with(dir, "h", ics);
    g_test_assert_expected_messages();
    GPtrArray *a = events(s, 2026, 12, 15, 2026, 12, 16);
    g_assert_cmpuint(a->len, ==, 1);
    g_ptr_array_unref(a);
    CcEvent *d = cc_event_new();
    d->summary = g_strdup("B");
    d->start = at(2026, 12, 15, 12, 0);
    GError *err = NULL;
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*h.ics: some lines could not be read*");
    g_assert_null(cc_store_add(s, "h", d, &err));
    g_test_assert_expected_messages();
    g_assert_error(err, CC_STORE_ERROR, CC_STORE_ERROR_READ_ONLY);
    g_clear_error(&err);
    cc_event_free(d);
    char *path = g_build_filename(dir, "h.ics", NULL), *text = NULL;
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, ics);
    g_free(text);
    g_free(path);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: security refusal: a small downloaded file cannot ask for millions
 * of occurrences: a rule by the second is its first occurrence, and one
 * query stops at 20000. */
static void
test_occurrence_limit(void)
{
    char *dir = tmpdir();
    GString *ics = g_string_new(HEAD);
    for (int i = 0; i < 20; i++)
        g_string_append_printf(ics, "BEGIN:VEVENT\r\nUID:s%d\r\nDTSTART:20261215T100000Z\r\n"
                                    "RRULE:FREQ=SECONDLY\r\nEND:VEVENT\r\n", i);
    for (int i = 0; i < 30; i++)
        g_string_append_printf(ics, "BEGIN:VEVENT\r\nUID:m%d\r\nDTSTART:20261215T100000Z\r\n"
                                    "RRULE:FREQ=MINUTELY\r\nEND:VEVENT\r\n", i);
    g_string_append(ics, TAIL);
    CcStore *s = store_with(dir, "flood", ics->str);
    GPtrArray *a = events(s, 2026, 12, 15, 2026, 12, 23);
    g_assert_cmpuint(a->len, ==, 20000);
    g_ptr_array_unref(a);
    /* the 20 by the second, alone in the hour before the others start */
    GDateTime *from = g_date_time_new_utc(2026, 12, 15, 10, 0, 0), *to = g_date_time_new_utc(2026, 12, 15, 10, 0, 30);
    a = cc_store_events(s, from, to, NULL, NULL);
    guint seconds = 0;
    for (guint i = 0; i < a->len; i++)
        seconds += ((CcEvent *)a->pdata[i])->uid[0] == 's';
    g_assert_cmpuint(seconds, ==, 20);
    g_ptr_array_unref(a);
    g_date_time_unref(from);
    g_date_time_unref(to);
    g_string_free(ics, TRUE);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: persisted data: a file of several VCALENDARs keeps all their
 * events after a change. */
static void
test_several_calendars(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "two",
                            HEAD "BEGIN:VEVENT\r\nUID:a\r\nDTSTART:20261215T100000\r\nSUMMARY:A\r\nEND:VEVENT\r\n" TAIL
                            HEAD "BEGIN:VEVENT\r\nUID:b\r\nDTSTART:20261215T110000\r\nSUMMARY:B\r\nEND:VEVENT\r\n" TAIL);
    CcEvent *d = cc_event_new();
    d->summary = g_strdup("C");
    d->start = at(2026, 12, 15, 12, 0);
    GError *err = NULL;
    char *uid = cc_store_add(s, "two", d, &err);
    g_assert_no_error(err);
    g_free(uid);
    cc_event_free(d);
    cc_store_free(s);
    s = cc_store_new(dir);
    cc_store_load_all(s);
    GPtrArray *a = events(s, 2026, 12, 15, 2026, 12, 16);
    assert_starts(a, (const char *[]){ "2026-12-15 10:00", "2026-12-15 11:00", "2026-12-15 12:00", NULL });
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: recovery: a damaged file is refused and keeps its contents. */
static void
test_damaged(void)
{
    char *dir = tmpdir();
    /* a name the calendar list refuses is no calendar here either */
    char *odd = g_build_filename(dir, "Família.ics", NULL);
    g_assert_true(g_file_set_contents(odd, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nEND:VCALENDAR\r\n", -1, NULL));
    g_free(odd);
    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*bad.ics: not an iCalendar file");
    CcStore *s = store_with(dir, "bad", "this is not iCalendar\n");
    g_test_assert_expected_messages();
    GPtrArray *ids = cc_store_calendars(s);
    g_assert_cmpuint(ids->len, ==, 0);
    g_ptr_array_unref(ids);
    GError *err = NULL;
    g_assert_false(cc_store_load(s, "bad", &err));
    g_assert_error(err, CC_STORE_ERROR, CC_STORE_ERROR_PARSE);
    g_clear_error(&err);
    g_assert_false(cc_store_load(s, "../escape", &err));
    g_clear_error(&err);
    char *path = g_build_filename(dir, "bad.ics", NULL), *text = NULL;
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "this is not iCalendar\n");
    g_free(text);
    g_free(path);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

static void
test_import(void)
{
    char *dir = tmpdir(), *src = g_build_filename(dir, "in.ics.txt", NULL);
    g_assert_true(g_file_set_contents(src,
                                      HEAD "BEGIN:VEVENT\r\nUID:a\r\nDTSTART;TZID=Europe/Lisbon:20261215T100000\r\n"
                                           "SUMMARY:A\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:b\r\n"
                                           "DTSTART;VALUE=DATE:20261216\r\nSUMMARY:B\r\nEND:VEVENT\r\n"
                                           "BEGIN:VEVENT\r\nDTSTART:20261216T090000\r\nSUMMARY:No UID\r\n"
                                           "END:VEVENT\r\n" TAIL,
                                      -1, NULL));
    CcStore *s = cc_store_new(dir);
    GError *err = NULL;
    /* the event without a UID gets one (RFC 5545 requires it) */
    g_assert_cmpint(cc_store_import(s, "local", src, &err), ==, 3);
    g_assert_no_error(err);
    GPtrArray *a = events(s, 2026, 12, 15, 2026, 12, 17);
    /* 10:00 in Lisbon (UTC+0 in December) is 07:00 here */
    assert_starts(a, (const char *[]){ "2026-12-15 07:00", "2026-12-16 00:00", "2026-12-16 09:00", NULL });
    g_assert_nonnull(((CcEvent *)a->pdata[2])->uid);
    g_ptr_array_unref(a);
    /* the ones with a UID are there already; a new UID each time for the other */
    g_assert_cmpint(cc_store_import(s, "local", src, &err), ==, 1);
    g_assert_no_error(err);
    a = events(s, 2026, 12, 15, 2026, 12, 17);
    g_assert_cmpuint(a->len, ==, 4);
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(src);
    g_free(dir);
}

/* Guards: persisted data: a change starts from the file, not from an older
 * copy in memory, so another writer's change survives (the sync, a second
 * window). */
static void
test_two_writers(void)
{
    char *dir = tmpdir();
    CcStore *one = store_with(dir, "w", HEAD "BEGIN:VEVENT\r\nUID:a\r\nDTSTART:20261215T100000\r\n"
                                            "SUMMARY:A\r\nEND:VEVENT\r\n" TAIL);
    CcStore *two = cc_store_new(dir);
    cc_store_load_all(two);
    CcEvent *d = cc_event_new();
    d->summary = g_strdup("B");
    d->start = at(2026, 12, 15, 12, 0);
    d->end = at(2026, 12, 15, 13, 0);
    GError *err = NULL;
    char *uid = cc_store_add(two, "w", d, &err);
    g_assert_no_error(err);
    g_free(uid);
    g_free(d->summary);
    d->summary = g_strdup("C");
    uid = cc_store_add(one, "w", d, &err);
    g_assert_no_error(err);
    g_free(uid);
    cc_event_free(d);
    CcStore *fresh = cc_store_new(dir);
    cc_store_load_all(fresh);
    GPtrArray *a = events(fresh, 2026, 12, 15, 2026, 12, 16);
    g_assert_cmpuint(a->len, ==, 3);
    g_ptr_array_unref(a);
    cc_store_free(fresh);
    cc_store_free(two);
    cc_store_free(one);
    rmtree(dir);
    g_free(dir);
}

static guint
count_uid(GPtrArray *a, const char *uid)
{
    guint n = 0;
    for (guint k = 0; k < a->len; k++)
        n += g_str_equal(((CcEvent *)a->pdata[k])->uid, uid);
    return n;
}

/* Guards: regression: a calendar whose rules ask for too many steps or
 * fill the window cannot hide the occurrences of another one, whatever
 * order the ids hash in. */
static void
test_fair_budget(void)
{
    for (int i = 0; i < 4; i++) {
        char *dir = tmpdir(), *id = g_strdup_printf("d%d", i);
        /* each series walks MAX_STEPS from 2020 and never reaches the window */
        GString *steps = g_string_new(HEAD);
        for (int j = 0; j < 3; j++)
            g_string_append_printf(steps, "BEGIN:VEVENT\r\nUID:f%d\r\nDTSTART:20200101T000000Z\r\n"
                                          "RRULE:FREQ=MINUTELY;COUNT=90000000\r\nEND:VEVENT\r\n", j);
        g_string_append(steps, "BEGIN:VEVENT\r\nUID:late\r\nDTSTART:20261216T100000Z\r\n"
                               "RRULE:FREQ=DAILY\r\nEND:VEVENT\r\n" TAIL);
        g_autofree char *path = g_build_filename(dir, "steps.ics", NULL);
        g_assert_true(g_file_set_contents(path, steps->str, -1, NULL));
        g_string_free(steps, TRUE);
        /* three series of a minute each fill the window past the cap */
        GString *many = g_string_new(HEAD);
        for (int j = 0; j < 3; j++)
            g_string_append_printf(many, "BEGIN:VEVENT\r\nUID:m%d\r\nDTSTART:20261201T000000Z\r\n"
                                         "RRULE:FREQ=MINUTELY\r\nEND:VEVENT\r\n", j);
        g_string_append(many, TAIL);
        g_free(path);
        path = g_build_filename(dir, "many.ics", NULL);
        g_assert_true(g_file_set_contents(path, many->str, -1, NULL));
        g_string_free(many, TRUE);
        g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_MESSAGE, "* too many occurrences*");
        g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_MESSAGE, "* too many occurrences*");
        CcStore *s = store_with(dir, id,
                                HEAD "BEGIN:VEVENT\r\nUID:daily\r\nDTSTART:20261201T120000Z\r\n"
                                     "RRULE:FREQ=DAILY\r\nEND:VEVENT\r\n" TAIL);
        GDateTime *from = at(2026, 12, 15, 0, 0), *to = at(2026, 12, 23, 0, 0);
        GPtrArray *a = cc_store_events(s, from, to, NULL, NULL);
        g_test_assert_expected_messages();
        g_assert_cmpuint(count_uid(a, "daily"), ==, 8);
        /* a series after the budget is spent keeps its first occurrence */
        g_assert_cmpuint(count_uid(a, "late"), ==, 1);
        g_ptr_array_unref(a);
        g_date_time_unref(from);
        g_date_time_unref(to);
        cc_store_free(s);
        rmtree(dir);
        g_free(dir);
        g_free(id);
    }
}

/* Rules by the hour and the minute every few of them keep their phase from
 * DTSTART far from it, across a daylight saving change too; the oracle
 * counts the intervals of elapsed time from DTSTART one by one, as
 * libical's walk from DTSTART does. */
static void
test_interval_phase(void)
{
    static const struct {
        const char *dtstart, *rule;
        int start[5], window[3];
        GTimeSpan step;
    } rows[] = {
        { "DTSTART:20261201T010000Z", "FREQ=HOURLY;INTERVAL=5", { 2026, 12, 1, 1, 0 }, { 2026, 12, 20 },
          5 * G_TIME_SPAN_HOUR },
        { "DTSTART:20261201T010000Z", "FREQ=MINUTELY;INTERVAL=90", { 2026, 12, 1, 1, 0 }, { 2026, 12, 20 },
          90 * G_TIME_SPAN_MINUTE },
        { "DTSTART:20261201T010000Z", "FREQ=HOURLY;INTERVAL=7", { 2026, 12, 1, 1, 0 }, { 2026, 12, 20 },
          7 * G_TIME_SPAN_HOUR },
        { "DTSTART;TZID=America/New_York:20260301T013000", "FREQ=HOURLY;INTERVAL=5", { 2026, 3, 1, 6, 30 },
          { 2026, 3, 20 }, 5 * G_TIME_SPAN_HOUR },
        { "DTSTART;TZID=America/New_York:20260301T013000", "FREQ=HOURLY;INTERVAL=2", { 2026, 3, 1, 6, 30 },
          { 2026, 3, 20 }, 2 * G_TIME_SPAN_HOUR },
        /* far from DTSTART: more intervals than one series may walk */
        { "DTSTART:20251201T000000Z", "FREQ=MINUTELY;INTERVAL=5", { 2025, 12, 1, 0, 0 }, { 2026, 12, 14 },
          5 * G_TIME_SPAN_MINUTE },
        { "DTSTART;TZID=America/New_York:20160101T013000", "FREQ=HOURLY;INTERVAL=2", { 2016, 1, 1, 6, 30 },
          { 2026, 12, 14 }, 2 * G_TIME_SPAN_HOUR },
    };
    for (guint i = 0; i < G_N_ELEMENTS(rows); i++) {
        char *dir = tmpdir();
        char *ics = g_strdup_printf(HEAD "BEGIN:VEVENT\r\nUID:p\r\n%s\r\nRRULE:%s\r\nEND:VEVENT\r\n" TAIL,
                                    rows[i].dtstart, rows[i].rule);
        CcStore *s = store_with(dir, "p", ics);
        const int *w = rows[i].window, *st = rows[i].start;
        GDateTime *from = at(w[0], w[1], w[2], 0, 0), *to = g_date_time_add_days(from, 1);
        GPtrArray *a = cc_store_events(s, from, to, NULL, NULL);
        GPtrArray *want = g_ptr_array_new_with_free_func(g_free);
        GDateTime *t = g_date_time_new_utc(st[0], st[1], st[2], st[3], st[4], 0);
        while (g_date_time_compare(t, to) < 0) {
            if (g_date_time_compare(t, from) >= 0) {
                GDateTime *l = g_date_time_to_local(t);
                g_ptr_array_add(want, g_date_time_format(l, "%Y-%m-%d %H:%M"));
                g_date_time_unref(l);
            }
            GDateTime *next = g_date_time_add(t, rows[i].step);
            g_date_time_unref(t);
            t = next;
        }
        g_date_time_unref(t);
        g_ptr_array_add(want, NULL);
        assert_starts(a, (const char *const *)want->pdata);
        g_ptr_array_unref(want);
        g_ptr_array_unref(a);
        g_date_time_unref(from);
        g_date_time_unref(to);
        cc_store_free(s);
        g_free(ics);
        rmtree(dir);
        g_free(dir);
    }
}

/* A local UNTIL (a date, or a time without Z, which feeds write) ends a
 * sub-daily interval rule where libical's own walk from DTSTART ends it. */
static void
test_local_until(void)
{
    static const char *const rows[][2] = {
        { "America/New_York", "FREQ=HOURLY;INTERVAL=5;UNTIL=20260321" },
        { "America/Los_Angeles", "FREQ=HOURLY;INTERVAL=2;UNTIL=20260321" },
        { "Asia/Tokyo", "FREQ=HOURLY;INTERVAL=2;UNTIL=20260321T050000" },
    };
    for (guint i = 0; i < G_N_ELEMENTS(rows); i++) {
        char *dir = tmpdir();
        char *ics = g_strdup_printf(HEAD "BEGIN:VEVENT\r\nUID:u\r\nDTSTART;TZID=%s:20260301T013000\r\n"
                                         "RRULE:%s\r\nEND:VEVENT\r\n" TAIL,
                                    rows[i][0], rows[i][1]);
        CcStore *s = store_with(dir, "u", ics);
        GPtrArray *a = events(s, 2026, 3, 19, 2026, 3, 24);
        icaltimezone *z = icaltimezone_get_builtin_timezone(rows[i][0]);
        icaltimetype start = icaltime_from_string("20260301T013000");
        start = icaltime_set_timezone(&start, z);
        struct icalrecurrencetype *rule = icalrecurrencetype_new_from_string(rows[i][1]);
        icalrecur_iterator *it = icalrecur_iterator_new(rule, start);
        GDateTime *from = at(2026, 3, 19, 0, 0), *to = at(2026, 3, 24, 0, 0);
        GPtrArray *want = g_ptr_array_new_with_free_func(g_free);
        for (icaltimetype o = icalrecur_iterator_next(it); !icaltime_is_null_time(o); o = icalrecur_iterator_next(it)) {
            o.zone = z;
            GDateTime *l = g_date_time_new_from_unix_local(icaltime_as_timet_with_zone(o, z));
            gboolean before = g_date_time_compare(l, from) < 0, after = g_date_time_compare(l, to) >= 0;
            if (!before && !after)
                g_ptr_array_add(want, g_date_time_format(l, "%Y-%m-%d %H:%M"));
            g_date_time_unref(l);
            if (after)
                break;
        }
        g_ptr_array_add(want, NULL);
        g_assert_cmpuint(want->len, >, 1);
        assert_starts(a, (const char *const *)want->pdata);
        g_ptr_array_unref(want);
        g_date_time_unref(from);
        g_date_time_unref(to);
        icalrecur_iterator_free(it);
        icalrecurrencetype_unref(rule);
        g_ptr_array_unref(a);
        cc_store_free(s);
        g_free(ics);
        rmtree(dir);
        g_free(dir);
    }
}

/* Guards: persisted data: one occurrence out of a zoned series names the
 * zone, so every program skips the same instant. */
static void
test_exdate_zone(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "b",
                            HEAD "BEGIN:VEVENT\r\nUID:berlin\r\nDTSTART;TZID=Europe/Berlin:20261204T090000\r\n"
                                 "DTEND;TZID=Europe/Berlin:20261204T100000\r\nRRULE:FREQ=WEEKLY\r\n"
                                 "SUMMARY:Call\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 18, 2026, 12, 19);
    g_assert_cmpuint(a->len, ==, 1);
    GError *err = NULL;
    g_assert_true(cc_store_remove(s, a->pdata[0], CC_SCOPE_THIS, &err));
    g_assert_no_error(err);
    g_ptr_array_unref(a);
    char *text = file_text(dir, "b");
    g_assert_nonnull(strstr(text, "EXDATE;TZID=Europe/Berlin:20261218T090000"));
    g_free(text);
    a = events(s, 2026, 12, 11, 2026, 12, 26);
    assert_starts(a, (const char *[]){ "2026-12-11 05:00", "2026-12-25 05:00", NULL });
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: persisted data: an edit keeps the reminders the editor does not
 * offer (by email, at a set time, before the end), and changes only its own. */
static void
test_foreign_alarms(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "r",
                            HEAD "BEGIN:VEVENT\r\nUID:r\r\nDTSTART:20261215T100000Z\r\nDTEND:20261215T110000Z\r\n"
                                 "SUMMARY:Old\r\n"
                                 "BEGIN:VALARM\r\nACTION:EMAIL\r\nTRIGGER:-PT1H\r\nSUMMARY:s\r\nDESCRIPTION:d\r\n"
                                 "ATTENDEE:mailto:ana@example.org\r\nEND:VALARM\r\n"
                                 "BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER;VALUE=DATE-TIME:20261214T120000Z\r\n"
                                 "DESCRIPTION:d\r\nEND:VALARM\r\n"
                                 "BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER;RELATED=END:-PT5M\r\nDESCRIPTION:d\r\n"
                                 "END:VALARM\r\n"
                                 "BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nDESCRIPTION:d\r\nEND:VALARM\r\n"
                                 "END:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 15, 2026, 12, 16);
    CcEvent *e = a->pdata[0];
    g_assert_cmpuint(e->alarms->len, ==, 1);
    CcEvent *m = moved_copy(e, g_date_time_ref(e->start), g_date_time_ref(e->end));
    g_free(m->summary);
    m->summary = g_strdup("New");
    GError *err = NULL;
    g_assert_true(cc_store_update(s, e, m, CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    char *text = file_text(dir, "r");
    g_assert_nonnull(strstr(text, "ACTION:EMAIL"));
    g_assert_nonnull(strstr(text, "TRIGGER;VALUE=DATE-TIME:20261214T120000Z"));
    g_assert_nonnull(strstr(text, "TRIGGER;RELATED=END:-PT5M"));
    g_assert_nonnull(strstr(text, "TRIGGER:-PT15M"));
    g_free(text);
    g_ptr_array_unref(a);
    cc_event_free(m);

    a = events(s, 2026, 12, 15, 2026, 12, 16);
    e = a->pdata[0];
    m = moved_copy(e, g_date_time_ref(e->start), g_date_time_ref(e->end));
    g_array_index(m->alarms, int, 0) = 1800;
    g_assert_true(cc_store_update(s, e, m, CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    text = file_text(dir, "r");
    g_assert_nonnull(strstr(text, "ACTION:EMAIL"));
    g_assert_nonnull(strstr(text, "TRIGGER;VALUE=DATE-TIME:20261214T120000Z"));
    g_assert_nonnull(strstr(text, "TRIGGER;RELATED=END:-PT5M"));
    g_assert_nonnull(strstr(text, "TRIGGER:-PT1800S"));
    g_assert_null(strstr(text, "TRIGGER:-PT15M"));
    g_free(text);
    g_ptr_array_unref(a);
    cc_event_free(m);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

/* Guards: persisted data: deleting one occurrence of an invitation to two
 * (overrides without their series) keeps the other. */
static void
test_lone_overrides(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "i",
                            HEAD "BEGIN:VEVENT\r\nUID:inv\r\nRECURRENCE-ID:20261215T100000Z\r\n"
                                 "DTSTART:20261215T100000Z\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:inv\r\nRECURRENCE-ID:20261222T100000Z\r\n"
                                 "DTSTART:20261222T100000Z\r\nSUMMARY:Two\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 15, 2026, 12, 16);
    g_assert_cmpuint(a->len, ==, 1);
    GError *err = NULL;
    g_assert_true(cc_store_remove(s, a->pdata[0], CC_SCOPE_THIS, &err));
    g_assert_no_error(err);
    g_ptr_array_unref(a);
    a = events(s, 2026, 12, 1, 2027, 1, 1);
    g_assert_cmpuint(a->len, ==, 1);
    g_assert_cmpstr(((CcEvent *)a->pdata[0])->summary, ==, "Two");
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

static void
assert_series(CcStore *s, const char *calendar, const char *const *want)
{
    GPtrArray *a = cc_store_series(s, calendar);
    for (guint i = 0; i < a->len || want[i]; i++) {
        g_assert_nonnull(want[i]);
        g_assert_cmpuint(i, <, a->len);
        const CcEvent *e = a->pdata[i];
        char *got = g_strdup_printf("%s %s", e->uid, e->summary);
        g_assert_cmpstr(got, ==, want[i]);
        g_free(got);
    }
    g_ptr_array_unref(a);
}

/* Guards: persisted data: a change the server replaced, taken back, replaces
 * the whole series with its overrides and nothing else. */
static void
test_take(void)
{
    char *dir = tmpdir(), *kept = g_build_filename(dir, "kept.ics.txt", NULL);
    CcStore *s = store_with(dir, "c",
                            HEAD "BEGIN:VEVENT\r\nUID:s\r\nDTSTART:20261214T100000Z\r\nRRULE:FREQ=WEEKLY\r\n"
                                 "SUMMARY:Server\r\nEND:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:s\r\nRECURRENCE-ID:20261221T100000Z\r\n"
                                 "DTSTART:20261221T150000Z\r\nSUMMARY:Moved\r\nEND:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:x\r\nDTSTART:20261215T100000Z\r\nSUMMARY:X server\r\n"
                                 "END:VEVENT\r\n"
                                 "BEGIN:VEVENT\r\nUID:inv\r\nRECURRENCE-ID:20261216T100000Z\r\n"
                                 "DTSTART:20261216T100000Z\r\nSUMMARY:Invited\r\nEND:VEVENT\r\n" TAIL);
    /* one per uid, a series at its first occurrence, by start */
    assert_series(s, "c", (const char *const[]){ "s Server", "x X server", "inv Invited", NULL });
    g_assert_true(g_file_set_contents(kept,
                                      HEAD "BEGIN:VEVENT\r\nUID:s\r\nDTSTART:20261214T110000Z\r\n"
                                           "RRULE:FREQ=WEEKLY\r\nSUMMARY:Mine\r\nEND:VEVENT\r\n"
                                           "BEGIN:VEVENT\r\nUID:x\r\nDTSTART:20261215T100000Z\r\n"
                                           "SUMMARY:X mine\r\nEND:VEVENT\r\n" TAIL,
                                      -1, NULL));
    GError *err = NULL;
    g_assert_true(cc_store_take(s, "c", kept, "s", &err));
    g_assert_no_error(err);
    /* the server's override went with its series; x stays the server's */
    GPtrArray *a = events(s, 2026, 12, 21, 2026, 12, 22);
    g_assert_cmpuint(a->len, ==, 1);
    g_assert_cmpstr(((CcEvent *)a->pdata[0])->summary, ==, "Mine");
    g_ptr_array_unref(a);
    g_assert_false(cc_store_take(s, "c", kept, "gone", &err));
    g_assert_error(err, CC_STORE_ERROR, CC_STORE_ERROR_NOT_FOUND);
    g_clear_error(&err);
    cc_store_free(s);
    /* on disk */
    s = cc_store_new(dir);
    g_assert_true(cc_store_load(s, "c", NULL));
    assert_series(s, "c", (const char *const[]){ "s Mine", "x X server", "inv Invited", NULL });
    cc_store_free(s);
    g_remove(kept);
    rmtree(dir);
    g_free(kept);
    g_free(dir);
}

/* Guards: persisted data: a TZID this machine does not know stays on the
 * event after an edit, for the programs that do. */
static void
test_unknown_zone(void)
{
    char *dir = tmpdir();
    CcStore *s = store_with(dir, "z",
                            HEAD "BEGIN:VEVENT\r\nUID:z\r\nDTSTART;TZID=Customized Time Zone:20261214T100000\r\n"
                                 "DTEND;TZID=Customized Time Zone:20261214T110000\r\nRRULE:FREQ=WEEKLY\r\n"
                                 "SUMMARY:Old\r\nEND:VEVENT\r\n" TAIL);
    GPtrArray *a = events(s, 2026, 12, 14, 2026, 12, 15);
    g_assert_cmpuint(a->len, ==, 1);
    CcEvent *e = a->pdata[0];
    CcEvent *m = moved_copy(e, g_date_time_ref(e->start), g_date_time_ref(e->end));
    g_free(m->summary);
    m->summary = g_strdup("New");
    GError *err = NULL;
    g_assert_true(cc_store_update(s, e, m, CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    char *text = file_text(dir, "z");
    g_assert_nonnull(strstr(text, "DTSTART;TZID=Customized Time Zone:20261214T100000"));
    g_assert_nonnull(strstr(text, "DTEND;TZID=Customized Time Zone:20261214T110000"));
    g_free(text);
    cc_event_free(m);
    g_ptr_array_unref(a);

    /* one occurrence changed: its override names the zone too */
    a = events(s, 2026, 12, 21, 2026, 12, 22);
    e = a->pdata[0];
    m = moved_copy(e, g_date_time_ref(e->start), g_date_time_ref(e->end));
    g_free(m->summary);
    m->summary = g_strdup("One");
    g_assert_true(cc_store_update(s, e, m, CC_SCOPE_THIS, &err));
    g_assert_no_error(err);
    text = file_text(dir, "z");
    g_assert_nonnull(strstr(text, "RECURRENCE-ID;TZID=Customized Time Zone:20261221T100000"));
    g_assert_nonnull(strstr(text, "DTSTART;TZID=Customized Time Zone:20261221T100000"));
    g_free(text);
    cc_event_free(m);
    g_ptr_array_unref(a);

    /* the whole series an hour later: the override's moves with it */
    a = events(s, 2026, 12, 14, 2026, 12, 15);
    e = a->pdata[0];
    m = moved_copy(e, g_date_time_add_hours(e->start, 1), g_date_time_add_hours(e->end, 1));
    g_assert_true(cc_store_update(s, e, m, CC_SCOPE_ALL, &err));
    g_assert_no_error(err);
    text = file_text(dir, "z");
    g_assert_nonnull(strstr(text, "RECURRENCE-ID;TZID=Customized Time Zone:20261221T110000"));
    g_free(text);
    cc_event_free(m);
    g_ptr_array_unref(a);
    cc_store_free(s);
    rmtree(dir);
    g_free(dir);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/store/zones", test_zones);
    g_test_add_func("/store/all-day", test_all_day);
    g_test_add_func("/store/exceptions", test_exceptions);
    g_test_add_func("/store/running", test_running);
    g_test_add_func("/store/changes", test_changes);
    g_test_add_func("/store/series-move", test_series_move);
    g_test_add_func("/store/move", test_move);
    g_test_add_func("/store/series-zone", test_series_zone);
    g_test_add_func("/store/unreadable-lines", test_unreadable_lines);
    g_test_add_func("/store/occurrence-limit", test_occurrence_limit);
    g_test_add_func("/store/several-calendars", test_several_calendars);
    g_test_add_func("/store/damaged", test_damaged);
    g_test_add_func("/store/import", test_import);
    g_test_add_func("/store/take", test_take);
    g_test_add_func("/store/two-writers", test_two_writers);
    g_test_add_func("/store/fair-budget", test_fair_budget);
    g_test_add_func("/store/interval-phase", test_interval_phase);
    g_test_add_func("/store/local-until", test_local_until);
    g_test_add_func("/store/exdate-zone", test_exdate_zone);
    g_test_add_func("/store/foreign-alarms", test_foreign_alarms);
    g_test_add_func("/store/lone-overrides", test_lone_overrides);
    g_test_add_func("/store/unknown-zone", test_unknown_zone);
    g_test_add_func("/store/empty-values", test_empty_values);
    return g_test_run();
}
