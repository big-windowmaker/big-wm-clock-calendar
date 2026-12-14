/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Signing in as an installed app (RFC 8252): the consent page in the browser
 * returns to a listener on the loopback address with a code that only this
 * process can redeem, since it alone holds the PKCE verifier (RFC 7636); the
 * state value ties the return to this sign-in. The tokens are read here and
 * requested by big-wm-calendar-sync, which keeps the account's credentials on
 * its server.
 */
#include "cc-oauth.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gi18n.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>
#include <sys/random.h>

#define SIGN_IN_S (10 * 60)
#define MAX_STRAYS 10 /* returns with another state before the sign-in gives up */

typedef struct {
    /* each built-in value, and the variable a test build reads instead */
    const char *client_id, *client_id_variable;
    const char *client_secret, *client_secret_variable;
    const char *authorize, *authorize_variable;
    const char *token, *token_variable;
    const char *server, *server_variable;
    const char *scopes;
    const char *calendar_scope; /* without it, the sign-in reaches no calendar */
    /* the ID token's claims that key the account in the keyring and name it
     * for the person: Microsoft's names change and a personal and a work
     * account can share one; its object id never changes and, unlike its
     * subject, is the same under another build's client ID */
    const char *user_claim, *name_claim;
    /* Google takes the address 127.0.0.1; Microsoft ignores the port only
     * of "localhost", which a browser may reach over IPv6 */
    const char *redirect_host;
    const char *prompt;
} Provider;

static const Provider providers[] = {
    [CC_OAUTH_GOOGLE] = {
        .client_id = CC_GOOGLE_CLIENT_ID, .client_id_variable = "CC_GOOGLE_CLIENT_ID",
        .client_secret = CC_GOOGLE_CLIENT_SECRET, .client_secret_variable = "CC_GOOGLE_CLIENT_SECRET",
        .authorize = CC_GOOGLE_ACCOUNTS, .authorize_variable = "CC_GOOGLE_ACCOUNTS",
        .token = CC_GOOGLE_TOKEN, .token_variable = "CC_GOOGLE_TOKEN",
        .server = CC_GOOGLE_CALDAV, .server_variable = "CC_GOOGLE_CALDAV",
        .scopes = "openid email https://www.googleapis.com/auth/calendar",
        .calendar_scope = "https://www.googleapis.com/auth/calendar",
        .user_claim = "email",
        .name_claim = "email",
        .redirect_host = "127.0.0.1",
    },
    [CC_OAUTH_MICROSOFT] = {
        .client_id = CC_MICROSOFT_CLIENT_ID, .client_id_variable = "CC_MICROSOFT_CLIENT_ID",
        .client_secret = "", /* a public client has none */
        .authorize = CC_MICROSOFT_AUTHORIZE, .authorize_variable = "CC_MICROSOFT_AUTHORIZE",
        .token = CC_MICROSOFT_TOKEN, .token_variable = "CC_MICROSOFT_TOKEN",
        .server = CC_MICROSOFT_GRAPH, .server_variable = "CC_MICROSOFT_GRAPH",
        .scopes = "openid profile offline_access https://graph.microsoft.com/Calendars.Read",
        .calendar_scope = "https://graph.microsoft.com/Calendars.Read",
        .user_claim = "oid",
        .name_claim = "preferred_username",
        .redirect_host = "localhost",
        .prompt = "select_account", /* a second account, beside the browser's */
    },
};

/* The test build talks to a server of the test instead of the provider's. */
static const char *
endpoint(const char *variable, const char *built_in)
{
#ifdef CC_OAUTH_FROM_ENV
    const char *v = variable ? g_getenv(variable) : NULL;
    if (v)
        return v;
#endif
    return built_in;
}

const char *
cc_oauth_client_id(CcOAuthProvider provider)
{
    return endpoint(providers[provider].client_id_variable, providers[provider].client_id);
}

static const char *
client_secret(CcOAuthProvider provider)
{
    return endpoint(providers[provider].client_secret_variable, providers[provider].client_secret);
}

const char *
cc_oauth_token_url(CcOAuthProvider provider)
{
    return endpoint(providers[provider].token_variable, providers[provider].token);
}

const char *
cc_oauth_server(CcOAuthProvider provider)
{
    return endpoint(providers[provider].server_variable, providers[provider].server);
}

char *
cc_google_principal(const char *email)
{
    char *id = g_uri_escape_string(email, NULL, FALSE);
    char *url = g_strdup_printf("%s/caldav/v2/%s/user", cc_oauth_server(CC_OAUTH_GOOGLE), id);
    g_free(id);
    return url;
}

void
cc_oauth_wipe(char *text)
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
    cc_oauth_wipe(v);
}

