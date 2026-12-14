/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * big-wm-clock-calendar: the Clock & Calendar dock-app, a 64×64 Window Maker
 * tile showing the time, the date and the next event in one of five layouts.
 *
 * Left click and the wheel change the layout; the middle button opens the
 * calendar; the pointer resting on the tile shows the month and the agenda;
 * the right button shows the menu (wlmaker shows its own, from
 * /usr/share/wlmaker/Dockapps.d). The popup, the menu and the calendar are
 * the calendar application (big-wm-calendar, started by D-Bus on the first
 * use), so this process stays small: Xlib, cairo and the calendar files. It
 * also shows the reminders and starts big-wm-calendar-sync on the refresh
 * interval of the remote calendars, since it runs for the whole session:
 * sooner after a failed run, a resume from sleep or the network coming back.
 */
#include <cairo-xlib.h>
#include <errno.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <glib/gi18n.h>
#include <locale.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/shape.h>

#include "cc-agenda.h"
#include "cc-calendars.h"
#include "cc-face.h"
#include "cc-settings.h"
#include "cc-store.h"
#include "cc-sun.h"

#define NAME "big-wm-clock-calendar"
#define APP_ID "io.github.big_windowmaker.ClockCalendar"
#define APP_PATH "/io/github/big_windowmaker/ClockCalendar"
#define SELF_BUS_NAME APP_ID ".DockApp"
#define DRAG_THRESHOLD 4
#define HORIZON_DAYS 8 /* the events kept for the face and the reminders */
#define LOOKAHEAD_DAYS 366 /* where the agenda layout stops looking for the next event */
#define SUN_WINDOW_S (30 * 60) /* the sunrise and sunset signs, before and after */
#define RELOAD_MS 400
#define NOTIFIED_KEEP (2 * 24 * 3600)
#define FIRST_SYNC_S 60 /* after login, once the network is up */
#define WAKE_SYNC_S 15  /* after a resume or the network coming back, once it settles */

/* The waits after failed runs in a row (no network, a server down), the
 * last one repeating; a wait as long as the refresh interval is none. */
static const guint retry_s[] = { 5 * 60, 15 * 60, 60 * 60 };

/* The titles of wlmaker's menu of the dock-app (Dockapps.d/big-wm-clock-calendar.plist,
 * TextDomain big-wm-clock-calendar): listed here so xgettext puts them in the catalog. */
static const char *const wlmaker_titles[] G_GNUC_UNUSED = {
    N_("Open Calendar"), N_("New Event..."),  N_("Layout"),        N_("Calendar"),
    N_("Time and calendar"), N_("Calendar and agenda"), N_("Agenda"), N_("Complete"),
    N_("Style"), N_("Cyan LCD"), N_("Red LED"), N_("Monochrome"),
    N_("24-hour clock"), N_("Blink seconds"), N_("Discreet (hide event titles)"), NULL,
};

typedef struct {
    GMainLoop *loop;
    Display *dpy;
    Window root, leader, icon;
    int depth;
    Visual *visual;
    Pixmap pixmap;
    /* Xorg shows the face's transparent pixels black: the shape leaves them
     * out, as they were last drawn. */
    gboolean shape_follows_face;
    unsigned char shape[CC_TILE * CC_TILE / 8];

    CcSettings settings;
    char *settings_path;
    GFileMonitor *settings_monitor;

    /* the time zone's city; sunrise and sunset on events_day */
    GFileMonitor *zone_monitor;
    gboolean located;
    CcSunDay sun;
    double latitude, longitude;
    gint64 sunrise, sunset;

    char *calendars_dir;
    GFileMonitor *store_monitor;
    GPtrArray *calendars; /* names, colors and which are shown */
    char *calendars_path;
    GFileMonitor *calendars_monitor;
    guint reload_id;
    /* occurrences from events_day for HORIZON_DAYS; when none starts after
     * that day, the first one later, for the agenda layout */
    GPtrArray *events;
    GDateTime *events_day;
    guint sync_id, sync_minutes;
    GPid sync_pid;
    guint failures;      /* failed runs in a row */
    gboolean sync_again; /* a wake or the network came back during a run */
    gboolean online;

    int timer_fd;
    GHashTable *notified; /* reminder key -> its trigger (Unix seconds) */
    char *notified_path;
    GHashTable *notifications; /* notification id -> the event's day (ISO date) */
    GDBusConnection *bus;
    gboolean app_warned, notify_warned;

    int press_x, press_y, press_xr, press_yr;
    unsigned pressed;
    gboolean dragged, menu_pending, popup_asked;
    guint hover_id;

    gboolean wlmaker;
    char *wlm_path, *wlm_written;
    GFileMonitor *wlm_monitor;
} Clock;

static void tick(Clock *c);

/* ---- the calendar application ------------------------------------------- */

static void
app_action_done(GObject *bus, GAsyncResult *res, gpointer data)
{
    Clock *c = data;
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), res, &err);
    if (r)
        g_variant_unref(r);
    else if (!c->app_warned) {
        c->app_warned = TRUE;
        g_warning("%s: %s", APP_ID, err->message);
    }
    g_clear_error(&err);
}

/* Runs an action of big-wm-calendar; D-Bus starts it when needed. */
static void
app_action(Clock *c, const char *name, GVariant *param)
{
    if (!c->bus) {
        if (param)
            g_variant_unref(g_variant_ref_sink(param));
        return;
    }
    GVariantBuilder params;
    g_variant_builder_init(&params, G_VARIANT_TYPE("av"));
    if (param)
        g_variant_builder_add(&params, "v", param);
    g_dbus_connection_call(c->bus, APP_ID, APP_PATH, "org.freedesktop.Application", "ActivateAction",
                           g_variant_new("(sava{sv})", name, &params, NULL), NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                           NULL, app_action_done, c);
}

