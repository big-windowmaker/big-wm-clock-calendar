/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <json-glib/json-glib.h>
#include <libical/ical.h>

/* Microsoft Graph's calendars and events, read as iCalendar. */

/* The items of one page of a collection, owned by the parser; *next: the
 * next page's address, NULL on the last. */
JsonArray *cc_graph_page(JsonParser *parser, GBytes *body, char **next, GError **error);
/* A calendar of /me/calendars as --microsoft lists it: address under
 * server, name and color, tab-separated; NULL for an item without an id or
 * shared by another account (reading it needs Calendars.Read.Shared). */
char *cc_graph_calendar_line(JsonObject *calendar, const char *server);
/* An occurrence of a calendar view as a VEVENT whose UID is the
 * occurrence's id. NULL without an error: a canceled occurrence. */
icalcomponent *cc_graph_event(JsonObject *event, GError **error);
