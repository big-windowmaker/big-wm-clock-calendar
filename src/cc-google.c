/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Signing in to Google as an installed app (RFC 8252): the consent page in
 * the browser returns to a listener on 127.0.0.1 with a code that only this
 * process can redeem, since it alone holds the PKCE verifier (RFC 7636); the
 * state value ties the return to this sign-in. The tokens are read here and
 * requested by big-wm-calendar-sync, which keeps the account's credentials on
 * its server.
 */
#include "cc-google.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gi18n.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>
#include <sys/random.h>

#define SCOPE_CALENDAR "https://www.googleapis.com/auth/calendar"
#define SCOPES "openid email " SCOPE_CALENDAR
#define SIGN_IN_S (10 * 60)
#define MAX_STRAYS 10 /* returns with another state before the sign-in gives up */

/* The test build talks to a server of the test instead of Google's. */
static const char *
endpoint(const char *variable, const char *built_in)
{
#ifdef CC_GOOGLE_FROM_ENV
    const char *v = g_getenv(variable);
    if (v)
        return v;
#endif
    return built_in;
}

const char *
cc_google_client_id(void)
{
    return endpoint("CC_GOOGLE_CLIENT_ID", CC_GOOGLE_CLIENT_ID);
}

static const char *
client_secret(void)
{
    return endpoint("CC_GOOGLE_CLIENT_SECRET", CC_GOOGLE_CLIENT_SECRET);
}

const char *
cc_google_token_url(void)
{
    return endpoint("CC_GOOGLE_TOKEN", CC_GOOGLE_TOKEN);
}

const char *
cc_google_caldav(void)
{
    return endpoint("CC_GOOGLE_CALDAV", CC_GOOGLE_CALDAV);
}

char *
cc_google_principal(const char *email)
{
    char *id = g_uri_escape_string(email, NULL, FALSE);
    char *url = g_strdup_printf("%s/caldav/v2/%s/user", cc_google_caldav(), id);
    g_free(id);
    return url;
}

void
cc_google_wipe(char *text)
{
    if (text)
        explicit_bzero(text, strlen(text));
    g_free(text);
}

/* application/x-www-form-urlencoded; an empty value is left out. */
static void
form_field(GString *form, const char *name, const char *value)
{
    if (!value || !*value)
        return;
    char *v = g_uri_escape_string(value, NULL, FALSE);
    g_string_append_printf(form, "%s%s=%s", form->len ? "&" : "", name, v);
    cc_google_wipe(v);
}

char *
cc_google_refresh_form(const char *refresh_token)
{
    GString *form = g_string_new(NULL);
    form_field(form, "client_id", cc_google_client_id());
    form_field(form, "client_secret", client_secret());
    form_field(form, "grant_type", "refresh_token");
    form_field(form, "refresh_token", refresh_token);
    return g_string_free(form, FALSE);
}

static char *
base64url(const guint8 *data, gsize n)
{
    char *s = g_base64_encode(data, n);
    g_strdelimit(s, "+", '-');
    g_strdelimit(s, "/", '_');
    char *pad = strchr(s, '=');
    if (pad)
        *pad = '\0';
    return s;
}

/* 32 bytes from the kernel's random source, as base64url: a PKCE verifier
 * (43 characters) or a state value. */
static char *
random_text(GError **error)
{
    guint8 bytes[32];
    if (getrandom(bytes, sizeof bytes, 0) != sizeof bytes) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "getrandom: %s", g_strerror(errno));
        return NULL;
    }
    char *s = base64url(bytes, sizeof bytes);
    explicit_bzero(bytes, sizeof bytes);
    return s;
}

/* ---- the sign-in -------------------------------------------------------------- */

struct _CcGoogleSignIn {
    SoupServer *server;
    char *verifier, *state, *redirect, *url;
    char *code;
    GError *error;
    int strays;
    GMainLoop *loop;
    guint timer;
};

static gboolean
same_text(const char *a, const char *b)
{
    gsize n = strlen(a);
    if (strlen(b) != n)
        return FALSE;
    guint8 differ = 0;
    for (gsize i = 0; i < n; i++)
        differ |= (guint8)a[i] ^ (guint8)b[i];
    return differ == 0;
}

static void
answer(SoupServerMessage *msg, guint status, const char *text)
{
    char *escaped = g_markup_escape_text(text, -1);
    char *page = g_strdup_printf("<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>%s</title></head>"
                                 "<body><p>%s</p></body></html>\n",
                                 g_get_application_name(), escaped);
    soup_server_message_set_status(msg, status, NULL);
    soup_server_message_set_response(msg, "text/html; charset=utf-8", SOUP_MEMORY_TAKE, page, strlen(page));
    g_free(escaped);
}

