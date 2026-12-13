/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

/* One occurrence of an event, in local time. */
typedef struct {
    char *calendar; /* the calendar's id: its file name without ".ics" */
    char *uid;
    /* Which occurrence of a recurring event: its original start, as Unix
     * seconds, or YYYYMMDD for an all-day event; NULL for a single event. */
    char *rid;
    char *summary, *location, *description, *url;
    char *rrule; /* the series' rule ("FREQ=WEEKLY;BYDAY=FR"), or NULL */
    GDateTime *start, *end;
    gboolean all_day;
    GArray *alarms; /* int: seconds before the start (negative: after) */
} CcEvent;

typedef struct _CcStore CcStore;

/* The calendars are the files <dir>/<id>.ics. */
CcStore *cc_store_new(const char *dir);
void cc_store_free(CcStore *store);
const char *cc_store_dir(CcStore *store);
char *cc_store_path(CcStore *store, const char *calendar);
/* A calendar id is a file name: ASCII letters, digits, - and _, up to 64. */
gboolean cc_store_id_valid(const char *id);

/* (Re)reads a calendar's file; a missing file is an empty calendar. */
gboolean cc_store_load(CcStore *store, const char *calendar, GError **error);
/* Reads every .ics file of the directory; the ones that fail are reported
 * in the warning log and left out. */
void cc_store_load_all(CcStore *store);
/* The ids of the calendars loaded, sorted. */
GPtrArray *cc_store_calendars(CcStore *store);

/* Occurrences overlapping [from, to), sorted by start, then all-day first,
 * then summary. With a filter, only the calendars it accepts. */
typedef gboolean (*CcCalendarFilter)(const char *calendar, gpointer data);
GPtrArray *cc_store_events(CcStore *store, GDateTime *from, GDateTime *to, CcCalendarFilter filter, gpointer data);

/* Which occurrences a change touches. */
typedef enum { CC_SCOPE_THIS, CC_SCOPE_ALL } CcScope;

/* Adds a new event from the fields of draft (uid and rid ignored); returns
 * its uid. */
char *cc_store_add(CcStore *store, const char *calendar, const CcEvent *draft, GError **error);
/* Changes the event or the occurrence `old` to the fields of draft. */
gboolean cc_store_update(CcStore *store, const CcEvent *old, const CcEvent *draft, CcScope scope, GError **error);
gboolean cc_store_remove(CcStore *store, const CcEvent *event, CcScope scope, GError **error);
/* Moves `old` to the calendar `to` with the fields of draft, in one change
 * of both files: the whole series with its overrides and exceptions, or one
 * occurrence as an event of its own (CC_SCOPE_THIS). */
gboolean cc_store_move(CcStore *store, const CcEvent *old, const char *to, const CcEvent *draft, CcScope scope,
                       GError **error);
/* Adds the events of an .ics file not already in the calendar (by uid);
 * returns how many, or -1. */
int cc_store_import(CcStore *store, const char *calendar, const char *path, GError **error);
/* Replaces the event uid, its series with every override, with its version
 * in the .ics file at path: a change made here the server's one replaced. */
gboolean cc_store_take(CcStore *store, const char *calendar, const char *path, const char *uid, GError **error);
/* The events of a loaded calendar, one per uid: a series or single event as
 * written (a series at its first occurrence), or an occurrence kept without
 * its series; sorted by start. */
GPtrArray *cc_store_series(CcStore *store, const char *calendar);
/* The writers' lock (an flock on <dir>/.lock), held until the descriptor is
 * closed; -1 with an error. The changes below take it themselves. */
int cc_store_lock(CcStore *store, GError **error);
/* Replaces a calendar with the text of an .ics document, checked before the
 * file is replaced; call with the lock. Durable when the text holds changes
 * made here (a CalDAV merge), not for a download the server still holds. */
gboolean cc_store_replace(CcStore *store, const char *calendar, const char *ics, gsize length, gboolean durable,
                          GError **error);
/* The rule of the series an occurrence belongs to, also for an occurrence
 * changed on its own (which has none). */
char *cc_store_rule(CcStore *store, const CcEvent *event);
gboolean cc_store_export(CcStore *store, const char *calendar, const char *path, GError **error);

CcEvent *cc_event_new(void);
CcEvent *cc_event_copy(const CcEvent *event);
void cc_event_free(CcEvent *event);
/* A key naming one occurrence: "uid@rid", or the uid of a single event. */
char *cc_event_key(const CcEvent *event);

#define CC_STORE_ERROR (cc_store_error_quark())
GQuark cc_store_error_quark(void);
typedef enum { CC_STORE_ERROR_PARSE, CC_STORE_ERROR_NOT_FOUND, CC_STORE_ERROR_READ_ONLY } CcStoreError;
