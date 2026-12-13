/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cc-settings.h"

#include <errno.h>
#include <langinfo.h>
#include <string.h>

#define GROUP "Clock"

char *
cc_settings_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "big-wm", "clock-calendar.conf", NULL);
}

char *
cc_calendars_dir(void)
{
    return g_build_filename(g_get_user_data_dir(), "big-wm-clock-calendar", "calendars", NULL);
}

/* The locale's time format: %r and %I are the 12-hour clock. */
static gboolean
locale_h24(void)
{
    const char *fmt = nl_langinfo(T_FMT);
    return !(strstr(fmt, "%r") || strstr(fmt, "%I") || strstr(fmt, "%l"));
}

static void
defaults(CcSettings *s)
{
    *s = (CcSettings){ .layout = CC_LAYOUT_CLOCK, .h24 = locale_h24(), .hover_ms = 600 };
}

static gboolean
get_bool(GKeyFile *kf, const char *key, gboolean fallback)
{
    GError *err = NULL;
    gboolean v = g_key_file_get_boolean(kf, GROUP, key, &err);
    if (err) {
        g_error_free(err);
        return fallback;
    }
    return v;
}

gboolean
cc_settings_load(CcSettings *s, const char *path, GError **error)
{
    defaults(s);
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        g_key_file_free(kf);
        if (g_error_matches(err, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_error_free(err);
            return TRUE;
        }
        g_propagate_error(error, err);
        return FALSE;
    }
    char *layout = g_key_file_get_string(kf, GROUP, "Layout", NULL);
    if (layout)
        s->layout = cc_layout_from_name(layout);
    g_free(layout);
    char *style = g_key_file_get_string(kf, GROUP, "Style", NULL);
    if (style)
        s->style = cc_style_from_name(style);
    g_free(style);
    s->h24 = get_bool(kf, "Hours24", s->h24);
    s->seconds = get_bool(kf, "Seconds", s->seconds);
    s->discreet = get_bool(kf, "Discreet", s->discreet);
    if (g_key_file_has_key(kf, GROUP, "HoverDelay", NULL))
        s->hover_ms = CLAMP(g_key_file_get_integer(kf, GROUP, "HoverDelay", NULL), 0, 5000);
    g_key_file_free(kf);
    return TRUE;
}

gboolean
cc_settings_save(const CcSettings *s, const char *path, GError **error)
{
    GKeyFile *kf = g_key_file_new();
    g_key_file_set_string(kf, GROUP, "Layout", cc_layout_name(s->layout));
    g_key_file_set_string(kf, GROUP, "Style", cc_style_name(s->style));
    g_key_file_set_boolean(kf, GROUP, "Hours24", s->h24);
    g_key_file_set_boolean(kf, GROUP, "Seconds", s->seconds);
    g_key_file_set_boolean(kf, GROUP, "Discreet", s->discreet);
    g_key_file_set_integer(kf, GROUP, "HoverDelay", s->hover_ms);
    gsize len = 0;
    char *text = g_key_file_to_data(kf, &len, NULL);
    g_key_file_free(kf);
    char *dir = g_path_get_dirname(path);
    gboolean ok = g_mkdir_with_parents(dir, 0700) == 0 &&
                  g_file_set_contents_full(path, text, len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
    if (!ok && error && !*error)
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s: %s", dir, g_strerror(errno));
    g_free(dir);
    g_free(text);
    return ok;
}

char *
cc_settings_to_wlmaker(const CcSettings *s)
{
    return g_strdup_printf("{\n  Discreet = %s;\n  Hours24 = %s;\n  Layout = %s;\n  Seconds = %s;\n"
                           "  Style = %s;\n}\n",
                           s->discreet ? "Yes" : "No", s->h24 ? "Yes" : "No", cc_layout_name(s->layout),
                           s->seconds ? "Yes" : "No", cc_style_name(s->style));
}

gboolean
cc_settings_from_wlmaker(CcSettings *s, const char *text)
{
    CcSettings before = *s;
    GRegex *re = g_regex_new("^\\s*\"?([A-Za-z0-9]+)\"?\\s*=\\s*\"?([A-Za-z]+)\"?\\s*;", G_REGEX_MULTILINE, 0, NULL);
    GMatchInfo *mi = NULL;
    g_regex_match(re, text, 0, &mi);
    for (; g_match_info_matches(mi); g_match_info_next(mi, NULL)) {
        char *key = g_match_info_fetch(mi, 1);
        char *value = g_match_info_fetch(mi, 2);
        gboolean yes = !g_ascii_strcasecmp(value, "yes") || !g_ascii_strcasecmp(value, "true");
        if (g_str_equal(key, "Layout"))
            s->layout = cc_layout_from_name(value);
        else if (g_str_equal(key, "Style"))
            s->style = cc_style_from_name(value);
        else if (g_str_equal(key, "Hours24"))
            s->h24 = yes;
        else if (g_str_equal(key, "Seconds"))
            s->seconds = yes;
        else if (g_str_equal(key, "Discreet"))
            s->discreet = yes;
        g_free(key);
        g_free(value);
    }
    g_match_info_free(mi);
    g_regex_unref(re);
    return memcmp(&before, s, sizeof before) != 0;
}
