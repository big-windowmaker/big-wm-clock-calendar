/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The calendar window: day, week, month, year and agenda views of the
 * visible calendars, a month and the list of calendars at the side.
 */
#include "cc-app.h"

#include <glib/gi18n.h>
#include <langinfo.h>

#define HOUR_HEIGHT 44
#define GUTTER 52
#define AGENDA_DAYS 60
#define MONTH_LINES 3

typedef enum { VIEW_DAY, VIEW_WEEK, VIEW_MONTH, VIEW_YEAR, VIEW_AGENDA, VIEW_COUNT } View;

static const char *const view_names[VIEW_COUNT] = { "day", "week", "month", "year", "agenda" };

typedef struct {
    CcEvent *event;
    double x, y, width, height;
} Block;

/* The day and the week views: hours down, days across. */
typedef struct {
    CcWindow *window;
    GtkWidget *box, *heads, *all_day, *area, *scroll;
    int days;
    GDateTime *first;  /* the first day shown */
    GPtrArray *events; /* its occurrences */
    GArray *blocks;    /* the timed ones as drawn */
    int laid_width;    /* the width the blocks were laid out for */
    gboolean scrolled;
} Grid;

struct _CcWindow {
    CcApp *app;
    GtkWidget *win, *title, *stack, *mini, *calendars_box;
    GtkWidget *month_grid, *month_cells[42], *month_heads[7];
    Grid day_grid, week_grid;
    GtkWidget *year_cals[12];
    GtkWidget *agenda_list;
    GDateTime *day; /* the selected day, local midnight */
    View view;
    GPtrArray *events; /* what the month or the agenda shows */
    gboolean syncing;
};

static void show_view(CcWindow *w);

/* ---- days ----------------------------------------------------------------------- */

/* The locale's first day of the week, 0 for Sunday (glibc: 1 = Sunday). */
static int
first_weekday(void)
{
    return (*nl_langinfo(_NL_TIME_FIRST_WEEKDAY) - 1 + 7) % 7;
}

static GDateTime *
week_start(GDateTime *day)
{
    int dow = g_date_time_get_day_of_week(day) % 7; /* 0 = Sunday */
    return g_date_time_add_days(day, -((dow - first_weekday() + 7) % 7));
}

static GDateTime *
month_start(GDateTime *day)
{
    return g_date_time_new_local(g_date_time_get_year(day), g_date_time_get_month(day), 1, 0, 0, 0);
}

static gboolean
same_day(GDateTime *a, GDateTime *b)
{
    return g_date_time_get_year(a) == g_date_time_get_year(b) &&
           g_date_time_get_day_of_year(a) == g_date_time_get_day_of_year(b);
}

static GDateTime *
today(void)
{
    GDateTime *now = g_date_time_new_now_local(), *d = cc_day_start(now);
    g_date_time_unref(now);
    return d;
}

/* Does the occurrence cover any part of the day? */
static gboolean
on_day(const CcEvent *e, GDateTime *day)
{
    GDateTime *next = g_date_time_add_days(day, 1);
    gboolean on = g_date_time_compare(e->start, next) < 0 &&
                  (g_date_time_compare(e->end, day) > 0 ||
                   (g_date_time_equal(e->start, e->end) && g_date_time_compare(e->start, day) >= 0));
    g_date_time_unref(next);
    return on;
}

static void
select_day(CcWindow *w, GDateTime *day)
{
    GDateTime *d = cc_day_start(day);
    g_clear_pointer(&w->day, g_date_time_unref);
    w->day = d;
    w->syncing = TRUE;
    gtk_calendar_select_month(GTK_CALENDAR(w->mini), g_date_time_get_month(d) - 1, g_date_time_get_year(d));
    gtk_calendar_select_day(GTK_CALENDAR(w->mini), g_date_time_get_day_of_month(d));
    w->syncing = FALSE;
}

static void
mark_calendar(CcWindow *w, GtkCalendar *cal, int year, int month)
{
    gtk_calendar_clear_marks(cal);
    GDateTime *from = g_date_time_new_local(year, month, 1, 0, 0, 0), *to = g_date_time_add_months(from, 1);
    GPtrArray *events = cc_app_events(w->app, from, to);
    int days = g_date_get_days_in_month(month, year);
    for (int n = 1; n <= days; n++) {
        GDateTime *d = g_date_time_new_local(year, month, n, 0, 0, 0);
        for (guint i = 0; i < events->len; i++) {
            if (on_day(events->pdata[i], d)) {
                gtk_calendar_mark_day(cal, n);
                break;
            }
        }
        g_date_time_unref(d);
    }
    g_ptr_array_unref(events);
    g_date_time_unref(to);
    g_date_time_unref(from);
}

static char *
event_title(const CcEvent *e)
{
    return g_strdup(e->summary && *e->summary ? e->summary : C_("face", "Event"));
}

/* ---- the month ------------------------------------------------------------------- */

static void
on_cell_clicked(GtkButton *b, CcWindow *w)
{
    GDateTime *day = g_object_get_data(G_OBJECT(b), "day");
    if (!day)
        return;
    if (same_day(day, w->day)) {
        /* a second click on the selected day (or Enter): that day */
        w->view = VIEW_DAY;
        gtk_stack_set_visible_child_name(GTK_STACK(w->stack), view_names[VIEW_DAY]);
        return;
    }
    select_day(w, day);
    show_view(w);
}

