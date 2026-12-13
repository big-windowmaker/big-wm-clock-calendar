/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <libsecret/secret.h>

/* The keyring items: a CalDAV account's credential (kind "caldav", server,
 * user), its password or, for a Google account, the OAuth refresh token; and
 * a subscription's address (kind "subscription", calendar), which often
 * carries a private token in its path. */
const SecretSchema *cc_secret_schema(void);

#define CC_SECRET_CALDAV "caldav"
#define CC_SECRET_SUBSCRIPTION "subscription"

/* "scheme://host[:port]" of an address; NULL when it is not one. */
char *cc_secret_server(const char *url);
