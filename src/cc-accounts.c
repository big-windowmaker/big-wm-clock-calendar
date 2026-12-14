/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Calendars and Accounts: each calendar with its color, name and how it last
 * synced; new local calendars, subscriptions to an .ics address (kept in the
 * keyring: such addresses often carry a private token) and CalDAV accounts
 * (Nextcloud, iCloud or any other server), whose calendars
 * big-wm-calendar-sync --discover finds (the password goes to the keyring),
 * or, for Google and Microsoft, big-wm-calendar-sync --google or
 * --microsoft after the sign-in in the browser (it keeps the refresh token
 * in the keyring itself).
 * A deleted calendar's file goes to the trash.
 */
#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#include "cc-app.h"
#include "cc-oauth.h"
#include "cc-secret.h"

struct _CcAccounts {
    CcApp *app;
    GtkWidget *dialog, *list, *adding, *sync;
    char *shown; /* what the rows show, to rebuild them only on a change */
};

static void build_rows(CcAccounts *a);

static void
save_or_warn(CcAccounts *a)
{
    GError *err = NULL;
    if (!cc_app_save_calendars(a->app, &err)) {
        cc_app_error(a->dialog, _("Could not save the calendars"), err);
        g_error_free(err);
    }
}

/* "Synced at 14:05", or the last error; and changes to review. */
static char *
sync_status(const CcCalendar *c, gboolean *failed)
{
    *failed = FALSE;
    if (c->kind == CC_KIND_LOCAL)
        return g_strdup(_("On this computer only"));
    char *path = cc_calendars_sync_state(c->id), *out = NULL;
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        char *error = g_key_file_get_string(kf, "Calendar", "Error", NULL);
        gint64 when = g_key_file_get_int64(kf, "Calendar", "Synced", NULL);
        if (error) {
            *failed = TRUE;
            out = g_strdup_printf(_("Not synced: %s"), error);
        } else if (when > 0) {
            GDateTime *t = g_date_time_new_from_unix_local(when);
            /* TRANSLATORS: when a calendar last synced (strftime) */
            char *at = g_date_time_format(t, _("%x at %H:%M"));
            out = g_strdup_printf(_("Synced on %s"), at);
            g_free(at);
            g_date_time_unref(t);
        }
        g_free(error);
    }
    g_key_file_unref(kf);
    g_free(path);
    if (cc_conflicts_waiting(c->id)) {
        char *more = g_strdup_printf(_("%s. The server replaced changes made here"), out ? out : _("Not synced yet"));
        g_free(out);
        out = more;
    }
    return out ? out : g_strdup(_("Not synced yet"));
}

static gboolean
google_calendar(const CcCalendar *c)
{
    char *server = c->kind == CC_KIND_CALDAV && c->url ? cc_secret_server(c->url) : NULL;
    gboolean yes = g_strcmp0(server, CC_GOOGLE_CALDAV) == 0;
    g_free(server);
    return yes;
}

static char *
kind_text(const CcCalendar *c)
{
    if (google_calendar(c))
        return g_strdup_printf(_("Google · %s"), c->user ? c->user : "");
    switch (c->kind) {
    case CC_KIND_MICROSOFT:
        return g_strdup_printf(_("Microsoft, read-only · %s"), c->account_name ? c->account_name : "");
    case CC_KIND_SUBSCRIPTION:
        return g_strdup_printf(_("Subscription, read-only · %s"), c->url ? c->url : "");
    case CC_KIND_CALDAV: {
        char *server = c->url ? cc_secret_server(c->url) : NULL;
        char *s = g_strdup_printf(_("CalDAV · %s at %s"), c->user ? c->user : "", server ? server : "");
        g_free(server);
        return s;
    }
    case CC_KIND_LOCAL:
        break;
    }
    return g_strdup(_("Local calendar"));
}

/* ---- the rows --------------------------------------------------------------- */

static CcCalendar *
row_calendar(CcAccounts *a, GtkWidget *w)
{
    return cc_calendars_find(a->app->calendars, g_object_get_data(G_OBJECT(w), "calendar"));
}

static void
on_color(GtkColorButton *b, CcAccounts *a)
{
    CcCalendar *c = row_calendar(a, GTK_WIDGET(b));
    if (!c)
        return;
    GdkRGBA rgba;
    gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(b), &rgba);
    g_free(c->color);
    c->color = g_strdup_printf("#%02x%02x%02x", (int)(rgba.red * 255 + 0.5), (int)(rgba.green * 255 + 0.5),
                               (int)(rgba.blue * 255 + 0.5));
    save_or_warn(a);
    cc_app_refresh(a->app);
}

static void
apply_name(GtkEntry *e, CcAccounts *a)
{
    CcCalendar *c = row_calendar(a, GTK_WIDGET(e));
    char *name = g_strstrip(g_strdup(gtk_entry_get_text(e)));
    if (c && *name && !g_str_equal(name, c->name)) {
        g_free(c->name);
        c->name = name;
        name = NULL;
        save_or_warn(a);
        cc_app_refresh(a->app);
    } else if (c) {
        gtk_entry_set_text(e, c->name);
    }
    g_free(name);
}

static gboolean
on_name_focus_out(GtkWidget *e, GdkEvent *ev, CcAccounts *a)
{
    apply_name(GTK_ENTRY(e), a);
    return GDK_EVENT_PROPAGATE;
}

static gboolean
ask(GtkWidget *parent, const char *question, const char *detail, const char *action)
{
    GtkWidget *d = cc_app_message_new(GTK_WINDOW(parent), GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, question);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
    gtk_dialog_add_button(GTK_DIALOG(d), _("_Cancel"), GTK_RESPONSE_CANCEL);
    GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), action, GTK_RESPONSE_ACCEPT);
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "destructive-action");
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
    gboolean yes = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT;
    gtk_widget_destroy(d);
    return yes;
}

/* Whether the calendar's account is the keyring item of its server and user. */
static gboolean
in_keyring(CcKind kind)
{
    return kind == CC_KIND_CALDAV || kind == CC_KIND_MICROSOFT;
}