/* ---- the tile ------------------------------------------------------------- */

static GPtrArray *
today_events(Clock *c, GDateTime *now)
{
    GPtrArray *today = g_ptr_array_new();
    GDateTime *midnight = cc_day_start(now), *tomorrow = g_date_time_add_days(midnight, 1);
    /* sorted by start: the rest begin tomorrow or later */
    for (guint i = 0; c->events && i < c->events->len; i++) {
        const CcEvent *e = c->events->pdata[i];
        if (g_date_time_compare(e->start, tomorrow) >= 0)
            break;
        if (cc_event_on_day(e, midnight))
            g_ptr_array_add(today, c->events->pdata[i]);
    }
    g_date_time_unref(tomorrow);
    g_date_time_unref(midnight);
    return today;
}

/* The first event starting after now, any day. */
static const CcEvent *
next_event(Clock *c, GDateTime *now)
{
    for (guint i = 0; c->events && i < c->events->len; i++) {
        const CcEvent *e = c->events->pdata[i];
        if (g_date_time_compare(e->start, now) > 0)
            return e;
    }
    return NULL;
}

/* The sign by the clock, the first that holds: a reminder rang for an
 * event still to start, a timed event in progress, the hour around sunrise
 * or sunset, the night. */
static CcIndicator
indicator(Clock *c, GDateTime *now, GPtrArray *today, GArray *due, gboolean *night)
{
    const gint64 t = g_date_time_to_unix(now);
    const gboolean rises = c->located && c->sun == CC_SUN_RISES;
    *night = (c->located && c->sun == CC_SUN_DOWN) ||
             (rises && (t < c->sunrise - SUN_WINDOW_S || t >= c->sunset + SUN_WINDOW_S));
    for (guint i = 0; due && i < due->len; i++)
        if (g_date_time_compare(g_array_index(due, CcAlarm, i).event->start, now) > 0)
            return CC_INDICATOR_ALARM;
    for (guint i = 0; i < today->len; i++) {
        const CcEvent *e = today->pdata[i];
        if (!e->all_day && g_date_time_compare(e->start, now) <= 0 && g_date_time_compare(e->end, now) > 0)
            return CC_INDICATOR_EVENT;
    }
    if (rises && ABS(t - c->sunrise) < SUN_WINDOW_S)
        return CC_INDICATOR_SUNRISE;
    if (rises && ABS(t - c->sunset) < SUN_WINDOW_S)
        return CC_INDICATOR_SUNSET;
    return *night ? CC_INDICATOR_NIGHT : CC_INDICATOR_NONE;
}

/* The window's shape: the face's pixels that are not transparent. */
static void
shape_to_face(Clock *c, cairo_surface_t *face)
{
    unsigned char bits[sizeof c->shape] = { 0 };
    const unsigned char *d = cairo_image_surface_get_data(face);
    const int stride = cairo_image_surface_get_stride(face);
    for (int y = 0; y < CC_TILE; y++) {
        const guint32 *row = (const guint32 *)(d + y * stride);
        for (int x = 0; x < CC_TILE; x++)
            if (row[x] >> 24)
                bits[(y * CC_TILE + x) / 8] |= 1 << x % 8;
    }
    if (memcmp(bits, c->shape, sizeof bits) == 0)
        return;
    memcpy(c->shape, bits, sizeof bits);
    Pixmap mask = XCreateBitmapFromData(c->dpy, c->icon, (const char *)bits, CC_TILE, CC_TILE);
    XShapeCombineMask(c->dpy, c->icon, ShapeBounding, 0, 0, mask, ShapeSet);
    XFreePixmap(c->dpy, mask);
}

static void
redraw(Clock *c, GDateTime *now, GArray *due)
{
    CcFaceInfo info = { .now = now, .h24 = c->settings.h24, .seconds = c->settings.seconds,
                        .style = c->settings.style, .discreet = c->settings.discreet };
    GPtrArray *today = today_events(c, now);
    info.total = (int)today->len;
    info.indicator = indicator(c, now, today, due, &info.night);
    const CcEvent *focus = cc_agenda_focus(today, now, &info.more);
    if (!focus && c->settings.layout == CC_LAYOUT_AGENDA)
        focus = next_event(c, now);
    if (focus) {
        info.title = focus->summary && *focus->summary ? focus->summary : C_("face", "Event");
        info.start = focus->start;
        info.end = focus->end;
        info.all_day = focus->all_day;
        info.in_progress = !focus->all_day && g_date_time_compare(focus->start, now) <= 0;
    }
    cairo_surface_t *face = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, CC_TILE, CC_TILE);
    cairo_t *cr = cairo_create(face);
    cc_face_draw(cr, c->settings.layout, &info);
    cairo_destroy(cr);
    cairo_surface_flush(face);
    g_ptr_array_unref(today);
    if (c->shape_follows_face)
        shape_to_face(c, face);
    if (!c->pixmap)
        c->pixmap = XCreatePixmap(c->dpy, c->icon, CC_TILE, CC_TILE, c->depth);
    cairo_surface_t *s = cairo_xlib_surface_create(c->dpy, c->pixmap, c->visual, CC_TILE, CC_TILE);
    cr = cairo_create(s);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(cr, face, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    cairo_surface_destroy(s);
    cairo_surface_destroy(face);
    /* the window keeps it as its background: nothing to do on Expose */
    XSetWindowBackgroundPixmap(c->dpy, c->icon, c->pixmap);
    XClearWindow(c->dpy, c->icon);
    XFlush(c->dpy);
}

