/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The event editor: a new event, or a change of one (of one occurrence or
 * of its whole series), its deletion and its move to another calendar.
 */
#include "cc-app.h"
#include "cc-rule.h"

#include <glib/gi18n.h>

enum { RESPONSE_DELETE = 1, RESPONSE_THIS = 2, RESPONSE_ALL = 3 };

static const int alarm_offsets[] = { 0, 300, 600, 900, 1800, 3600, 86400 };

typedef struct {
    CcApp *app;
    GtkWidget *dialog, *title, *calendar, *all_day, *start_date, *start_time, *end_date, *end_time, *repeat, *ends,
        *until_date, *count, *alarm, *location, *url, *description, *problem, *save;
    CcEvent *old;   /* the occurrence changed; NULL: a new event */
    char *old_rule; /* the rule of its series */
    GDate start_day, end_day, until_day;
    GArray *custom_alarms; /* kept while "custom" stays chosen */
    gboolean read_only, ready;
} Editor;

static void validate(Editor *ed);

/* ---- a date button with a calendar in its popover -------------------------- */

static void
date_label(GtkWidget *button, const GDate *day)
{
    char text[64];
    /* TRANSLATORS: a date on the editor's buttons (strftime) */
    g_date_strftime(text, sizeof text, C_("editor", "%a, %b %-d, %Y"), day);
    gtk_button_set_label(GTK_BUTTON(button), text);
}

static void
on_date_picked(GtkCalendar *cal, Editor *ed)
{
    GDate *day = g_object_get_data(G_OBJECT(cal), "day");
    GtkWidget *button = g_object_get_data(G_OBJECT(cal), "button");
    guint y, m, d;
    gtk_calendar_get_date(cal, &y, &m, &d);
    GDate before = *day;
    g_date_set_dmy(day, d, m + 1, y);
    date_label(button, day);
    if (!ed->ready)
        return;
    /* the end follows the start, keeping the length */
    if (day == &ed->start_day && g_date_valid(&before)) {
        int shift = g_date_days_between(&before, day);
        if (shift) {
            if (shift > 0)
                g_date_add_days(&ed->end_day, shift);
            else
                g_date_subtract_days(&ed->end_day, -shift);
            date_label(ed->end_date, &ed->end_day);
        }
    }
    validate(ed);
}

static void
on_date_double_click(GtkCalendar *cal, GtkPopover *popover)
{
    gtk_popover_popdown(popover);
}

static void
on_date_popup(GtkMenuButton *button, GParamSpec *ps, GtkCalendar *cal)
{
    if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(button)))
        return;
    GDate *day = g_object_get_data(G_OBJECT(cal), "day");
    gtk_calendar_select_month(cal, g_date_get_month(day) - 1, g_date_get_year(day));
    gtk_calendar_select_day(cal, g_date_get_day(day));
}

static GtkWidget *
date_button(Editor *ed, GDate *day)
{
    GtkWidget *button = gtk_menu_button_new();
    GtkWidget *popover = gtk_popover_new(button);
    GtkWidget *cal = gtk_calendar_new();
    g_object_set(cal, "margin", 6, NULL);
    gtk_container_add(GTK_CONTAINER(popover), cal);
    gtk_widget_show(cal);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), popover);
    g_object_set_data(G_OBJECT(cal), "day", day);
    g_object_set_data(G_OBJECT(cal), "button", button);
    g_signal_connect(button, "notify::active", G_CALLBACK(on_date_popup), cal);
    g_signal_connect(cal, "day-selected", G_CALLBACK(on_date_picked), ed);
    g_signal_connect(cal, "day-selected-double-click", G_CALLBACK(on_date_double_click), popover);
    return button;
}

static void
set_day(GDate *day, GDateTime *t)
{
    g_date_clear(day, 1);
    g_date_set_dmy(day, g_date_time_get_day_of_month(t), g_date_time_get_month(t), g_date_time_get_year(t));
}

/* ---- reading the fields ------------------------------------------------------- */