char *
cc_oauth_refresh_form(CcOAuthProvider provider, const char *refresh_token)
{
    GString *form = g_string_new(NULL);
    form_field(form, "client_id", cc_oauth_client_id(provider));
    form_field(form, "client_secret", client_secret(provider));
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

struct _CcOAuthSignIn {
    CcOAuthProvider provider;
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
on_answered(SoupServerMessage *msg, CcOAuthSignIn *s)
{
    g_main_loop_quit(s->loop);
}

static void
finish(CcOAuthSignIn *s, SoupServerMessage *msg)
{
    g_signal_connect(msg, "finished", G_CALLBACK(on_answered), s);
}

static void
on_request(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query, gpointer data)
{
    CcOAuthSignIn *s = data;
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
        /* TRANSLATORS: Google or Microsoft, then the error code it sent */
        g_set_error(&s->error, G_IO_ERROR, G_IO_ERROR_FAILED, _("%s refused the sign-in: %s"),
                    cc_oauth_name(s->provider), refused ? refused : _("no code"));
    else
        s->code = g_strdup(code);
    answer(msg, s->code ? 200 : 400,
           s->code ? _("Signed in. You can close this page and go back to the calendar.") : s->error->message);
    finish(s, msg);
}

CcOAuthSignIn *
cc_oauth_sign_in_new(CcOAuthProvider provider, GError **error)
{
    const Provider *p = &providers[provider];
    CcOAuthSignIn *s = g_new0(CcOAuthSignIn, 1);
    s->provider = provider;
    s->verifier = random_text(error);
    s->state = s->verifier ? random_text(error) : NULL;
    s->server = soup_server_new(NULL, NULL);
    soup_server_add_handler(s->server, NULL, on_request, s, NULL);
    SoupServerListenOptions only = g_str_equal(p->redirect_host, "localhost") ? 0 : SOUP_SERVER_LISTEN_IPV4_ONLY;
    if (!s->state || !soup_server_listen_local(s->server, 0, only, error)) {
        cc_oauth_sign_in_free(s);
        return NULL;
    }
    GSList *uris = soup_server_get_uris(s->server);
    s->redirect = g_strdup_printf("http://%s:%d", p->redirect_host, g_uri_get_port(uris->data));
    g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);

    guint8 digest[32];
    gsize n = sizeof digest;
    GChecksum *sha = g_checksum_new(G_CHECKSUM_SHA256);
    g_checksum_update(sha, (const guchar *)s->verifier, strlen(s->verifier));
    g_checksum_get_digest(sha, digest, &n);
    g_checksum_free(sha);
    char *challenge = base64url(digest, n);
    GString *query = g_string_new(NULL);
    form_field(query, "client_id", cc_oauth_client_id(provider));
    form_field(query, "redirect_uri", s->redirect);
    form_field(query, "response_type", "code");
    form_field(query, "scope", p->scopes);
    form_field(query, "code_challenge", challenge);
    form_field(query, "code_challenge_method", "S256");
    form_field(query, "state", s->state);
    form_field(query, "prompt", p->prompt);
    s->url = g_strconcat(endpoint(p->authorize_variable, p->authorize), "?", query->str, NULL);
    g_string_free(query, TRUE);
    g_free(challenge);
    return s;
}

const char *
cc_oauth_sign_in_url(const CcOAuthSignIn *s)
{
    return s->url;
}

static gboolean
on_too_late(gpointer data)
{
    CcOAuthSignIn *s = data;
    s->timer = 0;
    g_set_error(&s->error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, _("The sign-in did not finish in %d minutes"),
                SIGN_IN_S / 60);
    g_main_loop_quit(s->loop);
    return G_SOURCE_REMOVE;
}

char *
cc_oauth_sign_in_wait(CcOAuthSignIn *s, GError **error)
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
    form_field(form, "client_id", cc_oauth_client_id(s->provider));
    form_field(form, "client_secret", client_secret(s->provider));
    form_field(form, "code", s->code);
    form_field(form, "code_verifier", s->verifier);
    form_field(form, "grant_type", "authorization_code");
    form_field(form, "redirect_uri", s->redirect);
    return g_string_free(form, FALSE);
}

