/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Changes made here that a CalDAV server's version replaced, as
 * big-wm-calendar-sync keeps them (one .ics file per sync that found some, in
 * the calendar's conflicts directory), each beside the event as it is now:
 * the server's version stays, or the one made here goes back into the
 * calendar, and to the server on the next sync.
 */
#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <string.h>

#include "cc-app.h"
#include "cc-rule.h"

typedef struct {
    CcApp *app;
    char *calendar, *dir;
    CcStore *kept; /* the conflicts directory: one calendar per kept file */
    GtkWidget *dialog, *list;
    GtkSizeGroup *labels; /* the field names of every event: columns line up */
} Conflicts;

gboolean
cc_conflicts_waiting(const char *calendar)
{
    char *dir = cc_calendars_conflicts_dir(calendar);
    GDir *d = g_dir_open(dir, 0, NULL);
    gboolean any = FALSE;
    for (const char *name; d && !any && (name = g_dir_read_name(d));)
        any = g_str_has_suffix(name, ".ics");
    if (d)
        g_dir_close(d);
    g_free(dir);
    return any;
}

static char *
when_text(CcApp *app, const CcEvent *e)
{
    char *day = g_date_time_format(e->start, "%x"), *span = cc_app_span(app, e, NULL);
    char *text = g_strdup_printf("%s, %s", day, span);
    g_free(span);
    g_free(day);
    return text;
}

static char *
repeat_text(const CcEvent *e)
{
    CcRule rule;
    cc_rule_parse(e->rrule, &rule);
    const char *name = cc_repeat_name(rule.repeat);
    return g_strdup(name ? name : e->rrule);
}

/* One field of both versions; the values that differ stand out. Nothing when
 * both are empty. */
static void
field(Conflicts *x, GtkWidget *grid, int *row, const char *label, const char *mine, const char *now)
{
    if (!(mine && *mine) && !(now && *now))
        return;
    GtkWidget *l = gtk_label_new(label);
    gtk_size_group_add_widget(x->labels, l);
    gtk_label_set_xalign(GTK_LABEL(l), 1);
    gtk_label_set_yalign(GTK_LABEL(l), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    gtk_grid_attach(GTK_GRID(grid), l, 0, *row, 1, 1);
    gboolean differs = g_strcmp0(mine ? mine : "", now ? now : "") != 0;
    const char *values[] = { mine, now };
    for (int i = 0; i < 2; i++) {
        GtkWidget *v = gtk_label_new(NULL);
        char *markup = g_markup_printf_escaped(differs ? "<b>%s</b>" : "%s", values[i] ? values[i] : "");
        gtk_label_set_markup(GTK_LABEL(v), markup);
        g_free(markup);
        gtk_label_set_xalign(GTK_LABEL(v), 0);
        gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(v), 30);
        gtk_label_set_lines(GTK_LABEL(v), 4);
        gtk_label_set_ellipsize(GTK_LABEL(v), PANGO_ELLIPSIZE_END);
        gtk_label_set_selectable(GTK_LABEL(v), TRUE);
        gtk_widget_set_hexpand(v, TRUE);
        gtk_grid_attach(GTK_GRID(grid), v, 1 + i, *row, 1, 1);
    }
    (*row)++;
}

/* The change is dealt with: out of its kept file, which goes once empty. */
static gboolean
forget(Conflicts *x, const char *file, const char *uid, GError **error)
{
    CcEvent key = { .calendar = (char *)file, .uid = (char *)uid };
    if (!cc_store_remove(x->kept, &key, CC_SCOPE_ALL, error))
        return FALSE;
    GPtrArray *left = cc_store_series(x->kept, file);
    if (!left->len) {
        char *path = cc_store_path(x->kept, file);
        g_unlink(path);
        g_free(path);
    }
    g_ptr_array_unref(left);
    return TRUE;
}

static void
row_done(Conflicts *x, GtkWidget *button)
{
    gtk_widget_destroy(gtk_widget_get_ancestor(button, GTK_TYPE_LIST_BOX_ROW));
    GList *rows = gtk_container_get_children(GTK_CONTAINER(x->list));
    gboolean empty = rows == NULL;
    g_list_free(rows);
    if (empty) {
        /* the directory held only the files and the store's lock */
        char *lock = g_build_filename(x->dir, ".lock", NULL);
        g_unlink(lock);
        g_free(lock);
        g_rmdir(x->dir);
    }
    if (x->app->accounts)
        cc_accounts_refresh(x->app->accounts);
    if (empty)
        gtk_widget_destroy(x->dialog);
}

static void
on_keep_server(GtkButton *b, Conflicts *x)
{
    GError *err = NULL;
    if (forget(x, g_object_get_data(G_OBJECT(b), "file"), g_object_get_data(G_OBJECT(b), "uid"), &err)) {
        row_done(x, GTK_WIDGET(b));
    } else {
        cc_app_error(x->dialog, _("Could not drop the change"), err);
        g_error_free(err);
    }
}

static void
on_use_mine(GtkButton *b, Conflicts *x)
{
    const char *file = g_object_get_data(G_OBJECT(b), "file"), *uid = g_object_get_data(G_OBJECT(b), "uid");
    char *path = cc_store_path(x->kept, file);
    GError *err = NULL;
    gboolean taken = cc_store_take(x->app->store, x->calendar, path, uid, &err);
    g_free(path);
    if (!taken) {
        cc_app_error(x->dialog, _("Could not restore the change"), err);
        g_error_free(err);
        return;
    }
    cc_app_changed(x->app, x->calendar);
    if (!forget(x, file, uid, &err)) {
        cc_app_error(x->dialog, _("The change was restored, but its kept copy could not be removed"), err);
        g_error_free(err);
    }
    row_done(x, GTK_WIDGET(b));
}

static GtkWidget *
action(GtkWidget *box, const char *label, const char *file, const char *uid, GCallback cb, Conflicts *x)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    g_object_set_data_full(G_OBJECT(b), "file", g_strdup(file), g_free);
    g_object_set_data_full(G_OBJECT(b), "uid", g_strdup(uid), g_free);
    g_signal_connect(b, "clicked", cb, x);
    gtk_container_add(GTK_CONTAINER(box), b);
    return b;
}