static gboolean
on_cell_press(GtkWidget *b, GdkEventButton *ev, CcWindow *w)
{
    if (ev->type == GDK_2BUTTON_PRESS && ev->button == 1) {
        GDateTime *day = g_object_get_data(G_OBJECT(b), "day");
        cc_editor_run(w->app, GTK_WINDOW(w->win), NULL, day);
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

static void
fill_month(CcWindow *w)
{
    GDateTime *first = month_start(w->day), *start = week_start(first), *now = today();
    GDateTime *end = g_date_time_add_days(start, 42);
    g_clear_pointer(&w->events, g_ptr_array_unref);
    w->events = cc_app_events(w->app, start, end);
    for (int c = 0; c < 7; c++) {
        GDateTime *d = g_date_time_add_days(start, c);
        char *name = g_date_time_format(d, "%a");
        gtk_label_set_text(GTK_LABEL(w->month_heads[c]), name);
        g_free(name);
        g_date_time_unref(d);
    }
    for (int i = 0; i < 42; i++) {
        GtkWidget *cell = w->month_cells[i];
        GDateTime *d = g_date_time_add_days(start, i);
        g_object_set_data_full(G_OBJECT(cell), "day", g_date_time_ref(d), (GDestroyNotify)g_date_time_unref);
        GtkWidget *old = gtk_bin_get_child(GTK_BIN(cell));
        if (old)
            gtk_widget_destroy(old);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        char *num = g_strdup_printf("%d", g_date_time_get_day_of_month(d));
        GtkWidget *n = gtk_label_new(num);
        g_free(num);
        gtk_widget_set_halign(n, GTK_ALIGN_START);
        GtkStyleContext *sc = gtk_widget_get_style_context(cell);
        gboolean other = g_date_time_get_month(d) != g_date_time_get_month(first);
        if (other)
            gtk_style_context_add_class(sc, "cc-other");
        else
            gtk_style_context_remove_class(sc, "cc-other");
        if (same_day(d, w->day))
            gtk_style_context_add_class(sc, "cc-selected");
        else
            gtk_style_context_remove_class(sc, "cc-selected");
        if (same_day(d, now))
            gtk_style_context_add_class(gtk_widget_get_style_context(n), "cc-today");
        gtk_container_add(GTK_CONTAINER(box), n);
        int count = 0, shown = 0;
        for (guint k = 0; k < w->events->len; k++) {
            CcEvent *e = w->events->pdata[k];
            if (!on_day(e, d))
                continue;
            count++;
            if (shown == MONTH_LINES)
                continue;
            char *dot = cc_app_dot(w->app, e->calendar), *title = event_title(e);
            char *time = e->all_day || !same_day(e->start, d) ? g_strdup("") : cc_app_time(w->app, e->start);
            char *markup = g_markup_printf_escaped("%s%s%s", *time ? " " : "", time, *time ? " " : " ");
            char *esc = g_markup_escape_text(title, -1);
            char *line = g_strconcat(dot, markup, esc, NULL);
            GtkWidget *l = gtk_label_new(NULL);
            gtk_label_set_markup(GTK_LABEL(l), line);
            gtk_label_set_xalign(GTK_LABEL(l), 0);
            gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
            gtk_style_context_add_class(gtk_widget_get_style_context(l), "cc-line");
            gtk_container_add(GTK_CONTAINER(box), l);
            g_free(dot), g_free(title), g_free(time), g_free(markup), g_free(esc), g_free(line);
            shown++;
        }
        if (count > shown) {
            char *more = g_strdup_printf(g_dngettext(NULL, "%d more", "%d more", count - shown), count - shown);
            GtkWidget *l = gtk_label_new(more);
            gtk_label_set_xalign(GTK_LABEL(l), 0);
            gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
            gtk_style_context_add_class(gtk_widget_get_style_context(l), "cc-line");
            gtk_container_add(GTK_CONTAINER(box), l);
            g_free(more);
        }
        gtk_container_add(GTK_CONTAINER(cell), box);
        gtk_widget_show_all(box);
        /* the name a screen reader says */
        char *date = g_date_time_format(d, C_("window", "%A, %B %-d"));
        char *spoken = count ? g_strdup_printf(g_dngettext(NULL, "%s, %d event", "%s, %d events", count), date, count)
                             : g_strdup(date);
        atk_object_set_name(gtk_widget_get_accessible(cell), spoken);
        g_free(date);
        g_free(spoken);
        g_date_time_unref(d);
    }
    g_date_time_unref(end);
    g_date_time_unref(now);
    g_date_time_unref(start);
    g_date_time_unref(first);
}

static GtkWidget *
build_month(CcWindow *w)
{
    w->month_grid = gtk_grid_new();
    gtk_grid_set_row_homogeneous(GTK_GRID(w->month_grid), FALSE);
    gtk_grid_set_column_homogeneous(GTK_GRID(w->month_grid), TRUE);
    for (int c = 0; c < 7; c++) {
        w->month_heads[c] = gtk_label_new(NULL);
        gtk_style_context_add_class(gtk_widget_get_style_context(w->month_heads[c]), "dim-label");
        gtk_widget_set_margin_bottom(w->month_heads[c], 4);
        gtk_grid_attach(GTK_GRID(w->month_grid), w->month_heads[c], c, 0, 1, 1);
    }
    for (int i = 0; i < 42; i++) {
        GtkWidget *cell = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(cell), GTK_RELIEF_NONE);
        gtk_style_context_add_class(gtk_widget_get_style_context(cell), "cc-cell");
        gtk_widget_set_hexpand(cell, TRUE);
        gtk_widget_set_vexpand(cell, TRUE);
        g_signal_connect(cell, "clicked", G_CALLBACK(on_cell_clicked), w);
        g_signal_connect(cell, "button-press-event", G_CALLBACK(on_cell_press), w);
        w->month_cells[i] = cell;
        gtk_grid_attach(GTK_GRID(w->month_grid), cell, i % 7, 1 + i / 7, 1, 1);
    }
    g_object_set(w->month_grid, "margin", 6, NULL);
    return w->month_grid;
}

/* ---- the week and the day: hours down, days across ------------------------------ */

static int
by_start(gconstpointer a, gconstpointer b)
{
    const CcEvent *x = *(CcEvent *const *)a, *y = *(CcEvent *const *)b;
    return g_date_time_compare(x->start, y->start);
}

/* Timed events side by side where they overlap: each takes the first free
 * column of its group, the group shares the day's width. */
static void
layout_blocks(Grid *g, int width)
{
    if (g->blocks)
        g_array_set_size(g->blocks, 0);
    else
        g->blocks = g_array_new(FALSE, FALSE, sizeof(Block));
    g->laid_width = width;
    double col = (double)(width - GUTTER) / g->days;
    for (int k = 0; k < g->days; k++) {
        GDateTime *day = g_date_time_add_days(g->first, k), *next = g_date_time_add_days(day, 1);
        GPtrArray *mine = g_ptr_array_new();
        for (guint i = 0; i < g->events->len; i++) {
            CcEvent *e = g->events->pdata[i];
            if (!e->all_day && on_day(e, day))
                g_ptr_array_add(mine, e);
        }
        g_ptr_array_sort(mine, by_start);
        guint group_start = 0;
        GArray *ends = g_array_new(FALSE, FALSE, sizeof(gint64)); /* per column: when it is free */
        GArray *cols = g_array_new(FALSE, FALSE, sizeof(int));
        gint64 group_end = G_MININT64;
        for (guint i = 0; i <= mine->len; i++) {
            CcEvent *e = i < mine->len ? mine->pdata[i] : NULL;
            gint64 s = e ? g_date_time_to_unix(e->start) : G_MAXINT64;
            if (s >= group_end && i > group_start) {
                /* the group closes: its blocks share the width */
                for (guint j = group_start; j < i; j++) {
                    CcEvent *ge = mine->pdata[j];
                    GDateTime *from = g_date_time_compare(ge->start, day) < 0 ? day : ge->start;
                    GDateTime *to = g_date_time_compare(ge->end, next) > 0 ? next : ge->end;
                    double top = g_date_time_difference(from, day) / (double)G_TIME_SPAN_HOUR * HOUR_HEIGHT;
                    double h = g_date_time_difference(to, from) / (double)G_TIME_SPAN_HOUR * HOUR_HEIGHT;
                    double cw = col / ends->len;
                    Block b = { ge, GUTTER + k * col + g_array_index(cols, int, j - group_start) * cw + 1, top,
                                cw - 2, MAX(h, 18) };
                    g_array_append_val(g->blocks, b);
                }
                g_array_set_size(ends, 0);
                g_array_set_size(cols, 0);
                group_start = i;
            }
            if (!e)
                break;
            gint64 end = MAX(g_date_time_to_unix(e->end), s + 15 * 60); /* a short event still takes a line */
            int c = 0;
            while (c < (int)ends->len && g_array_index(ends, gint64, c) > s)
                c++;
            if (c == (int)ends->len)
                g_array_append_val(ends, end);
            else
                g_array_index(ends, gint64, c) = end;
            g_array_append_val(cols, c);
            group_end = i == group_start ? end : MAX(group_end, end);
        }
        g_array_unref(ends);
        g_array_unref(cols);
        g_ptr_array_unref(mine);
        g_date_time_unref(next);
        g_date_time_unref(day);
    }
}

static void
rgba_of(CcWindow *w, const char *calendar, GdkRGBA *c)
{
    const CcCalendar *cal = cc_app_calendar(w->app, calendar);
    if (!cal || !gdk_rgba_parse(c, cal->color))
        gdk_rgba_parse(c, "#3465a4");
}

static gboolean
draw_week(GtkWidget *area, cairo_t *cr, Grid *g)
{
    CcWindow *w = g->window;
    int width = gtk_widget_get_allocated_width(area);
    GtkStyleContext *sc = gtk_widget_get_style_context(area);
    GdkRGBA fg;
    gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
    double col = (double)(width - GUTTER) / g->days;
    PangoLayout *pl = gtk_widget_create_pango_layout(area, NULL);
    PangoFontDescription *small = pango_font_description_copy(pango_context_get_font_description(
        pango_layout_get_context(pl)));
    pango_font_description_set_size(small, pango_font_description_get_size(small) * 0.85);
    pango_layout_set_font_description(pl, small);
    /* the hours */
    for (int h = 0; h < 24; h++) {
        double y = h * HOUR_HEIGHT + 0.5;
        cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.15);
        cairo_move_to(cr, GUTTER, y);
        cairo_line_to(cr, width, y);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.06);
        cairo_move_to(cr, GUTTER, y + HOUR_HEIGHT / 2.0);
        cairo_line_to(cr, width, y + HOUR_HEIGHT / 2.0);
        cairo_stroke(cr);
        if (h == 0)
            continue;
        GDateTime *t = g_date_time_add_hours(g->first, h);
        char *label = cc_app_time(w->app, t);
        g_date_time_unref(t);
        pango_layout_set_text(pl, label, -1);
        g_free(label);
        int lw, lh;
        pango_layout_get_pixel_size(pl, &lw, &lh);
        cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.6);
        cairo_move_to(cr, GUTTER - 6 - lw, y - lh / 2.0);
        pango_cairo_show_layout(cr, pl);
    }
    for (int k = 0; k <= g->days; k++) {
        double x = GUTTER + k * col + 0.5;
        cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.15);
        cairo_move_to(cr, x, 0);
        cairo_line_to(cr, x, 24 * HOUR_HEIGHT);
        cairo_stroke(cr);
    }
    /* the events */
    if (!g->blocks || g->laid_width != width)
        layout_blocks(g, width);
    for (guint i = 0; i < g->blocks->len; i++) {
        Block *b = &g_array_index(g->blocks, Block, i);
        GdkRGBA c;
        rgba_of(w, b->event->calendar, &c);
        cairo_set_source_rgba(cr, c.red, c.green, c.blue, 0.85);
        cairo_rectangle(cr, b->x, b->y + 1, b->width, b->height - 2);
        cairo_fill(cr);
        char *title = event_title(b->event), *span = cc_app_span(w->app, b->event, NULL);
        char *text = b->height >= 34 ? g_strdup_printf("%s\n%s", title, span) : g_strdup_printf("%s  %s", span, title);
        cairo_save(cr);
        cairo_rectangle(cr, b->x + 3, b->y + 2, b->width - 6, b->height - 4);
        cairo_clip(cr);
        pango_layout_set_text(pl, text, -1);
        pango_layout_set_width(pl, (int)((b->width - 6) * PANGO_SCALE));
        pango_layout_set_ellipsize(pl, PANGO_ELLIPSIZE_END);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_move_to(cr, b->x + 3, b->y + 2);
        pango_cairo_show_layout(cr, pl);
        cairo_restore(cr);
        g_free(title);
        g_free(span);
        g_free(text);
    }
    /* now */
    GDateTime *now = g_date_time_new_now_local();
    for (int k = 0; k < g->days; k++) {
        GDateTime *day = g_date_time_add_days(g->first, k);
        if (same_day(day, now)) {
            double y = g_date_time_difference(now, day) / (double)G_TIME_SPAN_HOUR * HOUR_HEIGHT;
            cairo_set_source_rgb(cr, 0.8, 0.1, 0.1);
            cairo_set_line_width(cr, 2);
            cairo_move_to(cr, GUTTER + k * col, y);
            cairo_line_to(cr, GUTTER + (k + 1) * col, y);
            cairo_stroke(cr);
        }
        g_date_time_unref(day);
    }
    g_date_time_unref(now);
    pango_font_description_free(small);
    g_object_unref(pl);
    return FALSE;
}