/* The keyring items no calendar of the list needs any more. */
static void
forget_secrets(CcAccounts *a, CcKind kind, const char *id, const char *url, const char *user)
{
    if (kind == CC_KIND_SUBSCRIPTION) {
        secret_password_clear_sync(cc_secret_schema(), NULL, NULL, "kind", CC_SECRET_SUBSCRIPTION, "calendar", id,
                                   NULL);
        return;
    }
    /* a list that could not be read does not say which passwords are in use */
    if (!in_keyring(kind) || !url || !user || a->app->calendars_unread)
        return;
    char *server = cc_secret_server(url);
    gboolean used = FALSE;
    for (guint i = 0; i < a->app->calendars->len; i++) {
        CcCalendar *c = a->app->calendars->pdata[i];
        char *s = in_keyring(c->kind) && c->url ? cc_secret_server(c->url) : NULL;
        used = used || (g_strcmp0(s, server) == 0 && g_strcmp0(c->user, user) == 0);
        g_free(s);
    }
    if (!used && server)
        secret_password_clear_sync(cc_secret_schema(), NULL, NULL, "kind", CC_SECRET_CALDAV, "server", server, "user",
                                   user, NULL);
    g_free(server);
}

/* Saves the list with the calendars ADDED (their ids, NULL-terminated), or
 * takes them back: kept only in memory, they would be gone at the next start
 * and leave their secrets in the keyring. Taken back before the error is
 * shown, since its dialog runs the main loop, where a reload can replace the
 * list. */
static gboolean
save_added(CcAccounts *a, const char *const *added)
{
    GError *err = NULL;
    if (cc_app_save_calendars(a->app, &err))
        return TRUE;
    for (const char *const *id = added; *id; id++) {
        guint i;
        CcCalendar *c = cc_calendars_find(a->app->calendars, *id);
        if (!c || !g_ptr_array_find(a->app->calendars, c, &i))
            continue;
        g_ptr_array_steal_index(a->app->calendars, i);
        forget_secrets(a, c->kind, c->id, c->url, c->user);
        cc_calendar_free(c);
    }
    cc_app_error(a->dialog, _("Could not save the calendars"), err);
    g_error_free(err);
    return FALSE;
}

static void
on_delete(GtkButton *b, CcAccounts *a)
{
    CcCalendar *c = row_calendar(a, GTK_WIDGET(b));
    if (!c)
        return;
    char *question = g_strdup_printf(_("Delete “%s”?"), c->name);
    const char *detail = c->kind == CC_KIND_LOCAL
                             ? _("Its events go to the trash, where they can be restored from.")
                             : _("The copy on this computer goes to the trash; the server keeps its events.");
    char *id = g_strdup(c->id);
    /* the dialog runs the main loop: a reload can replace the list */
    gboolean yes = ask(a->dialog, question, detail, _("_Delete"));
    g_free(question);
    c = yes ? cc_calendars_find(a->app->calendars, id) : NULL;
    if (!c) {
        g_free(id);
        return;
    }
    char *url = g_strdup(c->url), *user = g_strdup(c->user);
    CcKind kind = c->kind;
    g_ptr_array_remove(a->app->calendars, c);
    GError *err = NULL, *trash_err = NULL;
    /* under the writers' lock, which a sync that has the calendar takes to
     * check it is still listed before writing its file; no dialog or
     * keyring call while it is held */
    int lock = cc_store_lock(a->app->store, &err);
    gboolean saved = lock >= 0 && cc_app_save_calendars(a->app, &err);
    if (saved) {
        /* with the calendar gone from the list: a file left behind would
         * come back as a calendar of its own, so nothing is lost */
        char *path = cc_store_path(a->app->store, id);
        GFile *f = g_file_new_for_path(path);
        if (!g_file_trash(f, NULL, &trash_err) && g_error_matches(trash_err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
            g_clear_error(&trash_err);
        g_object_unref(f);
        g_free(path);
        char *state = cc_calendars_sync_state(id);
        g_unlink(state);
        g_free(state);
        /* the only copies of changes the server replaced */
        char *kept = cc_calendars_conflicts_dir(id);
        GFile *k = g_file_new_for_path(kept);
        GError *kept_err = NULL;
        if (!g_file_trash(k, NULL, &kept_err) && !g_error_matches(kept_err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) &&
            !trash_err)
            trash_err = g_steal_pointer(&kept_err);
        g_clear_error(&kept_err);
        g_object_unref(k);
        g_free(kept);
    }
    if (lock >= 0)
        close(lock);
    if (!saved) {
        cc_app_error(a->dialog, _("Could not save the calendars"), err);
    } else {
        if (trash_err)
            cc_app_error(a->dialog, _("Could not move the calendar to the trash"), trash_err);
        forget_secrets(a, kind, id, url, user);
    }
    g_clear_error(&err);
    g_clear_error(&trash_err);
    g_free(user);
    g_free(url);
    g_free(id);
    cc_app_refresh(a->app);
}

static void
on_review(GtkButton *b, CcAccounts *a)
{
    CcCalendar *c = row_calendar(a, GTK_WIDGET(b));
    if (c)
        cc_conflicts_present(a->app, GTK_WINDOW(a->dialog), c->id);
}

static GtkWidget *
row_new(CcAccounts *a, const CcCalendar *c)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    g_object_set(row, "margin", 8, NULL);
    GdkRGBA rgba;
    gdk_rgba_parse(&rgba, c->color);
    GtkWidget *color = gtk_color_button_new_with_rgba(&rgba);
    gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(color), FALSE);
    char *label = g_strdup_printf(_("Color of “%s”"), c->name);
    gtk_widget_set_tooltip_text(color, label);
    atk_object_set_name(gtk_widget_get_accessible(color), label);
    g_free(label);
    gtk_widget_set_valign(color, GTK_ALIGN_CENTER);
    g_object_set_data_full(G_OBJECT(color), "calendar", g_strdup(c->id), g_free);
    g_signal_connect(color, "color-set", G_CALLBACK(on_color), a);
    gtk_container_add(GTK_CONTAINER(row), color);

    GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(texts, TRUE);
    GtkWidget *name = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(name), c->name);
    atk_object_set_name(gtk_widget_get_accessible(name), _("Calendar name"));
    g_object_set_data_full(G_OBJECT(name), "calendar", g_strdup(c->id), g_free);
    g_object_set_data_full(G_OBJECT(row), "name", g_object_ref(name), g_object_unref);
    g_signal_connect(name, "activate", G_CALLBACK(apply_name), a);
    g_signal_connect(name, "focus-out-event", G_CALLBACK(on_name_focus_out), a);
    gtk_container_add(GTK_CONTAINER(texts), name);
    char *kind = kind_text(c);
    GtkWidget *k = gtk_label_new(kind);
    g_free(kind);
    gtk_label_set_xalign(GTK_LABEL(k), 0);
    gtk_label_set_ellipsize(GTK_LABEL(k), PANGO_ELLIPSIZE_MIDDLE);
    gtk_style_context_add_class(gtk_widget_get_style_context(k), "dim-label");
    gtk_container_add(GTK_CONTAINER(texts), k);
    gboolean failed;
    char *status = sync_status(c, &failed);
    GtkWidget *s = gtk_label_new(status);
    g_free(status);
    gtk_label_set_xalign(GTK_LABEL(s), 0);
    gtk_label_set_line_wrap(GTK_LABEL(s), TRUE);
    gtk_label_set_selectable(GTK_LABEL(s), failed);
    gtk_style_context_add_class(gtk_widget_get_style_context(s), failed ? "error" : "dim-label");
    gtk_container_add(GTK_CONTAINER(texts), s);
    gtk_container_add(GTK_CONTAINER(row), texts);

    if (c->kind == CC_KIND_CALDAV && cc_conflicts_waiting(c->id)) {
        GtkWidget *review = gtk_button_new_with_label(_("Review Changes…"));
        gtk_widget_set_valign(review, GTK_ALIGN_CENTER);
        g_object_set_data_full(G_OBJECT(review), "calendar", g_strdup(c->id), g_free);
        g_signal_connect(review, "clicked", G_CALLBACK(on_review), a);
        gtk_container_add(GTK_CONTAINER(row), review);
    }
    GtkWidget *del = gtk_button_new_from_icon_name("user-trash-symbolic", GTK_ICON_SIZE_BUTTON);
    char *what = g_strdup_printf(_("Delete “%s”"), c->name);
    gtk_widget_set_tooltip_text(del, what);
    atk_object_set_name(gtk_widget_get_accessible(del), what);
    g_free(what);
    gtk_widget_set_valign(del, GTK_ALIGN_CENTER);
    g_object_set_data_full(G_OBJECT(del), "calendar", g_strdup(c->id), g_free);
    g_signal_connect(del, "clicked", G_CALLBACK(on_delete), a);
    gtk_container_add(GTK_CONTAINER(row), del);
    return row;
}