static void
add_row(Conflicts *x, const char *file, const CcEvent *mine, const CcEvent *now)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    g_object_set(box, "margin", 12, NULL);
    const char *summary = mine->summary && *mine->summary ? mine->summary : C_("face", "Event");
    GtkWidget *title = gtk_label_new(NULL);
    char *markup = g_markup_printf_escaped("<b>%s</b>", summary);
    gtk_label_set_markup(GTK_LABEL(title), markup);
    g_free(markup);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_container_add(GTK_CONTAINER(box), title);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    GtkWidget *corner = gtk_label_new(NULL);
    gtk_size_group_add_widget(x->labels, corner);
    gtk_grid_attach(GTK_GRID(grid), corner, 0, 0, 1, 1);
    const char *heads[] = { _("Made here"), now ? _("Now, from the server") : _("Now: deleted") };
    for (int i = 0; i < 2; i++) {
        GtkWidget *h = gtk_label_new(heads[i]);
        gtk_label_set_xalign(GTK_LABEL(h), 0);
        gtk_widget_set_hexpand(h, TRUE);
        gtk_style_context_add_class(gtk_widget_get_style_context(h), "dim-label");
        gtk_grid_attach(GTK_GRID(grid), h, 1 + i, 0, 1, 1);
    }
    int row = 1;
    char *mine_when = when_text(x->app, mine), *now_when = now ? when_text(x->app, now) : NULL;
    char *mine_repeat = repeat_text(mine), *now_repeat = now ? repeat_text(now) : NULL;
    field(x, grid, &row, _("Title"), mine->summary, now ? now->summary : NULL);
    field(x, grid, &row, _("When"), mine_when, now_when);
    if (mine->rrule || (now && now->rrule))
        field(x, grid, &row, _("Repeats"), mine_repeat, now_repeat);
    field(x, grid, &row, _("Place"), mine->location, now ? now->location : NULL);
    field(x, grid, &row, _("Notes"), mine->description, now ? now->description : NULL);
    g_free(mine_when);
    g_free(now_when);
    g_free(mine_repeat);
    g_free(now_repeat);
    gtk_container_add(GTK_CONTAINER(box), grid);

    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    action(buttons, now ? _("Keep the Server’s") : _("Keep It Deleted"), file, mine->uid, G_CALLBACK(on_keep_server),
           x);
    action(buttons, _("Use Mine"), file, mine->uid, G_CALLBACK(on_use_mine), x);
    gtk_container_add(GTK_CONTAINER(box), buttons);
    gtk_container_add(GTK_CONTAINER(x->list), box);
}