static GDateTime *
field_time(Editor *ed, const GDate *day, GtkWidget *entry, gboolean *ok)
{
    int h = 0, m = 0;
    gboolean all_day = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ed->all_day));
    if (!all_day && !cc_parse_time(gtk_entry_get_text(GTK_ENTRY(entry)), &h, &m)) {
        *ok = FALSE;
        return NULL;
    }
    return g_date_time_new_local(g_date_get_year(day), g_date_get_month(day), g_date_get_day(day), h, m, 0);
}

/* The event as the fields describe it; NULL (and why) when they do not. */
static CcEvent *
read_fields(Editor *ed, const char **problem)
{
    gboolean ok = TRUE, all_day = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ed->all_day));
    GDateTime *start = field_time(ed, &ed->start_day, ed->start_time, &ok);
    GDateTime *end = field_time(ed, &ed->end_day, ed->end_time, &ok);
    if (!ok) {
        *problem = _("Type the time as 14:30 (or 2:30 pm).");
        g_clear_pointer(&start, g_date_time_unref);
        g_clear_pointer(&end, g_date_time_unref);
        return NULL;
    }
    if (all_day) {
        GDateTime *after = g_date_time_add_days(end, 1); /* the last day is included */
        g_date_time_unref(end);
        end = after;
    }
    if (g_date_time_compare(end, start) < 0) {
        *problem = _("The event ends before it starts.");
        g_date_time_unref(start);
        g_date_time_unref(end);
        return NULL;
    }
    CcRule rule = { 0 };
    rule.repeat = gtk_combo_box_get_active(GTK_COMBO_BOX(ed->repeat));
    rule.end = gtk_combo_box_get_active(GTK_COMBO_BOX(ed->ends));
    rule.until = ed->until_day;
    rule.count = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(ed->count));
    if (rule.repeat != CC_REPEAT_NONE && rule.end == CC_END_UNTIL && g_date_compare(&ed->until_day, &ed->start_day) < 0) {
        *problem = _("The repetition ends before the event starts.");
        g_date_time_unref(start);
        g_date_time_unref(end);
        return NULL;
    }
    CcEvent *e = cc_event_new();
    e->start = start;
    e->end = end;
    e->all_day = all_day;
    e->summary = g_strdup(gtk_entry_get_text(GTK_ENTRY(ed->title)));
    e->location = g_strdup(gtk_entry_get_text(GTK_ENTRY(ed->location)));
    e->url = g_strdup(gtk_entry_get_text(GTK_ENTRY(ed->url)));
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ed->description));
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buf, &a, &b);
    e->description = gtk_text_buffer_get_text(buf, &a, &b, FALSE);
    e->rrule = rule.repeat == CC_REPEAT_CUSTOM ? g_strdup(ed->old_rule) : cc_rule_build(&rule, all_day);
    int alarm = gtk_combo_box_get_active(GTK_COMBO_BOX(ed->alarm));
    if (alarm >= 1 && alarm <= (int)G_N_ELEMENTS(alarm_offsets))
        g_array_append_val(e->alarms, alarm_offsets[alarm - 1]);
    else if (alarm > (int)G_N_ELEMENTS(alarm_offsets) && ed->custom_alarms)
        g_array_append_vals(e->alarms, ed->custom_alarms->data, ed->custom_alarms->len);
    return e;
}

static void
validate(Editor *ed)
{
    gboolean all_day = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ed->all_day));
    gtk_widget_set_visible(ed->start_time, !all_day);
    gtk_widget_set_visible(ed->end_time, !all_day);
    gboolean repeats = gtk_combo_box_get_active(GTK_COMBO_BOX(ed->repeat)) != CC_REPEAT_NONE &&
                       gtk_combo_box_get_active(GTK_COMBO_BOX(ed->repeat)) != CC_REPEAT_CUSTOM;
    int end = gtk_combo_box_get_active(GTK_COMBO_BOX(ed->ends));
    gtk_widget_set_sensitive(ed->ends, repeats && !ed->read_only);
    gtk_widget_set_visible(ed->until_date, repeats && end == CC_END_UNTIL);
    gtk_widget_set_visible(ed->count, repeats && end == CC_END_COUNT);
    if (ed->read_only)
        return;
    const char *problem = NULL;
    CcEvent *e = read_fields(ed, &problem);
    gtk_label_set_text(GTK_LABEL(ed->problem), problem ? problem : "");
    gtk_widget_set_visible(ed->problem, problem != NULL);
    gtk_widget_set_sensitive(ed->save, e != NULL);
    cc_event_free(e);
}