/* What the rows show: they are built again only when it changes, so a
 * reload caused by a change made here leaves the row being edited alone. */
static char *
signature(CcAccounts *a)
{
    GString *s = g_string_new(a->app->calendars_unread ? "unread\n" : NULL);
    for (guint i = 0; i < a->app->calendars->len; i++) {
        CcCalendar *c = a->app->calendars->pdata[i];
        gboolean failed;
        char *status = sync_status(c, &failed);
        g_string_append_printf(s, "%s\n%s\n%s\n%d\n%s\n", c->id, c->name, c->color, c->kind, status);
        g_free(status);
    }
    return g_string_free(s, FALSE);
}

static GtkWidget *
name_entry(CcAccounts *a, const char *id)
{
    GtkWidget *found = NULL;
    GList *rows = gtk_container_get_children(GTK_CONTAINER(a->list));
    for (GList *r = rows; r && !found; r = r->next) {
        GtkWidget *name = g_object_get_data(G_OBJECT(gtk_bin_get_child(GTK_BIN(r->data))), "name");
        if (name && g_strcmp0(g_object_get_data(G_OBJECT(name), "calendar"), id) == 0)
            found = name;
    }
    g_list_free(rows);
    return found;
}

/* A name being typed survives a rebuild: a sync finishing while it is typed,
 * or the list read back in another order. */
static void
build_rows(CcAccounts *a)
{
    char *now = signature(a);
    if (g_strcmp0(now, a->shown) == 0) {
        g_free(now);
        return;
    }
    g_free(a->shown);
    a->shown = now;
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(a->dialog));
    char *editing = NULL, *typed = NULL;
    int position = 0;
    if (focus && GTK_IS_ENTRY(focus) && gtk_widget_is_ancestor(focus, a->list)) {
        editing = g_strdup(g_object_get_data(G_OBJECT(focus), "calendar"));
        typed = g_strdup(gtk_entry_get_text(GTK_ENTRY(focus)));
        position = gtk_editable_get_position(GTK_EDITABLE(focus));
        /* not applied as it goes away */
        g_signal_handlers_disconnect_by_func(focus, on_name_focus_out, a);
    }
    cc_clear(a->list);
    if (a->app->calendars_unread) {
        /* the list shown is not the one on disk: saying so before an edit
         * fails, and nothing is added to it */
        char *text = g_strdup_printf(_("%s could not be read; it is left as it is until it can"),
                                     a->app->calendars_path);
        GtkWidget *l = gtk_label_new(text);
        g_free(text);
        gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_label_set_selectable(GTK_LABEL(l), TRUE);
        g_object_set(l, "margin", 12, NULL);
        gtk_container_add(GTK_CONTAINER(a->list), l);
    }
    gboolean remote = FALSE;
    for (guint i = 0; i < a->app->calendars->len; i++) {
        CcCalendar *c = a->app->calendars->pdata[i];
        gtk_container_add(GTK_CONTAINER(a->list), row_new(a, c));
        remote = remote || c->kind != CC_KIND_LOCAL;
    }
    gtk_widget_set_sensitive(a->sync, remote);
    gtk_widget_set_sensitive(a->adding, !a->app->calendars_unread);
    gtk_widget_show_all(a->list);
    GtkWidget *name = editing ? name_entry(a, editing) : NULL;
    if (name) {
        gtk_entry_set_text(GTK_ENTRY(name), typed);
        gtk_widget_grab_focus(name);
        gtk_editable_set_position(GTK_EDITABLE(name), position);
    }
    g_free(editing);
    g_free(typed);
}

void
cc_accounts_refresh(CcAccounts *a)
{
    build_rows(a);
}

/* ---- new calendars ---------------------------------------------------------- */

static void
on_new_local(GtkButton *b, CcAccounts *a)
{
    CcCalendar *c = cc_calendars_add(a->app->calendars, _("New Calendar"));
    char *id = g_strdup(c->id);
    const char *new_ids[] = { id, NULL };
    save_added(a, new_ids);
    build_rows(a);
    /* focused with its text selected: typing names it */
    GtkWidget *name = name_entry(a, id);
    if (name)
        gtk_widget_grab_focus(name);
    g_free(id);
}