/* ---- the clock: one wakeup per minute (per second while the colon blinks) -- */

static gboolean
shows_seconds(const CcSettings *s)
{
    return s->seconds && (s->layout == CC_LAYOUT_CLOCK || s->layout == CC_LAYOUT_FULL);
}

/* The next moment the tile or the reminders change: the next minute (or
 * second), an event of today starting or ending, a reminder. */
static gint64
next_wake(Clock *c, GDateTime *now)
{
    gint64 t = g_date_time_to_unix(now);
    gint64 wake = shows_seconds(&c->settings) ? t + 1 : t - g_date_time_get_second(now) + 60;
    GPtrArray *today = today_events(c, now);
    for (guint i = 0; i < today->len; i++) {
        CcEvent *e = today->pdata[i];
        gint64 start = g_date_time_to_unix(e->start), end = g_date_time_to_unix(e->end);
        if (start > t && start < wake)
            wake = start;
        if (end > t && end < wake)
            wake = end;
    }
    g_ptr_array_unref(today);
    if (c->events)
        wake = MIN(wake, cc_agenda_next_trigger(c->events, now));
    return wake;
}

/* An absolute timer on the real-time clock: it fires on time after a
 * suspend, and at once when the clock is set (the read fails with ECANCELED). */
static void
arm(Clock *c, gint64 when)
{
    struct itimerspec it = { .it_value = { .tv_sec = when } };
    if (timerfd_settime(c->timer_fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &it, NULL) < 0)
        g_warning("timerfd: %s", g_strerror(errno));
}

static gboolean
on_timer(int fd, GIOCondition cond, gpointer data)
{
    guint64 expirations;
    if (read(fd, &expirations, sizeof expirations) < 0 && errno != ECANCELED && errno != EAGAIN)
        g_warning("timerfd: %s", g_strerror(errno));
    tick(data);
    return G_SOURCE_CONTINUE;
}

/* ---- events ------------------------------------------------------------------ */

static void
refresh_events(Clock *c, GDateTime *now)
{
    g_clear_pointer(&c->events, g_ptr_array_unref);
    g_clear_pointer(&c->events_day, g_date_time_unref);
    c->events_day = cc_day_start(now);
    if (c->located)
        c->sun = cc_sun_times(now, c->latitude, c->longitude, &c->sunrise, &c->sunset);
    GDateTime *tomorrow = g_date_time_add_days(c->events_day, 1);
    GDateTime *horizon = g_date_time_add_days(c->events_day, HORIZON_DAYS);
    /* parsed only for this: a calendar holds about ten times its file in
     * memory, and the files are read again on any change anyway; glibc
     * keeps what is freed until malloc_trim hands it back */
    CcStore *store = cc_store_new(c->calendars_dir);
    cc_store_load_all(store);
    c->events = cc_store_events(store, c->events_day, horizon, cc_calendars_visible, c->calendars);
    /* a year of a busy calendar takes 20 times the horizon's time and memory:
     * looked into only when the horizon holds nothing after today */
    if (!c->events->len ||
        g_date_time_compare(((CcEvent *)c->events->pdata[c->events->len - 1])->start, tomorrow) < 0) {
        GDateTime *to = g_date_time_add_days(c->events_day, LOOKAHEAD_DAYS);
        GPtrArray *later = cc_store_events(store, horizon, to, cc_calendars_visible, c->calendars);
        for (guint i = 0; i < later->len; i++)
            if (g_date_time_compare(((CcEvent *)later->pdata[i])->start, horizon) >= 0) {
                g_ptr_array_add(c->events, g_ptr_array_steal_index(later, i));
                break;
            }
        g_ptr_array_unref(later);
        g_date_time_unref(to);
    }
    cc_store_free(store);
    malloc_trim(0);
    g_date_time_unref(horizon);
    g_date_time_unref(tomorrow);
}

static void
load_calendars(Clock *c)
{
    GError *err = NULL;
    GPtrArray *list = cc_calendars_load(c->calendars_path, c->calendars_dir, &err);
    if (!list) {
        g_warning("%s: %s", c->calendars_path, err->message); /* the last list read stays */
        g_error_free(err);
        return;
    }
    g_clear_pointer(&c->calendars, g_ptr_array_unref);
    c->calendars = list;
}

/* ---- sync ------------------------------------------------------------------ */

static void schedule_sync(Clock *c);

static gboolean on_sync_timer(gpointer data);

static void
on_sync_exit(GPid pid, int status, gpointer data)
{
    Clock *c = data;
    g_spawn_close_pid(pid);
    c->sync_pid = 0;
    if (c->sync_again) {
        c->sync_again = FALSE;
        g_clear_handle_id(&c->sync_id, g_source_remove);
        c->sync_id = g_timeout_add_seconds(WAKE_SYNC_S, on_sync_timer, c);
        return;
    }
    if (g_spawn_check_wait_status(status, NULL)) {
        c->failures = 0;
        return;
    }
    guint wait = retry_s[MIN(c->failures, G_N_ELEMENTS(retry_s) - 1)];
    c->failures++;
    if (wait < c->sync_minutes * 60) {
        g_clear_handle_id(&c->sync_id, g_source_remove);
        c->sync_id = g_timeout_add_seconds(wait, on_sync_timer, c);
    }
}

