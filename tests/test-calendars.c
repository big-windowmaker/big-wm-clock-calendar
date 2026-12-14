/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <glib/gstdio.h>
#include <string.h>

#include "cc-calendars.h"

static void
test_round_trip(void)
{
    char *dir = g_dir_make_tmp("cc-calendars-XXXXXX", NULL);
    char *conf = g_build_filename(dir, "calendars.conf", NULL);
    char *ics = g_build_filename(dir, "loose.ics", NULL);
    g_assert_true(g_file_set_contents(conf,
                                      "[Calendar work]\nName=Trabalho\nColor=#112233\nVisible=false\n"
                                      "Kind=caldav\nUrl=https://dav.example/cal/\nUser=ana\nRefresh=30\n"
                                      "[Calendar ../escape]\nName=x\n"
                                      "[Calendar feriados]\nName=Feriados\nKind=subscription\nColor=red\n"
                                      "[Calendar outlook]\nName=Outlook\nKind=microsoft\n"
                                      "Url=https://graph.microsoft.com/v1.0/me/calendars/AAMk\nUser=sub-1\n"
                                      "AccountName=ana@outlook.com\n",
                                      -1, NULL));
    g_assert_true(g_file_set_contents(ics, "", -1, NULL));

    GPtrArray *list = cc_calendars_load(conf, dir, NULL);
    g_assert_nonnull(list);
    g_assert_cmpuint(list->len, ==, 4); /* "../escape" refused; loose.ics added */
    /* sorted by name: Feriados, loose, Outlook, Trabalho */
    g_assert_cmpstr(((CcCalendar *)list->pdata[0])->id, ==, "feriados");
    g_assert_cmpstr(((CcCalendar *)list->pdata[1])->id, ==, "loose");
    CcCalendar *w = cc_calendars_find(list, "work");
    g_assert_cmpstr(w->color, ==, "#112233");
    g_assert_false(w->visible);
    g_assert_cmpint(w->kind, ==, CC_KIND_CALDAV);
    g_assert_cmpstr(w->user, ==, "ana");
    g_assert_cmpint(w->refresh_minutes, ==, 30);
    CcCalendar *f = cc_calendars_find(list, "feriados");
    g_assert_cmpint(f->kind, ==, CC_KIND_SUBSCRIPTION);
    g_assert_true(f->color[0] == '#' && strlen(f->color) == 7); /* "red" refused: a palette color */
    CcCalendar *o = cc_calendars_find(list, "outlook");
    g_assert_cmpint(o->kind, ==, CC_KIND_MICROSOFT);
    g_assert_cmpstr(o->user, ==, "sub-1");
    g_assert_cmpstr(o->account_name, ==, "ana@outlook.com");
    g_assert_true(cc_calendar_read_only(o));
    g_assert_false(cc_calendars_visible("work", list));
    g_assert_true(cc_calendars_visible("loose", list));

    g_assert_true(cc_calendars_save(list, conf, NULL));
    GPtrArray *again = cc_calendars_load(conf, dir, NULL);
    g_assert_cmpuint(again->len, ==, list->len);
    for (guint i = 0; i < list->len; i++) {
        CcCalendar *a = list->pdata[i], *b = again->pdata[i];
        g_assert_cmpstr(a->id, ==, b->id);
        g_assert_cmpstr(a->name, ==, b->name);
        g_assert_cmpstr(a->color, ==, b->color);
        g_assert_cmpint(a->visible, ==, b->visible);
        g_assert_cmpint(a->kind, ==, b->kind);
        g_assert_cmpstr(a->url, ==, b->url);
        g_assert_cmpstr(a->user, ==, b->user);
        g_assert_cmpstr(a->account_name, ==, b->account_name);
    }

    char *id = cc_calendars_new_id(list, "Trabalho");
    g_assert_cmpstr(id, ==, "trabalho");
    g_free(id);
    id = cc_calendars_new_id(list, "Feriados");
    g_assert_cmpstr(id, ==, "feriados-2");
    g_free(id);
    id = cc_calendars_new_id(list, "Ação & Cia.");
    g_assert_cmpstr(id, ==, "acao-cia");
    g_free(id);
    id = cc_calendars_new_id(list, "★");
    g_assert_cmpstr(id, ==, "calendar");
    g_free(id);

    g_assert_true(g_file_set_contents(conf, "[Calendar work\n", -1, NULL));
    GError *err = NULL;
    g_assert_null(cc_calendars_load(conf, dir, &err));
    g_assert_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE);
    g_clear_error(&err);

    g_ptr_array_unref(again);
    g_ptr_array_unref(list);
    g_remove(ics);
    g_remove(conf);
    g_rmdir(dir);
    g_free(ics);
    g_free(conf);
    g_free(dir);
}

static void
test_empty(void)
{
    char *dir = g_dir_make_tmp("cc-calendars-XXXXXX", NULL);
    char *conf = g_build_filename(dir, "none.conf", NULL);
    GPtrArray *list = cc_calendars_load(conf, dir, NULL);
    g_assert_cmpuint(list->len, ==, 1);
    g_assert_cmpstr(((CcCalendar *)list->pdata[0])->id, ==, "personal");
    g_assert_cmpint(((CcCalendar *)list->pdata[0])->kind, ==, CC_KIND_LOCAL);
    g_ptr_array_unref(list);
    g_rmdir(dir);
    g_free(conf);
    g_free(dir);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/calendars/round-trip", test_round_trip);
    g_test_add_func("/calendars/empty", test_empty);
    return g_test_run();
}