static Block *
block_at(Grid *g, double x, double y)
{
    for (guint i = 0; g->blocks && i < g->blocks->len; i++) {
        Block *b = &g_array_index(g->blocks, Block, i);
        if (x >= b->x && x < b->x + b->width && y >= b->y && y < b->y + b->height)
            return b;
    }
    return NULL;
}

static void
on_week_press(GtkGestureMultiPress *gesture, int n, double x, double y, Grid *g)
{
    CcWindow *w = g->window;
    Block *b = block_at(g, x, y);
    if (b && n == 1) {
        CcEvent *e = cc_event_copy(b->event);
        cc_editor_run(w->app, GTK_WINDOW(w->win), e, NULL);
        cc_event_free(e);
        return;
    }
    if (!b && n == 2 && x > GUTTER) {
        int width = gtk_widget_get_allocated_width(g->area);
        int k = (int)((x - GUTTER) / ((double)(width - GUTTER) / g->days));
        int half_hours = (int)(y / (HOUR_HEIGHT / 2.0));
        GDateTime *day = g_date_time_add_days(g->first, CLAMP(k, 0, g->days - 1));
        GDateTime *start = g_date_time_add_minutes(day, CLAMP(half_hours, 0, 47) * 30);
        cc_editor_run(w->app, GTK_WINDOW(w->win), NULL, start);
        g_date_time_unref(start);
        g_date_time_unref(day);
    }
}