static void
on_changed(GtkWidget *w, Editor *ed)
{
    if (ed->ready)
        validate(ed);
}

/* ---- saving ----------------------------------------------------------------- */

/* For an occurrence of a series: this one or all of them (0: cancelled). */
static int
ask_scope(Editor *ed, const char *question, const char *this_label, const char *all_label)
{
    GtkWidget *d = cc_app_message_new(GTK_WINDOW(ed->dialog), GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, question);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s",
                                             _("The event repeats. The change can be only for this day, or for "
                                               "every repetition."));
    gtk_dialog_add_buttons(GTK_DIALOG(d), _("_Cancel"), GTK_RESPONSE_CANCEL, this_label, RESPONSE_THIS, all_label,
                           RESPONSE_ALL, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), RESPONSE_THIS);
    int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    return r == RESPONSE_THIS || r == RESPONSE_ALL ? r : 0;
}

static gboolean
confirm(Editor *ed, const char *question, const char *action)
{
    GtkWidget *d = cc_app_message_new(GTK_WINDOW(ed->dialog), GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, question);
    gtk_dialog_add_buttons(GTK_DIALOG(d), _("_Cancel"), GTK_RESPONSE_CANCEL, action, GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *b = gtk_dialog_get_widget_for_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "destructive-action");
    int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    return r == GTK_RESPONSE_ACCEPT;
}

static const char *
chosen_calendar(Editor *ed)
{
    return gtk_combo_box_get_active_id(GTK_COMBO_BOX(ed->calendar));
}

/* A calendar picked that the list does not have yet (the first, local one). */
static void
ensure_calendar(Editor *ed, const char *id)
{
    gboolean listed = cc_app_calendar(ed->app, id) != NULL;
    if (listed && g_file_test(ed->app->calendars_path, G_FILE_TEST_EXISTS))
        return;
    if (!listed) {
        CcCalendar *c = g_new0(CcCalendar, 1);
        c->id = g_strdup(id);
        c->name = g_strdup(_("Personal"));
        c->color = g_strdup("#3465a4");
        c->visible = TRUE;
        c->refresh_minutes = 60;
        g_ptr_array_add(ed->app->calendars, c);
    }
    /* the first event: the list is written, so the calendar keeps its name */
    GError *err = NULL;
    if (!cc_app_save_calendars(ed->app, &err)) {
        g_warning("%s", err->message);
        g_error_free(err);
    }
}

static gboolean
save(Editor *ed)
{
    const char *problem = NULL;
    CcEvent *d = read_fields(ed, &problem);
    if (!d)
        return FALSE;
    const char *cal = chosen_calendar(ed);
    GError *err = NULL;
    gboolean ok = FALSE;
    if (!ed->old) {
        ensure_calendar(ed, cal);
        char *uid = cc_store_add(ed->app->store, cal, d, &err);
        ok = uid != NULL;
        g_free(uid);
    } else {
        int scope = CC_SCOPE_ALL;
        /* the old rule as the editor writes it, so an untouched one is equal */
        CcRule old_rule;
        cc_rule_parse(ed->old_rule, &old_rule);
        char *before = old_rule.repeat == CC_REPEAT_CUSTOM ? g_strdup(ed->old_rule)
                                                           : cc_rule_build(&old_rule, ed->old->all_day);
        gboolean rule_changed = g_strcmp0(d->rrule, before) != 0;
        g_free(before);
        /* untouched: the rule as written (its UNTIL time, WKST and the rest) */
        if (!rule_changed) {
            g_free(d->rrule);
            d->rrule = g_strdup(ed->old_rule);
        }
        gboolean moved = !g_str_equal(cal, ed->old->calendar);
        if (ed->old->rid && !rule_changed) {
            int r = ask_scope(ed, _("Change this event?"), _("Only _This Day"), _("_Every Repetition"));
            if (!r) {
                cc_event_free(d);
                return FALSE;
            }
            scope = r == RESPONSE_THIS ? CC_SCOPE_THIS : CC_SCOPE_ALL;
        }
        if (moved) {
            ensure_calendar(ed, cal);
            ok = cc_store_move(ed->app->store, ed->old, cal, d, scope, &err);
        } else {
            ok = cc_store_update(ed->app->store, ed->old, d, scope, &err);
        }
    }
    cc_event_free(d);
    if (!ok) {
        cc_app_error(ed->dialog, _("Could not save the event"), err);
        g_clear_error(&err);
        return FALSE;
    }
    cc_app_changed(ed->app, cal);
    if (ed->old)
        cc_app_changed(ed->app, ed->old->calendar);
    return TRUE;
}

