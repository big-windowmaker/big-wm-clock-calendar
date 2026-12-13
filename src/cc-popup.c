/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The popup beside the tile: the date, the month with the days that have
 * events, and the agenda (now, later today, tomorrow; or the day picked in
 * the month). It never takes the focus while the pointer only rests on it;
 * on X11, after a click inside it holds the pointer and the keyboard, as a
 * menu does: Esc, its close button, a click outside or the pointer staying
 * away for IDLE_MS closes it. Under wlmaker the pointer leaving closes it.
 */
#include "cc-app.h"

#include <glib/gi18n.h>

#define AWAY_MS 350
#define IDLE_MS 10000
#define GAP 4
#define WIDTH 300
#define ROWS_PER_SECTION 6

struct _CcPopup {
    CcApp *app;
    GtkWidget *win, *weekday, *date, *calendar, *list;
    GtkSizeGroup *times;
    GtkGesture *press;
    GdkRectangle tile;
    GPtrArray *events; /* what the list shows */
    GDateTime *day;    /* the day picked in the month; NULL: today */
    guint away_id, idle_id;
    gint64 away_since;  /* when the pointer left (monotonic) */
    gboolean left_tile; /* the last leave: the tile's, or the popup's */
    gboolean over;      /* the pointer is on the popup, by its crossing events */
    gboolean grabbed, held, syncing;
};

static void rebuild(CcPopup *p);

/* ---- showing and hiding --------------------------------------------------- */

void
cc_popup_hide(CcPopup *p)
{
    g_clear_handle_id(&p->away_id, g_source_remove);
    g_clear_handle_id(&p->idle_id, g_source_remove);
    if (p->grabbed) {
        gdk_seat_ungrab(gdk_display_get_default_seat(gdk_display_get_default()));
        p->grabbed = FALSE;
    }
    gtk_widget_hide(p->win);
    p->over = FALSE;
    if (p->held) {
        p->held = FALSE;
        g_application_release(G_APPLICATION(p->app->app));
    }
}

static gboolean
inside(const GdkRectangle *r, int x, int y)
{
    return x >= r->x && y >= r->y && x < r->x + r->width && y < r->y + r->height;
}

/* Under XWayland, with the pointer over a Wayland surface, the X server still
 * reports the last position over an X window. Whether the pointer is on the
 * popup comes from its crossing events; the position only tells the tile,
 * and only for the hover delay: the dock-app asks for the popup again after
 * it, and past it the position is that stale one, at the edge of a tile the
 * pointer left. */
static gboolean
away_check(gpointer data)
{
    CcPopup *p = data;
    p->away_id = 0;
    if (p->over)
        return G_SOURCE_REMOVE;
    GdkDevice *pointer = gdk_seat_get_pointer(gdk_display_get_default_seat(gdk_display_get_default()));
    int x = 0, y = 0;
    gdk_device_get_position(pointer, NULL, &x, &y);
    gboolean stay;
    if (g_getenv("WAYLAND_DISPLAY")) {
        gint64 wait = (gint64)(p->app->settings.hover_ms + AWAY_MS) * G_TIME_SPAN_MILLISECOND;
        stay = !p->left_tile && inside(&p->tile, x, y) && g_get_monotonic_time() - p->away_since < wait;
    } else {
        /* X11 reports the real position; another client's grab (a WM menu, a
         * screenshot) sends a leave with the pointer still on the popup. */
        GdkRectangle win;
        gdk_window_get_frame_extents(gtk_widget_get_window(p->win), &win);
        stay = inside(&win, x, y) || inside(&p->tile, x, y);
    }
    if (stay)
        p->away_id = g_timeout_add(AWAY_MS, away_check, p);
    else
        cc_popup_hide(p);
    return G_SOURCE_REMOVE;
}

static void
away(CcPopup *p, gboolean left_tile)
{
    if (!gtk_widget_get_visible(p->win) || p->grabbed)
        return;
    p->left_tile = left_tile;
    p->away_since = g_get_monotonic_time();
    if (!p->away_id)
        p->away_id = g_timeout_add(AWAY_MS, away_check, p);
}

void
cc_popup_away(CcPopup *p)
{
    away(p, TRUE);
}