static GtkWidget *
form_dialog(CcAccounts *a, const char *title, const char *accept)
{
    GtkWidget *d = gtk_dialog_new_with_buttons(title, GTK_WINDOW(a->dialog),
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                               _("_Cancel"), GTK_RESPONSE_CANCEL, accept, GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(gtk_dialog_get_widget_for_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT)),
        "suggested-action");
    return d;
}

static GtkWidget *
field(GtkWidget *grid, int row, const char *label, GtkWidget *w)
{
    GtkWidget *l = gtk_label_new_with_mnemonic(label);
    gtk_label_set_xalign(GTK_LABEL(l), 1);
    gtk_label_set_mnemonic_widget(GTK_LABEL(l), w);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
    gtk_widget_set_hexpand(w, TRUE);
    gtk_grid_attach(GTK_GRID(grid), w, 1, row, 1, 1);
    if (GTK_IS_ENTRY(w))
        gtk_entry_set_activates_default(GTK_ENTRY(w), TRUE);
    return w;
}

static GtkWidget *
form_grid(GtkWidget *dialog)
{
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    g_object_set(grid, "margin", 18, NULL);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid);
    return grid;
}

static void
note(GtkWidget *grid, int row, const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 48);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_grid_attach(GTK_GRID(grid), l, 1, row, 1, 1);
}

/* An http(s) or webcal(s) address with a host. */
static gboolean
web_address(const char *text)
{
    GUri *u = g_uri_parse(text, G_URI_FLAGS_NONE, NULL);
    gboolean ok = u && g_uri_get_host(u) && *g_uri_get_host(u) &&
                  (g_str_equal(g_uri_get_scheme(u), "https") || g_str_equal(g_uri_get_scheme(u), "http") ||
                   g_str_equal(g_uri_get_scheme(u), "webcal") || g_str_equal(g_uri_get_scheme(u), "webcals"));
    if (u)
        g_uri_unref(u);
    return ok;
}

static void
on_address_changed(GtkEntry *e, GtkDialog *d)
{
    gtk_dialog_set_response_sensitive(d, GTK_RESPONSE_ACCEPT, web_address(gtk_entry_get_text(e)));
}

static void
on_subscribe(GtkButton *b, CcAccounts *a)
{
    GtkWidget *d = form_dialog(a, _("Subscribe to a Calendar"), _("_Subscribe"));
    GtkWidget *grid = form_grid(d);
    GtkWidget *address = field(grid, 0, _("_Address"), gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(address), "webcal://… / https://….ics");
    gtk_entry_set_input_purpose(GTK_ENTRY(address), GTK_INPUT_PURPOSE_URL);
    GtkWidget *name = field(grid, 1, _("_Name"), gtk_entry_new());
    note(grid, 2, _("The address is kept in the keyring: it may hold a private key."));
    gtk_dialog_set_response_sensitive(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT, FALSE);
    g_signal_connect(address, "changed", G_CALLBACK(on_address_changed), d);
    gtk_widget_show_all(d);
    gboolean done = FALSE;
    while (!done && gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        const char *url = gtk_entry_get_text(GTK_ENTRY(address));
        char *server = cc_secret_server(url);
        const char *typed = gtk_entry_get_text(GTK_ENTRY(name));
        char *title = g_strstrip(g_strdup(*typed ? typed : (server ? server : url)));
        CcCalendar *c = cc_calendars_add(a->app->calendars, title);
        char *label = g_strdup_printf(_("Calendar subscription “%s”"), title);
        GError *err = NULL;
        if (secret_password_store_sync(cc_secret_schema(), SECRET_COLLECTION_DEFAULT, label, url, NULL, &err,
                                       "kind", CC_SECRET_SUBSCRIPTION, "calendar", c->id, NULL)) {
            c->kind = CC_KIND_SUBSCRIPTION;
            c->url = g_strdup(server);
            char *id = g_strdup(c->id);
            const char *new_ids[] = { id, NULL };
            if (save_added(a, new_ids))
                cc_app_sync(a->app, id);
            g_free(id);
            done = TRUE;
        } else {
            g_ptr_array_remove(a->app->calendars, c);
            cc_app_error(d, _("Could not keep the address in the keyring"), err);
            g_clear_error(&err);
        }
        g_free(label);
        g_free(title);
        g_free(server);
    }
    gtk_widget_destroy(d);
    cc_app_refresh(a->app);
}

/* ---- CalDAV accounts -------------------------------------------------------- */

typedef enum {
    PROVIDER_GOOGLE,
    PROVIDER_MICROSOFT,
    PROVIDER_NEXTCLOUD,
    PROVIDER_ICLOUD,
    PROVIDER_CALDAV,
} Provider;

/* iCloud's CalDAV entry; the account's calendars live on another server it names. */
#define ICLOUD_SERVER "https://caldav.icloud.com"

typedef struct {
    CcAccounts *accounts;
    Provider provider;
    /* NULL address: the server is ICLOUD_SERVER; Google and Microsoft: no
     * address, user or password */
    GtkWidget *dialog, *address, *user, *password, *find, *status, *found;
    GSubprocess *discovery;
    GCancellable *cancel;
    /* Google and Microsoft: the sign-in's output after the consent page's
     * address, the link that opens that page again, and the account signed
     * in to (its keyring item's server and user, and its name) */
    GDataInputStream *out;
    GString *output;
    GtkWidget *again;
    char *signed_in, *signed_in_user, *signed_in_name;
    gboolean closing;
} Account;

static gboolean
signs_in(const Account *ac)
{
    return ac->provider == PROVIDER_GOOGLE || ac->provider == PROVIDER_MICROSOFT;
}

static const char *
account_server(const Account *ac)
{
    return ac->address ? gtk_entry_get_text(GTK_ENTRY(ac->address)) : ICLOUD_SERVER;
}

