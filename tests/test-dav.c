/* SPDX-License-Identifier: GPL-2.0-or-later */
/* WebDAV multistatus replies (RFC 4918 14.16) as CalDAV servers send them,
 * and replies that are not one. */
#include "cc-dav.h"

#define MS(body) "<?xml version=\"1.0\"?>\n<d:multistatus xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\">" body "</d:multistatus>"

static void
test_replies(void)
{
    /* RFC 4791 7.9 example shape: a multiget reply, CDATA and an entity */
    const char *multiget = MS("<d:response><d:href>/cal/a.ics</d:href><d:propstat><d:prop>"
                              "<d:getetag>&quot;1-a&quot;</d:getetag>"
                              "<c:calendar-data><![CDATA[BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n]]></c:calendar-data>"
                              "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
                              "<d:response><d:href>/cal/gone.ics</d:href>"
                              "<d:status>HTTP/1.1 404 Not Found</d:status></d:response>");
    GError *err = NULL;
    GPtrArray *a = cc_dav_parse(multiget, -1, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(a->len, ==, 2);
    CcDavResponse *r = a->pdata[0];
    g_assert_cmpstr(r->href, ==, "/cal/a.ics");
    g_assert_cmpstr(cc_dav_prop(r, "getetag"), ==, "\"1-a\"");
    g_assert_cmpstr(cc_dav_prop(r, "calendar-data"), ==, "BEGIN:VCALENDAR\r\nEND:VCALENDAR");
    g_assert_false(((CcDavResponse *)a->pdata[0])->gone);
    g_assert_true(((CcDavResponse *)a->pdata[1])->gone);
    g_ptr_array_unref(a);

    /* a calendar home: the home, an event calendar, a task list; a 404
     * propstat names properties the server lacks */
    const char *home = MS("<d:response><d:href>/home/</d:href><d:propstat><d:prop>"
                          "<d:resourcetype><d:collection/></d:resourcetype></d:prop>"
                          "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"
                          "<d:response><d:href>/home/work/</d:href><d:propstat><d:prop>"
                          "<d:resourcetype><d:collection/><c:calendar/></d:resourcetype>"
                          "<d:displayname>Work</d:displayname>"
                          "<c:supported-calendar-component-set><c:comp name=\"VEVENT\"/><c:comp name=\"VTODO\"/>"
                          "</c:supported-calendar-component-set></d:prop>"
                          "<d:status>HTTP/1.1 200 OK</d:status></d:propstat><d:propstat><d:prop>"
                          "<x:calendar-color xmlns:x=\"http://apple.com/ns/ical/\"/></d:prop>"
                          "<d:status>HTTP/1.1 404 Not Found</d:status></d:propstat></d:response>"
                          "<d:response><d:href>/home/tasks/</d:href><d:propstat><d:prop>"
                          "<d:resourcetype><d:collection/><c:calendar/></d:resourcetype>"
                          "<c:supported-calendar-component-set><c:comp name=\"VTODO\"/>"
                          "</c:supported-calendar-component-set></d:prop>"
                          "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>");
    a = cc_dav_parse(home, -1, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(a->len, ==, 3);
    r = a->pdata[0];
    g_assert_true(r->collection);
    g_assert_false(r->calendar);
    r = a->pdata[1];
    g_assert_true(r->calendar && r->events);
    g_assert_cmpstr(cc_dav_prop(r, "displayname"), ==, "Work");
    g_assert_null(cc_dav_prop(r, "calendar-color"));
    r = a->pdata[2];
    g_assert_true(r->calendar);
    g_assert_false(r->events);
    g_ptr_array_unref(a);

    /* another prefix, a default namespace, an href-valued property */
    const char *principal = "<multistatus xmlns=\"DAV:\"><response><href>/</href><propstat><prop>"
                            "<current-user-principal><href>/principals/ana/</href></current-user-principal>"
                            "<C:calendar-home-set xmlns:C=\"urn:ietf:params:xml:ns:caldav\">"
                            "<href>/home/ana/</href></C:calendar-home-set>"
                            "</prop><status>HTTP/1.1 200 OK</status></propstat></response></multistatus>";
    a = cc_dav_parse(principal, -1, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(a->len, ==, 1);
    g_assert_cmpstr(cc_dav_prop(a->pdata[0], "current-user-principal"), ==, "/principals/ana/");
    g_assert_cmpstr(cc_dav_prop(a->pdata[0], "calendar-home-set"), ==, "/home/ana/");
    g_ptr_array_unref(a);

    /* a calendar that names no components takes every kind */
    a = cc_dav_parse(MS("<d:response><d:href>/c/</d:href><d:propstat><d:prop><d:resourcetype><c:calendar/>"
                        "</d:resourcetype></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>"),
                     -1, &err);
    g_assert_no_error(err);
    g_assert_true(((CcDavResponse *)a->pdata[0])->events);
    g_ptr_array_unref(a);
}

/* Guards: security refusal: replies that are not multistatus documents. */
static void
test_refused(void)
{
    static const char *const bad[] = {
        "",
        "not xml at all",
        "<d:multistatus xmlns:d=\"DAV:\"><d:response><d:href>/a</d:href>",
        "<d:multistatus xmlns:d=\"DAV:\"><d:response></d:multistatus>",
        "<d:multistatus xmlns:d=\"DAV:\"><d:response><d:href>\xff\xfe</d:href></d:response></d:multistatus>",
        "<!DOCTYPE x [<!ENTITY e \"boom\">]><x>&e;</x>",
        /* a 207 whose root is no multistatus would read as an empty collection */
        "<d:error xmlns:d=\"DAV:\"><d:response><d:href>/a</d:href></d:response></d:error>",
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        GError *err = NULL;
        GPtrArray *a = cc_dav_parse(bad[i], -1, &err);
        if (a)
            g_error("row %u: accepted with %u responses", i, a->len);
        g_assert_nonnull(err);
        g_clear_error(&err);
    }
    /* an empty 207: GBytes holds NULL for no bytes */
    GError *err = NULL;
    GPtrArray *a = cc_dav_parse(NULL, 0, &err);
    g_assert_null(a);
    g_assert_nonnull(err);
    g_clear_error(&err);

    /* a response without an href names nothing: left out */
    a = cc_dav_parse(MS("<d:response><d:propstat/></d:response>"), -1, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(a->len, ==, 0);
    g_ptr_array_unref(a);

    /* the same names nested deeper are content, never a second response */
    a = cc_dav_parse(MS("<d:response><d:href>/c/</d:href><d:propstat><d:status>HTTP/1.1 200 OK</d:status>"
                        "<d:multistatus><d:response><d:href>/b</d:href></d:response></d:multistatus>"
                        "<d:prop><d:displayname>C</d:displayname><x:response xmlns:x=\"urn:x\">"
                        "<d:href>/x</d:href><d:propstat/></x:response></d:prop>"
                        "</d:propstat></d:response>"),
                     -1, &err);
    g_assert_no_error(err);
    g_assert_cmpuint(a->len, ==, 1);
    g_assert_cmpstr(((CcDavResponse *)a->pdata[0])->href, ==, "/c/");
    g_assert_cmpstr(cc_dav_prop(a->pdata[0], "displayname"), ==, "C");
    g_ptr_array_unref(a);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/dav/replies", test_replies);
    g_test_add_func("/dav/refused", test_refused);
    return g_test_run();
}
