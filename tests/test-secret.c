/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The keyring's server attribute: one string per server (RFC 3986 6.2.2,
 * 6.2.3), the form the password is stored and looked up under. */
#include "cc-secret.h"

static void
test_server(void)
{
    static const char *const rows[][2] = {
        { "https://dav.example.org/cal/", "https://dav.example.org" },
        { "https://dav.example.org:443/cal/", "https://dav.example.org" },
        { "https://DAV.Example.ORG/cal/", "https://dav.example.org" },
        { "HTTPS://dav.example.org", "https://dav.example.org" },
        { "https://dav.example.org:8443/x", "https://dav.example.org:8443" },
        { "http://127.0.0.1:80/", "http://127.0.0.1" },
        { "http://127.0.0.1:5232/ana/", "http://127.0.0.1:5232" },
        { "https://[::1]:443/", "https://[::1]" },
        { "not an address", NULL },
        { "file:///home/ana/cal.ics", NULL },
    };
    for (guint i = 0; i < G_N_ELEMENTS(rows); i++) {
        char *got = cc_secret_server(rows[i][0]);
        g_assert_cmpstr(got, ==, rows[i][1]);
        g_free(got);
    }
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/secret/server", test_server);
    return g_test_run();
}