static gboolean
remove_event(Editor *ed)
{
    int scope = CC_SCOPE_ALL;
    if (ed->old->rid) {
        int r = ask_scope(ed, _("Delete this event?"), _("Delete Only _This Day"), _("Delete _Every Repetition"));
        if (!r)
            return FALSE;
        scope = r == RESPONSE_THIS ? CC_SCOPE_THIS : CC_SCOPE_ALL;
    } else {
        char *q = g_strdup_printf(_("Delete “%s”?"), ed->old->summary && *ed->old->summary ? ed->old->summary
                                                                                          : C_("face", "Event"));
        gboolean yes = confirm(ed, q, _("_Delete"));
        g_free(q);
        if (!yes)
            return FALSE;
    }
    GError *err = NULL;
    if (!cc_store_remove(ed->app->store, ed->old, scope, &err)) {
        cc_app_error(ed->dialog, _("Could not delete the event"), err);
        g_clear_error(&err);
        return FALSE;
    }
    cc_app_changed(ed->app, ed->old->calendar);
    return TRUE;
}

static void
editor_free(Editor *ed)
{
    cc_event_free(ed->old);
    g_free(ed->old_rule);
    if (ed->custom_alarms)
        g_array_unref(ed->custom_alarms);
    g_free(ed);
}

static void
on_response(GtkDialog *dialog, int response, Editor *ed)
{
    if (response == GTK_RESPONSE_ACCEPT && !save(ed))
        return;
    if (response == RESPONSE_DELETE && !remove_event(ed))
        return;
    gtk_widget_destroy(ed->dialog);
    editor_free(ed);
}

/* ---- building the dialog --------------------------------------------------------- */

static GtkWidget *
row_label(GtkWidget *grid, int row, const char *text, GtkWidget *field)
{
    GtkWidget *l = gtk_label_new_with_mnemonic(text);
    gtk_label_set_xalign(GTK_LABEL(l), 1);
    gtk_label_set_mnemonic_widget(GTK_LABEL(l), field);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
    gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
    return l;
}

static GtkWidget *
hbox(GtkWidget *a, GtkWidget *b)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_add(GTK_CONTAINER(box), a);
    if (b)
        gtk_container_add(GTK_CONTAINER(box), b);
    return box;
}

static GtkWidget *
time_entry(Editor *ed)
{
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(e), 8);
    gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_DIGITS);
    g_signal_connect(e, "changed", G_CALLBACK(on_changed), ed);
    return e;
}

static void
fill_calendars(Editor *ed, const char *current)
{
    GtkComboBoxText *box = GTK_COMBO_BOX_TEXT(ed->calendar);
    gboolean any = FALSE;
    for (guint i = 0; i < ed->app->calendars->len; i++) {
        CcCalendar *c = ed->app->calendars->pdata[i];
        if (cc_calendar_read_only(c) && g_strcmp0(c->id, current) != 0)
            continue;
        gtk_combo_box_text_append(box, c->id, c->name);
        any = TRUE;
    }
    if (!any) {
        /* a read-only calendar may hold "personal": sync would drop the event */
        char *id = cc_calendars_new_id(ed->app->calendars, "personal");
        gtk_combo_box_text_append(box, id, _("Personal"));
        g_free(id);
    }
    if (!current || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(box), current))
        gtk_combo_box_set_active(GTK_COMBO_BOX(box), 0);
}

