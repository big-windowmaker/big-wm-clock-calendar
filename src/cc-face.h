/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <cairo.h>
#include <glib.h>

#define CC_TILE 64
/* The face inside the tile; the margin around it, and every pixel of the
 * face left transparent, show the Dock's tile. */
#define CC_FACE_X 4
#define CC_FACE_SIZE 56

typedef enum {
    CC_LAYOUT_CALENDAR,
    CC_LAYOUT_CLOCK,
    CC_LAYOUT_DAY,
    CC_LAYOUT_AGENDA,
    CC_LAYOUT_FULL,
    CC_LAYOUT_COUNT
} CcLayout;

typedef enum {
    CC_STYLE_CYAN, /* cyan LCD, paper */
    CC_STYLE_RED,  /* red LED, dark plates */
    CC_STYLE_MONO, /* black on a grey LCD, paper */
    CC_STYLE_COUNT
} CcStyle;

/* The sign left of the clock's digits. */
typedef enum {
    CC_INDICATOR_NONE,
    CC_INDICATOR_ALARM, /* a reminder rang for an event still to start */
    CC_INDICATOR_EVENT, /* a timed event in progress */
    CC_INDICATOR_SUNRISE,
    CC_INDICATOR_SUNSET,
    CC_INDICATOR_NIGHT,
} CcIndicator;

typedef struct {
    GDateTime *now;
    gboolean h24;
    /* The colon blinks: lit in even seconds. */
    gboolean seconds;
    CcStyle style;
    CcIndicator indicator;
    /* Between dusk and dawn: the clock dims. */
    gboolean night;
    /* Hides titles: the face shows only times and counts. */
    gboolean discreet;
    /* The event in progress, or else the next one; NULL title: none. Only
     * the agenda layout is given one after today. */
    const char *title;
    GDateTime *start;
    GDateTime *end;
    gboolean all_day;
    gboolean in_progress;
    /* Events today after this one, and all of today's. */
    int more;
    int total;
} CcFaceInfo;

void cc_face_draw(cairo_t *cr, CcLayout layout, const CcFaceInfo *info);

/* Lower-case name of a layout or style, as stored in the settings; and back. */
const char *cc_layout_name(CcLayout layout);
CcLayout cc_layout_from_name(const char *name);
const char *cc_style_name(CcStyle style);
CcStyle cc_style_from_name(const char *name);

/* "in 28 min", "in 1 h 05", "now", for the time from now to then. */
char *cc_face_countdown(GDateTime *now, GDateTime *then);