static void
on_destroy(GtkWidget *w, Conflicts *x)
{
    cc_store_free(x->kept);
    g_object_unref(x->labels);
    g_free(x->calendar);
    g_free(x->dir);
    g_free(x);
}

static int
by_name(gconstpointer a, gconstpointer b)
{
    return g_strcmp0(*(const char *const *)a, *(const char *const *)b);
}

/* The kept files, oldest first: their names are their times. */
static GPtrArray *
kept_files(const char *dir)
{
    GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(dir, 0, NULL);
    for (const char *name; d && (name = g_dir_read_name(d));)
        if (g_str_has_suffix(name, ".ics"))
            g_ptr_array_add(files, g_strndup(name, strlen(name) - 4));
    if (d)
        g_dir_close(d);
    g_ptr_array_sort(files, by_name);
    return files;
}

void
cc_conflicts_present(CcApp *app, GtkWindow *parent, const char *calendar)
{
    Conflicts *x = g_new0(Conflicts, 1);
    x->app = app;
    x->calendar = g_strdup(calendar);
    x->dir = cc_calendars_conflicts_dir(calendar);
    x->kept = cc_store_new(x->dir);
    x->labels = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    const CcCalendar *c = cc_app_calendar(app, calendar);
    char *title = g_strdup_printf(_("Changes Replaced in “%s”"), c ? c->name : calendar);
    x->dialog = gtk_dialog_new_with_buttons(title, parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                            _("_Close"), GTK_RESPONSE_CLOSE, NULL);
    g_free(title);
    gtk_window_set_default_size(GTK_WINDOW(x->dialog), 640, 480);
    g_signal_connect(x->dialog, "destroy", G_CALLBACK(on_destroy), x);
    g_signal_connect(x->dialog, "response", G_CALLBACK(gtk_widget_destroy), NULL);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(x->dialog));
    GtkWidget *intro = gtk_label_new(_("These changes were made here while the server changed the same events. "
                                       "The server’s version is in the calendar now; choose which one stays."));
    gtk_label_set_line_wrap(GTK_LABEL(intro), TRUE);
    gtk_label_set_xalign(GTK_LABEL(intro), 0);
    g_object_set(intro, "margin", 12, NULL);
    gtk_container_add(GTK_CONTAINER(content), intro);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(sw, TRUE);
    x->list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(x->list), GTK_SELECTION_NONE);
    gtk_container_add(GTK_CONTAINER(sw), x->list);
    gtk_container_add(GTK_CONTAINER(content), sw);

    GHashTable *now = g_hash_table_new(g_str_hash, g_str_equal);
    GPtrArray *current = cc_store_series(app->store, calendar);
    for (guint i = 0; i < current->len; i++) {
        CcEvent *e = current->pdata[i];
        g_hash_table_insert(now, e->uid, e);
    }
    GPtrArray *files = kept_files(x->dir);
    for (guint i = 0; i < files->len; i++) {
        const char *file = files->pdata[i];
        GError *err = NULL;
        if (!cc_store_load(x->kept, file, &err)) {
            char *path = cc_store_path(x->kept, file);
            char *text = g_strdup_printf(_("Could not read %s: %s"), path, err->message);
            GtkWidget *l = gtk_label_new(text);
            gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
            gtk_label_set_selectable(GTK_LABEL(l), TRUE);
            g_object_set(l, "margin", 12, NULL);
            gtk_container_add(GTK_CONTAINER(x->list), l);
            g_free(text);
            g_free(path);
            g_error_free(err);
            continue;
        }
        GPtrArray *mine = cc_store_series(x->kept, file);
        for (guint j = 0; j < mine->len; j++) {
            const CcEvent *e = mine->pdata[j];
            add_row(x, file, e, g_hash_table_lookup(now, e->uid));
        }
        g_ptr_array_unref(mine);
    }
    g_ptr_array_unref(files);
    g_ptr_array_unref(current);
    g_hash_table_unref(now);
    gtk_widget_show_all(x->dialog);
}
