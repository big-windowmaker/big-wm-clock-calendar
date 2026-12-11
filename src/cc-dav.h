/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

/* One <response> of a WebDAV multistatus (RFC 4918), with the properties of
 * its 200 propstats under their local names ("getetag", "displayname",
 * "calendar-data"); a property holding an <href> (current-user-principal,
 * calendar-home-set) maps to that href. */
typedef struct {
    char *href;
    GHashTable *props;
    gboolean collection, calendar;
    gboolean events; /* the calendar takes VEVENTs (or names no components) */
    gboolean gone;   /* the response's own status is 404 */
} CcDavResponse;

/* The responses of a multistatus document; NULL with an error when the text
 * is not one. Namespaces are matched by local name only. */
GPtrArray *cc_dav_parse(const char *xml, gssize length, GError **error);
const char *cc_dav_prop(const CcDavResponse *response, const char *name);
void cc_dav_response_free(CcDavResponse *response);
