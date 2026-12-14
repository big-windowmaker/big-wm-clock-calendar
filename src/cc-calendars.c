/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cc-calendars.h"
#include "cc-store.h"

#include <errno.h>
#include <glib/gi18n.h>
#include <string.h>

#define PREFIX "Calendar "

static const char *const palette[] = { "#3465a4", "#a52a2a", "#4e9a06", "#c4a000", "#75507b", "#ce5c00", "#06989a" };
static const char *const kind_names[] = { "local", "subscription", "caldav", "microsoft" };

char *
cc_calendars_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "big-wm", "calendars.conf", NULL);
}

void
cc_calendar_free(CcCalendar *c)
{
    if (!c)
        return;
    g_free(c->id);
    g_free(c->name);
    g_free(c->color);
    g_free(c->url);
    g_free(c->user);
    g_free(c->account_name);
    g_free(c);
}

gboolean
cc_calendar_read_only(const CcCalendar *c)
{
    return c->kind == CC_KIND_SUBSCRIPTION || c->kind == CC_KIND_MICROSOFT;
}

CcCalendar *
cc_calendars_find(GPtrArray *list, const char *id)
{
    for (guint i = 0; i < list->len; i++) {
        CcCalendar *c = list->pdata[i];
        if (g_str_equal(c->id, id))
            return c;
    }
    return NULL;
}

gboolean
cc_calendars_visible(const char *id, gpointer list)
{
    CcCalendar *c = cc_calendars_find(list, id);
    return !c || c->visible;
}

static CcCalendar *
calendar_new(GPtrArray *list, const char *id, const char *name)
{
    CcCalendar *c = g_new0(CcCalendar, 1);
    c->id = g_strdup(id);
    c->name = g_strdup(name);
    c->color = g_strdup(palette[list->len % G_N_ELEMENTS(palette)]);
    c->visible = TRUE;
    c->refresh_minutes = 60;
    g_ptr_array_add(list, c);
    return c;
}

static int
by_name(gconstpointer a, gconstpointer b)
{
    const CcCalendar *x = *(CcCalendar *const *)a, *y = *(CcCalendar *const *)b;
    char *fx = g_utf8_casefold(x->name, -1), *fy = g_utf8_casefold(y->name, -1);
    int r = g_utf8_collate(fx, fy);
    g_free(fx);
    g_free(fy);
    return r ? r : strcmp(x->id, y->id);
}

gboolean
cc_color_valid(const char *color)
{
    if (!color || color[0] != '#' || strlen(color) != 7)
        return FALSE;
    for (int i = 1; i < 7; i++)
        if (!g_ascii_isxdigit(color[i]))
            return FALSE;
    return TRUE;
}

GPtrArray *
cc_calendars_load(const char *path, const char *dir, GError **error)
{
    GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)cc_calendar_free);
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        if (!g_error_matches(err, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_propagate_error(error, err);
            g_key_file_free(kf);
            g_ptr_array_unref(list);
            return NULL;
        }
        g_clear_error(&err);
    }
    char **groups = g_key_file_get_groups(kf, NULL);
    for (char **g = groups; *g; g++) {
        if (!g_str_has_prefix(*g, PREFIX))
            continue;
        const char *id = *g + strlen(PREFIX);
        if (!cc_store_id_valid(id) || cc_calendars_find(list, id))
            continue;
        char *name = g_key_file_get_string(kf, *g, "Name", NULL);
        CcCalendar *c = calendar_new(list, id, name && *name ? name : id);
        g_free(name);
        char *color = g_key_file_get_string(kf, *g, "Color", NULL);
        if (cc_color_valid(color)) {
            g_free(c->color);
            c->color = color;
        } else {
            g_free(color);
        }
        if (g_key_file_has_key(kf, *g, "Visible", NULL))
            c->visible = g_key_file_get_boolean(kf, *g, "Visible", NULL);
        char *kind = g_key_file_get_string(kf, *g, "Kind", NULL);
        for (guint k = 0; kind && k < G_N_ELEMENTS(kind_names); k++)
            if (g_str_equal(kind, kind_names[k]))
                c->kind = k;
        g_free(kind);
        c->url = g_key_file_get_string(kf, *g, "Url", NULL);
        c->user = g_key_file_get_string(kf, *g, "User", NULL);
        c->account_name = g_key_file_get_string(kf, *g, "AccountName", NULL);
        if (g_key_file_has_key(kf, *g, "Refresh", NULL))
            c->refresh_minutes = CLAMP(g_key_file_get_integer(kf, *g, "Refresh", NULL), 5, 7 * 24 * 60);
    }
    g_strfreev(groups);
    g_key_file_free(kf);

    GDir *d = g_dir_open(dir, 0, NULL);
    for (const char *f; d && (f = g_dir_read_name(d));) {
        if (!g_str_has_suffix(f, ".ics"))
            continue;
        char *id = g_strndup(f, strlen(f) - 4);
        if (cc_store_id_valid(id) && !cc_calendars_find(list, id))
            calendar_new(list, id, id);
        g_free(id);
    }
    if (d)
        g_dir_close(d);
    if (list->len == 0)
        calendar_new(list, "personal", _("Personal"));
    g_ptr_array_sort(list, by_name);
    return list;
}