static gboolean
on_sync_timer(gpointer data)
{
    Clock *c = data;
    c->sync_id = 0;
    char *argv[] = { "big-wm-calendar-sync", "--due", NULL };
    GError *err = NULL;
    if (!c->sync_pid && g_spawn_async(NULL, argv, NULL,
                                      G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL,
                                      NULL, NULL, &c->sync_pid, &err))
        g_child_watch_add(c->sync_pid, on_sync_exit, c);
    if (err) {
        g_warning("big-wm-calendar-sync: %s", err->message);
        g_error_free(err);
    }
    schedule_sync(c);
    return G_SOURCE_REMOVE;
}

/* The shortest refresh interval of the remote calendars; none: no timer. */
static void
schedule_sync(Clock *c)
{
    guint minutes = 0;
    for (guint i = 0; c->calendars && i < c->calendars->len; i++) {
        const CcCalendar *cal = c->calendars->pdata[i];
        if (cal->kind != CC_KIND_LOCAL && (!minutes || (guint)cal->refresh_minutes < minutes))
            minutes = cal->refresh_minutes;
    }
    if (c->sync_id && minutes == c->sync_minutes)
        return;
    gboolean first = !c->sync_minutes;
    g_clear_handle_id(&c->sync_id, g_source_remove);
    c->sync_minutes = minutes;
    if (minutes)
        c->sync_id = g_timeout_add_seconds(first ? FIRST_SYNC_S : minutes * 60, on_sync_timer, c);
}

/* The timers stood still during sleep, and a run may have failed without the
 * network: one soon catches up, with the calendars that are due, after the
 * run in progress if any. Failures before say nothing about the network now. */
static void
sync_soon(Clock *c)
{
    if (!c->sync_minutes)
        return;
    c->failures = 0;
    if (c->sync_pid) {
        c->sync_again = TRUE;
        return;
    }
    g_clear_handle_id(&c->sync_id, g_source_remove);
    c->sync_id = g_timeout_add_seconds(WAKE_SYNC_S, on_sync_timer, c);
}

static void
on_network_changed(GNetworkMonitor *monitor, gboolean available, gpointer data)
{
    Clock *c = data;
    if (available && !c->online)
        sync_soon(c);
    c->online = available;
}

/* logind's PrepareForSleep(false): the machine woke up. */
static void
on_prepare_for_sleep(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                     const char *signal, GVariant *params, gpointer data)
{
    gboolean sleeping;
    g_variant_get(params, "(b)", &sleeping);
    if (!sleeping)
        sync_soon(data);
}

static gboolean
reload_events(gpointer data)
{
    Clock *c = data;
    c->reload_id = 0;
    load_calendars(c);
    schedule_sync(c);
    g_clear_pointer(&c->events_day, g_date_time_unref); /* tick() refreshes */
    tick(c);
    return G_SOURCE_REMOVE;
}

static void
on_store_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, Clock *c)
{
    if (e == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED)
        return;
    if (c->reload_id)
        g_source_remove(c->reload_id);
    c->reload_id = g_timeout_add(RELOAD_MS, reload_events, c);
}

/* ---- reminders ------------------------------------------------------------- */

static void
notified_load(Clock *c)
{
    char *text = NULL;
    if (!g_file_get_contents(c->notified_path, &text, NULL, NULL))
        return;
    char **lines = g_strsplit(text, "\n", -1);
    for (char **l = lines; *l; l++) {
        char *space = strchr(*l, ' ');
        if (!space)
            continue;
        *space = '\0';
        gint64 trigger = g_ascii_strtoll(*l, NULL, 10);
        g_hash_table_insert(c->notified, g_strdup(space + 1), g_memdup2(&trigger, sizeof trigger));
    }
    g_strfreev(lines);
    g_free(text);
}

/* Program state: replaced atomically, never synced (a reminder shown twice
 * after a power cut costs nothing). */
static void
notified_save(Clock *c, gint64 now)
{
    GString *s = g_string_new(NULL);
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, c->notified);
    while (g_hash_table_iter_next(&it, &key, &value)) {
        gint64 trigger = *(gint64 *)value;
        if (trigger < now - NOTIFIED_KEEP)
            g_hash_table_iter_remove(&it);
        else
            g_string_append_printf(s, "%" G_GINT64_FORMAT " %s\n", trigger, (char *)key);
    }
    char *dir = g_path_get_dirname(c->notified_path);
    GError *err = NULL;
    if (g_mkdir_with_parents(dir, 0700) != 0 ||
        !g_file_set_contents_full(c->notified_path, s->str, s->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &err))
        g_warning("%s: %s", c->notified_path, err ? err->message : g_strerror(errno));
    g_clear_error(&err);
    g_free(dir);
    g_string_free(s, TRUE);
}

static char *
time_text(const CcSettings *s, GDateTime *t)
{
    return g_date_time_format(t, s->h24 ? "%H:%M" : "%l:%M %p");
}

/* A notification on its way: its event's day ("%F"), kept by id when shown. */
typedef struct {
    Clock *clock;
    char *day;
} Sent;

static void
notify_done(GObject *bus, GAsyncResult *res, gpointer data)
{
    Sent *sent = data;
    Clock *c = sent->clock;
    char *day = sent->day;
    g_free(sent);
    GError *err = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), res, &err);
    if (r) {
        guint32 id = 0;
        g_variant_get(r, "(u)", &id);
        g_hash_table_insert(c->notifications, GUINT_TO_POINTER(id), day);
        g_variant_unref(r);
        return;
    }
    if (!c->notify_warned) {
        c->notify_warned = TRUE;
        g_warning("org.freedesktop.Notifications: %s", err->message);
    }
    g_error_free(err);
    g_free(day);
}

