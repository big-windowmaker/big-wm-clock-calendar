/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * big-wm-calendar: the calendar of the Clock & Calendar dock-app. D-Bus
 * starts it for the dock-app's actions (the popup, the menu, the window)
 * and it leaves a few minutes after its last window closes.
 *
 * It runs on X11 (XWayland under wlmaker): the popup and the menu are
 * placed beside the tile, at coordinates of the X screen.
 */
#include "cc-app.h"

#include <gdk/gdkx.h>
#include <glib/gi18n.h>
#include <locale.h>
#include <stdio.h>
#include <X11/Xlib.h>

#define LINGER_MS (5 * 60 * 1000)
#define RELOAD_MS 300

static void
destroy_child(GtkWidget *child, gpointer data)
{
    gtk_widget_destroy(child);
}

void
cc_clear(GtkWidget *container)
{
    gtk_container_foreach(GTK_CONTAINER(container), destroy_child, NULL);
}

/* ---- the shared model ---------------------------------------------------- */

GPtrArray *
cc_app_events(CcApp *app, GDateTime *from, GDateTime *to)
{
    return cc_store_events(app->store, from, to, cc_calendars_visible, app->calendars);
}

const CcCalendar *
cc_app_calendar(CcApp *app, const char *id)
{
    return cc_calendars_find(app->calendars, id);
}

char *
cc_app_time(CcApp *app, GDateTime *t)
{
    char *s = g_date_time_format(t, app->settings.h24 ? "%H:%M" : "%l:%M %p");
    return g_strstrip(s);
}

char *
cc_app_span(CcApp *app, const CcEvent *e, GDateTime *day)
{
    if (e->all_day)
        return g_strdup(C_("event", "all day"));
    /* an event over several days shows, on a day after its first, from 00:00 */
    GDateTime *from = e->start, *midnight = day ? cc_day_start(day) : NULL;
    if (midnight && g_date_time_compare(from, midnight) < 0)
        from = midnight;
    char *a = cc_app_time(app, from), *b = cc_app_time(app, e->end);
    char *s = g_date_time_equal(e->start, e->end) ? g_strdup(a) : g_strdup_printf("%s – %s", a, b);
    g_free(a);
    g_free(b);
    if (midnight)
        g_date_time_unref(midnight);
    return s;
}

char *
cc_app_dot(CcApp *app, const char *calendar)
{
    const CcCalendar *c = cc_app_calendar(app, calendar);
    return g_strdup_printf("<span foreground=\"%s\">●</span>", c ? c->color : "#888888");
}

GtkWidget *
cc_app_message_new(GtkWindow *parent, GtkMessageType type, GtkButtonsType buttons, const char *text)
{
    GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, type, buttons,
                                          "%s", text);
    gtk_window_set_title(GTK_WINDOW(d), g_get_application_name());
    return d;
}

void
cc_app_error(GtkWidget *parent, const char *what, const GError *error)
{
    GtkWidget *d = cc_app_message_new(parent ? GTK_WINDOW(gtk_widget_get_toplevel(parent)) : NULL,
                                      GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, what);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", error ? error->message : "");
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

gboolean
cc_app_save_calendars(CcApp *app, GError **error)
{
    if (app->calendars_unread) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    _("%s could not be read; it is left as it is until it can"), app->calendars_path);
        return FALSE;
    }
    return cc_calendars_save(app->calendars, app->calendars_path, error);
}

gboolean
cc_app_save_settings(CcApp *app, GError **error)
{
    return cc_settings_save(&app->settings, app->settings_path, error);
}

void
cc_app_refresh(CcApp *app)
{
    if (app->popup)
        cc_popup_refresh(app->popup);
    if (app->window)
        cc_window_refresh(app->window);
    if (app->accounts)
        cc_accounts_refresh(app->accounts);
}

void
cc_app_changed(CcApp *app, const char *calendar)
{
    cc_app_refresh(app);
    const CcCalendar *c = cc_app_calendar(app, calendar);
    if (c && c->kind == CC_KIND_CALDAV)
        cc_app_sync(app, calendar);
}

static void
on_sync_done(GObject *source, GAsyncResult *res, gpointer data)
{
    CcApp *app = data;
    /* failures are in each calendar's sync state */
    g_subprocess_wait_finish(G_SUBPROCESS(source), res, NULL);
    g_clear_object(&app->sync);
    if (app->accounts)
        cc_accounts_refresh(app->accounts);
    if (app->sync_again) {
        char *id = g_steal_pointer(&app->sync_again_id);
        app->sync_again = FALSE;
        cc_app_sync(app, id);
        g_free(id);
    }
    g_application_release(G_APPLICATION(app->app));
}