static gboolean
on_week_tooltip(GtkWidget *area, int x, int y, gboolean keyboard, GtkTooltip *tip, Grid *g)
{
    CcWindow *w = g->window;
    Block *b = block_at(g, x, y);
    if (!b)
        return FALSE;
    char *title = event_title(b->event), *span = cc_app_span(w->app, b->event, NULL);
    char *text = b->event->location && *b->event->location
                     ? g_strdup_printf("%s\n%s\n%s", title, span, b->event->location)
                     : g_strdup_printf("%s\n%s", title, span);
    gtk_tooltip_set_text(tip, text);
    g_free(title);
    g_free(span);
    g_free(text);
    return TRUE;
}

static void
on_all_day_clicked(GtkButton *b, CcWindow *w)
{
    CcEvent *e = cc_event_copy(g_object_get_data(G_OBJECT(b), "event"));
    cc_editor_run(w->app, GTK_WINDOW(w->win), e, NULL);
    cc_event_free(e);
}

static void
on_head_clicked(GtkButton *b, CcWindow *w)
{
    select_day(w, g_object_get_data(G_OBJECT(b), "day"));
    if (w->view == VIEW_DAY)
        show_view(w);
    else
        gtk_stack_set_visible_child_name(GTK_STACK(w->stack), view_names[VIEW_DAY]);
}

/* The working day from 07:00, or lower when the hour after this one would
 * fall below the page. */
static gboolean
scroll_to_now(gpointer data)
{
    Grid *g = data;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(g->scroll));
    GDateTime *now = g_date_time_new_now_local();
    int hour = g_date_time_get_hour(now);
    g_date_time_unref(now);
    double top = CLAMP(hour - 1, 0, 7) * HOUR_HEIGHT;
    double page = gtk_adjustment_get_page_size(adj);
    top = MAX(top, (hour + 2) * HOUR_HEIGHT - page);
    gtk_adjustment_set_value(adj, top);
    return G_SOURCE_REMOVE;
}

static void
fill_week(Grid *g, GDateTime *selected)
{
    CcWindow *w = g->window;
    int days = g->days;
    g_clear_pointer(&g->first, g_date_time_unref);
    g->first = days == 7 ? week_start(selected) : g_date_time_ref(selected);
    GDateTime *end = g_date_time_add_days(g->first, days), *now = today();
    g_clear_pointer(&g->events, g_ptr_array_unref);
    g->events = cc_app_events(w->app, g->first, end);
    g->laid_width = 0;
    cc_clear(g->heads);
    cc_clear(g->all_day);
    GtkWidget *pad = gtk_label_new(NULL);
    gtk_widget_set_size_request(pad, GUTTER, -1);
    gtk_container_add(GTK_CONTAINER(g->heads), pad);
    pad = gtk_label_new(NULL);
    gtk_widget_set_size_request(pad, GUTTER, -1);
    gtk_container_add(GTK_CONTAINER(g->all_day), pad);
    for (int k = 0; k < days; k++) {
        GDateTime *d = g_date_time_add_days(g->first, k);
        /* TRANSLATORS: a day's heading in the week view (strftime) */
        char *label = g_date_time_format(d, days == 7 ? C_("window", "%a %-d") : C_("window", "%A, %B %-d"));
        GtkWidget *h = gtk_button_new_with_label(label);
        g_free(label);
        gtk_button_set_relief(GTK_BUTTON(h), GTK_RELIEF_NONE);
        gtk_widget_set_hexpand(h, TRUE);
        if (same_day(d, now)) {
            GtkWidget *l = gtk_bin_get_child(GTK_BIN(h));
            gtk_widget_set_halign(l, GTK_ALIGN_CENTER);
            gtk_style_context_add_class(gtk_widget_get_style_context(l), "cc-today");
        }
        g_object_set_data_full(G_OBJECT(h), "day", g_date_time_ref(d), (GDestroyNotify)g_date_time_unref);
        g_signal_connect(h, "clicked", G_CALLBACK(on_head_clicked), w);
        gtk_container_add(GTK_CONTAINER(g->heads), h);
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_set_hexpand(col, TRUE);
        for (guint i = 0; i < g->events->len; i++) {
            CcEvent *e = g->events->pdata[i];
            if (!e->all_day || !on_day(e, d))
                continue;
            char *dot = cc_app_dot(w->app, e->calendar), *title = event_title(e), *esc = g_markup_escape_text(title, -1);
            char *markup = g_strconcat(dot, " ", esc, NULL);
            GtkWidget *b = gtk_button_new();
            GtkWidget *l = gtk_label_new(NULL);
            gtk_label_set_markup(GTK_LABEL(l), markup);
            gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
            gtk_label_set_xalign(GTK_LABEL(l), 0);
            gtk_container_add(GTK_CONTAINER(b), l);
            gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
            g_object_set_data(G_OBJECT(b), "event", e);
            g_signal_connect(b, "clicked", G_CALLBACK(on_all_day_clicked), w);
            gtk_container_add(GTK_CONTAINER(col), b);
            g_free(dot), g_free(title), g_free(esc), g_free(markup);
        }
        gtk_container_add(GTK_CONTAINER(g->all_day), col);
        g_date_time_unref(d);
    }
    gtk_widget_show_all(g->heads);
    gtk_widget_show_all(g->all_day);
    gtk_widget_queue_draw(g->area);
    if (!g->scrolled) {
        g->scrolled = TRUE;
        g_idle_add(scroll_to_now, g);
    }
    g_date_time_unref(now);
    g_date_time_unref(end);
}

