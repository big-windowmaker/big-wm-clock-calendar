/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "cc-store.h"

/* Local midnight of the day of time. */
GDateTime *cc_day_start(GDateTime *time);
gboolean cc_same_day(GDateTime *a, GDateTime *b);
/* Whether the occurrence covers part of the day that starts at day; one
 * without length counts on the day it is at. */
gboolean cc_event_on_day(const CcEvent *event, GDateTime *day);

/* What the face shows among today's occurrences (sorted, as cc_store_events
 * returns them): the timed event in progress that started last, else the
 * next timed one, else the first all-day event; NULL when none. *more: the
 * timed events still to start today besides it. */
const CcEvent *cc_agenda_focus(GPtrArray *today, GDateTime *now, int *more);

typedef struct {
    const CcEvent *event;
    int offset;     /* seconds before the start */
    gint64 trigger; /* Unix seconds */
} CcAlarm;

/* Reminders due at now: triggered in the last day, for an event not over. */
GArray *cc_agenda_alarms_due(GPtrArray *events, GDateTime *now);
/* The first trigger after now, or G_MAXINT64. */
gint64 cc_agenda_next_trigger(GPtrArray *events, GDateTime *now);
/* Names a reminder: the occurrence, its offset and its trigger, so a moved
 * event reminds again. */
char *cc_alarm_key(const CcAlarm *alarm);