void
cc_app_sync(CcApp *app, const char *calendar)
{
    gboolean remote = FALSE;
    for (guint i = 0; i < app->calendars->len; i++)
        remote = remote || ((CcCalendar *)app->calendars->pdata[i])->kind != CC_KIND_LOCAL;
    if (!remote)
        return;
    if (app->sync && !app->sync_again) {
        app->sync_again = TRUE;
        app->sync_again_id = g_strdup(calendar);
        return;
    }
    if (app->sync) {
        if (g_strcmp0(app->sync_again_id, calendar) != 0)
            g_clear_pointer(&app->sync_again_id, g_free);
        return;
    }
    GError *err = NULL;
    app->sync = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE, &err, "big-wm-calendar-sync", calendar, NULL);
    if (!app->sync) {
        g_warning("big-wm-calendar-sync: %s", err->message);
        g_error_free(err);
        return;
    }
    g_application_hold(G_APPLICATION(app->app));
    g_subprocess_wait_async(app->sync, NULL, on_sync_done, app);
}

static gboolean
reload(gpointer data)
{
    CcApp *app = data;
    app->reload_id = 0;
    char *dir = g_strdup(cc_store_dir(app->store));
    cc_store_free(app->store);
    app->store = cc_store_new(dir);
    cc_store_load_all(app->store);
    GError *err = NULL;
    GPtrArray *list = cc_calendars_load(app->calendars_path, dir, &err);
    if (list) {
        g_ptr_array_unref(app->calendars);
        app->calendars = list;
        app->calendars_unread = FALSE;
    } else {
        /* kept as it was, never written over the edit that broke it */
        g_warning("%s: %s", app->calendars_path, err->message);
        g_error_free(err);
        app->calendars_unread = TRUE;
    }
    g_free(dir);
    cc_app_refresh(app);
    return G_SOURCE_REMOVE;
}

static void
on_files_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, CcApp *app)
{
    /* a mode change can make an unread list readable */
    if (e == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED && !app->calendars_unread)
        return;
    if (app->reload_id)
        g_source_remove(app->reload_id);
    app->reload_id = g_timeout_add(RELOAD_MS, reload, app);
}

static void
on_settings_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, CcApp *app)
{
    if (e != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && e != G_FILE_MONITOR_EVENT_CREATED &&
        e != G_FILE_MONITOR_EVENT_RENAMED && e != G_FILE_MONITOR_EVENT_MOVED_IN)
        return;
    cc_settings_load(&app->settings, app->settings_path, NULL);
    cc_app_refresh(app);
}

static GFileMonitor *
watch(const char *path, gboolean directory, GCallback cb, CcApp *app)
{
    GFile *f = g_file_new_for_path(path);
    GFileMonitor *m = directory ? g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL)
                                : g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    g_object_unref(f);
    if (m)
        g_signal_connect(m, "changed", cb, app);
    return m;
}

/* ---- the dock-app's menu (X11; wlmaker shows its own) ------------------- */

static const char *const layout_titles[CC_LAYOUT_COUNT] = {
    [CC_LAYOUT_CALENDAR] = N_("Calendar"),
    [CC_LAYOUT_CLOCK] = N_("Time and calendar"),
    [CC_LAYOUT_DAY] = N_("Calendar and agenda"),
    [CC_LAYOUT_AGENDA] = N_("Agenda"),
    [CC_LAYOUT_FULL] = N_("Complete"),
};

static const char *const style_titles[CC_STYLE_COUNT] = {
    [CC_STYLE_CYAN] = N_("Cyan LCD"),
    [CC_STYLE_RED] = N_("Red LED"),
    [CC_STYLE_MONO] = N_("Monochrome"),
};

static void
save_settings_or_warn(CcApp *app)
{
    GError *err = NULL;
    if (!cc_app_save_settings(app, &err)) {
        cc_app_error(NULL, _("Could not save the settings"), err);
        g_error_free(err);
    }
}

static void
on_menu_layout(GtkCheckMenuItem *item, CcApp *app)
{
    if (!gtk_check_menu_item_get_active(item))
        return;
    app->settings.layout = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "choice"));
    save_settings_or_warn(app);
}

