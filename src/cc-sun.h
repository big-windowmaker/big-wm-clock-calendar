/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

/* Where tzdata in dir places a time zone (its principal city, from zone.tab
 * or zone1970.tab), in degrees north and east; FALSE for a zone neither
 * lists. */
gboolean cc_sun_zone_position(const char *dir, const char *zone, double *latitude, double *longitude);

/* Sunrise and sunset on the date of day, as Unix seconds, within about five
 * minutes; FALSE when the sun stays up or down all day. */
gboolean cc_sun_times(GDateTime *day, double latitude, double longitude, gint64 *rise, gint64 *set);