static void
account_check(Account *ac)
{
    gboolean any = FALSE;
    GList *rows = gtk_container_get_children(GTK_CONTAINER(ac->found));
    for (GList *r = rows; r; r = r->next)
        any = any || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(gtk_bin_get_child(GTK_BIN(r->data))));
    g_list_free(rows);
    gtk_dialog_set_response_sensitive(GTK_DIALOG(ac->dialog), GTK_RESPONSE_ACCEPT, any);
    gboolean filled = signs_in(ac) ||
                      (web_address(account_server(ac)) && *gtk_entry_get_text(GTK_ENTRY(ac->user)));
    gtk_widget_set_sensitive(ac->find, !ac->discovery && filled);
}

static void
on_account_changed(GtkWidget *w, Account *ac)
{
    account_check(ac);
}

/* Calendars found belong to the account and password they were found with:
 * an edit or a new search drops them. */
static void
drop_found(Account *ac)
{
    cc_clear(ac->found);
    gtk_widget_hide(ac->found);
    account_check(ac);
}

static void
on_account_edited(GtkWidget *w, Account *ac)
{
    if (ac->discovery) {
        g_subprocess_force_exit(ac->discovery);
        g_clear_object(&ac->discovery);
    }
    drop_found(ac);
    gtk_label_set_text(GTK_LABEL(ac->status), _("The password is kept in the keyring."));
}

static gboolean
added(CcAccounts *a, const char *url)
{
    for (guint i = 0; i < a->app->calendars->len; i++)
        if (g_strcmp0(((CcCalendar *)a->app->calendars->pdata[i])->url, url) == 0)
            return TRUE;
    return FALSE;
}

/* The calendars found: one line each, address, name and color. */
static void
show_found(Account *ac, char **lines)
{
    cc_clear(ac->found);
    int n = 0;
    for (char **l = lines; *l; l++) {
        char **f = g_strsplit(*l, "\t", 3);
        if (g_strv_length(f) == 3) {
            GtkWidget *check = gtk_check_button_new_with_label(f[1]);
            gtk_widget_set_tooltip_text(check, f[0]);
            g_object_set_data_full(G_OBJECT(check), "url", g_strdup(f[0]), g_free);
            g_object_set_data_full(G_OBJECT(check), "name", g_strdup(f[1]), g_free);
            g_object_set_data_full(G_OBJECT(check), "color", g_strdup(f[2]), g_free);
            gboolean have = added(ac->accounts, f[0]);
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), !have);
            gtk_widget_set_sensitive(check, !have);
            g_signal_connect(check, "toggled", G_CALLBACK(on_account_changed), ac);
            gtk_container_add(GTK_CONTAINER(ac->found), check);
            n++;
        }
        g_strfreev(f);
    }
    gtk_label_set_text(GTK_LABEL(ac->status), n ? _("Choose the calendars to add:") : _("No calendars found"));
    if (n)
        gtk_widget_show_all(ac->found);
    else
        gtk_widget_hide(ac->found);
}

static void
show_failure(Account *ac, const char *why)
{
    cc_clear(ac->found);
    gtk_widget_hide(ac->found);
    char *text = g_strdup_printf(_("Could not reach the calendars: %s"), why);
    gtk_label_set_text(GTK_LABEL(ac->status), text);
    g_free(text);
}

static void
on_discovered(GObject *source, GAsyncResult *res, gpointer data)
{
    Account *ac = data;
    char *out = NULL, *err_text = NULL;
    GError *err = NULL;
    gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), res, &out, &err_text, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_error_free(err);
        return; /* the dialog is gone */
    }
    if (G_SUBPROCESS(source) != ac->discovery) {
        g_clear_error(&err); /* a search for what was typed before an edit */
        g_free(out);
        g_free(err_text);
        return;
    }
    g_clear_object(&ac->discovery);
    if (ok && g_subprocess_get_successful(G_SUBPROCESS(source))) {
        char **lines = g_strsplit(out, "\n", -1);
        show_found(ac, lines);
        g_strfreev(lines);
    } else {
        char *msg = err ? g_strdup(err->message) : g_strstrip(g_strdup(err_text ? err_text : ""));
        show_failure(ac, msg);
        g_free(msg);
    }
    g_clear_error(&err);
    g_free(out);
    g_free(err_text);
    account_check(ac);
}

/* ---- Google and Microsoft ---- */

/* The account a sign-in in this dialog stored but no calendar uses. */
static void
forget_signed_in(Account *ac)
{
    if (ac->signed_in_user)
        forget_secrets(ac->accounts, ac->provider == PROVIDER_MICROSOFT ? CC_KIND_MICROSOFT : CC_KIND_CALDAV, NULL,
                       ac->signed_in, ac->signed_in_user);
    g_clear_pointer(&ac->signed_in, g_free);
    g_clear_pointer(&ac->signed_in_user, g_free);
    g_clear_pointer(&ac->signed_in_name, g_free);
}

/* The sign-in's errors: it has exited, so the pipe holds all of them. */
static char *
sign_in_errors(GSubprocess *p)
{
    char text[4096];
    gsize n = 0;
    g_input_stream_read_all(g_subprocess_get_stderr_pipe(p), text, sizeof text - 1, &n, NULL, NULL);
    text[n] = '\0';
    return g_strstrip(g_strdup(text));
}

static void
on_signed_in(GObject *source, GAsyncResult *res, gpointer data)
{
    Account *ac = data;
    GError *err = NULL;
    gboolean exited = g_subprocess_wait_finish(G_SUBPROCESS(source), res, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_error_free(err);
        return; /* the dialog is gone */
    }
    gtk_widget_hide(ac->again);
    char **lines = g_strsplit(ac->output->str, "\n", -1);
    if (exited && g_subprocess_get_successful(G_SUBPROCESS(source)) && ac->signed_in_user) {
        show_found(ac, lines + 1);
    } else {
        char *why = err ? g_strdup(err->message) : sign_in_errors(G_SUBPROCESS(source));
        show_failure(ac, *why ? why : _("the sign-in stopped"));
        g_free(why);
    }
    g_strfreev(lines);
    g_clear_error(&err);
    g_clear_object(&ac->out);
    g_clear_object(&ac->discovery);
    account_check(ac);
}

/* The account the sign-in stores, from the line it prints just before: taken
 * at once, so it is forgotten even when the search for calendars fails or the
 * dialog closes first. */
static void
signed_in_as(Account *ac, const char *line)
{
    char **account = g_strsplit(line, "\t", 3);
    if (g_strv_length(account) == 3 &&
        (g_strcmp0(ac->signed_in, account[0]) != 0 || g_strcmp0(ac->signed_in_user, account[1]) != 0)) {
        forget_signed_in(ac);
        ac->signed_in = g_strdup(account[0]);
        ac->signed_in_user = g_strdup(account[1]);
        ac->signed_in_name = g_strdup(account[2]);
    }
    g_strfreev(account);
}

