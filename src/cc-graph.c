/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Microsoft Graph lists a calendar view with every occurrence of a series
 * expanded, each with an id of its own, so each one becomes a single VEVENT.
 * Times come in UTC, the zone of an answer that does not ask for another.
 */
#include "cc-graph.h"

#include <gio/gio.h>
#include <glib/gi18n.h>
#include <string.h>

#include "cc-calendars.h"

static const char *
text(JsonObject *o, const char *name)
{
    return o ? json_object_get_string_member_with_default(o, name, NULL) : NULL;
}

static JsonObject *
object(JsonObject *o, const char *name)
{
    JsonNode *n = o ? json_object_get_member(o, name) : NULL;
    return n && JSON_NODE_HOLDS_OBJECT(n) ? json_node_get_object(n) : NULL;
}

JsonArray *
cc_graph_page(JsonParser *parser, GBytes *body, char **next, GError **error)
{
    *next = NULL;
    gsize n;
    const char *data = g_bytes_get_data(body, &n);
    if (!json_parser_load_from_data(parser, data, n, error))
        return NULL;
    JsonNode *root = json_parser_get_root(parser);
    JsonObject *o = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
    JsonNode *value = o ? json_object_get_member(o, "value") : NULL;
    if (!value || !JSON_NODE_HOLDS_ARRAY(value)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Microsoft Graph’s answer holds no list"));
        return NULL;
    }
    *next = g_strdup(text(o, "@odata.nextLink"));
    return json_node_get_array(value);
}

char *
cc_graph_calendar_line(JsonObject *calendar, const char *server)
{
    const char *id = text(calendar, "id"), *name = text(calendar, "name"), *color = text(calendar, "hexColor");
    if (!id || !*id || json_object_get_boolean_member_with_default(calendar, "isSharedWithMe", FALSE))
        return NULL;
    char *escaped = g_uri_escape_string(id, NULL, FALSE);
    char *title = g_strdup(name && *name ? name : id);
    g_strdelimit(title, "\t\r\n", ' ');
    char *line = g_strdup_printf("%s/v1.0/me/calendars/%s\t%s\t%s", server, escaped, title,
                                 cc_color_valid(color) ? color : "");
    g_free(title);
    g_free(escaped);
    return line;
}

/* A dateTimeTimeZone member, in UTC. */
static GDateTime *
utc_time(JsonObject *event, const char *name, GError **error)
{
    JsonObject *t = object(event, name);
    const char *when = text(t, "dateTime");
    GTimeZone *utc = g_time_zone_new_utc();
    GDateTime *d = when && g_strcmp0(text(t, "timeZone"), "UTC") == 0 ? g_date_time_new_from_iso8601(when, utc) : NULL;
    g_time_zone_unref(utc);
    if (!d)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                    _("Microsoft Graph sent an event without a readable time in UTC"));
    return d;
}

/* The day an all-day event's midnight names. Graph gives it at midnight
 * UTC; a mailbox may give its own zone's midnight in UTC instead, taken as
 * this computer's zone or else as a zone from UTC-10 to UTC+13: a midnight
 * 13 hours ahead at most. */
static struct icaltimetype
all_day_date(GDateTime *t)
{
    GDateTime *day = NULL;
    if (g_date_time_get_hour(t) == 0 && g_date_time_get_minute(t) == 0 && g_date_time_get_second(t) == 0)
        day = g_date_time_ref(t);
    if (!day) {
        GDateTime *local = g_date_time_to_local(t);
        if (g_date_time_get_hour(local) == 0 && g_date_time_get_minute(local) == 0 &&
            g_date_time_get_second(local) == 0)
            day = local;
        else
            g_date_time_unref(local);
    }
    if (!day)
        day = g_date_time_add_hours(t, 13);
    struct icaltimetype d = icaltime_null_date();
    d.year = g_date_time_get_year(day);
    d.month = g_date_time_get_month(day);
    d.day = g_date_time_get_day_of_month(day);
    g_date_time_unref(day);
    return d;
}

static struct icaltimetype
utc_ical(GDateTime *t)
{
    return icaltime_from_timet_with_zone(g_date_time_to_unix(t), 0, icaltimezone_get_utc_timezone());
}

static void
add_text(icalcomponent *ev, icalproperty *(*make)(const char *), const char *value)
{
    if (value && *value)
        icalcomponent_add_property(ev, make(value));
}

icalcomponent *
cc_graph_event(JsonObject *e, GError **error)
{
    const char *id = text(e, "id");
    if (!id || !*id) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Microsoft Graph sent an event without an id"));
        return NULL;
    }
    if (json_object_get_boolean_member_with_default(e, "isCancelled", FALSE))
        return NULL;
    GDateTime *start = utc_time(e, "start", error), *end = start ? utc_time(e, "end", error) : NULL;
    if (!end) {
        g_clear_pointer(&start, g_date_time_unref);
        return NULL;
    }
    icalcomponent *ev = icalcomponent_new_vevent();
    icalcomponent_set_uid(ev, id);
    GDateTime *modified = NULL;
    if (text(e, "lastModifiedDateTime")) {
        GTimeZone *utc = g_time_zone_new_utc();
        modified = g_date_time_new_from_iso8601(text(e, "lastModifiedDateTime"), utc);
        g_time_zone_unref(utc);
    }
    /* DTSTAMP is required (RFC 5545 3.6.1); the start keeps a listing that
     * did not change the same text */
    icalcomponent_set_dtstamp(ev, utc_ical(modified ? modified : start));
    g_clear_pointer(&modified, g_date_time_unref);
    if (json_object_get_boolean_member_with_default(e, "isAllDay", FALSE)) {
        struct icaltimetype from = all_day_date(start), to = all_day_date(end);
        icalcomponent_set_dtstart(ev, from);
        /* without DTEND, an all-day event lasts its one day (RFC 5545 3.6.1) */
        if (icaltime_compare_date_only(to, from) > 0)
            icalcomponent_set_dtend(ev, to);
    } else {
        icalcomponent_set_dtstart(ev, utc_ical(start));
        icalcomponent_set_dtend(ev, utc_ical(end));
    }
    g_date_time_unref(start);
    g_date_time_unref(end);
    const char *subject = text(e, "subject");
    add_text(ev, icalproperty_new_summary, subject);
    add_text(ev, icalproperty_new_location, text(object(e, "location"), "displayName"));
    add_text(ev, icalproperty_new_url, text(object(e, "onlineMeeting"), "joinUrl"));
    char *body = g_strdup(text(object(e, "body"), "content"));
    add_text(ev, icalproperty_new_description, body ? g_strstrip(body) : NULL);
    g_free(body);
    gint64 before = json_object_get_int_member_with_default(e, "reminderMinutesBeforeStart", 0);
    if (json_object_get_boolean_member_with_default(e, "isReminderOn", FALSE) && before >= 0 &&
        before <= 4 * 7 * 24 * 60) {
        icalcomponent *al = icalcomponent_new(ICAL_VALARM_COMPONENT);
        icalcomponent_add_property(al, icalproperty_new_action(ICAL_ACTION_DISPLAY));
        icalcomponent_add_property(al, icalproperty_new_trigger(icaltriggertype_from_seconds(-(int)before * 60)));
        icalcomponent_add_property(al, icalproperty_new_description(subject ? subject : ""));
        icalcomponent_add_component(ev, al);
    }
    return ev;
}