static void
notify(Clock *c, const CcAlarm *a, GDateTime *now)
{
    const CcEvent *e = a->event;
    GString *body = g_string_new(NULL);
    if (e->all_day) {
        g_string_append(body, C_("event", "all day"));
    } else {
        char *from = time_text(&c->settings, e->start), *to = time_text(&c->settings, e->end);
        g_string_append_printf(body, "%s – %s", g_strstrip(from), g_strstrip(to));
        if (g_date_time_compare(e->start, now) > 0) {
            char *left = cc_face_countdown(now, e->start);
            g_string_append_printf(body, " (%s)", left);
            g_free(left);
        }
        g_free(from);
        g_free(to);
    }
    if (e->location && *e->location)
        g_string_append_printf(body, "\n%s", e->location);
    char *markup = g_markup_escape_text(body->str, -1);
    const char *actions[] = { "default", _("Open Calendar"), NULL };
    GVariantBuilder hints;
    g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&hints, "{sv}", "desktop-entry", g_variant_new_string(APP_ID));
    g_variant_builder_add(&hints, "{sv}", "category", g_variant_new_string("x-big-wm.calendar"));
    Sent *sent = g_new(Sent, 1);
    sent->clock = c;
    sent->day = g_date_time_format(e->start, "%F");
    g_dbus_connection_call(c->bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                           "org.freedesktop.Notifications", "Notify",
                           g_variant_new("(susss^asa{sv}i)", _("Clock & Calendar"), 0, NAME,
                                         e->summary && *e->summary ? e->summary : C_("face", "Event"), markup,
                                         actions, &hints, -1),
                           G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, notify_done, sent);
    g_free(markup);
    g_string_free(body, TRUE);
}

static void
on_notification_action(GDBusConnection *bus, const char *sender, const char *path, const char *iface,
                       const char *signal, GVariant *params, gpointer data)
{
    Clock *c = data;
    guint32 id = 0;
    const char *action = NULL;
    g_variant_get(params, "(u&s)", &id, &action);
    const char *day = g_hash_table_lookup(c->notifications, GUINT_TO_POINTER(id));
    if (day && g_str_equal(action, "default"))
        app_action(c, "open", g_variant_new_string(day));
}

static void
on_notification_closed(GDBusConnection *bus, const char *sender, const char *path, const char *iface,
                       const char *signal, GVariant *params, gpointer data)
{
    Clock *c = data;
    guint32 id = 0, reason = 0;
    g_variant_get(params, "(uu)", &id, &reason);
    g_hash_table_remove(c->notifications, GUINT_TO_POINTER(id));
}

static void
remind(Clock *c, GArray *due, GDateTime *now)
{
    if (!c->bus || !due)
        return;
    gboolean changed = FALSE;
    for (guint i = 0; i < due->len; i++) {
        CcAlarm *a = &g_array_index(due, CcAlarm, i);
        char *key = cc_alarm_key(a);
        if (g_hash_table_contains(c->notified, key)) {
            g_free(key);
            continue;
        }
        notify(c, a, now);
        g_hash_table_insert(c->notified, key, g_memdup2(&a->trigger, sizeof a->trigger));
        changed = TRUE;
    }
    if (changed)
        notified_save(c, g_date_time_to_unix(now));
}

static void
tick(Clock *c)
{
    GDateTime *now = g_date_time_new_now_local();
    if (!c->events_day || !cc_same_day(now, c->events_day))
        refresh_events(c, now);
    GArray *due = c->events ? cc_agenda_alarms_due(c->events, now) : NULL;
    remind(c, due, now);
    redraw(c, now, due);
    if (due)
        g_array_unref(due);
    arm(c, next_wake(c, now));
    g_date_time_unref(now);
}

/* ---- settings -------------------------------------------------------------- */

static void
wlm_write(Clock *c)
{
    if (!c->wlmaker)
        return;
    char *text = cc_settings_to_wlmaker(&c->settings);
    if (g_strcmp0(text, c->wlm_written) == 0) {
        g_free(text);
        return;
    }
    GError *err = NULL;
    if (g_file_set_contents_full(c->wlm_path, text, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &err)) {
        g_free(c->wlm_written);
        c->wlm_written = text;
    } else {
        g_warning("%s", err->message);
        g_error_free(err);
        g_free(text);
    }
}

static void
save_settings(Clock *c)
{
    GError *err = NULL;
    if (!cc_settings_save(&c->settings, c->settings_path, &err)) {
        g_warning("%s", err->message);
        g_error_free(err);
    }
    wlm_write(c);
}

static void
load_settings(Clock *c)
{
    GError *err = NULL;
    if (!cc_settings_load(&c->settings, c->settings_path, &err)) {
        g_warning("%s: %s", c->settings_path, err->message);
        g_error_free(err);
    }
}

static void
on_settings_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, Clock *c)
{
    if (e != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && e != G_FILE_MONITOR_EVENT_CREATED &&
        e != G_FILE_MONITOR_EVENT_RENAMED && e != G_FILE_MONITOR_EVENT_MOVED_IN && e != G_FILE_MONITOR_EVENT_DELETED)
        return;
    CcSettings before = c->settings;
    load_settings(c);
    if (memcmp(&before, &c->settings, sizeof before) != 0) {
        wlm_write(c);
        tick(c);
    }
}