static GtkWidget *
build_week(CcWindow *w, Grid *g, int days)
{
    g->window = w;
    g->days = days;
    g->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g->heads = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    g->all_day = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    g->area = gtk_drawing_area_new();
    gtk_widget_set_size_request(g->area, -1, 24 * HOUR_HEIGHT);
    gtk_widget_set_has_tooltip(g->area, TRUE);
    g_signal_connect(g->area, "draw", G_CALLBACK(draw_week), g);
    g_signal_connect(g->area, "query-tooltip", G_CALLBACK(on_week_tooltip), g);
    GtkGesture *press = gtk_gesture_multi_press_new(g->area);
    g_object_set_data_full(G_OBJECT(g->area), "press", press, g_object_unref);
    g_signal_connect(press, "pressed", G_CALLBACK(on_week_press), g);
    g->scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(g->scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(g->scroll, TRUE);
    gtk_container_add(GTK_CONTAINER(g->scroll), g->area);
    gtk_container_add(GTK_CONTAINER(g->box), g->heads);
    gtk_container_add(GTK_CONTAINER(g->box), g->all_day);
    gtk_container_add(GTK_CONTAINER(g->box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_container_add(GTK_CONTAINER(g->box), g->scroll);
    return g->box;
}

/* ---- the year ------------------------------------------------------------------------- */

static void
on_year_day(GtkCalendar *cal, CcWindow *w)
{
    if (w->syncing)
        return;
    guint y, m, d;
    gtk_calendar_get_date(cal, &y, &m, &d);
    if (!d)
        return;
    GDateTime *day = g_date_time_new_local(y, m + 1, d, 0, 0, 0);
    select_day(w, day);
    g_date_time_unref(day);
    w->view = VIEW_DAY;
    gtk_stack_set_visible_child_name(GTK_STACK(w->stack), view_names[VIEW_DAY]);
}

static void
fill_year(CcWindow *w)
{
    int year = g_date_time_get_year(w->day);
    w->syncing = TRUE;
    for (int m = 0; m < 12; m++) {
        GtkCalendar *cal = GTK_CALENDAR(w->year_cals[m]);
        gtk_calendar_select_month(cal, m, year);
        gtk_calendar_select_day(cal, g_date_time_get_month(w->day) == m + 1 ? g_date_time_get_day_of_month(w->day)
                                                                            : 0);
        mark_calendar(w, cal, year, m + 1);
    }
    w->syncing = FALSE;
}

static GtkWidget *
build_year(CcWindow *w)
{
    GtkWidget *flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(flow), TRUE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 4);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 12);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 12);
    gtk_widget_set_valign(flow, GTK_ALIGN_START);
    g_object_set(flow, "margin", 12, NULL);
    for (int m = 0; m < 12; m++) {
        GtkWidget *cal = gtk_calendar_new();
        gtk_calendar_set_display_options(GTK_CALENDAR(cal), GTK_CALENDAR_SHOW_HEADING | GTK_CALENDAR_SHOW_DAY_NAMES |
                                                                GTK_CALENDAR_NO_MONTH_CHANGE);
        g_signal_connect(cal, "day-selected-double-click", G_CALLBACK(on_year_day), w);
        w->year_cals[m] = cal;
        gtk_container_add(GTK_CONTAINER(flow), cal);
    }
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(sw), flow);
    return sw;
}

/* ---- the agenda ------------------------------------------------------------------------ */

static void
agenda_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer data)
{
    GDateTime *day = g_object_get_data(G_OBJECT(row), "day");
    GDateTime *prev = before ? g_object_get_data(G_OBJECT(before), "day") : NULL;
    if (!day || (prev && same_day(day, prev))) {
        gtk_list_box_row_set_header(row, NULL);
        return;
    }
    char *date = g_date_time_format(day, C_("window", "%A, %B %-d"));
    GtkWidget *l = gtk_label_new(date);
    g_free(date);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    g_object_set(l, "margin-start", 8, "margin-top", 10, "margin-bottom", 2, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(l), "cc-agenda-day");
    gtk_list_box_row_set_header(row, l);
}

static void
on_agenda_row(GtkListBox *box, GtkListBoxRow *row, CcWindow *w)
{
    CcEvent *e = g_object_get_data(G_OBJECT(row), "event");
    if (!e)
        return;
    CcEvent *copy = cc_event_copy(e);
    cc_editor_run(w->app, GTK_WINDOW(w->win), copy, NULL);
    cc_event_free(copy);
}

static void
fill_agenda(CcWindow *w)
{
    GDateTime *end = g_date_time_add_days(w->day, AGENDA_DAYS);
    g_clear_pointer(&w->events, g_ptr_array_unref);
    w->events = cc_app_events(w->app, w->day, end);
    cc_clear(w->agenda_list);
    for (guint i = 0; i < w->events->len; i++) {
        CcEvent *e = w->events->pdata[i];
        /* an event begun before the first day shows on it */
        GDateTime *day = g_date_time_compare(e->start, w->day) < 0 ? g_date_time_ref(w->day) : cc_day_start(e->start);
        char *dot = cc_app_dot(w->app, e->calendar), *span = cc_app_span(w->app, e, day), *title = event_title(e);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        g_object_set(box, "margin-start", 16, "margin-end", 8, "margin-top", 3, "margin-bottom", 3, NULL);
        GtkWidget *t = gtk_label_new(NULL);
        char *tm = g_markup_printf_escaped(" %s", span);
        char *markup = g_strconcat(dot, tm, NULL);
        gtk_label_set_markup(GTK_LABEL(t), markup);
        gtk_label_set_xalign(GTK_LABEL(t), 0);
        gtk_label_set_width_chars(GTK_LABEL(t), 16);
        GtkWidget *l = gtk_label_new(title);
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
        gtk_widget_set_hexpand(l, TRUE);
        gtk_container_add(GTK_CONTAINER(box), t);
        gtk_container_add(GTK_CONTAINER(box), l);
        if (e->location && *e->location) {
            GtkWidget *loc = gtk_label_new(e->location);
            gtk_label_set_ellipsize(GTK_LABEL(loc), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(loc), 30);
            gtk_style_context_add_class(gtk_widget_get_style_context(loc), "dim-label");
            gtk_container_add(GTK_CONTAINER(box), loc);
        }
        GtkWidget *row = gtk_list_box_row_new();
        gtk_container_add(GTK_CONTAINER(row), box);
        g_object_set_data(G_OBJECT(row), "event", e);
        g_object_set_data_full(G_OBJECT(row), "day", day, (GDestroyNotify)g_date_time_unref);
        gtk_container_add(GTK_CONTAINER(w->agenda_list), row);
        g_free(dot), g_free(span), g_free(title), g_free(tm), g_free(markup);
    }
    gtk_widget_show_all(w->agenda_list);
    g_date_time_unref(end);
}