static void
on_menu_style(GtkCheckMenuItem *item, CcApp *app)
{
    if (!gtk_check_menu_item_get_active(item))
        return;
    app->settings.style = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "choice"));
    save_settings_or_warn(app);
}

static void
on_menu_toggle(GtkCheckMenuItem *item, CcApp *app)
{
    gboolean *field = g_object_get_data(G_OBJECT(item), "field");
    *field = gtk_check_menu_item_get_active(item);
    save_settings_or_warn(app);
}

/* The window Window Maker framed the dock-app's icon in, or None where no
 * window manager reparents it (wlmaker's Xwayland: its tile menu is the
 * compositor's own). The icon id came over D-Bus and may be gone: an X
 * error here is ignored, not GDK's exit. */
static Window
icon_frame(Window icon, Window *root)
{
    GdkDisplay *display = gdk_display_get_default();
    Window parent = None, *kids = NULL;
    unsigned n = 0;
    gdk_x11_display_error_trap_push(display);
    if (!XQueryTree(GDK_DISPLAY_XDISPLAY(display), icon, root, &parent, &kids, &n) || parent == *root)
        parent = None;
    if (kids)
        XFree(kids);
    gdk_x11_display_error_trap_pop_ignored(display);
    return parent;
}

/* Window Maker's own menu of the icon: a synthetic press of the right
 * button on the frame our dock-app sits in. */
static void
on_menu_wm_options(GtkMenuItem *item, CcApp *app)
{
    GdkDisplay *display = gdk_display_get_default();
    Display *dpy = GDK_DISPLAY_XDISPLAY(display);
    Window icon = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "icon"));
    Window root, child;
    Window parent = icon_frame(icon, &root);
    gdk_x11_display_error_trap_push(display);
    if (parent) {
        int xr = 0, yr = 0, px = 0, py = 0;
        XTranslateCoordinates(dpy, icon, root, 32, 32, &xr, &yr, &child);
        XTranslateCoordinates(dpy, icon, parent, 32, 32, &px, &py, &child);
        XEvent ev = { 0 };
        ev.xbutton = (XButtonEvent){ .type = ButtonPress, .display = dpy, .window = parent, .root = root,
                                     .time = CurrentTime, .x = px, .y = py, .x_root = xr, .y_root = yr,
                                     .button = Button3, .same_screen = True };
        XSendEvent(dpy, parent, False, ButtonPressMask, &ev);
    }
    XFlush(dpy);
    gdk_x11_display_error_trap_pop_ignored(display);
}

static void
on_menu_open(GtkMenuItem *item, CcApp *app)
{
    cc_window_present(app, NULL);
}

static void
on_menu_new(GtkMenuItem *item, CcApp *app)
{
    cc_editor_run(app, NULL, NULL, NULL);
}

static void
on_menu_about(GtkMenuItem *item, CcApp *app)
{
    const char *authors[] = { "Big WindowMaker", NULL };
    gtk_show_about_dialog(NULL, "program-name", _("Clock & Calendar"), "version", CC_VERSION, "logo-icon-name",
                          "big-wm-clock-calendar", "license-type", GTK_LICENSE_GPL_2_0, "authors", authors,
                          "website", "https://github.com/big-windowmaker/big-wm-clock-calendar", NULL);
}

static GtkWidget *
check_item(GtkWidget *menu, const char *label, gboolean *field, CcApp *app)
{
    GtkWidget *i = gtk_check_menu_item_new_with_mnemonic(label);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(i), *field);
    g_object_set_data(G_OBJECT(i), "field", field);
    g_signal_connect(i, "toggled", G_CALLBACK(on_menu_toggle), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
    return i;
}

static GtkWidget *
item(GtkWidget *menu, const char *label, GCallback cb, CcApp *app)
{
    GtkWidget *i = gtk_menu_item_new_with_mnemonic(label);
    g_signal_connect(i, "activate", cb, app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
    return i;
}

/* A submenu of radio items, one per title, the current one active. */
static void
choice_menu(GtkWidget *menu, const char *label, const char *const *titles, int count, int current, GCallback cb,
            CcApp *app)
{
    GtkWidget *li = gtk_menu_item_new_with_mnemonic(label);
    GtkWidget *sub = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(li), sub);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), li);
    GSList *group = NULL;
    for (int i = 0; i < count; i++) {
        GtkWidget *r = gtk_radio_menu_item_new_with_label(group, _(titles[i]));
        group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(r));
        g_object_set_data(G_OBJECT(r), "choice", GINT_TO_POINTER(i));
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r), current == i);
        g_signal_connect(r, "toggled", cb, app);
        gtk_menu_shell_append(GTK_MENU_SHELL(sub), r);
    }
}