/* What the user picked in wlmaker's menu. */
static void
on_wlm_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, Clock *c)
{
    if (e != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && e != G_FILE_MONITOR_EVENT_CREATED &&
        e != G_FILE_MONITOR_EVENT_RENAMED && e != G_FILE_MONITOR_EVENT_MOVED_IN)
        return;
    char *text = NULL;
    if (!g_file_get_contents(c->wlm_path, &text, NULL, NULL))
        return;
    if (g_strcmp0(text, c->wlm_written) != 0 && cc_settings_from_wlmaker(&c->settings, text)) {
        save_settings(c);
        tick(c);
    }
    g_free(text);
}

static GFileMonitor *
watch(const char *path, gboolean directory, GCallback cb, Clock *c)
{
    GFile *f = g_file_new_for_path(path);
    GFileMonitor *m = directory ? g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL)
                                : g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    g_object_unref(f);
    if (m)
        g_signal_connect(m, "changed", cb, c);
    return m;
}

/* The city of the time zone, for sunrise and sunset; a zone tzdata places
 * nowhere (UTC) shows neither. */
static void
locate(Clock *c)
{
    GTimeZone *tz = g_time_zone_new_local();
    const char *dir = g_getenv("TZDIR");
    c->located = cc_sun_zone_position(dir ? dir : "/usr/share/zoneinfo", g_time_zone_get_identifier(tz),
                                      &c->latitude, &c->longitude);
    g_time_zone_unref(tz);
}

/* A new local time zone, set while running: GLib reads /etc/localtime again
 * on its own, but the city and the day's events were taken in the old one. */
static void
on_zone_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, Clock *c)
{
    if (e == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED)
        return;
    locate(c);
    g_clear_pointer(&c->events_day, g_date_time_unref); /* tick() refreshes */
    tick(c);
}

/* ---- pointer ---------------------------------------------------------------- */

/* The Window Maker icon our window sits in; None under wlmaker or with no
 * window manager. */
static Window
wm_parent(Clock *c)
{
    Window root, parent = None, *kids = NULL;
    unsigned n = 0;
    if (!XQueryTree(c->dpy, c->icon, &root, &parent, &kids, &n))
        return None;
    if (kids)
        XFree(kids);
    return parent == c->root ? None : parent;
}

/* Hands a press to Window Maker, which then moves the icon: a synthetic
 * press on its icon, after giving up our implicit grab. */
static gboolean
wm_forward(Clock *c, unsigned button, int x, int y, int xr, int yr)
{
    Window parent = wm_parent(c), child;
    if (parent == None)
        return FALSE;
    int px = x, py = y;
    XTranslateCoordinates(c->dpy, c->icon, parent, x, y, &px, &py, &child);
    XUngrabPointer(c->dpy, CurrentTime);
    XEvent ev = { 0 };
    ev.xbutton = (XButtonEvent){ .type = ButtonPress, .display = c->dpy, .window = parent, .root = c->root,
                                 .time = CurrentTime, .x = px, .y = py, .x_root = xr, .y_root = yr,
                                 .button = button, .same_screen = True };
    XSendEvent(c->dpy, parent, False, ButtonPressMask, &ev);
    XFlush(c->dpy);
    return TRUE;
}

static void
step_layout(Clock *c, int delta)
{
    c->settings.layout = (c->settings.layout + CC_LAYOUT_COUNT + delta) % CC_LAYOUT_COUNT;
    save_settings(c);
    tick(c);
}

static void
hover_cancel(Clock *c)
{
    if (c->hover_id) {
        g_source_remove(c->hover_id);
        c->hover_id = 0;
    }
}

static gboolean
hover_timeout(gpointer data)
{
    Clock *c = data;
    c->hover_id = 0;
    int x = 0, y = 0;
    Window child;
    XTranslateCoordinates(c->dpy, c->icon, c->root, 0, 0, &x, &y, &child);
    c->popup_asked = TRUE;
    app_action(c, "popup", g_variant_new("(iiii)", x, y, CC_TILE, CC_TILE));
    return G_SOURCE_REMOVE;
}

static void
on_press(Clock *c, XButtonEvent *ev)
{
    hover_cancel(c);
    switch (ev->button) {
    case Button4:
    case Button5:
        step_layout(c, ev->button == Button4 ? -1 : 1);
        return;
    case Button1:
        c->pressed = Button1;
        c->dragged = FALSE;
        c->press_x = ev->x;
        c->press_y = ev->y;
        c->press_xr = ev->x_root;
        c->press_yr = ev->y_root;
        return;
    case Button3:
        /* the menu opens on the release: our implicit grab holds the pointer
         * until then, and the menu's own grab would fail */
        c->menu_pending = TRUE;
        return;
    default:
        return;
    }
}

static void
on_motion(Clock *c, XMotionEvent *ev)
{
    if (c->pressed != Button1 || c->dragged)
        return;
    if (abs(ev->x - c->press_x) > DRAG_THRESHOLD || abs(ev->y - c->press_y) > DRAG_THRESHOLD) {
        c->dragged = TRUE;
        if (wm_forward(c, Button1, c->press_x, c->press_y, c->press_xr, c->press_yr))
            c->pressed = 0;
    }
}

static void
on_release(Clock *c, XButtonEvent *ev)
{
    switch (ev->button) {
    case Button1: {
        gboolean click = c->pressed == Button1 && !c->dragged;
        c->pressed = 0;
        if (click && ev->x >= 0 && ev->y >= 0 && ev->x < CC_TILE && ev->y < CC_TILE)
            step_layout(c, 1);
        return;
    }
    case Button2:
        app_action(c, "open", g_variant_new_string(""));
        return;
    case Button3:
        if (c->menu_pending) {
            c->menu_pending = FALSE;
            app_action(c, "menu", g_variant_new("(iiuu)", ev->x_root, ev->y_root, (guint32)ev->time,
                                                (guint32)c->icon));
        }
        return;
    default:
        return;
    }
}

