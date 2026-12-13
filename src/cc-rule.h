/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

/* The repetitions the editor offers; any other rule is CUSTOM and kept as
 * it is. */
typedef enum {
    CC_REPEAT_NONE,
    CC_REPEAT_DAILY,
    CC_REPEAT_WEEKLY,
    CC_REPEAT_WEEKDAYS, /* Monday to Friday */
    CC_REPEAT_MONTHLY,
    CC_REPEAT_YEARLY,
    CC_REPEAT_CUSTOM,
} CcRepeat;

typedef enum { CC_END_NEVER, CC_END_UNTIL, CC_END_COUNT } CcRepeatEnd;

typedef struct {
    CcRepeat repeat;
    CcRepeatEnd end;
    GDate until; /* the last day, local */
    int count;
} CcRule;

void cc_rule_parse(const char *rrule, CcRule *rule);
/* "Every week", translated; NULL for CUSTOM. */
const char *cc_repeat_name(CcRepeat repeat);
/* The RRULE value; NULL for NONE and CUSTOM. UNTIL is the end of the last
 * day: a date for an all-day event, else that local instant in UTC. */
char *cc_rule_build(const CcRule *rule, gboolean all_day);

/* A time typed by the user: "9", "09:30", "930", "9h30", "9:30 pm", "12am". */
gboolean cc_parse_time(const char *text, int *hour, int *minute);