static void
show_menu(CcApp *app, int x, int y, guint32 time, guint32 icon)
{
    if (app->popup)
        cc_popup_hide(app->popup);
    if (app->menu)
        gtk_widget_destroy(app->menu);
    GtkWidget *m = gtk_menu_new();
    app->menu = m;
    g_object_add_weak_pointer(G_OBJECT(m), (gpointer *)&app->menu);
    /* destroyed after the chosen item ran ("deactivate" comes before it) */
    g_signal_connect(m, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_application_add_window(app->app, GTK_WINDOW(gtk_widget_get_toplevel(m))); /* holds the app */

    GtkWidget *title = gtk_menu_item_new_with_label(_("Clock & Calendar"));
    gtk_widget_set_sensitive(title, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), title);
    item(m, _("_Open Calendar"), G_CALLBACK(on_menu_open), app);
    item(m, _("_New Event…"), G_CALLBACK(on_menu_new), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());

    choice_menu(m, _("_Layout"), layout_titles, CC_LAYOUT_COUNT, app->settings.layout, G_CALLBACK(on_menu_layout),
                app);
    choice_menu(m, _("S_tyle"), style_titles, CC_STYLE_COUNT, app->settings.style, G_CALLBACK(on_menu_style), app);
    check_item(m, _("_24-hour clock"), &app->settings.h24, app);
    check_item(m, _("Blin_k seconds"), &app->settings.seconds, app);
    check_item(m, _("_Discreet (hide event titles)"), &app->settings.discreet, app);
    gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
    Window root;
    if (icon_frame(icon, &root)) {
        GtkWidget *wm = item(m, _("_Window Maker Options…"), G_CALLBACK(on_menu_wm_options), app);
        g_object_set_data(G_OBJECT(wm), "icon", GUINT_TO_POINTER(icon));
    }
    item(m, _("A_bout"), G_CALLBACK(on_menu_about), app);
    gtk_widget_show_all(m);

    /* the trigger: a press on the root window where the pointer is, with the
     * seat's pointer, so the menu's grab takes it */
    GdkEvent *trigger = gdk_event_new(GDK_BUTTON_PRESS);
    trigger->button.window = g_object_ref(gdk_get_default_root_window());
    trigger->button.button = 3;
    trigger->button.time = time;
    trigger->button.x = trigger->button.x_root = x;
    trigger->button.y = trigger->button.y_root = y;
    GdkSeat *seat = gdk_display_get_default_seat(gdk_display_get_default());
    if (seat)
        gdk_event_set_device(trigger, gdk_seat_get_pointer(seat));
    gtk_menu_popup_at_pointer(GTK_MENU(m), trigger);
    gdk_event_free(trigger);
}

/* ---- actions (D-Bus: org.freedesktop.Application.ActivateAction) ----- */

static GDateTime *
parse_day(const char *iso)
{
    if (!iso || !*iso)
        return NULL;
    int y, m, d;
    if (sscanf(iso, "%4d-%2d-%2d", &y, &m, &d) != 3)
        return NULL;
    return g_date_time_new_local(y, m, d, 0, 0, 0);
}

static void
act_open(GSimpleAction *a, GVariant *param, gpointer data)
{
    GDateTime *day = parse_day(g_variant_get_string(param, NULL));
    cc_window_present(data, day);
    if (day)
        g_date_time_unref(day);
}

static void
act_new_event(GSimpleAction *a, GVariant *param, gpointer data)
{
    CcApp *app = data;
    GDateTime *day = parse_day(g_variant_get_string(param, NULL));
    cc_editor_run(app, gtk_application_get_active_window(app->app), NULL, day);
    if (day)
        g_date_time_unref(day);
}

static void
act_popup(GSimpleAction *a, GVariant *param, gpointer data)
{
    CcApp *app = data;
    GdkRectangle tile;
    g_variant_get(param, "(iiii)", &tile.x, &tile.y, &tile.width, &tile.height);
    if (app->menu)
        return; /* the menu is open: no popup over it */
    if (!app->popup)
        app->popup = cc_popup_new(app);
    cc_popup_show(app->popup, &tile);
}