static void
fill_alarms(Editor *ed, const GArray *alarms)
{
    GtkComboBoxText *box = GTK_COMBO_BOX_TEXT(ed->alarm);
    gtk_combo_box_text_append_text(box, _("None"));
    gtk_combo_box_text_append_text(box, _("At the start"));
    gtk_combo_box_text_append_text(box, _("5 minutes before"));
    gtk_combo_box_text_append_text(box, _("10 minutes before"));
    gtk_combo_box_text_append_text(box, _("15 minutes before"));
    gtk_combo_box_text_append_text(box, _("30 minutes before"));
    gtk_combo_box_text_append_text(box, _("1 hour before"));
    gtk_combo_box_text_append_text(box, _("1 day before"));
    int active = 0;
    if (alarms && alarms->len == 1) {
        for (guint i = 0; i < G_N_ELEMENTS(alarm_offsets); i++)
            if (g_array_index(alarms, int, 0) == alarm_offsets[i])
                active = i + 1;
    }
    if (alarms && alarms->len && !active) {
        /* other reminders (from another program): kept as they are */
        ed->custom_alarms = g_array_copy((GArray *)alarms);
        char *label = g_strdup_printf(g_dngettext(NULL, "As it is (%u reminder)", "As it is (%u reminders)",
                                                  alarms->len),
                                      alarms->len);
        gtk_combo_box_text_append_text(box, label);
        g_free(label);
        active = G_N_ELEMENTS(alarm_offsets) + 1;
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(box), active);
}

static GDateTime *
default_start(GDateTime *given)
{
    GDateTime *now = g_date_time_new_now_local();
    GDateTime *start;
    if (given && (g_date_time_get_hour(given) || g_date_time_get_minute(given))) {
        start = g_date_time_ref(given); /* a time picked in the week or the day */
    } else {
        GDateTime *day = given ? given : now;
        gboolean today = g_date_time_get_year(day) == g_date_time_get_year(now) &&
                         g_date_time_get_day_of_year(day) == g_date_time_get_day_of_year(now);
        /* today: the next full hour; another day: 9:00 */
        int hour = today ? MIN(g_date_time_get_hour(now) + 1, 23) : 9;
        start = g_date_time_new_local(g_date_time_get_year(day), g_date_time_get_month(day),
                                      g_date_time_get_day_of_month(day), hour, 0, 0);
    }
    g_date_time_unref(now);
    return start;
}