static void
handle_event(Clock *c, XEvent *ev)
{
    switch (ev->type) {
    case ButtonPress:
        on_press(c, &ev->xbutton);
        break;
    case ButtonRelease:
        on_release(c, &ev->xbutton);
        break;
    case MotionNotify:
        on_motion(c, &ev->xmotion);
        break;
    case EnterNotify:
        if (ev->xcrossing.mode == NotifyNormal && c->settings.hover_ms > 0 && !c->hover_id && !c->pressed)
            c->hover_id = g_timeout_add(c->settings.hover_ms, hover_timeout, c);
        break;
    case LeaveNotify:
        if (ev->xcrossing.mode != NotifyNormal)
            break;
        hover_cancel(c);
        if (c->popup_asked) {
            c->popup_asked = FALSE;
            app_action(c, "popup-away", NULL);
        }
        break;
    default:
        break;
    }
}

/* ---- X connection as a main-loop source ---------------------------------------- */

typedef struct {
    GSource source;
    Clock *clock;
    gpointer tag;
} XSource;

static gboolean
x_prepare(GSource *s, int *timeout)
{
    Display *dpy = ((XSource *)s)->clock->dpy;
    *timeout = -1;
    XFlush(dpy);
    return XQLength(dpy) > 0;
}

static gboolean
x_check(GSource *s)
{
    XSource *x = (XSource *)s;
    return XQLength(x->clock->dpy) > 0 || (g_source_query_unix_fd(s, x->tag) & G_IO_IN);
}

static gboolean
x_dispatch(GSource *s, GSourceFunc cb, gpointer data)
{
    Clock *c = ((XSource *)s)->clock;
    while (XPending(c->dpy)) {
        XEvent ev;
        XNextEvent(c->dpy, &ev);
        handle_event(c, &ev);
    }
    return G_SOURCE_CONTINUE;
}

static GSourceFuncs x_funcs = { x_prepare, x_check, x_dispatch, NULL, NULL, NULL };

/* ---- startup ------------------------------------------------------------------ */

static void
create_windows(Clock *c, int argc, char **argv)
{
    int scr = DefaultScreen(c->dpy);
    c->root = RootWindow(c->dpy, scr);
    XSetWindowAttributes a = { .background_pixel = BlackPixel(c->dpy, scr) };
    c->leader = XCreateWindow(c->dpy, c->root, 0, 0, 1, 1, 0, CopyFromParent, InputOutput, CopyFromParent,
                              CWBackPixel, &a);
    /* 32 bits: the face's alpha reaches a compositor, as Xwayland's */
    XVisualInfo argb;
    if (XMatchVisualInfo(c->dpy, scr, 32, TrueColor, &argb)) {
        c->depth = argb.depth;
        c->visual = argb.visual;
        a.colormap = XCreateColormap(c->dpy, c->root, c->visual, AllocNone);
        a.background_pixel = a.border_pixel = 0;
        c->icon = XCreateWindow(c->dpy, c->root, 0, 0, CC_TILE, CC_TILE, 0, c->depth, InputOutput, c->visual,
                                CWBackPixel | CWBorderPixel | CWColormap, &a);
    } else {
        g_warning("No 32-bit visual: a compositor shows the face's transparent parts black");
        c->depth = DefaultDepth(c->dpy, scr);
        c->visual = DefaultVisual(c->dpy, scr);
        c->icon = XCreateWindow(c->dpy, c->root, 0, 0, CC_TILE, CC_TILE, 0, CopyFromParent, InputOutput,
                                CopyFromParent, CWBackPixel, &a);
    }
    XClassHint ch = { NAME, "DockApp" };
    XSetClassHint(c->dpy, c->leader, &ch);
    XSetClassHint(c->dpy, c->icon, &ch);
    XStoreName(c->dpy, c->leader, _("Clock & Calendar"));
    XSizeHints sh = { .flags = PMinSize | PMaxSize | USPosition, .min_width = CC_TILE, .max_width = CC_TILE,
                      .min_height = CC_TILE, .max_height = CC_TILE };
    XSetWMNormalHints(c->dpy, c->leader, &sh);
    XWMHints wh = { .flags = StateHint | IconWindowHint | WindowGroupHint, .initial_state = WithdrawnState,
                    .icon_window = c->icon, .window_group = c->leader };
    XSetWMHints(c->dpy, c->leader, &wh);
    XSetCommand(c->dpy, c->leader, argv, argc); /* the Command Window Maker stores */
    /* wlmaker ends a dock-app dragged off the docks with SIGTERM to this
     * process; EWMH pairs the PID with the machine it is valid on. */
    char *host = (char *)g_get_host_name();
    XTextProperty machine;
    if (XStringListToTextProperty(&host, 1, &machine)) {
        XSetWMClientMachine(c->dpy, c->leader, &machine);
        XFree(machine.value);
    }
    long pid = getpid();
    Atom net_wm_pid = XInternAtom(c->dpy, "_NET_WM_PID", False);
    XChangeProperty(c->dpy, c->leader, net_wm_pid, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&pid, 1);
    XSelectInput(c->dpy, c->icon,
                 ButtonPressMask | ButtonReleaseMask | Button1MotionMask | EnterWindowMask | LeaveWindowMask);
    /* The margin around the face shows the Dock's tile. Xwayland's compositor
     * blends the face's alpha, but may read the shape only once, as the window
     * maps (wlmaker does): there the shape stays the face's square. */
    int opcode, event, error;
    c->shape_follows_face = !XQueryExtension(c->dpy, "XWAYLAND", &opcode, &event, &error);
    XRectangle face = { CC_FACE_X, CC_FACE_X, CC_FACE_SIZE, CC_FACE_SIZE };
    XShapeCombineRectangles(c->dpy, c->icon, ShapeBounding, 0, 0, &face, 1, ShapeSet, Unsorted);
}

