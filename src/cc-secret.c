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

/* The same server however it is written: the scheme's default port left out
 * and the host in lower case, as libsoup gives a request's address. */
char *
cc_secret_server(const char *url)
{
    GUri *u = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    if (!u)
        return NULL;
    char *s = NULL;
    if (g_uri_get_host(u) && *g_uri_get_host(u)) {
        const char *scheme = g_uri_get_scheme(u); /* always lower case */
        int port = g_uri_get_port(u);
        if ((port == 443 && g_str_equal(scheme, "https")) || (port == 80 && g_str_equal(scheme, "http")))
            port = -1;
        char *host = g_ascii_strdown(g_uri_get_host(u), -1);
        s = g_uri_join(G_URI_FLAGS_NONE, scheme, NULL, host, port, "", NULL, NULL);
        g_free(host);
    }
    g_uri_unref(u);
    return s;
}