static void
place(CcPopup *p)
{
    GtkRequisition size;
    gtk_widget_get_preferred_size(p->win, NULL, &size);
    GdkDisplay *display = gdk_display_get_default();
    GdkMonitor *monitor = gdk_display_get_monitor_at_point(display, p->tile.x + p->tile.width / 2,
                                                           p->tile.y + p->tile.height / 2);
    GdkRectangle area;
    gdk_monitor_get_workarea(monitor, &area);
    /* beside the tile, toward the middle of the monitor; never over it */
    gboolean left = p->tile.x + p->tile.width / 2 > area.x + area.width / 2;
    int x = left ? p->tile.x - size.width - GAP : p->tile.x + p->tile.width + GAP;
    int y = p->tile.y;
    x = CLAMP(x, area.x, MAX(area.x, area.x + area.width - size.width));
    y = CLAMP(y, area.y, MAX(area.y, area.y + area.height - size.height));
    gtk_window_move(GTK_WINDOW(p->win), x, y);
}

void
cc_popup_show(CcPopup *p, const GdkRectangle *tile)
{
    g_clear_handle_id(&p->away_id, g_source_remove);
    g_clear_handle_id(&p->idle_id, g_source_remove);
    p->tile = *tile;
    if (gtk_widget_get_visible(p->win))
        return;
    g_clear_pointer(&p->day, g_date_time_unref);
    GDateTime *now = g_date_time_new_now_local();
    p->syncing = TRUE;
    gtk_calendar_select_month(GTK_CALENDAR(p->calendar), g_date_time_get_month(now) - 1, g_date_time_get_year(now));
    gtk_calendar_select_day(GTK_CALENDAR(p->calendar), g_date_time_get_day_of_month(now));
    p->syncing = FALSE;
    g_date_time_unref(now);
    rebuild(p);
    place(p);
    gtk_widget_show(p->win);
    if (!p->held) {
        p->held = TRUE;
        g_application_hold(G_APPLICATION(p->app->app));
    }
}

/* ---- the pointer and the keyboard ------------------------------------------ */

static void
on_press(GtkGestureMultiPress *g, int n, double x, double y, CcPopup *p)
{
    GtkAllocation a;
    gtk_widget_get_allocation(p->win, &a);
    if (x < 0 || y < 0 || x >= a.width || y >= a.height) {
        cc_popup_hide(p); /* a click outside, while holding the pointer */
        return;
    }
    if (p->grabbed)
        return;
    if (p->away_id) {
        g_source_remove(p->away_id);
        p->away_id = 0;
    }
    /* Under wlmaker the X server sees neither a click outside nor a key (the
     * keyboard stays with the focused window): no grab, the pointer leaving
     * closes the popup. */
    if (g_getenv("WAYLAND_DISPLAY"))
        return;
    GdkSeat *seat = gdk_display_get_default_seat(gdk_display_get_default());
    p->grabbed = gdk_seat_grab(seat, gtk_widget_get_window(p->win), GDK_SEAT_CAPABILITY_ALL, TRUE, NULL,
                               gtk_get_current_event(), NULL, NULL) == GDK_GRAB_SUCCESS;
}

