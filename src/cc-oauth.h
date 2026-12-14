/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

/* Signing in with OAuth 2.0 for installed apps (PKCE, loopback redirect).
 * The account's keyring item (kind "caldav", its calendar server, the
 * account's user) holds the refresh token. */
typedef enum {
    CC_OAUTH_GOOGLE,    /* Google Calendar over CalDAV */
    CC_OAUTH_MICROSOFT, /* Outlook.com and Microsoft 365 over Microsoft Graph, read-only */
} CcOAuthProvider;

#define CC_GOOGLE_ACCOUNTS "https://accounts.google.com/o/oauth2/v2/auth"
#define CC_GOOGLE_TOKEN "https://oauth2.googleapis.com/token"
#define CC_GOOGLE_CALDAV "https://apidata.googleusercontent.com"
/* "common": personal, work and school accounts */
#define CC_MICROSOFT_AUTHORIZE "https://login.microsoftonline.com/common/oauth2/v2.0/authorize"
#define CC_MICROSOFT_TOKEN "https://login.microsoftonline.com/common/oauth2/v2.0/token"
#define CC_MICROSOFT_GRAPH "https://graph.microsoft.com"

/* A brand, never translated. */
static inline const char *
cc_oauth_name(CcOAuthProvider provider)
{
    return provider == CC_OAUTH_GOOGLE ? "Google" : "Microsoft";
}

/* Set at build time; empty: this build cannot sign in there. */
const char *cc_oauth_client_id(CcOAuthProvider provider);
const char *cc_oauth_token_url(CcOAuthProvider provider);
/* "scheme://host[:port]" of the provider's calendar server. */
const char *cc_oauth_server(CcOAuthProvider provider);
/* The principal of a Google account, where its calendars are found. */
char *cc_google_principal(const char *email);

typedef struct _CcOAuthSignIn CcOAuthSignIn;

/* Listens on the loopback address for the browser's return; the consent
 * page's address names it. */
CcOAuthSignIn *cc_oauth_sign_in_new(CcOAuthProvider provider, GError **error);
const char *cc_oauth_sign_in_url(const CcOAuthSignIn *sign_in);
/* Waits for the browser to come back from the consent page; the token
 * request's form for the authorization code it brings. */
char *cc_oauth_sign_in_wait(CcOAuthSignIn *sign_in, GError **error);
void cc_oauth_sign_in_free(CcOAuthSignIn *sign_in);

/* The token request's form for a new access token. */
char *cc_oauth_refresh_form(CcOAuthProvider provider, const char *refresh_token);

typedef struct {
    char *access;
    char *refresh; /* after a sign-in; after a refresh when the provider replaces it */
    /* only after a sign-in: the account's keyring user, and its name for
     * the person (Google: both its address) */
    char *user, *name;
} CcOAuthTokens;

/* The token endpoint's reply: the tokens, or the error it names. A sign-in
 * also needs the refresh token and the account's user and name. */
gboolean cc_oauth_tokens_read(CcOAuthProvider provider, guint status, GBytes *body, gboolean sign_in,
                              CcOAuthTokens *tokens, GError **error);
void cc_oauth_tokens_clear(CcOAuthTokens *tokens);
/* Overwrites a token or form before freeing it. */
void cc_oauth_wipe(char *text);