static GtkWidget *
build_agenda(CcWindow *w)
{
    w->agenda_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(w->agenda_list), GTK_SELECTION_NONE);
    gtk_list_box_set_header_func(GTK_LIST_BOX(w->agenda_list), agenda_header, NULL, NULL);
    g_signal_connect(w->agenda_list, "row-activated", G_CALLBACK(on_agenda_row), w);
    char *none = g_strdup_printf(g_dngettext(NULL, "No events in the next %d day.", "No events in the next %d days.",
                                             AGENDA_DAYS),
                                 AGENDA_DAYS);
    GtkWidget *empty = gtk_label_new(none);
    g_free(none);
    gtk_style_context_add_class(gtk_widget_get_style_context(empty), "dim-label");
    gtk_widget_show(empty);
    gtk_list_box_set_placeholder(GTK_LIST_BOX(w->agenda_list), empty);
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(sw), w->agenda_list);
    return sw;
}

/* ---- the side: a month and the calendars ------------------------------------------------- */

static void
on_mini_day(GtkCalendar *cal, CcWindow *w)
{
    if (w->syncing)
        return;
    guint y, m, d;
    gtk_calendar_get_date(cal, &y, &m, &d);
    g_clear_pointer(&w->day, g_date_time_unref);
    w->day = g_date_time_new_local(y, m + 1, d, 0, 0, 0);
    show_view(w);
}

static void
on_mini_month(GtkCalendar *cal, CcWindow *w)
{
    guint y, m, d;
    gtk_calendar_get_date(cal, &y, &m, &d);
    mark_calendar(w, cal, y, m + 1);
}

static void
on_visible_toggled(GtkToggleButton *b, CcWindow *w)
{
    CcCalendar *c = cc_calendars_find(w->app->calendars, g_object_get_data(G_OBJECT(b), "id"));
    if (!c)
        return;
    c->visible = gtk_toggle_button_get_active(b);
    GError *err = NULL;
    if (!cc_app_save_calendars(w->app, &err)) {
        cc_app_error(w->win, _("Could not save the list of calendars"), err);
        g_error_free(err);
    }
    show_view(w);
}

static void
fill_calendars(CcWindow *w)
{
    cc_clear(w->calendars_box);
    for (guint i = 0; i < w->app->calendars->len; i++) {
        CcCalendar *c = w->app->calendars->pdata[i];
        GtkWidget *b = gtk_check_button_new();
        char *dot = cc_app_dot(w->app, c->id), *name = g_markup_escape_text(c->name, -1);
        char *markup = g_strconcat(dot, " ", name, NULL);
        GtkWidget *l = gtk_label_new(NULL);
        gtk_label_set_markup(GTK_LABEL(l), markup);
        gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
        gtk_container_add(GTK_CONTAINER(b), l);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), c->visible);
        g_object_set_data_full(G_OBJECT(b), "id", g_strdup(c->id), g_free);
        g_signal_connect(b, "toggled", G_CALLBACK(on_visible_toggled), w);
        gtk_container_add(GTK_CONTAINER(w->calendars_box), b);
        g_free(dot), g_free(name), g_free(markup);
    }
    gtk_widget_show_all(w->calendars_box);
}

/* ---- the view shown --------------------------------------------------------------------------- */

static void
set_title(CcWindow *w)
{
    char *t = NULL;
    switch (w->view) {
    case VIEW_DAY:
        t = g_date_time_format(w->day, C_("window", "%A, %B %-d, %Y"));
        break;
    case VIEW_WEEK: {
        GDateTime *first = week_start(w->day), *last = g_date_time_add_days(first, 6);
        /* xgettext:no-c-format */
        char *a = g_date_time_format(first, C_("window", "%b %-d"));
        char *b = g_date_time_format(last, C_("window", "%b %-d, %Y"));
        /* TRANSLATORS: the week view's title: from the first day to the last */
        t = g_strdup_printf(C_("window", "%s – %s"), a, b);
        g_free(a), g_free(b);
        g_date_time_unref(first), g_date_time_unref(last);
        break;
    }
    case VIEW_MONTH:
        t = g_date_time_format(w->day, C_("window", "%B %Y"));
        break;
    case VIEW_YEAR:
        t = g_date_time_format(w->day, "%Y");
        break;
    default: {
        char *from = g_date_time_format(w->day, C_("window", "%B %-d, %Y"));
        /* TRANSLATORS: the agenda's title */
        t = g_strdup_printf(C_("window", "From %s"), from);
        g_free(from);
        break;
    }
    }
    /* month names in some languages are lower case */
    gunichar c = g_utf8_get_char(t);
    char head[8] = { 0 };
    g_unichar_to_utf8(g_unichar_totitle(c), head);
    char *cap = g_strconcat(head, g_utf8_next_char(t), NULL);
    gtk_label_set_text(GTK_LABEL(w->title), cap);
    gtk_window_set_title(GTK_WINDOW(w->win), cap);
    g_free(cap);
    g_free(t);
}

static void
show_view(CcWindow *w)
{
    switch (w->view) {
    case VIEW_DAY:
        fill_week(&w->day_grid, w->day);
        break;
    case VIEW_WEEK:
        fill_week(&w->week_grid, w->day);
        break;
    case VIEW_MONTH:
        fill_month(w);
        break;
    case VIEW_YEAR:
        fill_year(w);
        break;
    default:
        fill_agenda(w);
        break;
    }
    guint y, m, d;
    gtk_calendar_get_date(GTK_CALENDAR(w->mini), &y, &m, &d);
    mark_calendar(w, GTK_CALENDAR(w->mini), y, m + 1);
    set_title(w);
}

static void
on_stack_changed(GtkStack *stack, GParamSpec *ps, CcWindow *w)
{
    const char *name = gtk_stack_get_visible_child_name(stack);
    for (int v = 0; v < VIEW_COUNT; v++)
        if (g_strcmp0(name, view_names[v]) == 0)
            w->view = v;
    show_view(w);
}

void
cc_window_refresh(CcWindow *w)
{
    fill_calendars(w);
    show_view(w);
}

/* ---- actions ------------------------------------------------------------------------------- */

static void
step(CcWindow *w, int dir)
{
    GDateTime *d;
    switch (w->view) {
    case VIEW_DAY:
        d = g_date_time_add_days(w->day, dir);
        break;
    case VIEW_WEEK:
        d = g_date_time_add_weeks(w->day, dir);
        break;
    case VIEW_MONTH:
        d = g_date_time_add_months(w->day, dir);
        break;
    case VIEW_YEAR:
        d = g_date_time_add_years(w->day, dir);
        break;
    default:
        d = g_date_time_add_days(w->day, dir * 7);
        break;
    }
    select_day(w, d);
    g_date_time_unref(d);
    show_view(w);
}