static gboolean
on_key(GtkWidget *w, GdkEventKey *ev, CcPopup *p)
{
    if (ev->keyval == GDK_KEY_Escape) {
        cc_popup_hide(p);
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

static gboolean
idle_timeout(gpointer data)
{
    CcPopup *p = data;
    p->idle_id = 0;
    cc_popup_hide(p);
    return G_SOURCE_REMOVE;
}

static gboolean
on_crossing(GtkWidget *w, GdkEventCrossing *ev, CcPopup *p)
{
    if (ev->detail == GDK_NOTIFY_INFERIOR || !gtk_widget_get_visible(p->win))
        return GDK_EVENT_PROPAGATE;
    p->over = ev->type == GDK_ENTER_NOTIFY;
    if (p->over) {
        g_clear_handle_id(&p->away_id, g_source_remove);
        g_clear_handle_id(&p->idle_id, g_source_remove);
    } else if (p->grabbed) {
        if (!p->idle_id)
            p->idle_id = g_timeout_add(IDLE_MS, idle_timeout, p);
    } else {
        away(p, FALSE);
    }
    return GDK_EVENT_PROPAGATE;
}

/* Another grab took the pointer: it closes as when not held. */
static gboolean
on_grab_broken(GtkWidget *w, GdkEventGrabBroken *ev, CcPopup *p)
{
    p->grabbed = FALSE;
    g_clear_handle_id(&p->idle_id, g_source_remove);
    if (!p->over)
        away(p, FALSE); /* taken by another client (a locker, the WM) with the pointer outside */
    return GDK_EVENT_PROPAGATE;
}

/* ---- the content --------------------------------------------------------------- */

static GDateTime *
picked_day(CcPopup *p)
{
    if (p->day)
        return g_date_time_ref(p->day);
    GDateTime *now = g_date_time_new_now_local(), *day = cc_day_start(now);
    g_date_time_unref(now);
    return day;
}

static char *
capitalized(const char *s)
{
    gunichar c = g_utf8_get_char(s);
    char head[8] = { 0 };
    g_unichar_to_utf8(g_unichar_totitle(c), head);
    return g_strconcat(head, g_utf8_next_char(s), NULL);
}

static void
mark_month(CcPopup *p)
{
    GtkCalendar *cal = GTK_CALENDAR(p->calendar);
    guint year, month, day;
    gtk_calendar_get_date(cal, &year, &month, &day);
    gtk_calendar_clear_marks(cal);
    GDateTime *from = g_date_time_new_local(year, month + 1, 1, 0, 0, 0);
    GDateTime *to = g_date_time_add_months(from, 1);
    GPtrArray *events = cc_app_events(p->app, from, to);
    int days = g_date_get_days_in_month(month + 1, year);
    for (guint i = 0; i < events->len; i++) {
        CcEvent *e = events->pdata[i];
        /* every day of the month the event covers (its end is exclusive) */
        GDateTime *end = g_date_time_add_seconds(e->end, -1);
        int first = g_date_time_compare(e->start, from) < 0 ? 1 : g_date_time_get_day_of_month(e->start);
        int last = g_date_time_compare(end, to) >= 0 ? days : g_date_time_get_day_of_month(end);
        if (g_date_time_compare(end, e->start) < 0) /* a moment */
            last = first;
        for (int d = first; d <= last; d++)
            gtk_calendar_mark_day(cal, d);
        g_date_time_unref(end);
    }
    g_ptr_array_unref(events);
    g_date_time_unref(to);
    g_date_time_unref(from);
}

static void
add_header(CcPopup *p, const char *title)
{
    GtkWidget *l = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    PangoAttrList *attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    pango_attr_list_insert(attrs, pango_attr_scale_new(PANGO_SCALE_SMALL));
    gtk_label_set_attributes(GTK_LABEL(l), attrs);
    pango_attr_list_unref(attrs);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_widget_set_margin_top(l, 4);
    gtk_container_add(GTK_CONTAINER(row), l);
    gtk_container_add(GTK_CONTAINER(p->list), row);
}

static void
add_event(CcPopup *p, CcEvent *e, GDateTime *day)
{
    char *dot = cc_app_dot(p->app, e->calendar), *span = cc_app_span(p->app, e, day);
    char *markup = g_markup_printf_escaped(" %s", span);
    char *time = g_strconcat(dot, markup, NULL);
    GtkWidget *t = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(t), time);
    gtk_label_set_xalign(GTK_LABEL(t), 0);
    gtk_size_group_add_widget(p->times, t);
    GtkWidget *title = gtk_label_new(e->summary && *e->summary ? e->summary : C_("face", "Event"));
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(title, TRUE);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_container_add(GTK_CONTAINER(box), t);
    gtk_container_add(GTK_CONTAINER(box), title);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_container_add(GTK_CONTAINER(row), box);
    const CcCalendar *c = cc_app_calendar(p->app, e->calendar);
    GString *tip = g_string_new(c ? c->name : e->calendar);
    if (e->location && *e->location)
        g_string_append_printf(tip, "\n%s", e->location);
    gtk_widget_set_tooltip_text(row, tip->str);
    g_string_free(tip, TRUE);
    g_object_set_data(G_OBJECT(row), "event", e);
    gtk_container_add(GTK_CONTAINER(p->list), row);
    g_free(dot);
    g_free(span);
    g_free(markup);
    g_free(time);
}

static void
add_note(CcPopup *p, const char *text, GDateTime *open_day)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), open_day != NULL);
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
    if (open_day)
        g_object_set_data_full(G_OBJECT(row), "day", g_date_time_ref(open_day), (GDestroyNotify)g_date_time_unref);
    gtk_container_add(GTK_CONTAINER(row), l);
    gtk_container_add(GTK_CONTAINER(p->list), row);
}

/* A section: its events (those include() accepts), at most ROWS_PER_SECTION,
 * then a row opening the day in the calendar. */
typedef gboolean (*Include)(const CcEvent *e, GDateTime *now);

static gboolean
is_now(const CcEvent *e, GDateTime *now)
{
    return e->all_day || g_date_time_compare(e->start, now) <= 0;
}

static gboolean
is_later(const CcEvent *e, GDateTime *now)
{
    return !e->all_day && g_date_time_compare(e->start, now) > 0;
}

static gboolean
is_any(const CcEvent *e, GDateTime *now)
{
    return TRUE;
}

