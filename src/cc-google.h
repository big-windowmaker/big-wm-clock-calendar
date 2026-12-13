/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <glib.h>

/* Google Calendar over CalDAV, signed in with OAuth 2.0 for installed apps
 * (PKCE, loopback redirect). The account's keyring item (kind "caldav", the
 * CalDAV server, the Google address) holds the refresh token. */
#define CC_GOOGLE_ACCOUNTS "https://accounts.google.com/o/oauth2/v2/auth"
#define CC_GOOGLE_TOKEN "https://oauth2.googleapis.com/token"
#define CC_GOOGLE_CALDAV "https://apidata.googleusercontent.com"

/* Set at build time; empty: this build cannot sign in to Google. */
const char *cc_google_client_id(void);
const char *cc_google_token_url(void);
/* "scheme://host[:port]" of Google's CalDAV server. */
const char *cc_google_caldav(void);
/* The principal of an account, where its calendars are found. */
char *cc_google_principal(const char *email);

typedef struct _CcGoogleSignIn CcGoogleSignIn;

/* Listens on the loopback address for the browser's return; the consent
 * page's address names it. */
CcGoogleSignIn *cc_google_sign_in_new(GError **error);
const char *cc_google_sign_in_url(const CcGoogleSignIn *sign_in);
/* Waits for the browser to come back from the consent page; the token
 * request's form for the authorization code it brings. */
char *cc_google_sign_in_wait(CcGoogleSignIn *sign_in, GError **error);
void cc_google_sign_in_free(CcGoogleSignIn *sign_in);

/* The token request's form for a new access token. */
char *cc_google_refresh_form(const char *refresh_token);

typedef struct {
    char *access, *refresh, *email; /* refresh and email: only after a sign-in */
} CcGoogleTokens;

/* The token endpoint's reply: the tokens, or the error it names. A sign-in
 * also needs the refresh token and the account's address. */
gboolean cc_google_tokens_read(guint status, GBytes *body, gboolean sign_in, CcGoogleTokens *tokens, GError **error);
void cc_google_tokens_clear(CcGoogleTokens *tokens);
/* Overwrites a token or form before freeing it. */
void cc_google_wipe(char *text);