void
cc_oauth_sign_in_free(CcOAuthSignIn *s)
{
    g_clear_object(&s->server);
    g_clear_pointer(&s->loop, g_main_loop_unref);
    cc_oauth_wipe(s->verifier);
    cc_oauth_wipe(s->code);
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

/* Microsoft names the account's tenant in its issuer:
 * https://login.microsoftonline.com/{tenant id}/v2.0. */
static gboolean
issued_by(CcOAuthProvider provider, const char *iss)
{
    static const char ms_head[] = "https://login.microsoftonline.com/", ms_tail[] = "/v2.0";
    if (!iss)
        return FALSE;
    if (provider == CC_OAUTH_GOOGLE)
        return g_str_equal(iss, "https://accounts.google.com") || g_str_equal(iss, "accounts.google.com");
    gsize n = strlen(iss), head = sizeof ms_head - 1, tail = sizeof ms_tail - 1;
    return n > head + tail && g_str_has_prefix(iss, ms_head) && g_str_has_suffix(iss, ms_tail) &&
           !memchr(iss + head, '/', n - head - tail);
}

/* A claim fit for a line of the sign-in's output. */
static gboolean
one_field(const char *text)
{
    return text && *text && !strpbrk(text, "\t\r\n");
}

/* The account's user and name from the ID token. It came straight from the
 * token endpoint over TLS, which stands in for its signature (OpenID Connect
 * Core 3.1.3.7); its issuer and audience must still be the provider and this
 * app. */
static gboolean
id_account(CcOAuthProvider provider, const char *id_token, CcOAuthTokens *t, GError **error)
{
    char **parts = id_token ? g_strsplit(id_token, ".", 0) : NULL;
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
        const char *user = text_member(o, providers[provider].user_claim);
        const char *name = text_member(o, providers[provider].name_claim);
        if (issued_by(provider, text_member(o, "iss")) &&
            g_strcmp0(text_member(o, "aud"), cc_oauth_client_id(provider)) == 0 && one_field(user) &&
            one_field(name)) {
            t->user = g_strdup(user);
            t->name = g_strdup(name);
        }
        g_object_unref(parser);
        g_free(json);
    }
    g_strfreev(parts);
    if (!t->user)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The sign-in’s reply does not name the account"));
    return t->user != NULL;
}

/* A reply without the granted scopes grants the ones asked for (RFC 6749
 * 5.1). Microsoft may send them form-encoded, and as their short names. */
static gboolean
calendar_allowed(CcOAuthProvider provider, const char *scope)
{
    if (!scope)
        return TRUE;
    const char *wanted = providers[provider].calendar_scope, *short_name = strrchr(wanted, '/') + 1;
    char *plain = g_uri_unescape_string(scope, NULL);
    char **scopes = g_strsplit_set(plain ? plain : scope, " +", 0);
    gboolean ok = FALSE;
    for (char **s = scopes; *s && !ok; s++)
        ok = g_ascii_strcasecmp(*s, wanted) == 0 || g_ascii_strcasecmp(*s, short_name) == 0;
    g_strfreev(scopes);
    g_free(plain);
    return ok;
}

gboolean
cc_oauth_tokens_read(CcOAuthProvider provider, guint status, GBytes *body, gboolean sign_in, CcOAuthTokens *t,
                     GError **error)
{
    *t = (CcOAuthTokens){ 0 };
    const char *name = cc_oauth_name(provider);
    gsize n;
    const char *text = g_bytes_get_data(body, &n);
    JsonParser *parser = json_parser_new();
    JsonObject *o = json_object(parser, text, n);
    const char *refused = text_member(o, "error"), *why = text_member(o, "error_description");
    const char *type = text_member(o, "token_type");
    const char *reason = why ? why : refused;
    if (status != 200) {
        if (g_strcmp0(refused, "invalid_grant") == 0 || g_strcmp0(refused, "interaction_required") == 0)
            /* TRANSLATORS: Google or Microsoft, then its reason, in English */
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                        _("%s no longer accepts this sign-in (%s); sign in again"), name, reason);
        else
            /* TRANSLATORS: Google or Microsoft, the HTTP status and its reason, in English */
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("%s answered %u %s"), name, status,
                        reason ? reason : "");
    } else if (!text_member(o, "access_token") || !type || g_ascii_strcasecmp(type, "Bearer") != 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The sign-in’s reply holds no access token"));
    } else if (!calendar_allowed(provider, text_member(o, "scope"))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                    _("The sign-in did not allow access to the calendars; sign in again and allow it"));
    } else if (sign_in && !text_member(o, "refresh_token")) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("The sign-in’s reply holds no refresh token"));
    } else {
        if (!sign_in || id_account(provider, text_member(o, "id_token"), t, error)) {
            t->access = g_strdup(text_member(o, "access_token"));
            t->refresh = g_strdup(text_member(o, "refresh_token"));
        }
    }
    g_object_unref(parser);
    return t->access != NULL;
}

void
cc_oauth_tokens_clear(CcOAuthTokens *t)
{
    cc_oauth_wipe(t->access);
    cc_oauth_wipe(t->refresh);
    g_free(t->user);
    g_free(t->name);
    *t = (CcOAuthTokens){ 0 };
}