static int
section(CcPopup *p, const char *title, GPtrArray *events, Include include, GDateTime *now, GDateTime *day)
{
    int shown = 0, more = 0;
    for (guint i = 0; i < events->len; i++) {
        CcEvent *e = events->pdata[i];
        if (!include(e, now))
            continue;
        if (shown == 0 && title)
            add_header(p, title);
        if (shown < ROWS_PER_SECTION) {
            add_event(p, e, day);
            shown++;
        } else {
            more++;
        }
    }
    if (more) {
        char *t = g_strdup_printf(g_dngettext(NULL, "%d more…", "%d more…", more), more);
        add_note(p, t, day);
        g_free(t);
    }
    return shown;
}

static void
rebuild(CcPopup *p)
{
    GDateTime *now = g_date_time_new_now_local(), *day = picked_day(p);
    GDateTime *today = cc_day_start(now);
    gboolean is_today = g_date_time_equal(day, today);
    char *wd = g_date_time_format(day, "%A"), *head = capitalized(wd);
    /* TRANSLATORS: the date under the weekday in the popup (strftime) */
    char *date = g_date_time_format(day, C_("popup", "%B %-d, %Y"));
    gtk_label_set_text(GTK_LABEL(p->weekday), head);
    gtk_label_set_text(GTK_LABEL(p->date), date);
    g_free(wd);
    g_free(head);
    g_free(date);

    cc_clear(p->list);
    g_clear_pointer(&p->events, g_ptr_array_unref);
    GDateTime *next = g_date_time_add_days(day, 1), *after = g_date_time_add_days(day, 2);
    GPtrArray *one = cc_app_events(p->app, day, next);
    if (is_today) {
        /* still running or still to come */
        GPtrArray *left = g_ptr_array_new_with_free_func((GDestroyNotify)cc_event_free);
        for (guint i = 0; i < one->len; i++) {
            CcEvent *e = one->pdata[i];
            if (g_date_time_compare(e->end, now) > 0 || (e->all_day))
                g_ptr_array_add(left, cc_event_copy(e));
        }
        int n = section(p, C_("popup", "Now"), left, is_now, now, day);
        n += section(p, C_("popup", "Later today"), left, is_later, now, day);
        if (n == 0)
            add_note(p, _("Nothing more today"), NULL);
        GPtrArray *tomorrow = cc_app_events(p->app, next, after);
        if (tomorrow->len)
            section(p, C_("popup", "Tomorrow"), tomorrow, is_any, now, next);
        g_ptr_array_extend_and_steal(left, tomorrow);
        g_ptr_array_unref(one);
        p->events = left;
    } else {
        if (section(p, NULL, one, is_any, now, day) == 0)
            add_note(p, _("No events"), NULL);
        p->events = one;
    }
    gtk_widget_show_all(p->list);
    g_date_time_unref(next);
    g_date_time_unref(after);
    g_date_time_unref(today);
    g_date_time_unref(day);
    g_date_time_unref(now);
    mark_month(p);
}

void
cc_popup_refresh(CcPopup *p)
{
    if (gtk_widget_get_visible(p->win)) {
        rebuild(p);
        place(p);
    }
}

static void
on_day_selected(GtkCalendar *cal, CcPopup *p)
{
    if (p->syncing)
        return;
    guint y, m, d;
    gtk_calendar_get_date(cal, &y, &m, &d);
    g_clear_pointer(&p->day, g_date_time_unref);
    p->day = g_date_time_new_local(y, m + 1, d, 0, 0, 0);
    rebuild(p);
}

static void
on_month_changed(GtkCalendar *cal, CcPopup *p)
{
    if (!p->syncing)
        mark_month(p);
}

static void
on_day_double_click(GtkCalendar *cal, CcPopup *p)
{
    GDateTime *day = picked_day(p);
    cc_popup_hide(p);
    cc_window_present(p->app, day);
    g_date_time_unref(day);
}

static void
on_row(GtkListBox *box, GtkListBoxRow *row, CcPopup *p)
{
    CcEvent *e = g_object_get_data(G_OBJECT(row), "event");
    GDateTime *day = g_object_get_data(G_OBJECT(row), "day");
    if (day) {
        day = g_date_time_ref(day);
        cc_popup_hide(p);
        cc_window_present(p->app, day);
        g_date_time_unref(day);
    } else if (e) {
        CcEvent *copy = cc_event_copy(e);
        cc_popup_hide(p);
        cc_editor_run(p->app, NULL, copy, NULL);
        cc_event_free(copy);
    }
}

static void
on_new(GtkButton *b, CcPopup *p)
{
    GDateTime *day = p->day ? g_date_time_ref(p->day) : NULL;
    cc_popup_hide(p);
    cc_editor_run(p->app, NULL, NULL, day);
    if (day)
        g_date_time_unref(day);
}

