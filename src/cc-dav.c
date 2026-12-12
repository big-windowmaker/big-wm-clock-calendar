/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cc-dav.h"

#include <string.h>

typedef struct {
    GPtrArray *out;
    GPtrArray *names; /* local names of the open elements */
    GString *text;
    CcDavResponse *response;
    GHashTable *props; /* of the open propstat */
    gboolean ok, collection, calendar, compset, vevent;
    char *prop; /* the property open in <prop> */
} Parse;

static const char *
local_name(const char *name)
{
    const char *colon = strrchr(name, ':');
    return colon ? colon + 1 : name;
}

static const char *
parent(Parse *p)
{
    return p->names->len >= 2 ? p->names->pdata[p->names->len - 2] : "";
}

/* Elements by depth: multistatus 1, response 2, propstat 3, prop 4, a
 * property 5. A name matched at any other depth (a property that happens to
 * be called "response") is plain content. */
static void
on_start(GMarkupParseContext *ctx, const char *element, const char **attr_names, const char **attr_values,
         gpointer data, GError **error)
{
    Parse *p = data;
    const char *name = local_name(element);
    g_ptr_array_add(p->names, (gpointer)name);
    g_string_truncate(p->text, 0);
    guint depth = p->names->len;
    const char *up = parent(p);
    if (depth == 1 && !g_str_equal(name, "multistatus")) {
        g_set_error(error, G_MARKUP_ERROR, G_MARKUP_ERROR_INVALID_CONTENT, "<%s> is not a multistatus reply", name);
    } else if (depth == 2 && g_str_equal(name, "response")) {
        p->response = g_new0(CcDavResponse, 1);
        p->response->props = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    } else if (depth == 3 && g_str_equal(name, "propstat") && p->response) {
        p->props = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
        p->ok = p->collection = p->calendar = p->compset = p->vevent = FALSE;
    } else if (!p->props) {
        return;
    } else if (depth == 5 && g_str_equal(up, "prop")) {
        g_free(p->prop);
        p->prop = g_strdup(name);
        p->compset = p->compset || g_str_equal(name, "supported-calendar-component-set");
    } else if (depth == 6 && g_str_equal(up, "resourcetype")) {
        p->collection = p->collection || g_str_equal(name, "collection");
        p->calendar = p->calendar || g_str_equal(name, "calendar");
    } else if (depth == 6 && g_str_equal(name, "comp") && g_str_equal(up, "supported-calendar-component-set")) {
        for (int i = 0; attr_names[i]; i++)
            p->vevent = p->vevent || (g_str_equal(attr_names[i], "name") && g_str_equal(attr_values[i], "VEVENT"));
    }
}

static void
on_end(GMarkupParseContext *ctx, const char *element, gpointer data, GError **error)
{
    Parse *p = data;
    const char *name = local_name(element), *up = parent(p);
    guint depth = p->names->len;
    char *text = g_strstrip(p->text->str);
    if (depth == 3 && g_str_equal(name, "href") && p->response) {
        g_free(p->response->href);
        p->response->href = g_strdup(text);
    } else if (depth == 3 && g_str_equal(name, "status") && p->response) {
        p->response->gone = strstr(text, " 404") != NULL;
    } else if (depth == 4 && g_str_equal(name, "status") && p->props) {
        p->ok = strstr(text, " 200") != NULL;
    } else if (depth > 5 && p->props && p->prop && g_str_equal(name, "href")) {
        if (!g_hash_table_contains(p->props, p->prop))
            g_hash_table_insert(p->props, g_strdup(p->prop), g_strdup(text));
    } else if (depth == 5 && p->props && g_str_equal(up, "prop")) {
        if (!g_hash_table_contains(p->props, name))
            g_hash_table_insert(p->props, g_strdup(name), g_strdup(text));
        g_clear_pointer(&p->prop, g_free);
    } else if (depth == 3 && g_str_equal(name, "propstat") && p->props) {
        if (p->ok) {
            GHashTableIter it;
            gpointer k, v;
            g_hash_table_iter_init(&it, p->props);
            while (g_hash_table_iter_next(&it, &k, &v)) {
                g_hash_table_replace(p->response->props, k, v);
                g_hash_table_iter_steal(&it);
            }
            p->response->collection = p->response->collection || p->collection;
            p->response->calendar = p->response->calendar || p->calendar;
            p->response->events = p->response->events || p->vevent || (p->calendar && !p->compset);
        }
        g_clear_pointer(&p->props, g_hash_table_unref);
    } else if (depth == 2 && g_str_equal(name, "response") && p->response) {
        if (p->response->href && *p->response->href)
            g_ptr_array_add(p->out, p->response);
        else
            cc_dav_response_free(p->response);
        p->response = NULL;
    }
    g_string_truncate(p->text, 0);
    g_ptr_array_set_size(p->names, p->names->len - 1);
}

static void
on_text(GMarkupParseContext *ctx, const char *text, gsize length, gpointer data, GError **error)
{
    Parse *p = data;
    g_string_append_len(p->text, text, length);
}

GPtrArray *
cc_dav_parse(const char *xml, gssize length, GError **error)
{
    static const GMarkupParser parser = { on_start, on_end, on_text, NULL, NULL };
    Parse p = {
        .out = g_ptr_array_new_with_free_func((GDestroyNotify)cc_dav_response_free),
        .names = g_ptr_array_new(),
        .text = g_string_new(NULL),
    };
    GMarkupParseContext *ctx = g_markup_parse_context_new(&parser, G_MARKUP_TREAT_CDATA_AS_TEXT, &p, NULL);
    /* GBytes holds NULL for an empty body; the parser then reports an empty document */
    gboolean ok = g_markup_parse_context_parse(ctx, xml ? xml : "", length, error) &&
                  g_markup_parse_context_end_parse(ctx, error);
    g_markup_parse_context_free(ctx);
    if (p.response)
        cc_dav_response_free(p.response);
    if (p.props)
        g_hash_table_unref(p.props);
    g_free(p.prop);
    g_ptr_array_unref(p.names);
    g_string_free(p.text, TRUE);
    if (!ok) {
        g_ptr_array_unref(p.out);
        return NULL;
    }
    return p.out;
}

const char *
cc_dav_prop(const CcDavResponse *r, const char *name)
{
    return g_hash_table_lookup(r->props, name);
}

void
cc_dav_response_free(CcDavResponse *r)
{
    if (!r)
        return;
    g_free(r->href);
    g_hash_table_unref(r->props);
    g_free(r);
}
