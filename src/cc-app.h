/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <gtk/gtk.h>

#include "cc-agenda.h"
#include "cc-calendars.h"
#include "cc-settings.h"
#include "cc-store.h"

#define CC_APP_ID "io.github.big_windowmaker.ClockCalendar"

typedef struct _CcPopup CcPopup;
typedef struct _CcWindow CcWindow;
typedef struct _CcAccounts CcAccounts;

/* What the popup, the window and the editor share: the calendars, read
 * again when another process changes their files. */
typedef struct {
    GtkApplication *app;
    CcStore *store;
    GPtrArray *calendars;
    char *calendars_path;
    gboolean calendars_unread; /* the file could not be read: never written over */
    CcSettings settings;
    char *settings_path;
    GFileMonitor *store_monitor, *calendars_monitor, *settings_monitor;
    GFileMonitor *zone_monitor; /* floating times are read in the local zone */
    guint reload_id;
    CcPopup *popup;
    CcWindow *window;
    CcAccounts *accounts;
    GtkWidget *menu;
    GSubprocess *sync;
    gboolean sync_again;
    char *sync_again_id; /* the one calendar asked again; NULL: all */
} CcApp;

/* Shows the store's events again in the popup and the window. */
void cc_app_refresh(CcApp *app);
/* After this program changed a calendar: shown again, and sent to its
 * server when it is a CalDAV one. */
void cc_app_changed(CcApp *app, const char *calendar);
/* Runs big-wm-calendar-sync over one remote calendar, or over all of them
 * when calendar is NULL; once more after the running one when asked again
 * meanwhile. */
void cc_app_sync(CcApp *app, const char *calendar);
/* Writes calendars.conf (after a change in app->calendars). */
gboolean cc_app_save_calendars(CcApp *app, GError **error);
gboolean cc_app_save_settings(CcApp *app, GError **error);
/* Shows an error in a dialog over parent. */
void cc_app_error(GtkWidget *parent, const char *what, const GError *error);
/* A message dialog titled with the program's name: an untitled window shows
 * as an unnamed one in Window Maker's title bar. */
GtkWidget *cc_app_message_new(GtkWindow *parent, GtkMessageType type, GtkButtonsType buttons, const char *text);
/* Occurrences of the visible calendars in [from, to). */
GPtrArray *cc_app_events(CcApp *app, GDateTime *from, GDateTime *to);
const CcCalendar *cc_app_calendar(CcApp *app, const char *id);
/* "15:00" or "3:00 PM", as the settings say. */
char *cc_app_time(CcApp *app, GDateTime *time);
/* "15:00 – 16:00", "all day", for one occurrence on day (NULL: its first). */
char *cc_app_span(CcApp *app, const CcEvent *event, GDateTime *day);
/* A colored dot in Pango markup, for the calendar of an event. */
char *cc_app_dot(CcApp *app, const char *calendar);
/* Destroys the children of a container. */
void cc_clear(GtkWidget *container);

/* cc-popup.c: the month and the agenda beside the tile. */
CcPopup *cc_popup_new(CcApp *app);
void cc_popup_show(CcPopup *popup, const GdkRectangle *tile);
/* The pointer left the tile: hides unless it went into the popup. */
void cc_popup_away(CcPopup *popup);
/* Hides it at once, even with the pointer over the tile. */
void cc_popup_hide(CcPopup *popup);
void cc_popup_refresh(CcPopup *popup);

/* cc-window.c: the calendar window (one). */
void cc_window_present(CcApp *app, GDateTime *day);
void cc_window_refresh(CcWindow *window);

/* cc-accounts.c: the calendars, subscriptions and CalDAV accounts (one). */
void cc_accounts_present(CcApp *app, GtkWindow *parent);
void cc_accounts_refresh(CcAccounts *accounts);

/* cc-conflicts.c: changes made here that the server's version replaced. */
gboolean cc_conflicts_waiting(const char *calendar);
void cc_conflicts_present(CcApp *app, GtkWindow *parent, const char *calendar);

/* cc-editor.c: a new event (event NULL, from start) or a change. */
void cc_editor_run(CcApp *app, GtkWindow *parent, const CcEvent *event, GDateTime *start);
