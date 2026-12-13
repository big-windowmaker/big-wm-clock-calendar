/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

typedef enum {
    CC_KIND_LOCAL,        /* only here: the .ics file is the only copy */
    CC_KIND_SUBSCRIPTION, /* an .ics on the web (WebCal), read-only, downloaded again */
    CC_KIND_CALDAV,       /* a CalDAV collection, kept in sync both ways */
} CcKind;

/* A calendar's metadata, from ~/.config/big-wm/calendars.conf; its events
 * are in <calendars dir>/<id>.ics. */
typedef struct {
    char *id;
    char *name;
    char *color; /* "#rrggbb" */
    gboolean visible;
    CcKind kind;
    char *url;  /* subscription or CalDAV collection */
    char *user; /* CalDAV; the password is in the keyring (libsecret) */
    int refresh_minutes;
} CcCalendar;

/* The calendars of the file, plus one entry for every .ics in dir it does
 * not name (local, visible, named after its id); "personal" when none. */
GPtrArray *cc_calendars_load(const char *path, const char *dir, GError **error);
gboolean cc_calendars_save(GPtrArray *calendars, const char *path, GError **error);
char *cc_calendars_path(void);
CcCalendar *cc_calendars_find(GPtrArray *calendars, const char *id);
/* A new id for a calendar named name: lower-case ASCII, unique in the list. */
char *cc_calendars_new_id(GPtrArray *calendars, const char *name);
/* Adds a new visible local calendar named name, with a new id and the next
 * color of the palette, in the list's name order. */
CcCalendar *cc_calendars_add(GPtrArray *calendars, const char *name);
/* What big-wm-calendar-sync last did for a calendar: [Calendar] Synced (Unix
 * time), Error. */
char *cc_calendars_sync_state(const char *id);
/* Changes made here that the server's version replaced: one .ics file per
 * sync that found some, named after its time. */
char *cc_calendars_conflicts_dir(const char *id);
void cc_calendar_free(CcCalendar *calendar);
/* "#rrggbb": the only color form written to the file and into markup. */
gboolean cc_color_valid(const char *color);

/* The filter of cc_store_events: the visible calendars of the list. */
gboolean cc_calendars_visible(const char *id, gpointer calendars);
