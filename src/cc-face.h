/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <cairo.h>
#include <glib.h>

#define CC_TILE 64
/* The face inside the tile; the margin around it shows the Dock's tile. */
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

typedef struct {
    GDateTime *now;
    gboolean h24;
    gboolean seconds;
    gboolean dark;
    /* Hides titles: the face shows only times and counts. */
    gboolean discreet;
    /* The event in progress, or else the next one today; NULL title: none. */
    const char *title;
    GDateTime *start;
    GDateTime *end;
    gboolean all_day;
    gboolean in_progress;
    /* Events today after this one. */
    int more;
} CcFaceInfo;

void cc_face_draw(cairo_t *cr, CcLayout layout, const CcFaceInfo *info);

/* Lower-case name of a layout, as stored in the settings; and back. */
const char *cc_layout_name(CcLayout layout);
CcLayout cc_layout_from_name(const char *name);

/* "in 28 min", "in 1 h 05", "now", for the time from now to then. */
char *cc_face_countdown(GDateTime *now, GDateTime *then);
