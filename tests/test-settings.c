/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The settings survive both files the dock-app writes: its own and the copy
 * wlmaker's menu edits. */
#include <glib/gstdio.h>

#include "cc-settings.h"

static void
test_round_trip(void)
{
    const CcSettings want = { .layout = CC_LAYOUT_AGENDA, .style = CC_STYLE_MONO, .h24 = TRUE, .seconds = TRUE,
                              .discreet = TRUE, .hover_ms = 900 };
    char *dir = g_dir_make_tmp("cc-settings-XXXXXX", NULL);
    char *path = g_build_filename(dir, "clock-calendar.conf", NULL);
    GError *err = NULL;
    g_assert_true(cc_settings_save(&want, path, &err));
    g_assert_no_error(err);
    CcSettings got;
    g_assert_true(cc_settings_load(&got, path, &err));
    g_assert_no_error(err);
    g_assert_cmpmem(&got, sizeof got, &want, sizeof want);

    /* wlmaker's copy holds all but the hover delay */
    char *plist = cc_settings_to_wlmaker(&want);
    CcSettings from = { .hover_ms = want.hover_ms };
    g_assert_true(cc_settings_from_wlmaker(&from, plist));
    g_assert_cmpmem(&from, sizeof from, &want, sizeof want);
    g_assert_false(cc_settings_from_wlmaker(&from, plist));
    g_free(plist);

    g_remove(path);
    g_rmdir(dir);
    g_free(path);
    g_free(dir);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/settings/round-trip", test_round_trip);
    return g_test_run();
}