/* Opens the consent page, whose address the sign-in prints first. */
static void
open_consent(Account *ac, const char *url)
{
    /* the address comes from another process: only the provider's page opens */
    const char *page = ac->provider == PROVIDER_GOOGLE ? CC_GOOGLE_ACCOUNTS "?" : CC_MICROSOFT_AUTHORIZE "?";
    if (!g_str_has_prefix(url, page)) {
        g_subprocess_force_exit(ac->discovery);
        return;
    }
    gtk_link_button_set_uri(GTK_LINK_BUTTON(ac->again), url);
    if (ac->closing)
        return;
    gtk_widget_show(ac->again);
    GError *err = NULL;
    if (gtk_show_uri_on_window(GTK_WINDOW(ac->dialog), url, GDK_CURRENT_TIME, &err)) {
        CcOAuthProvider provider = ac->provider == PROVIDER_GOOGLE ? CC_OAUTH_GOOGLE : CC_OAUTH_MICROSOFT;
        /* TRANSLATORS: %s is Google or Microsoft */
        char *text = g_strdup_printf(_("Sign in to %s in the browser, then come back here."), cc_oauth_name(provider));
        gtk_label_set_text(GTK_LABEL(ac->status), text);
        g_free(text);
    } else {
        char *text = g_strdup_printf(_("Could not open the browser (%s). Open the sign-in page with the link."),
                                     err->message);
        gtk_label_set_text(GTK_LABEL(ac->status), text);
        g_free(text);
        g_error_free(err);
    }
}

static void
on_sign_in_line(GObject *source, GAsyncResult *res, gpointer data)
{
    Account *ac = data;
    GError *err = NULL;
    char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(source), res, NULL, &err);
    if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_error_free(err);
        return; /* the dialog is gone */
    }
    g_clear_error(&err);
    if (line && !gtk_link_button_get_uri(GTK_LINK_BUTTON(ac->again))[0]) {
        open_consent(ac, line);
    } else if (line) {
        if (!ac->output->len)
            signed_in_as(ac, line);
        g_string_append_printf(ac->output, "%s\n", line);
    }
    if (line)
        g_data_input_stream_read_line_async(ac->out, G_PRIORITY_DEFAULT, ac->cancel, on_sign_in_line, ac);
    else
        g_subprocess_wait_async(ac->discovery, ac->cancel, on_signed_in, ac);
    g_free(line);
}

static void
sign_in(Account *ac)
{
    GError *err = NULL;
    ac->discovery = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &err,
                                     "big-wm-calendar-sync",
                                     ac->provider == PROVIDER_GOOGLE ? "--google" : "--microsoft", NULL);
    if (!ac->discovery) {
        gtk_label_set_text(GTK_LABEL(ac->status), err->message);
        g_error_free(err);
        return;
    }
    drop_found(ac);
    gtk_label_set_text(GTK_LABEL(ac->status), _("Opening the sign-in page…"));
    gtk_link_button_set_uri(GTK_LINK_BUTTON(ac->again), "");
    g_string_truncate(ac->output, 0);
    ac->out = g_data_input_stream_new(g_subprocess_get_stdout_pipe(ac->discovery));
    g_data_input_stream_read_line_async(ac->out, G_PRIORITY_DEFAULT, ac->cancel, on_sign_in_line, ac);
    account_check(ac);
}

static void
on_find(GtkButton *b, Account *ac)
{
    GError *err = NULL;
    if (signs_in(ac)) {
        /* the sign-in stores its token: refused as add_found refuses */
        if (ac->accounts->app->calendars_unread && !cc_app_save_calendars(ac->accounts->app, &err)) {
            gtk_label_set_text(GTK_LABEL(ac->status), err->message);
            g_error_free(err);
            return;
        }
        sign_in(ac);
        return;
    }
    ac->discovery = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                         G_SUBPROCESS_FLAGS_STDERR_PIPE,
                                     &err, "big-wm-calendar-sync", "--discover", account_server(ac), "--user",
                                     gtk_entry_get_text(GTK_ENTRY(ac->user)), NULL);
    if (!ac->discovery) {
        gtk_label_set_text(GTK_LABEL(ac->status), err->message);
        g_error_free(err);
        return;
    }
    drop_found(ac);
    gtk_label_set_text(GTK_LABEL(ac->status), _("Looking for calendars…"));
    char *input = g_strconcat(gtk_entry_get_text(GTK_ENTRY(ac->password)), "\n", NULL);
    g_subprocess_communicate_utf8_async(ac->discovery, input, ac->cancel, on_discovered, ac);
    explicit_bzero(input, strlen(input));
    g_free(input);
    account_check(ac);
}