static void
on_answered(SoupServerMessage *msg, CcGoogleSignIn *s)
{
    g_main_loop_quit(s->loop);
}

static void
finish(CcGoogleSignIn *s, SoupServerMessage *msg)
{
    g_signal_connect(msg, "finished", G_CALLBACK(on_answered), s);
}

static void
on_request(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query, gpointer data)
{
    CcGoogleSignIn *s = data;
    const char *state = query ? g_hash_table_lookup(query, "state") : NULL;
    if (s->code || s->error || !g_str_equal(soup_server_message_get_method(msg), "GET") || !g_str_equal(path, "/")) {
        soup_server_message_set_status(msg, 404, NULL);
        return;
    }
    if (!state || !same_text(state, s->state)) {
        answer(msg, 400, _("This page does not belong to the sign-in under way."));
        if (++s->strays >= MAX_STRAYS) {
            g_set_error(&s->error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                        _("Too many returns from another sign-in; try again"));
            finish(s, msg);
        }
        return;
    }
    const char *refused = g_hash_table_lookup(query, "error"), *code = g_hash_table_lookup(query, "code");
    if (g_strcmp0(refused, "access_denied") == 0)
        g_set_error(&s->error, G_IO_ERROR, G_IO_ERROR_CANCELLED, _("The sign-in was canceled in the browser"));
    else if (refused || !code || !*code)
        g_set_error(&s->error, G_IO_ERROR, G_IO_ERROR_FAILED, _("Google refused the sign-in: %s"),
                    refused ? refused : _("no code"));
    else
        s->code = g_strdup(code);
    answer(msg, s->code ? 200 : 400,
           s->code ? _("Signed in. You can close this page and go back to the calendar.") : s->error->message);
    finish(s, msg);
}

CcGoogleSignIn *
cc_google_sign_in_new(GError **error)
{
    CcGoogleSignIn *s = g_new0(CcGoogleSignIn, 1);
    s->verifier = random_text(error);
    s->state = s->verifier ? random_text(error) : NULL;
    s->server = soup_server_new(NULL, NULL);
    soup_server_add_handler(s->server, NULL, on_request, s, NULL);
    if (!s->state || !soup_server_listen_local(s->server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, error)) {
        cc_google_sign_in_free(s);
        return NULL;
    }
    GSList *uris = soup_server_get_uris(s->server);
    s->redirect = g_strdup_printf("http://127.0.0.1:%d", g_uri_get_port(uris->data));
    g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);

    guint8 digest[32];
    gsize n = sizeof digest;
    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA256);
    g_checksum_update(sha, (const guchar *)s->verifier, strlen(s->verifier));
    g_checksum_get_digest(sha, digest, &n);
    g_checksum_free(sha);
    char *challenge = base64url(digest, n);
    GString *query = g_string_new(NULL);
    form_field(query, "client_id", cc_google_client_id());
    form_field(query, "redirect_uri", s->redirect);
    form_field(query, "response_type", "code");
    form_field(query, "scope", SCOPES);
    form_field(query, "code_challenge", challenge);
    form_field(query, "code_challenge_method", "S256");
    form_field(query, "state", s->state);
    s->url = g_strconcat(endpoint("CC_GOOGLE_ACCOUNTS", CC_GOOGLE_ACCOUNTS), "?", query->str, NULL);
    g_string_free(query, TRUE);
    g_free(challenge);
    return s;
}

const char *
cc_google_sign_in_url(const CcGoogleSignIn *s)
{
    return s->url;
}

static gboolean
on_too_late(gpointer data)
{
    CcGoogleSignIn *s = data;
    s->timer = 0;
    g_set_error(&s->error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, _("The sign-in did not finish in %d minutes"),
                SIGN_IN_S / 60);
    g_main_loop_quit(s->loop);
    return G_SOURCE_REMOVE;
}

char *
cc_google_sign_in_wait(CcGoogleSignIn *s, GError **error)
{
    s->loop = g_main_loop_new(NULL, FALSE);
    s->timer = g_timeout_add_seconds(SIGN_IN_S, on_too_late, s);
    g_main_loop_run(s->loop);
    g_clear_handle_id(&s->timer, g_source_remove);
    soup_server_disconnect(s->server);
    if (s->error) {
        g_propagate_error(error, g_steal_pointer(&s->error));
        return NULL;
    }
    GString *form = g_string_new(NULL);
    form_field(form, "client_id", cc_google_client_id());
    form_field(form, "client_secret", client_secret());
    form_field(form, "code", s->code);
    form_field(form, "code_verifier", s->verifier);
    form_field(form, "grant_type", "authorization_code");
    form_field(form, "redirect_uri", s->redirect);
    return g_string_free(form, FALSE);
}

