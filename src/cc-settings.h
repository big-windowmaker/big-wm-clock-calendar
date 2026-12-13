/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

#include "cc-face.h"

/* ~/.config/big-wm/clock-calendar.conf, written by the menu of the dock-app
 * and the calendar's preferences, followed by the dock-app. */
typedef struct {
    CcLayout layout;
    CcStyle style;
    gboolean h24;
    gboolean seconds;
    gboolean discreet;
    int hover_ms; /* pointer still on the tile before the agenda opens; 0: never */
} CcSettings;

char *cc_settings_path(void);
/* Missing file: the defaults (24 hours as the locale's time format). A file
 * that cannot be read: the defaults, and FALSE with the error. */
gboolean cc_settings_load(CcSettings *settings, const char *path, GError **error);
gboolean cc_settings_save(const CcSettings *settings, const char *path, GError **error);

/* $XDG_DATA_HOME/big-wm-clock-calendar/calendars: one .ics file per calendar. */
char *cc_calendars_dir(void);

/* The same settings in wlmaker's dock-app preferences file
 * (~/.config/wlmaker/big-wm-clock-calendar.plist), which its right-click
 * menu edits; reading applies the keys found, TRUE when one changed. */
char *cc_settings_to_wlmaker(const CcSettings *settings);
gboolean cc_settings_from_wlmaker(CcSettings *settings, const char *text);