static void
add_found(Account *ac)
{
    CcAccounts *a = ac->accounts;
    GError *err = NULL;
    /* refused before a password reaches the keyring: a list that could not
     * be read is never saved, nor says whether the password is in use */
    if (a->app->calendars_unread && !cc_app_save_calendars(a->app, &err)) {
        cc_app_error(ac->dialog, _("Could not save the calendars"), err);
        g_error_free(err);
        return;
    }
    gboolean oauth = signs_in(ac);
    const char *user = oauth ? ac->signed_in_user : gtk_entry_get_text(GTK_ENTRY(ac->user));
    GHashTable *stored = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GPtrArray *new_ids = g_ptr_array_new_with_free_func(g_free);
    GList *rows = gtk_container_get_children(GTK_CONTAINER(ac->found));
    for (GList *r = rows; r && !err; r = r->next) {
        GtkWidget *check = gtk_bin_get_child(GTK_BIN(r->data));
        const char *url = g_object_get_data(G_OBJECT(check), "url");
        if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(check)) || added(a, url))
            continue;
        char *server = cc_secret_server(url);
        if (!oauth && server && !g_hash_table_contains(stored, server)) {
            char *label = g_strdup_printf(_("CalDAV password of %s at %s"), user, server);
            const char *password = gtk_entry_get_text(GTK_ENTRY(ac->password));
            if (secret_password_store_sync(cc_secret_schema(), SECRET_COLLECTION_DEFAULT, label, password, NULL, &err,
                                           "kind", CC_SECRET_CALDAV, "server", server, "user", user, NULL))
                g_hash_table_add(stored, g_strdup(server));
            g_free(label);
        }
        if (server && !err) {
            CcCalendar *c = cc_calendars_add(a->app->calendars, g_object_get_data(G_OBJECT(check), "name"));
            const char *color = g_object_get_data(G_OBJECT(check), "color");
            if (cc_color_valid(color)) {
                g_free(c->color);
                c->color = g_ascii_strdown(color, -1);
            }
            c->kind = ac->provider == PROVIDER_MICROSOFT ? CC_KIND_MICROSOFT : CC_KIND_CALDAV;
            c->url = g_strdup(url);
            c->user = g_strdup(user);
            if (c->kind == CC_KIND_MICROSOFT)
                c->account_name = g_strdup(ac->signed_in_name);
            g_ptr_array_add(new_ids, g_strdup(c->id));
        }
        g_free(server);
    }
    g_list_free(rows);
    g_hash_table_unref(stored);
    /* saved before a dialog runs the main loop, where a reload can replace
     * the list */
    g_ptr_array_add(new_ids, NULL);
    const gboolean saved = save_added(a, (const char *const *)new_ids->pdata);
    g_ptr_array_unref(new_ids);
    if (err) {
        cc_app_error(ac->dialog, _("Could not keep the password in the keyring"), err);
        g_error_free(err);
    }
    if (saved)
        cc_app_sync(a->app, NULL);
}

static void
add_account(CcAccounts *a, Provider provider)
{
    static const char *const titles[] = {
        [PROVIDER_GOOGLE] = N_("Connect Google"),
        [PROVIDER_MICROSOFT] = N_("Connect Microsoft"),
        [PROVIDER_NEXTCLOUD] = N_("Connect Nextcloud"),
        [PROVIDER_ICLOUD] = N_("Connect iCloud"),
        [PROVIDER_CALDAV] = N_("Add a CalDAV Account"),
    };
    Account ac = { .accounts = a, .provider = provider, .cancel = g_cancellable_new(), .output = g_string_new(NULL) };
    ac.dialog = form_dialog(a, _(titles[provider]), _("_Add"));
    GtkWidget *grid = form_grid(ac.dialog);
    int row = 0;
    if (provider == PROVIDER_GOOGLE) {
        note(grid, row++,
             _("Google’s sign-in page opens in the browser. Your Google password stays there: the keyring keeps "
               "only the permission to reach your calendars, which you can take back in your Google Account."));
    } else if (provider == PROVIDER_MICROSOFT) {
        note(grid, row++,
             _("Microsoft’s sign-in page opens in the browser. Your Microsoft password stays there: the keyring "
               "keeps only the permission to read your calendars, which you can take back in your Microsoft "
               "account. Outlook.com and Microsoft 365 calendars are read-only here."));
    } else if (provider == PROVIDER_ICLOUD) {
        ac.user = field(grid, row++, _("Apple Acco_unt"), gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(ac.user), "name@icloud.com");
        gtk_entry_set_input_purpose(GTK_ENTRY(ac.user), GTK_INPUT_PURPOSE_EMAIL);
        ac.password = field(grid, row++, _("App-Specific _Password"), gtk_entry_new());
        note(grid, row++,
             _("Not your Apple Account password: create one at account.apple.com, under Sign-In and Security › "
               "App-Specific Passwords. It needs two-factor authentication."));
        GtkWidget *how = gtk_link_button_new_with_label("https://support.apple.com/102654",
                                                        _("How to create an app-specific password"));
        gtk_widget_set_halign(how, GTK_ALIGN_START);
        gtk_grid_attach(GTK_GRID(grid), how, 1, row++, 1, 1);
    } else {
        ac.address = field(grid, row++, _("_Server"), gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(ac.address), "https://cloud.example.com");
        gtk_entry_set_input_purpose(GTK_ENTRY(ac.address), GTK_INPUT_PURPOSE_URL);
        g_signal_connect(ac.address, "changed", G_CALLBACK(on_account_edited), &ac);
        ac.user = field(grid, row++, _("_User"), gtk_entry_new());
        ac.password = field(grid, row++, provider == PROVIDER_NEXTCLOUD ? _("App _Password") : _("_Password"),
                            gtk_entry_new());
        if (provider == PROVIDER_NEXTCLOUD)
            note(grid, row++,
                 _("Create an app password in Nextcloud under Settings › Security › Devices & sessions."));
    }
    if (ac.password) {
        gtk_entry_set_visibility(GTK_ENTRY(ac.password), FALSE);
        gtk_entry_set_input_purpose(GTK_ENTRY(ac.password), GTK_INPUT_PURPOSE_PASSWORD);
        g_signal_connect(ac.user, "changed", G_CALLBACK(on_account_edited), &ac);
        g_signal_connect(ac.password, "changed", G_CALLBACK(on_account_edited), &ac);
    }
    static const char *const finds[] = {
        [PROVIDER_GOOGLE] = N_("_Sign In with Google"),
        [PROVIDER_MICROSOFT] = N_("_Sign In with Microsoft"),
        [PROVIDER_NEXTCLOUD] = N_("_Find Calendars"),
        [PROVIDER_ICLOUD] = N_("_Find Calendars"),
        [PROVIDER_CALDAV] = N_("_Find Calendars"),
    };
    ac.find = gtk_button_new_with_mnemonic(_(finds[provider]));
    gtk_widget_set_halign(ac.find, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), ac.find, 1, row++, 1, 1);
    ac.status = gtk_label_new(signs_in(&ac) ? NULL : _("The password is kept in the keyring."));
    gtk_label_set_xalign(GTK_LABEL(ac.status), 0);
    gtk_label_set_line_wrap(GTK_LABEL(ac.status), TRUE);
    gtk_label_set_selectable(GTK_LABEL(ac.status), TRUE);
    gtk_grid_attach(GTK_GRID(grid), ac.status, 1, row++, 1, 1);
    ac.again = gtk_link_button_new_with_label("", _("Open the sign-in page again"));
    gtk_widget_set_halign(ac.again, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), ac.again, 1, row++, 1, 1);
    ac.found = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(ac.found), GTK_SELECTION_NONE);
    gtk_grid_attach(GTK_GRID(grid), ac.found, 1, row++, 1, 1);
    g_signal_connect(ac.find, "clicked", G_CALLBACK(on_find), &ac);
    account_check(&ac);
    gtk_widget_show_all(ac.dialog);
    gtk_widget_hide(ac.found); /* until calendars are found */
    gtk_widget_hide(ac.again);
    if (gtk_dialog_run(GTK_DIALOG(ac.dialog)) == GTK_RESPONSE_ACCEPT)
        add_found(&ac);
    if (ac.out) {
        /* the sign-in may have stored a token: what it printed and is not
         * read yet names it, for forget_signed_in; the dialog stays modal
         * and refuses a close, which would destroy it under the callbacks */
        g_signal_connect(ac.dialog, "delete-event", G_CALLBACK(gtk_true), NULL);
        ac.closing = TRUE;
        g_subprocess_force_exit(ac.discovery);
        while (ac.out)
            g_main_context_iteration(NULL, TRUE);
    }
    g_cancellable_cancel(ac.cancel);
    if (ac.discovery) {
        g_subprocess_force_exit(ac.discovery);
        g_clear_object(&ac.discovery);
    }
    g_clear_object(&ac.out);
    g_string_free(ac.output, TRUE);
    forget_signed_in(&ac);
    g_object_unref(ac.cancel);
    gtk_widget_destroy(ac.dialog);
    cc_app_refresh(a->app);
}