void
cc_google_sign_in_free(CcGoogleSignIn *s)
{
    g_clear_object(&s->server);
    g_clear_pointer(&s->loop, g_main_loop_unref);
    cc_google_wipe(s->verifier);
    cc_google_wipe(s->code);
    g_free(s->state);
    g_free(s->redirect);
    g_free(s->url);
    g_clear_error(&s->error);
    g_free(s);
}

/* ---- the token endpoint's replies ----------------------------------------- */

static const char *
text_member(JsonObject *o, const char *name)
{
    return o ? json_object_get_string_member_with_default(o, name, NULL) : NULL;
}

static JsonObject *
json_object(JsonParser *parser, const char *text, gssize n)
{
    if (!json_parser_load_from_data(parser, text, n, NULL))
        return NULL;
    JsonNode *root = json_parser_get_root(parser);
    return root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
}

/* The account's address from the ID token. It came straight from the token
 * endpoint over TLS, which stands in for its signature (OpenID Connect Core
 * 3.1.3.7); its audience must still be this app. */
static char *
id_email(const char *id_token, GError **error)
{
    char **parts = id_token ? g_strsplit(id_token, ".", 0) : NULL;
    char *email = NULL;
    if (parts && g_strv_length(parts) == 3) {
        GString *payload = g_string_new(parts[1]);
        g_strdelimit(payload->str, "-", '+');
        g_strdelimit(payload->str, "_", '/');
        while (payload->len % 4)
            g_string_append_c(payload, '=');
        gsize n = 0;
        guchar *json = g_base64_decode(payload->str, &n);
        g_string_free(payload, TRUE);
        JsonParser *parser = json_parser_new();
        JsonObject *o = json_object(parser, (const char *)json, n);
        const char *iss = text_member(o, "iss"), *address = text_member(o, "email");
        gboolean from_google = g_strcmp0(iss, "https://accounts.google.com") == 0 ||
                               g_strcmp0(iss, "accounts.google.com") == 0;
        if (from_google && g_strcmp0(text_member(o, "aud"), cc_google_client_id()) == 0 && address && *address)
            email = g_strdup(address);
        g_object_unref(parser);
        g_free(json);
    }
    g_strfreev(parts);
    if (!email)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Google’s reply does not name the account"));
    return email;
}

static gboolean
calendar_allowed(const char *scope)
{
    char **scopes = g_strsplit(scope ? scope : "", " ", 0);
    gboolean ok = g_strv_contains((const char *const *)scopes, SCOPE_CALENDAR);
    g_strfreev(scopes);
    return ok;
}

gboolean
cc_google_tokens_read(guint status, GBytes *body, gboolean sign_in, CcGoogleTokens *t, GError **error)
{
    *t = (CcGoogleTokens){ 0 };
    gsize n;
    const char *text = g_bytes_get_data(body, &n);
    JsonParser *parser = json_parser_new();
    JsonObject *o = json_object(parser, text, n);
    const char *refused = text_member(o, "error"), *why = text_member(o, "error_description");
    const char *type = text_member(o, "token_type");
    const char *reason = why ? why : refused;
    if (status != 200) {
        if (g_strcmp0(refused, "invalid_grant") == 0)
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                        _("Google no longer accepts this sign-in (%s); sign in again"), reason);
        else
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("Google answered %u %s"), status,
                        reason ? reason : "");
    } else if (!text_member(o, "access_token") || !type || g_ascii_strcasecmp(type, "Bearer") != 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Google’s reply holds no access token"));
    } else if (!calendar_allowed(text_member(o, "scope"))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                    _("The sign-in did not allow access to the calendars; sign in again and allow it"));
    } else if (sign_in && !text_member(o, "refresh_token")) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("Google’s reply holds no refresh token"));
    } else {
        t->email = sign_in ? id_email(text_member(o, "id_token"), error) : NULL;
        if (!sign_in || t->email) {
            t->access = g_strdup(text_member(o, "access_token"));
            t->refresh = g_strdup(text_member(o, "refresh_token"));
        }
    }
    g_object_unref(parser);
    return t->access != NULL;
}

void
cc_google_tokens_clear(CcGoogleTokens *t)
{
    cc_google_wipe(t->access);
    cc_google_wipe(t->refresh);
    g_free(t->email);
    *t = (CcGoogleTokens){ 0 };
}