static void
act_popup_away(GSimpleAction *a, GVariant *param, gpointer data)
{
    CcApp *app = data;
    if (app->popup)
        cc_popup_away(app->popup);
}

static void
act_menu(GSimpleAction *a, GVariant *param, gpointer data)
{
    int x, y;
    guint32 time, icon;
    g_variant_get(param, "(iiuu)", &x, &y, &time, &icon);
    show_menu(data, x, y, time, icon);
}

static void
act_calendars(GSimpleAction *a, GVariant *param, gpointer data)
{
    CcApp *app = data;
    cc_accounts_present(app, gtk_application_get_active_window(app->app));
}

static void
act_quit(GSimpleAction *a, GVariant *param, gpointer data)
{
    CcApp *app = data;
    g_application_quit(G_APPLICATION(app->app));
}

static void
on_startup(GApplication *gapp, CcApp *app)
{
    char *dir = cc_calendars_dir();
    g_mkdir_with_parents(dir, 0700);
    app->store = cc_store_new(dir);
    cc_store_load_all(app->store);
    app->calendars_path = cc_calendars_path();
    GError *err = NULL;
    app->calendars = cc_calendars_load(app->calendars_path, dir, &err);
    if (!app->calendars) {
        /* shown, and nothing is written over the file */
        g_warning("%s: %s", app->calendars_path, err->message);
        g_error_free(err);
        app->calendars = g_ptr_array_new_with_free_func((GDestroyNotify)cc_calendar_free);
        app->calendars_unread = TRUE;
    }
    app->settings_path = cc_settings_path();
    cc_settings_load(&app->settings, app->settings_path, NULL);
    app->store_monitor = watch(dir, TRUE, G_CALLBACK(on_files_changed), app);
    app->calendars_monitor = watch(app->calendars_path, FALSE, G_CALLBACK(on_files_changed), app);
    app->settings_monitor = watch(app->settings_path, FALSE, G_CALLBACK(on_settings_changed), app);
    app->zone_monitor = watch("/etc/localtime", FALSE, G_CALLBACK(on_files_changed), app);
    g_free(dir);

    static const GActionEntry actions[] = {
        { "open", act_open, "s", NULL, NULL },
        { "new-event", act_new_event, "s", NULL, NULL },
        { "popup", act_popup, "(iiii)", NULL, NULL },
        { "popup-away", act_popup_away, NULL, NULL, NULL },
        { "menu", act_menu, "(iiuu)", NULL, NULL },
        { "calendars", act_calendars, NULL, NULL, NULL },
        { "quit", act_quit, NULL, NULL, NULL },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(gapp), actions, G_N_ELEMENTS(actions), app);
    const char *quit[] = { "<Control>q", NULL };
    gtk_application_set_accels_for_action(app->app, "app.quit", quit);
}

static void
on_activate(GApplication *gapp, CcApp *app)
{
    cc_window_present(app, NULL);
}

static int
on_command_line(GApplication *gapp, GApplicationCommandLine *cl, CcApp *app)
{
    GVariantDict *opts = g_application_command_line_get_options_dict(cl);
    if (g_variant_dict_contains(opts, "new-event"))
        g_action_group_activate_action(G_ACTION_GROUP(gapp), "new-event", g_variant_new_string(""));
    else
        g_application_activate(gapp);
    return 0;
}

int
main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    bindtextdomain(GETTEXT_PACKAGE, LOCALEDIR);
    bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
    textdomain(GETTEXT_PACKAGE);
    gdk_set_allowed_backends("x11");
    g_set_prgname("big-wm-calendar");
    g_set_application_name(_("Calendar"));

    CcApp app = { 0 };
    app.app = gtk_application_new(CC_APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);
    const GOptionEntry entries[] = {
        { "new-event", 'n', 0, G_OPTION_ARG_NONE, NULL, N_("Create an event"), NULL },
        { NULL },
    };
    g_application_add_main_option_entries(G_APPLICATION(app.app), entries);
    g_application_set_inactivity_timeout(G_APPLICATION(app.app), LINGER_MS);
    g_signal_connect(app.app, "startup", G_CALLBACK(on_startup), &app);
    g_signal_connect(app.app, "activate", G_CALLBACK(on_activate), &app);
    g_signal_connect(app.app, "command-line", G_CALLBACK(on_command_line), &app);
    int status = g_application_run(G_APPLICATION(app.app), argc, argv);
    g_object_unref(app.app);
    return status;
}
