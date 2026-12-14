/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

typedef enum {
    CC_KIND_LOCAL,        /* only here: the .ics file is the only copy */
    CC_KIND_SUBSCRIPTION, /* an .ics on the web (WebCal), read-only, downloaded again */
    CC_KIND_CALDAV,       /* a CalDAV collection, kept in sync both ways */
    CC_KIND_MICROSOFT,    /* a Microsoft Graph calendar, read-only, downloaded again */
} CcKind;

/* A calendar's metadata, from ~/.config/big-wm/calendars.conf; its events
 * are in <calendars dir>/<id>.ics. */
typedef struct {
    char *id;
    char *name;
    char *color; /* "#rrggbb" */
    gboolean visible;
    CcKind kind;
    char *url;  /* subscription, CalDAV collection or Graph calendar */
    char *user; /* CalDAV, Microsoft; the password or sign-in is in the keyring (libsecret) */
    char *account_name; /* Microsoft: the account as the person knows it; user is its fixed id */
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
/* Its events are changed only where they come from. */
gboolean cc_calendar_read_only(const CcCalendar *calendar);
/* "#rrggbb": the only color form written to the file and into markup. */
gboolean cc_color_valid(const char *color);

/* The filter of cc_store_events: the visible calendars of the list. */
gboolean cc_calendars_visible(const char *id, gpointer calendars);