static void
act_prev(GSimpleAction *a, GVariant *p, gpointer w)
{
    step(w, -1);
}

static void
act_next(GSimpleAction *a, GVariant *p, gpointer w)
{
    step(w, 1);
}

static void
act_today(GSimpleAction *a, GVariant *p, gpointer data)
{
    CcWindow *w = data;
    GDateTime *t = today();
    select_day(w, t);
    g_date_time_unref(t);
    show_view(w);
}

static void
act_view(GSimpleAction *a, GVariant *p, gpointer data)
{
    CcWindow *w = data;
    gtk_stack_set_visible_child_name(GTK_STACK(w->stack), g_variant_get_string(p, NULL));
}

static void
act_new(GSimpleAction *a, GVariant *p, gpointer data)
{
    CcWindow *w = data;
    cc_editor_run(w->app, GTK_WINDOW(w->win), NULL, w->day);
}

/* Asks which calendar (writable ones only when writable); NULL: cancelled. */
static char *
pick_calendar(CcWindow *w, const char *title, const char *action, gboolean writable)
{
    GtkWidget *d = gtk_dialog_new_with_buttons(title, GTK_WINDOW(w->win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                               _("_Cancel"), GTK_RESPONSE_CANCEL, action, GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
    GtkWidget *combo = gtk_combo_box_text_new();
    for (guint i = 0; i < w->app->calendars->len; i++) {
        CcCalendar *c = w->app->calendars->pdata[i];
        if (!writable || c->kind != CC_KIND_SUBSCRIPTION)
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), c->id, c->name);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    g_object_set(box, "margin", 12, NULL);
    gtk_container_add(GTK_CONTAINER(box), gtk_label_new_with_mnemonic(_("_Calendar")));
    gtk_container_add(GTK_CONTAINER(box), combo);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);
    gtk_widget_show_all(box);
    char *id = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT
                   ? g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo)))
                   : NULL;
    gtk_widget_destroy(d);
    return id;
}

static GtkFileFilter *
ics_filter(void)
{
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, _("Calendars (iCalendar)"));
    gtk_file_filter_add_mime_type(f, "text/calendar");
    gtk_file_filter_add_pattern(f, "*.ics");
    return f;
}

static void
act_import(GSimpleAction *a, GVariant *p, gpointer data)
{
    CcWindow *w = data;
    GtkFileChooserNative *fc = gtk_file_chooser_native_new(_("Import Events"), GTK_WINDOW(w->win),
                                                           GTK_FILE_CHOOSER_ACTION_OPEN, _("_Open"), _("_Cancel"));
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), ics_filter());
    char *path = gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT
                     ? gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc))
                     : NULL;
    g_object_unref(fc);
    if (!path)
        return;
    char *id = pick_calendar(w, _("Import Events"), _("_Import"), TRUE);
    if (id) {
        GError *err = NULL;
        int n = cc_store_import(w->app->store, id, path, &err);
        if (n < 0) {
            cc_app_error(w->win, _("Could not import the events"), err);
            g_error_free(err);
        } else {
            GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(w->win), GTK_DIALOG_MODAL, GTK_MESSAGE_INFO,
                                                  GTK_BUTTONS_CLOSE,
                                                  g_dngettext(NULL, "%d event imported.", "%d events imported.", n), n);
            gtk_dialog_run(GTK_DIALOG(m));
            gtk_widget_destroy(m);
            cc_app_changed(w->app, id);
        }
    }
    g_free(id);
    g_free(path);
}

static void
act_export(GSimpleAction *a, GVariant *p, gpointer data)
{
    CcWindow *w = data;
    char *id = pick_calendar(w, _("Export a Calendar"), _("_Next"), FALSE);
    if (!id)
        return;
    GtkFileChooserNative *fc = gtk_file_chooser_native_new(_("Export a Calendar"), GTK_WINDOW(w->win),
                                                           GTK_FILE_CHOOSER_ACTION_SAVE, _("_Save"), _("_Cancel"));
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(fc), TRUE);
    char *name = g_strconcat(id, ".ics", NULL);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(fc), name);
    g_free(name);
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), ics_filter());
    char *path = gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT
                     ? gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc))
                     : NULL;
    g_object_unref(fc);
    GError *err = NULL;
    if (path && !cc_store_export(w->app->store, id, path, &err)) {
        cc_app_error(w->win, _("Could not export the calendar"), err);
        g_error_free(err);
    }
    g_free(path);
    g_free(id);
}

static void
act_close(GSimpleAction *a, GVariant *p, gpointer data)
{
    CcWindow *w = data;
    gtk_widget_destroy(w->win);
}

static void
on_destroy(GtkWidget *win, CcWindow *w)
{
    w->app->window = NULL;
    g_clear_pointer(&w->events, g_ptr_array_unref);
    Grid *grids[] = { &w->day_grid, &w->week_grid };
    for (int i = 0; i < 2; i++) {
        g_clear_pointer(&grids[i]->events, g_ptr_array_unref);
        g_clear_pointer(&grids[i]->blocks, g_array_unref);
        g_clear_pointer(&grids[i]->first, g_date_time_unref);
    }
    g_clear_pointer(&w->day, g_date_time_unref);
    g_free(w);
}

static GtkWidget *
tool_button(const char *icon, const char *tip, const char *action)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(b, tip);
    atk_object_set_name(gtk_widget_get_accessible(b), tip);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
    return b;
}