gboolean
cc_calendars_save(GPtrArray *list, const char *path, GError **error)
{
    GKeyFile *kf = g_key_file_new();
    for (guint i = 0; i < list->len; i++) {
        CcCalendar *c = list->pdata[i];
        char *g = g_strconcat(PREFIX, c->id, NULL);
        g_key_file_set_string(kf, g, "Name", c->name);
        g_key_file_set_string(kf, g, "Color", c->color);
        g_key_file_set_boolean(kf, g, "Visible", c->visible);
        g_key_file_set_string(kf, g, "Kind", kind_names[c->kind]);
        if (c->url)
            g_key_file_set_string(kf, g, "Url", c->url);
        if (c->user)
            g_key_file_set_string(kf, g, "User", c->user);
        if (c->account_name)
            g_key_file_set_string(kf, g, "AccountName", c->account_name);
        if (c->kind != CC_KIND_LOCAL)
            g_key_file_set_integer(kf, g, "Refresh", c->refresh_minutes);
        g_free(g);
    }
    gsize len = 0;
    char *text = g_key_file_to_data(kf, &len, NULL);
    g_key_file_free(kf);
    char *parent = g_path_get_dirname(path);
    gboolean ok = g_mkdir_with_parents(parent, 0700) == 0;
    if (!ok)
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", parent, g_strerror(errno));
    ok = ok && g_file_set_contents_full(path, text, len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
    g_free(parent);
    g_free(text);
    return ok;
}

char *
cc_calendars_new_id(GPtrArray *list, const char *name)
{
    GString *s = g_string_new(NULL);
    char *ascii = g_str_to_ascii(name, "C");
    for (const char *p = ascii; *p && s->len < 40; p++) {
        if (g_ascii_isalnum(*p))
            g_string_append_c(s, g_ascii_tolower(*p));
        else if (s->len && s->str[s->len - 1] != '-')
            g_string_append_c(s, '-');
    }
    g_free(ascii);
    while (s->len && s->str[s->len - 1] == '-')
        g_string_truncate(s, s->len - 1);
    if (!s->len)
        g_string_append(s, "calendar");
    char *base = g_string_free(s, FALSE), *id = g_strdup(base);
    for (int n = 2; cc_calendars_find(list, id); n++) {
        g_free(id);
        id = g_strdup_printf("%s-%d", base, n);
    }
    g_free(base);
    return id;
}

CcCalendar *
cc_calendars_add(GPtrArray *list, const char *name)
{
    char *id = cc_calendars_new_id(list, name);
    CcCalendar *c = calendar_new(list, id, name);
    g_free(id);
    /* in the order the file is read back in */
    g_ptr_array_sort(list, by_name);
    return c;
}

char *
cc_calendars_conflicts_dir(const char *id)
{
    return g_build_filename(g_get_user_state_dir(), "big-wm-clock-calendar", "conflicts", id, NULL);
}

char *
cc_calendars_sync_state(const char *id)
{
    char *name = g_strconcat(id, ".ini", NULL);
    char *p = g_build_filename(g_get_user_state_dir(), "big-wm-clock-calendar", "sync", name, NULL);
    g_free(name);
    return p;
}