static void
on_close(GtkButton *b, CcPopup *p)
{
    cc_popup_hide(p);
}

static void
on_open(GtkButton *b, CcPopup *p)
{
    GDateTime *day = p->day ? g_date_time_ref(p->day) : NULL;
    cc_popup_hide(p);
    cc_window_present(p->app, day);
    if (day)
        g_date_time_unref(day);
}

CcPopup *
cc_popup_new(CcApp *app)
{
    CcPopup *p = g_new0(CcPopup, 1);
    p->app = app;
    p->win = gtk_window_new(GTK_WINDOW_POPUP);
    gtk_window_set_type_hint(GTK_WINDOW(p->win), GDK_WINDOW_TYPE_HINT_TOOLTIP);
    gtk_window_set_default_size(GTK_WINDOW(p->win), WIDTH, -1);
    gtk_window_set_title(GTK_WINDOW(p->win), _("Agenda"));
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, ".cc-popup { border: 1px solid alpha(black, 0.4); }"
                                         ".cc-popup list { background: transparent; }", -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    GtkStyleContext *sc = gtk_widget_get_style_context(p->win);
    gtk_style_context_add_class(sc, "cc-popup");
    gtk_style_context_add_class(sc, "background");

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    g_object_set(box, "margin", 10, NULL);
    gtk_widget_set_size_request(box, WIDTH - 20, -1);
    p->weekday = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(p->weekday), 0);
    PangoAttrList *attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    pango_attr_list_insert(attrs, pango_attr_scale_new(PANGO_SCALE_LARGE));
    gtk_label_set_attributes(GTK_LABEL(p->weekday), attrs);
    pango_attr_list_unref(attrs);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
    gtk_widget_set_valign(close, GTK_ALIGN_START);
    gtk_widget_set_tooltip_text(close, _("Close"));
    atk_object_set_name(gtk_widget_get_accessible(close), _("Close"));
    g_signal_connect(close, "clicked", G_CALLBACK(on_close), p);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(head), p->weekday, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(head), close, FALSE, FALSE, 0);
    p->date = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(p->date), 0);
    p->calendar = gtk_calendar_new();
    g_signal_connect(p->calendar, "day-selected", G_CALLBACK(on_day_selected), p);
    g_signal_connect(p->calendar, "month-changed", G_CALLBACK(on_month_changed), p);
    g_signal_connect(p->calendar, "day-selected-double-click", G_CALLBACK(on_day_double_click), p);
    p->list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(p->list), GTK_SELECTION_NONE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(p->list), TRUE);
    g_signal_connect(p->list, "row-activated", G_CALLBACK(on_row), p);
    p->times = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    GtkWidget *buttons = gtk_button_box_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_button_box_set_layout(GTK_BUTTON_BOX(buttons), GTK_BUTTONBOX_EXPAND);
    GtkWidget *b = gtk_button_new_with_mnemonic(_("_New Event"));
    g_signal_connect(b, "clicked", G_CALLBACK(on_new), p);
    gtk_container_add(GTK_CONTAINER(buttons), b);
    b = gtk_button_new_with_mnemonic(_("_Open Calendar"));
    g_signal_connect(b, "clicked", G_CALLBACK(on_open), p);
    gtk_container_add(GTK_CONTAINER(buttons), b);

    gtk_container_add(GTK_CONTAINER(box), head);
    gtk_container_add(GTK_CONTAINER(box), p->date);
    gtk_container_add(GTK_CONTAINER(box), p->calendar);
    gtk_container_add(GTK_CONTAINER(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_container_add(GTK_CONTAINER(box), p->list);
    gtk_container_add(GTK_CONTAINER(box), buttons);
    gtk_container_add(GTK_CONTAINER(p->win), box);
    gtk_widget_show_all(box);

    gtk_widget_add_events(p->win, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_KEY_PRESS_MASK);
    g_signal_connect(p->win, "enter-notify-event", G_CALLBACK(on_crossing), p);
    g_signal_connect(p->win, "leave-notify-event", G_CALLBACK(on_crossing), p);
    g_signal_connect(p->win, "key-press-event", G_CALLBACK(on_key), p);
    g_signal_connect(p->win, "grab-broken-event", G_CALLBACK(on_grab_broken), p);
    p->press = gtk_gesture_multi_press_new(p->win);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(p->press), GTK_PHASE_CAPTURE);
    g_signal_connect(p->press, "pressed", G_CALLBACK(on_press), p);
    return p;
}
