/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cc-secret.h"

const SecretSchema *
cc_secret_schema(void)
{
    static const SecretSchema schema = {
        "io.github.big_windowmaker.ClockCalendar",
        SECRET_SCHEMA_NONE,
        {
            { "kind", SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "server", SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "user", SECRET_SCHEMA_ATTRIBUTE_STRING },
            { "calendar", SECRET_SCHEMA_ATTRIBUTE_STRING },
            { NULL, 0 },
        },
    };
    return &schema;
}

char *
cc_secret_server(const char *url)
{
    GUri *u = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    if (!u)
        return NULL;
    char *s = NULL;
    if (g_uri_get_host(u) && *g_uri_get_host(u)) {
        s = g_uri_join(G_URI_FLAGS_NONE, g_uri_get_scheme(u), NULL, g_uri_get_host(u), g_uri_get_port(u), "", NULL,
                       NULL);
    }
    g_uri_unref(u);
    return s;
}