/* One tile per session: a second start leaves. */
static gboolean
own_bus_name(Clock *c)
{
    GError *err = NULL;
    c->bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!c->bus) {
        g_warning("D-Bus: %s", err->message);
        g_error_free(err);
        return TRUE;
    }
    GVariant *r = g_dbus_connection_call_sync(c->bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                              "org.freedesktop.DBus", "RequestName",
                                              g_variant_new("(su)", SELF_BUS_NAME, 4 /* DO_NOT_QUEUE */),
                                              G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, &err);
    if (!r) {
        g_warning("D-Bus: %s", err->message);
        g_error_free(err);
        return TRUE;
    }
    guint32 reply = 0;
    g_variant_get(r, "(u)", &reply);
    g_variant_unref(r);
    return reply == 1; /* PRIMARY_OWNER */
}

int
main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    bindtextdomain(GETTEXT_PACKAGE, LOCALEDIR);
    bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
    textdomain(GETTEXT_PACKAGE);

    Clock clock = { .timer_fd = -1 }, *c = &clock;
    if (!own_bus_name(c)) {
        g_printerr("%s: already running\n", NAME);
        return 0;
    }
    c->dpy = XOpenDisplay(NULL);
    if (!c->dpy) {
        g_printerr("%s: cannot open the X display\n", NAME);
        return 1;
    }
    /* under wlmaker (XWayland) its own menu edits the settings */
    c->wlmaker = g_getenv("WAYLAND_DISPLAY") != NULL;

    c->settings_path = cc_settings_path();
    load_settings(c);
    locate(c);
    c->zone_monitor = watch("/etc/localtime", FALSE, G_CALLBACK(on_zone_changed), c);
    c->settings_monitor = watch(c->settings_path, FALSE, G_CALLBACK(on_settings_changed), c);
    if (c->wlmaker) {
        char *dir = g_build_filename(g_get_user_config_dir(), "wlmaker", NULL);
        g_mkdir_with_parents(dir, 0700);
        c->wlm_path = g_build_filename(dir, NAME ".plist", NULL);
        g_free(dir);
        c->wlm_monitor = watch(c->wlm_path, FALSE, G_CALLBACK(on_wlm_changed), c);
        wlm_write(c);
    }

    c->calendars_dir = cc_calendars_dir();
    g_mkdir_with_parents(c->calendars_dir, 0700);
    c->store_monitor = watch(c->calendars_dir, TRUE, G_CALLBACK(on_store_changed), c);
    c->calendars_path = cc_calendars_path();
    load_calendars(c);
    schedule_sync(c);
    if (!c->calendars)
        c->calendars = g_ptr_array_new();
    c->calendars_monitor = watch(c->calendars_path, FALSE, G_CALLBACK(on_store_changed), c);
    GNetworkMonitor *network = g_network_monitor_get_default();
    c->online = g_network_monitor_get_network_available(network);
    g_signal_connect(network, "network-changed", G_CALLBACK(on_network_changed), c);
    GError *err = NULL;
    GDBusConnection *system = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (system)
        g_dbus_connection_signal_subscribe(system, "org.freedesktop.login1", "org.freedesktop.login1.Manager",
                                           "PrepareForSleep", "/org/freedesktop/login1", NULL,
                                           G_DBUS_SIGNAL_FLAGS_NONE, on_prepare_for_sleep, c, NULL);
    else
        g_warning("D-Bus: %s; no sync after a resume", err->message);
    g_clear_error(&err);

    c->notified = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    c->notifications = g_hash_table_new_full(NULL, NULL, NULL, g_free);
    c->notified_path = g_build_filename(g_get_user_state_dir(), NAME, "reminded", NULL);
    notified_load(c);
    if (c->bus) {
        g_dbus_connection_signal_subscribe(c->bus, "org.freedesktop.Notifications", "org.freedesktop.Notifications",
                                           "ActionInvoked", "/org/freedesktop/Notifications", NULL,
                                           G_DBUS_SIGNAL_FLAGS_NONE, on_notification_action, c, NULL);
        g_dbus_connection_signal_subscribe(c->bus, "org.freedesktop.Notifications", "org.freedesktop.Notifications",
                                           "NotificationClosed", "/org/freedesktop/Notifications", NULL,
                                           G_DBUS_SIGNAL_FLAGS_NONE, on_notification_closed, c, NULL);
    }

    create_windows(c, argc, argv);
    c->timer_fd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
    if (c->timer_fd < 0) {
        g_printerr("%s: timerfd: %s\n", NAME, g_strerror(errno));
        return 1;
    }
    g_unix_fd_add(c->timer_fd, G_IO_IN, on_timer, c);
    tick(c);
    XMapWindow(c->dpy, c->leader);
    XFlush(c->dpy);

    GSource *xs = g_source_new(&x_funcs, sizeof(XSource));
    ((XSource *)xs)->clock = c;
    ((XSource *)xs)->tag = g_source_add_unix_fd(xs, ConnectionNumber(c->dpy), G_IO_IN);
    g_source_attach(xs, NULL);

    c->loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(c->loop);
    return 0;
}