static CcWindow *
window_new(CcApp *app)
{
    CcWindow *w = g_new0(CcWindow, 1);
    w->app = app;
    w->view = VIEW_MONTH;
    w->day = today();
    w->win = gtk_application_window_new(app->app);
    gtk_window_set_default_size(GTK_WINDOW(w->win), 1000, 680);
    gtk_window_set_icon_name(GTK_WINDOW(w->win), "big-wm-clock-calendar");
    g_signal_connect(w->win, "destroy", G_CALLBACK(on_destroy), w);

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css,
                                    ".cc-cell { border-radius: 0; padding: 2px 4px; border: 1px solid alpha(currentColor, 0.12); }"
                                    ".cc-cell.cc-other { opacity: 0.55; }"
                                    ".cc-cell.cc-selected { background: alpha(@theme_selected_bg_color, 0.18); }"
                                    /* the red of the dock-app's date band: the theme's selection color can be gray */
                                    ".cc-today { background: #9e2b24; color: white; border-radius: 9px; padding: 0 5px;"
                                    " font-weight: bold; }"
                                    ".cc-line { font-size: smaller; }"
                                    ".cc-agenda-day { font-weight: bold; }",
                                    -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    static const GActionEntry actions[] = {
        { "prev", act_prev, NULL, NULL, NULL },       { "next", act_next, NULL, NULL, NULL },
        { "today", act_today, NULL, NULL, NULL },     { "view", act_view, "s", NULL, NULL },
        { "new-event", act_new, NULL, NULL, NULL },   { "import", act_import, NULL, NULL, NULL },
        { "export", act_export, NULL, NULL, NULL },   { "close", act_close, NULL, NULL, NULL },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(w->win), actions, G_N_ELEMENTS(actions), w);
    static const struct {
        const char *action, *accels[3];
    } keys[] = {
        { "win.prev", { "Page_Up", "<Alt>Left", NULL } },
        { "win.next", { "Page_Down", "<Alt>Right", NULL } },
        { "win.today", { "<Control>t", "Home", NULL } },
        { "win.new-event", { "<Control>n", NULL } },
        { "win.import", { "<Control>o", NULL } },
        { "win.close", { "<Control>w", NULL } },
        { "win.view::day", { "<Control>1", NULL } },
        { "win.view::week", { "<Control>2", NULL } },
        { "win.view::month", { "<Control>3", NULL } },
        { "win.view::year", { "<Control>4", NULL } },
        { "win.view::agenda", { "<Control>5", NULL } },
    };
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++)
        gtk_application_set_accels_for_action(app->app, keys[i].action, keys[i].accels);

    /* the toolbar */
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    g_object_set(bar, "margin", 6, NULL);
    GtkWidget *b = gtk_button_new_with_mnemonic(_("_Today"));
    gtk_actionable_set_action_name(GTK_ACTIONABLE(b), "win.today");
    gtk_container_add(GTK_CONTAINER(bar), b);
    GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(nav), "linked");
    gtk_container_add(GTK_CONTAINER(nav), tool_button("go-previous-symbolic", _("Previous"), "win.prev"));
    gtk_container_add(GTK_CONTAINER(nav), tool_button("go-next-symbolic", _("Next"), "win.next"));
    gtk_container_add(GTK_CONTAINER(bar), nav);
    w->title = gtk_label_new(NULL);
    PangoAttrList *attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    pango_attr_list_insert(attrs, pango_attr_scale_new(PANGO_SCALE_LARGE));
    gtk_label_set_attributes(GTK_LABEL(w->title), attrs);
    pango_attr_list_unref(attrs);
    gtk_widget_set_margin_start(w->title, 8);
    gtk_container_add(GTK_CONTAINER(bar), w->title);
    w->stack = gtk_stack_new();
    GtkWidget *switcher = gtk_stack_switcher_new();
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(w->stack));
    gtk_widget_set_hexpand(switcher, TRUE);
    gtk_widget_set_halign(switcher, GTK_ALIGN_END);
    gtk_container_add(GTK_CONTAINER(bar), switcher);
    b = gtk_button_new_with_mnemonic(_("_New Event"));
    gtk_actionable_set_action_name(GTK_ACTIONABLE(b), "win.new-event");
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "suggested-action");
    gtk_container_add(GTK_CONTAINER(bar), b);
    GMenu *menu = g_menu_new();
    g_menu_append(menu, _("_Import Events…"), "win.import");
    g_menu_append(menu, _("_Export a Calendar…"), "win.export");
    g_menu_append(menu, _("_Calendars and Accounts…"), "app.calendars");
    GtkWidget *mb = gtk_menu_button_new();
    gtk_button_set_image(GTK_BUTTON(mb), gtk_image_new_from_icon_name("open-menu-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(mb, _("Menu"));
    atk_object_set_name(gtk_widget_get_accessible(mb), _("Menu"));
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(mb), G_MENU_MODEL(menu));
    g_object_unref(menu);
    gtk_container_add(GTK_CONTAINER(bar), mb);

    /* the views */
    gtk_stack_add_titled(GTK_STACK(w->stack), build_week(w, &w->day_grid, 1), "day", _("Day"));
    gtk_stack_add_titled(GTK_STACK(w->stack), build_week(w, &w->week_grid, 7), "week", _("Week"));
    gtk_stack_add_titled(GTK_STACK(w->stack), build_month(w), "month", _("Month"));
    gtk_stack_add_titled(GTK_STACK(w->stack), build_year(w), "year", _("Year"));
    gtk_stack_add_titled(GTK_STACK(w->stack), build_agenda(w), "agenda", _("Agenda"));

    /* the side */
    GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    g_object_set(side, "margin", 8, NULL);
    w->mini = gtk_calendar_new();
    g_signal_connect(w->mini, "day-selected", G_CALLBACK(on_mini_day), w);
    g_signal_connect(w->mini, "month-changed", G_CALLBACK(on_mini_month), w);
    gtk_container_add(GTK_CONTAINER(side), w->mini);
    GtkWidget *heading = gtk_label_new(_("Calendars"));
    gtk_label_set_xalign(GTK_LABEL(heading), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(heading), "dim-label");
    gtk_container_add(GTK_CONTAINER(side), heading);
    w->calendars_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_add(GTK_CONTAINER(side), w->calendars_box);

    GtkWidget *paned = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_container_add(GTK_CONTAINER(paned), side);
    gtk_container_add(GTK_CONTAINER(paned), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    gtk_widget_set_hexpand(w->stack, TRUE);
    gtk_widget_set_vexpand(w->stack, TRUE);
    gtk_container_add(GTK_CONTAINER(paned), w->stack);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(root), bar);
    gtk_container_add(GTK_CONTAINER(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_container_add(GTK_CONTAINER(root), paned);
    gtk_container_add(GTK_CONTAINER(w->win), root);
    gtk_widget_show_all(root);
    g_signal_connect(w->stack, "notify::visible-child-name", G_CALLBACK(on_stack_changed), w);
    return w;
}

void
cc_window_present(CcApp *app, GDateTime *day)
{
    CcWindow *w = app->window;
    if (!w) {
        w = app->window = window_new(app);
        fill_calendars(w);
        gtk_stack_set_visible_child_name(GTK_STACK(w->stack), view_names[VIEW_MONTH]);
        cc_app_sync(app);
    }
    if (day)
        select_day(w, day);
    else
        select_day(w, w->day);
    show_view(w);
    gtk_window_present(GTK_WINDOW(w->win));
}