static void
on_add_google(GtkMenuItem *item, CcAccounts *a)
{
    add_account(a, PROVIDER_GOOGLE);
}

static void
on_add_microsoft(GtkMenuItem *item, CcAccounts *a)
{
    add_account(a, PROVIDER_MICROSOFT);
}

static void
on_add_nextcloud(GtkMenuItem *item, CcAccounts *a)
{
    add_account(a, PROVIDER_NEXTCLOUD);
}

static void
on_add_icloud(GtkMenuItem *item, CcAccounts *a)
{
    add_account(a, PROVIDER_ICLOUD);
}

static void
on_add_caldav(GtkMenuItem *item, CcAccounts *a)
{
    add_account(a, PROVIDER_CALDAV);
}

/* ---- the dialog ------------------------------------------------------------- */

static void
on_sync_now(GtkButton *b, CcAccounts *a)
{
    cc_app_sync(a->app, NULL);
}

static void
on_destroy(GtkWidget *w, CcAccounts *a)
{
    a->app->accounts = NULL;
    g_free(a->shown);
    g_free(a);
}

static GtkWidget *
button(GtkWidget *box, const char *label, GCallback cb, CcAccounts *a)
{
    GtkWidget *b = gtk_button_new_with_mnemonic(label);
    g_signal_connect(b, "clicked", cb, a);
    gtk_container_add(GTK_CONTAINER(box), b);
    return b;
}

static void
menu_item(GtkWidget *menu, const char *label, GCallback cb, CcAccounts *a)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic(label);
    g_signal_connect(item, "activate", cb, a);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

static void
add_account_menu(GtkWidget *box, CcAccounts *a)
{
    GtkWidget *menu = gtk_menu_new();
    if (*CC_GOOGLE_CLIENT_ID)
        menu_item(menu, _("_Google…"), G_CALLBACK(on_add_google), a);
    if (*CC_MICROSOFT_CLIENT_ID)
        menu_item(menu, _("_Microsoft…"), G_CALLBACK(on_add_microsoft), a);
    menu_item(menu, _("_Nextcloud…"), G_CALLBACK(on_add_nextcloud), a);
    menu_item(menu, _("_iCloud…"), G_CALLBACK(on_add_icloud), a);
    menu_item(menu, _("Other _CalDAV Server…"), G_CALLBACK(on_add_caldav), a);
    gtk_widget_show_all(menu);
    GtkWidget *b = gtk_menu_button_new(), *inside = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *label = gtk_label_new_with_mnemonic(_("Add _Account"));
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), b);
    gtk_container_add(GTK_CONTAINER(inside), label);
    gtk_container_add(GTK_CONTAINER(inside), gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_container_add(GTK_CONTAINER(b), inside);
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(b), menu);
    gtk_container_add(GTK_CONTAINER(box), b);
}

void
cc_accounts_present(CcApp *app, GtkWindow *parent)
{
    if (app->accounts) {
        gtk_window_present(GTK_WINDOW(app->accounts->dialog));
        return;
    }
    CcAccounts *a = g_new0(CcAccounts, 1);
    a->app = app;
    app->accounts = a;
    /* modal, as the event editor */
    a->dialog = gtk_dialog_new_with_buttons(_("Calendars and Accounts"), parent,
                                            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, _("_Close"),
                                            GTK_RESPONSE_CLOSE, NULL);
    gtk_window_set_default_size(GTK_WINDOW(a->dialog), 560, 460);
    gtk_application_add_window(app->app, GTK_WINDOW(a->dialog));
    g_signal_connect(a->dialog, "destroy", G_CALLBACK(on_destroy), a);
    g_signal_connect(a->dialog, "response", G_CALLBACK(gtk_widget_destroy), NULL);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(a->dialog));
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(sw, TRUE);
    a->list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(a->list), GTK_SELECTION_NONE);
    gtk_container_add(GTK_CONTAINER(sw), a->list);
    gtk_container_add(GTK_CONTAINER(content), sw);
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    g_object_set(bar, "margin", 8, NULL);
    a->adding = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    button(a->adding, _("_New Calendar"), G_CALLBACK(on_new_local), a);
    button(a->adding, _("_Subscribe…"), G_CALLBACK(on_subscribe), a);
    add_account_menu(a->adding, a);
    gtk_container_add(GTK_CONTAINER(bar), a->adding);
    a->sync = gtk_button_new_from_icon_name("view-refresh-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(a->sync, _("Sync Now"));
    atk_object_set_name(gtk_widget_get_accessible(a->sync), _("Sync Now"));
    g_signal_connect(a->sync, "clicked", G_CALLBACK(on_sync_now), a);
    gtk_widget_set_hexpand(a->sync, TRUE);
    gtk_widget_set_halign(a->sync, GTK_ALIGN_END);
    gtk_container_add(GTK_CONTAINER(bar), a->sync);
    gtk_container_add(GTK_CONTAINER(content), bar);
    build_rows(a);
    gtk_widget_show_all(a->dialog);
}