void
cc_editor_run(CcApp *app, GtkWindow *parent, const CcEvent *event, GDateTime *start)
{
    Editor *ed = g_new0(Editor, 1);
    ed->app = app;
    const char *why_read_only = _("This calendar is a subscription: its events can only be read.");
    if (event) {
        ed->old = cc_event_copy(event);
        ed->old_rule = cc_store_rule(app->store, event);
        const CcCalendar *c = cc_app_calendar(app, event->calendar);
        ed->read_only = c && cc_calendar_read_only(c);
        if (c && c->kind == CC_KIND_MICROSOFT)
            why_read_only = _("This Microsoft calendar is read-only here: change its events in Outlook.");
    }
    ed->dialog = gtk_dialog_new();
    gtk_window_set_title(GTK_WINDOW(ed->dialog), event ? (ed->read_only ? _("Event") : _("Edit Event"))
                                                       : _("New Event"));
    gtk_window_set_default_size(GTK_WINDOW(ed->dialog), 460, -1);
    /* modal: wlmaker shows a transient X11 window that is not modal as a
     * popup, without a frame or the keyboard */
    if (parent) {
        gtk_window_set_transient_for(GTK_WINDOW(ed->dialog), parent);
        gtk_window_set_modal(GTK_WINDOW(ed->dialog), TRUE);
    }
    gtk_application_add_window(app->app, GTK_WINDOW(ed->dialog));
    if (ed->old && !ed->read_only) {
        GtkWidget *del = gtk_dialog_add_button(GTK_DIALOG(ed->dialog), _("_Delete"), RESPONSE_DELETE);
        gtk_style_context_add_class(gtk_widget_get_style_context(del), "destructive-action");
    }
    if (ed->read_only) {
        gtk_dialog_add_button(GTK_DIALOG(ed->dialog), _("_Close"), GTK_RESPONSE_CLOSE);
    } else {
        gtk_dialog_add_button(GTK_DIALOG(ed->dialog), _("_Cancel"), GTK_RESPONSE_CANCEL);
        ed->save = gtk_dialog_add_button(GTK_DIALOG(ed->dialog), _("_Save"), GTK_RESPONSE_ACCEPT);
        gtk_style_context_add_class(gtk_widget_get_style_context(ed->save), "suggested-action");
        gtk_dialog_set_default_response(GTK_DIALOG(ed->dialog), GTK_RESPONSE_ACCEPT);
    }

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    g_object_set(grid, "margin", 12, NULL);
    int row = 0;

    ed->title = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(ed->title), _("What is it?"));
    gtk_entry_set_activates_default(GTK_ENTRY(ed->title), TRUE);
    gtk_widget_set_hexpand(ed->title, TRUE);
    row_label(grid, row, _("T_itle"), ed->title);
    gtk_grid_attach(GTK_GRID(grid), ed->title, 1, row++, 1, 1);

    ed->calendar = gtk_combo_box_text_new();
    row_label(grid, row, _("Ca_lendar"), ed->calendar);
    gtk_grid_attach(GTK_GRID(grid), ed->calendar, 1, row++, 1, 1);

    ed->all_day = gtk_check_button_new_with_mnemonic(_("_All day"));
    g_signal_connect(ed->all_day, "toggled", G_CALLBACK(on_changed), ed);
    gtk_grid_attach(GTK_GRID(grid), ed->all_day, 1, row++, 1, 1);

    ed->start_date = date_button(ed, &ed->start_day);
    ed->start_time = time_entry(ed);
    row_label(grid, row, _("S_tarts"), ed->start_time);
    gtk_grid_attach(GTK_GRID(grid), hbox(ed->start_date, ed->start_time), 1, row++, 1, 1);
    ed->end_date = date_button(ed, &ed->end_day);
    ed->end_time = time_entry(ed);
    row_label(grid, row, _("_Ends"), ed->end_time);
    gtk_grid_attach(GTK_GRID(grid), hbox(ed->end_date, ed->end_time), 1, row++, 1, 1);

    ed->repeat = gtk_combo_box_text_new();
    for (CcRepeat r = CC_REPEAT_NONE; r < CC_REPEAT_CUSTOM; r++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ed->repeat), cc_repeat_name(r));
    row_label(grid, row, _("_Repeats"), ed->repeat);
    gtk_grid_attach(GTK_GRID(grid), ed->repeat, 1, row++, 1, 1);
    ed->ends = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ed->ends), _("Forever"));
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ed->ends), _("Until"));
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ed->ends), _("A number of times"));
    ed->until_date = date_button(ed, &ed->until_day);
    ed->count = gtk_spin_button_new_with_range(1, 999, 1);
    g_signal_connect(ed->ends, "changed", G_CALLBACK(on_changed), ed);
    g_signal_connect(ed->count, "value-changed", G_CALLBACK(on_changed), ed);
    g_signal_connect(ed->repeat, "changed", G_CALLBACK(on_changed), ed);
    GtkWidget *ends = hbox(ed->ends, ed->until_date);
    gtk_container_add(GTK_CONTAINER(ends), ed->count);
    row_label(grid, row, _("Repetition e_nds"), ed->ends);
    gtk_grid_attach(GTK_GRID(grid), ends, 1, row++, 1, 1);

    ed->alarm = gtk_combo_box_text_new();
    row_label(grid, row, _("Re_minder"), ed->alarm);
    gtk_grid_attach(GTK_GRID(grid), ed->alarm, 1, row++, 1, 1);

    ed->location = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(ed->location), TRUE);
    row_label(grid, row, _("_Place"), ed->location);
    gtk_grid_attach(GTK_GRID(grid), ed->location, 1, row++, 1, 1);
    ed->url = gtk_entry_new();
    gtk_entry_set_input_purpose(GTK_ENTRY(ed->url), GTK_INPUT_PURPOSE_URL);
    gtk_entry_set_activates_default(GTK_ENTRY(ed->url), TRUE);
    row_label(grid, row, _("Lin_k"), ed->url);
    gtk_grid_attach(GTK_GRID(grid), ed->url, 1, row++, 1, 1);
    ed->description = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(ed->description), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(ed->description), FALSE);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(sw), GTK_SHADOW_IN);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), 80);
    gtk_container_add(GTK_CONTAINER(sw), ed->description);
    GtkWidget *nl = row_label(grid, row, _("N_otes"), ed->description);
    gtk_widget_set_valign(nl, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), sw, 1, row++, 1, 1);

    ed->problem = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(ed->problem), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(ed->problem), "error");
    gtk_widget_set_margin_start(ed->problem, 12);

    /* the values */
    GDateTime *s = event ? g_date_time_ref(event->start) : default_start(start);
    GDateTime *e = event ? g_date_time_ref(event->end) : g_date_time_add_hours(s, 1);
    gboolean all_day = event && event->all_day;
    if (all_day) {
        GDateTime *last = g_date_time_add_days(e, -1); /* the end is exclusive */
        if (g_date_time_compare(last, s) >= 0) {
            g_date_time_unref(e);
            e = last;
        } else {
            g_date_time_unref(last);
        }
    }
    set_day(&ed->start_day, s);
    set_day(&ed->end_day, e);
    date_label(ed->start_date, &ed->start_day);
    date_label(ed->end_date, &ed->end_day);
    char *st = cc_app_time(app, s), *et = cc_app_time(app, all_day ? s : e);
    gtk_entry_set_text(GTK_ENTRY(ed->start_time), st);
    gtk_entry_set_text(GTK_ENTRY(ed->end_time), all_day ? "" : et);
    g_free(st);
    g_free(et);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->all_day), all_day);
    CcRule rule;
    cc_rule_parse(ed->old_rule, &rule);
    if (rule.repeat == CC_REPEAT_CUSTOM) {
        char *label = g_strdup_printf(_("As it is (%s)"), ed->old_rule);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ed->repeat), label);
        g_free(label);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(ed->repeat), rule.repeat);
    gtk_combo_box_set_active(GTK_COMBO_BOX(ed->ends), rule.end);
    if (rule.end == CC_END_COUNT)
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(ed->count), rule.count);
    if (rule.end == CC_END_UNTIL)
        ed->until_day = rule.until;
    else {
        GDateTime *month = g_date_time_add_months(s, 1);
        set_day(&ed->until_day, month);
        g_date_time_unref(month);
    }
    date_label(ed->until_date, &ed->until_day);
    fill_calendars(ed, event ? event->calendar : NULL);
    fill_alarms(ed, event ? event->alarms : NULL);
    if (event) {
        gtk_entry_set_text(GTK_ENTRY(ed->title), event->summary ? event->summary : "");
        gtk_entry_set_text(GTK_ENTRY(ed->location), event->location ? event->location : "");
        gtk_entry_set_text(GTK_ENTRY(ed->url), event->url ? event->url : "");
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(ed->description)),
                                 event->description ? event->description : "", -1);
    } else {
        gtk_combo_box_set_active(GTK_COMBO_BOX(ed->alarm), 4); /* 15 minutes before */
    }
    g_date_time_unref(s);
    g_date_time_unref(e);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(ed->dialog));
    if (ed->read_only) {
        GtkWidget *bar = gtk_info_bar_new();
        GtkWidget *note = gtk_label_new(why_read_only);
        gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
        gtk_container_add(GTK_CONTAINER(gtk_info_bar_get_content_area(GTK_INFO_BAR(bar))), note);
        gtk_container_add(GTK_CONTAINER(content), bar);
        gtk_widget_set_sensitive(grid, FALSE);
    }
    GtkWidget *form = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(form), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(form), FALSE);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(form), TRUE);
    gtk_container_add(GTK_CONTAINER(form), grid);
    gtk_box_pack_start(GTK_BOX(content), form, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(content), ed->problem);
    g_signal_connect(ed->dialog, "response", G_CALLBACK(on_response), ed);
    gtk_widget_show_all(ed->dialog);
    ed->ready = TRUE;
    validate(ed);
    gtk_widget_grab_focus(ed->title);
    gtk_window_present(GTK_WINDOW(ed->dialog));
}
