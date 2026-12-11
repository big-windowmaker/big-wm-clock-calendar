/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the face shows and which reminders are due, at Friday 2026-12-11
 * 14:32 (TZ=America/Sao_Paulo, set by meson); expected values by hand. */
#include <glib/gstdio.h>

#include "cc-agenda.h"
#include "cc-settings.h"

static GDateTime *
at(int day, int hour, int minute)
{
    return g_date_time_new_local(2026, 12, day, hour, minute, 0);
}

static CcEvent *
event(const char *uid, int h1, int m1, int h2, int m2, const int *alarms)
{
    CcEvent *e = cc_event_new();
    e->uid = g_strdup(uid);
    e->summary = g_strdup(uid);
    e->start = at(11, h1, m1);
    e->end = at(11, h2, m2);
    for (; alarms && *alarms >= 0; alarms++)
        g_array_append_val(e->alarms, *alarms);
    return e;
}

static CcEvent *
all_day_event(const char *uid)
{
    CcEvent *e = cc_event_new();
    e->uid = g_strdup(uid);
    e->all_day = TRUE;
    e->start = at(11, 0, 0);
    e->end = at(12, 0, 0);
    return e;
}

/* Sorted as cc_store_events returns them: by start, all-day first. */
static GPtrArray *
day(void)
{
    static const int c_alarms[] = { 600, -1 }, b_alarms[] = { 300, -1 }, e_alarms[] = { 900, 86400, -1 },
                     f_alarms[] = { 0, -1 };
    GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)cc_event_free);
    g_ptr_array_add(a, all_day_event("A"));
    g_ptr_array_add(a, event("B", 9, 0, 10, 0, b_alarms));
    g_ptr_array_add(a, event("C", 14, 0, 15, 0, c_alarms));
    g_ptr_array_add(a, event("D", 14, 30, 14, 45, NULL));
    g_ptr_array_add(a, event("E", 16, 0, 17, 0, e_alarms));
    g_ptr_array_add(a, event("F", 18, 0, 18, 30, f_alarms));
    return a;
}

static void
test_focus(void)
{
    static const struct {
        int hour, minute;
        const char *focus;
        int more;
    } rows[] = {
        { 14, 32, "D", 2 }, /* C and D run: D started last; E and F to come */
        { 11, 0, "C", 3 },  /* nothing runs: the next, then D, E, F */
        { 15, 30, "E", 1 },
        { 23, 0, "A", 0 },  /* all over: the all-day event */
    };
    GPtrArray *events = day();
    for (guint i = 0; i < G_N_ELEMENTS(rows); i++) {
        GDateTime *now = at(11, rows[i].hour, rows[i].minute);
        int more = -1;
        const CcEvent *f = cc_agenda_focus(events, now, &more);
        g_assert_nonnull(f);
        g_assert_cmpstr(f->uid, ==, rows[i].focus);
        g_assert_cmpint(more, ==, rows[i].more);
        g_date_time_unref(now);
    }
    g_ptr_array_unref(events);

    GPtrArray *empty = g_ptr_array_new();
    GDateTime *now = at(11, 14, 32);
    int more = -1;
    g_assert_null(cc_agenda_focus(empty, now, &more));
    g_assert_cmpint(more, ==, 0);
    g_ptr_array_unref(empty);
    g_date_time_unref(now);
}

static void
test_alarms(void)
{
    GPtrArray *events = day();
    static const int g_alarms[] = { 0, -1 };
    g_ptr_array_add(events, event("G", 14, 32, 14, 32, g_alarms)); /* a moment: due as it starts */
    GDateTime *now = at(11, 14, 32);
    GArray *due = cc_agenda_alarms_due(events, now);
    /* B is over; C at 13:50 (runs till 15:00); E a day before (yesterday
     * 16:00, inside the last day); G at 14:32; E's 15:45 and F's 18:00 later */
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < due->len; i++) {
        CcAlarm *a = &g_array_index(due, CcAlarm, i);
        g_hash_table_add(seen, g_strdup_printf("%s#%d", a->event->uid, a->offset));
    }
    g_assert_cmpuint(g_hash_table_size(seen), ==, 3);
    g_assert_true(g_hash_table_contains(seen, "C#600"));
    g_assert_true(g_hash_table_contains(seen, "E#86400"));
    g_assert_true(g_hash_table_contains(seen, "G#0"));

    GDateTime *quarter_to_four = at(11, 15, 45);
    g_assert_cmpint(cc_agenda_next_trigger(events, now), ==, g_date_time_to_unix(quarter_to_four));

    CcAlarm c = g_array_index(due, CcAlarm, 0);
    char *key = cc_alarm_key(&c);
    char *expected = g_strdup_printf("%s#%d@%" G_GINT64_FORMAT, c.event->uid, c.offset, c.trigger);
    g_assert_cmpstr(key, ==, expected);
    g_free(expected);
    g_free(key);

    /* the next day: E's day-before reminder of yesterday is past the window */
    GDateTime *tomorrow = at(12, 16, 1);
    GArray *later = cc_agenda_alarms_due(events, tomorrow);
    g_assert_cmpuint(later->len, ==, 0);
    g_array_unref(later);

    g_date_time_unref(tomorrow);
    g_date_time_unref(quarter_to_four);
    g_hash_table_unref(seen);
    g_array_unref(due);
    g_date_time_unref(now);
    g_ptr_array_unref(events);
}

static void
test_settings(void)
{
    char *dir = g_dir_make_tmp("cc-settings-XXXXXX", NULL);
    char *path = g_build_filename(dir, "sub", "clock-calendar.conf", NULL);
    CcSettings s;
    g_assert_true(cc_settings_load(&s, path, NULL)); /* missing: defaults */
    g_assert_cmpint(s.layout, ==, CC_LAYOUT_CLOCK);
    g_assert_true(s.h24); /* LC_ALL=C.UTF-8: %H:%M:%S */
    g_assert_false(s.seconds);
    g_assert_cmpint(s.hover_ms, ==, 600);

    CcSettings w = { .layout = CC_LAYOUT_AGENDA, .h24 = FALSE, .seconds = TRUE, .discreet = TRUE, .hover_ms = 250 };
    g_assert_true(cc_settings_save(&w, path, NULL));
    GStatBuf st;
    g_assert_cmpint(g_stat(path, &st), ==, 0);
    g_assert_cmpint(st.st_mode & 0777, ==, 0600);
    g_assert_true(cc_settings_load(&s, path, NULL));
    g_assert_cmpmem(&s, sizeof s, &w, sizeof w);

    g_assert_true(g_file_set_contents(path, "[Clock\nLayout=agenda\n", -1, NULL));
    GError *err = NULL;
    g_assert_false(cc_settings_load(&s, path, &err));
    g_assert_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE);
    g_assert_cmpint(s.layout, ==, CC_LAYOUT_CLOCK);
    g_clear_error(&err);

    g_remove(path);
    char *sub = g_path_get_dirname(path);
    g_rmdir(sub);
    g_rmdir(dir);
    g_free(sub);
    g_free(path);
    g_free(dir);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/agenda/focus", test_focus);
    g_test_add_func("/agenda/alarms", test_alarms);
    g_test_add_func("/settings/round-trip", test_settings);
    return g_test_run();
}
