/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The editor's repetitions and typed times. TZ=America/Sao_Paulo (UTC-3):
 * the end of a local day, 23:59:59, is 02:59:59 UTC the next day. */
#include "cc-rule.h"

static void
test_rules(void)
{
    static const struct {
        const char *in;
        CcRepeat repeat;
        CcRepeatEnd end;
        int count, y, m, d;
        const char *out; /* rebuilt, timed event */
    } rows[] = {
        { NULL, CC_REPEAT_NONE, CC_END_NEVER, 0, 0, 0, 0, NULL },
        { "FREQ=DAILY", CC_REPEAT_DAILY, CC_END_NEVER, 0, 0, 0, 0, "FREQ=DAILY" },
        { "FREQ=WEEKLY;INTERVAL=1", CC_REPEAT_WEEKLY, CC_END_NEVER, 0, 0, 0, 0, "FREQ=WEEKLY" },
        { "FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR", CC_REPEAT_WEEKDAYS, CC_END_NEVER, 0, 0, 0, 0,
          "FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR" },
        { "FREQ=MONTHLY;COUNT=4", CC_REPEAT_MONTHLY, CC_END_COUNT, 4, 0, 0, 0, "FREQ=MONTHLY;COUNT=4" },
        { "FREQ=YEARLY;UNTIL=20301225", CC_REPEAT_YEARLY, CC_END_UNTIL, 0, 2030, 12, 25,
          "FREQ=YEARLY;UNTIL=20301226T025959Z" },
        /* 01:00 UTC is still the 11th in Sao Paulo (22:00 on the 10th) */
        { "FREQ=DAILY;UNTIL=20261211T010000Z", CC_REPEAT_DAILY, CC_END_UNTIL, 0, 2026, 12, 10,
          "FREQ=DAILY;UNTIL=20261211T025959Z" },
        { "FREQ=WEEKLY;INTERVAL=2", CC_REPEAT_CUSTOM, CC_END_NEVER, 0, 0, 0, 0, NULL },
        { "FREQ=WEEKLY;BYDAY=SA,SU", CC_REPEAT_CUSTOM, CC_END_NEVER, 0, 0, 0, 0, NULL },
        { "FREQ=MONTHLY;BYMONTHDAY=-1", CC_REPEAT_CUSTOM, CC_END_NEVER, 0, 0, 0, 0, NULL },
        { "FREQ=DAILY;COUNT=0", CC_REPEAT_CUSTOM, CC_END_NEVER, 0, 0, 0, 0, NULL },
        { "garbage", CC_REPEAT_CUSTOM, CC_END_NEVER, 0, 0, 0, 0, NULL },
    };
    for (guint i = 0; i < G_N_ELEMENTS(rows); i++) {
        CcRule r;
        cc_rule_parse(rows[i].in, &r);
        g_assert_cmpint(r.repeat, ==, rows[i].repeat);
        g_assert_cmpint(r.end, ==, rows[i].end);
        if (rows[i].end == CC_END_COUNT)
            g_assert_cmpint(r.count, ==, rows[i].count);
        if (rows[i].end == CC_END_UNTIL) {
            g_assert_cmpint(g_date_get_year(&r.until), ==, rows[i].y);
            g_assert_cmpint(g_date_get_month(&r.until), ==, rows[i].m);
            g_assert_cmpint(g_date_get_day(&r.until), ==, rows[i].d);
        }
        char *out = cc_rule_build(&r, FALSE);
        g_assert_cmpstr(out, ==, rows[i].out);
        g_free(out);
    }
    CcRule r;
    cc_rule_parse("FREQ=YEARLY;UNTIL=20301225", &r);
    char *out = cc_rule_build(&r, TRUE);
    g_assert_cmpstr(out, ==, "FREQ=YEARLY;UNTIL=20301225");
    g_free(out);
}

static void
test_times(void)
{
    static const struct {
        const char *in;
        int h, m; /* -1: refused */
    } rows[] = {
        { "9", 9, 0 },       { "09:30", 9, 30 }, { "930", 9, 30 },     { "2105", 21, 5 },  { "9h30", 9, 30 },
        { "9h", 9, 0 },      { " 7:05 ", 7, 5 }, { "9:30 pm", 21, 30 }, { "9pm", 21, 0 },  { "12am", 0, 0 },
        { "12 pm", 12, 0 },  { "0:00", 0, 0 },   { "23:59", 23, 59 },  { "24:00", -1, 0 }, { "9:60", -1, 0 },
        { "13pm", -1, 0 },   { "", -1, 0 },      { "abc", -1, 0 },     { "9:5", -1, 0 },   { "12345", -1, 0 },
        { "9:30 xx", -1, 0 }, { "0am", -1, 0 },
    };
    for (guint i = 0; i < G_N_ELEMENTS(rows); i++) {
        int h = -7, m = -7;
        gboolean ok = cc_parse_time(rows[i].in, &h, &m);
        if (rows[i].h < 0) {
            if (ok)
                g_error("\"%s\": accepted as %d:%02d", rows[i].in, h, m);
            continue;
        }
        if (!ok || h != rows[i].h || m != rows[i].m)
            g_error("\"%s\": got %s %d:%02d, want %d:%02d", rows[i].in, ok ? "" : "refused", h, m, rows[i].h,
                    rows[i].m);
    }
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/rule/rules", test_rules);
    g_test_add_func("/rule/times", test_times);
    return g_test_run();
}
