/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * big-wm-calendar-sync: downloads the subscribed calendars again and keeps
 * the CalDAV ones (RFC 4791) in sync both ways; with --discover, lists the
 * calendars of a CalDAV account, and with --google or --microsoft, signs in
 * to an account there and lists its calendars. The dock-app starts it on the
 * calendars' refresh interval and the calendar after a change; one runs at a
 * time. A Microsoft calendar is read-only: each run takes Microsoft Graph's
 * events of a fixed range of days, as a subscription takes its file.
 *
 * A CalDAV calendar is one local .ics file. Its state file records each
 * resource of the collection (href, ETag, UID) and a hash of its events as
 * last synced, which tells a change made here from one made on the server:
 *
 *   changed on the server   the server's version; a change made here too is
 *                           kept in the conflicts directory
 *   deleted on the server   deleted here, unless changed here: sent again
 *   changed here            PUT, If-Match the last ETag
 *   new here                PUT, If-None-Match *
 *   deleted here            DELETE, If-Match the last ETag
 *
 * A refused precondition (412) forgets the event's ETag, so the next run
 * fetches the server's version and keeps the change here as a conflict.
 * Without a state, or without the local file, the run starts over:
 * everything on the server is taken, nothing is deleted. The state also keeps
 * the collection's token after a run that left every resource listed
 * remembered with its ETag: a scheduled run (--due) that gets the same token
 * does not list the collection again, for a day at most.
 */
#include <errno.h>
#include <fcntl.h>
#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <libical/ical.h>
#include <libsoup/soup.h>
#include <locale.h>
#include <string.h>
#include <sys/file.h>

#include "cc-calendars.h"
#include "cc-dav.h"
#include "cc-graph.h"
#include "cc-oauth.h"
#include "cc-secret.h"
#include "cc-settings.h"
#include "cc-store.h"

#define MAX_BODY (32 << 20)
#define MAX_REDIRECTS 5
#define BATCH 100
#define RESOURCE "Resource "

#define XML_HEAD "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
#define NAMESPACES                                                                                         \
    "xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\" xmlns:a=\"http://apple.com/ns/ical/\" "          \
    "xmlns:cs=\"http://calendarserver.org/ns/\""
/* what changes with any change of a collection: RFC 6578's sync-token, or
 * the CTag of Apple's calendar server, which servers without one keep */
#define TOKEN_PROPS "<d:sync-token/><cs:getctag/>"
/* how long an unchanged token stands for the listing: bounds a server whose
 * token misses a change */
#define LIST_EVERY_S (24 * 60 * 60)
#define CAL_HEAD "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Big WindowMaker//Clock and Calendar//EN\r\n"
#define CAL_TAIL "END:VCALENDAR\r\n"

/* ---- HTTP ---------------------------------------------------------------- */

typedef struct {
    SoupSession *session;
    char *server; /* where the credentials may go: "scheme://host[:port]" */
    char *user, *password;
    char *bearer;         /* "Bearer <access token>" of an account signed in with OAuth */
    char *bearer_account; /* its server and user */
    const char *prefer;   /* the Prefer header of a request to Microsoft Graph */
    const char *shown; /* names the server in messages when the address is secret */
    gboolean plain_refused; /* the password was asked for over plain http */
} Http;

typedef struct {
    guint status;
    GBytes *body;
    char *etag;
    char *url; /* after redirects */
} Reply;

static void
reply_clear(Reply *r)
{
    g_clear_pointer(&r->body, g_bytes_unref);
    g_clear_pointer(&r->etag, g_free);
    g_clear_pointer(&r->url, g_free);
}

static gboolean
loopback(const char *host)
{
    return g_ascii_strcasecmp(host, "localhost") == 0 || g_str_equal(host, "127.0.0.1") || g_str_equal(host, "::1");
}

/* Where a password may go in clear text: nowhere but this machine. */
static gboolean
private_channel(GUri *u)
{
    return g_str_equal(g_uri_get_scheme(u), "https") || loopback(g_uri_get_host(u));
}

/* The account's credentials go to its server only, and in clear text only
 * to this machine; *ours: the request is for its server. */
static gboolean
credentials_go(const Http *h, SoupMessage *msg, gboolean *ours)
{
    GUri *u = soup_message_get_uri(msg);
    char *uri = g_uri_to_string(u), *server = cc_secret_server(uri);
    *ours = g_strcmp0(server, h->server) == 0;
    g_free(server);
    g_free(uri);
    return *ours && private_channel(u);
}

/* The password, never for a proxy. */
static gboolean
on_authenticate(SoupMessage *msg, SoupAuth *auth, gboolean retrying, gpointer data)
{
    Http *h = data;
    if (retrying || !h->user || !h->password || soup_auth_is_for_proxy(auth))
        return FALSE;
    gboolean ours, ok = credentials_go(h, msg, &ours);
    h->plain_refused = h->plain_refused || (ours && !ok);
    if (ok)
        soup_auth_authenticate(auth, h->user, h->password);
    return ok;
}

static gboolean
read_capped(GInputStream *in, Reply *r, const char *where, GError **error)
{
    GByteArray *buf = g_byte_array_new();
    guint8 chunk[65536];
    gssize n;
    while ((n = g_input_stream_read(in, chunk, sizeof chunk, NULL, error)) > 0) {
        if (buf->len + n > MAX_BODY) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE, _("%s: the answer is over %d MiB"), where,
                        MAX_BODY >> 20);
            n = -1;
            break;
        }
        g_byte_array_append(buf, chunk, n);
    }
    if (n < 0) {
        g_byte_array_unref(buf);
        return FALSE;
    }
    r->body = g_byte_array_free_to_bytes(buf);
    return TRUE;
}

typedef struct {
    const char *type;
    GBytes *body;
} Body;

/* A message restarted to authenticate sends no body unless it is set again. */
static void
on_restarted(SoupMessage *msg, gpointer data)
{
    Body *b = data;
    soup_message_set_request_body_from_bytes(msg, b->type, b->body);
}

/* A redirection keeps the method: the well-known address answers PROPFIND
 * with 301 (RFC 6764 5). 303 asks for a GET, so it is followed only by one.
 * Reads go anywhere; a REPORT, PUT or DELETE stays on the server it was
 * sent to, so a server cannot aim them at another one. */
static gboolean
followed(const char *method, guint status, const char *from, const char *to)
{
    if (status == 303)
        return g_str_equal(method, "GET");
    if (status != 301 && status != 302 && status != 307 && status != 308)
        return FALSE;
    if (g_str_equal(method, "GET") || g_str_equal(method, "PROPFIND"))
        return TRUE;
    char *a = cc_secret_server(from), *b = cc_secret_server(to);
    gboolean same = a && b && g_str_equal(a, b);
    g_free(a);
    g_free(b);
    return same;
}

/* An address in a message: the server alone when the rest is secret. */
static const char *
shown(const Http *h, const char *url)
{
    return h->shown ? h->shown : url;
}

/* One request, following redirections; any status is a reply. */
static gboolean
request(Http *h, const char *method, const char *url, const char *depth, const char *type, const char *body,
        const char *if_match, const char *if_none_match, Reply *r, GError **error)
{
    *r = (Reply){ .url = g_strdup(url) };
    for (int hop = 0;; hop++) {
        SoupMessage *msg = soup_message_new(method, r->url);
        if (!msg) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("%s: not a web address"), shown(h, r->url));
            reply_clear(r);
            return FALSE;
        }
        soup_message_set_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
        SoupMessageHeaders *head = soup_message_get_request_headers(msg);
        if (depth)
            soup_message_headers_replace(head, "Depth", depth);
        if (if_match)
            soup_message_headers_replace(head, "If-Match", if_match);
        if (if_none_match)
            soup_message_headers_replace(head, "If-None-Match", if_none_match);
        gboolean ours;
        if (h->bearer && credentials_go(h, msg, &ours))
            soup_message_headers_replace(head, "Authorization", h->bearer);
        if (h->prefer)
            soup_message_headers_replace(head, "Prefer", h->prefer);
        Body b = { type, body ? g_bytes_new_static(body, strlen(body)) : NULL };
        if (b.body) {
            soup_message_set_request_body_from_bytes(msg, type, b.body);
            g_signal_connect(msg, "restarted", G_CALLBACK(on_restarted), &b);
        }
        g_signal_connect(msg, "authenticate", G_CALLBACK(on_authenticate), h);
        GInputStream *in = soup_session_send(h->session, msg, NULL, error);
        g_signal_handlers_disconnect_by_data(msg, &b);
        if (b.body)
            g_bytes_unref(b.body);
        if (!in) {
            g_object_unref(msg);
            reply_clear(r);
            return FALSE;
        }
        r->status = soup_message_get_status(msg);
        SoupMessageHeaders *got = soup_message_get_response_headers(msg);
        const char *location = soup_message_headers_get_one(got, "Location");
        char *next = location && hop < MAX_REDIRECTS ? g_uri_resolve_relative(r->url, location, G_URI_FLAGS_ENCODED, NULL)
                                                     : NULL;
        if (next && followed(method, r->status, r->url, next)) {
            g_input_stream_close(in, NULL, NULL);
            g_object_unref(in);
            g_object_unref(msg);
            g_free(r->url);
            r->url = next;
            continue;
        }
        g_free(next);
        r->etag = g_strdup(soup_message_headers_get_one(got, "ETag"));
        gboolean ok = read_capped(in, r, shown(h, r->url), error);
        g_input_stream_close(in, NULL, NULL);
        g_object_unref(in);
        g_object_unref(msg);
        if (!ok)
            reply_clear(r);
        return ok;
    }
}

static void
status_error(const Http *h, const Reply *r, GError **error)
{
    if (r->status == 401 && h->plain_refused)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                    _("%s: the password goes to another computer only over https"), shown(h, r->url));
    else if (r->status == 401 || r->status == 403)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, _("%s: the server answered %u %s"),
                    shown(h, r->url), r->status, soup_status_get_phrase(r->status));
    else
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("%s: the server answered %u %s"), shown(h, r->url),
                    r->status, soup_status_get_phrase(r->status));
}

/* A PROPFIND or REPORT, expecting a multistatus; *url: where it ended. */
static GPtrArray *
dav(Http *h, const char *method, const char *url, const char *depth, const char *xml, char **final_url,
    GError **error)
{
    Reply r;
    if (!request(h, method, url, depth, "application/xml; charset=utf-8", xml, NULL, NULL, &r, error))
        return NULL;
    GPtrArray *out = NULL;
    if (r.status != 207) {
        status_error(h, &r, error);
    } else {
        gsize n;
        const char *text = g_bytes_get_data(r.body, &n);
        out = cc_dav_parse(text, n, error);
        if (out && final_url)
            *final_url = g_strdup(r.url);
    }
    reply_clear(&r);
    return out;
}

static char *
propfind(const char *props)
{
    return g_strconcat(XML_HEAD "<d:propfind " NAMESPACES "><d:prop>", props, "</d:prop></d:propfind>", NULL);
}

/* An href of a reply, as an address. */
static char *
resolve(const char *base, const char *href)
{
    return g_uri_resolve_relative(base, href, G_URI_FLAGS_ENCODED, NULL);
}

/* A resource of the collection: under its address, never another server's
 * or another path, where a PUT or DELETE could land. */
static gboolean
inside(const char *base, const char *url)
{
    gsize n = strlen(base);
    while (n && base[n - 1] == '/')
        n--;
    return strncmp(url, base, n) == 0 && url[n] == '/' && url[n + 1];
}

static gboolean
same_collection(const char *a, const char *b)
{
    gsize la = strlen(a), lb = strlen(b);
    while (la && a[la - 1] == '/')
        la--;
    while (lb && b[lb - 1] == '/')
        lb--;
    return la == lb && strncmp(a, b, la) == 0;
}

/* ---- discovery (RFC 6764, RFC 4791 6.2.1) ---------------------------------- */

#define DISCOVERY_PROPS                                                                                         \
    "<d:resourcetype/><d:displayname/><d:current-user-principal/><c:calendar-home-set/><a:calendar-color/>" \
    "<c:supported-calendar-component-set/>"

/* One line per calendar: address, name, color. The password is stored for
 * the server holding the calendar home and goes only there, so a calendar
 * the home places on another server is left out. */
static gboolean
print_calendar(const char *origin, const char *base, const CcDavResponse *r)
{
    char *url = resolve(base, r->href), *server = url ? cc_secret_server(url) : NULL;
    gboolean ours = server && origin && g_str_equal(server, origin);
    if (url && !ours)
        g_printerr(_("%s: on another server, left out\n"), url);
    if (ours) {
        const char *name = cc_dav_prop(r, "displayname"), *color = cc_dav_prop(r, "calendar-color");
        char *title = g_strdup(name && *name ? name : r->href);
        g_strdelimit(title, "\t\r\n", ' ');
        char hex[8] = ""; /* "#rrggbb" of "#rrggbbaa" (Apple's calendar-color) */
        if (color)
            g_strlcpy(hex, color, sizeof hex);
        if (!cc_color_valid(hex))
            hex[0] = '\0';
        printf("%s\t%s\t%s\n", url, title, hex);
        g_free(title);
    }
    g_free(server);
    g_free(url);
    return ours;
}

static gboolean
dav_entry(const CcDavResponse *r)
{
    return r && (r->calendar || cc_dav_prop(r, "current-user-principal") || cc_dav_prop(r, "calendar-home-set"));
}

/* The server answered with another status or another document: another
 * address may have the entry. A refused password (G_IO_ERROR_PERMISSION_DENIED)
 * or an unreachable server ends the search. */
static gboolean
not_there(const GError *error)
{
    return g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED) || error->domain == G_MARKUP_ERROR;
}

/* Where an account's calendars start: the typed address, the server's
 * well-known one (RFC 6764), or Nextcloud's and ownCloud's under the typed
 * address, for an install in a subdirectory whose server root does not
 * redirect the well-known one. NULL without an error: none is there. */
static GPtrArray *
find_entry(Http *h, const char *start, const char *xml, char **at, GError **error)
{
    char *server = cc_secret_server(start);
    if (!server) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("%s: not a web address"), start);
        return NULL;
    }
    char *slashed = g_str_has_suffix(start, "/") ? g_strdup(start) : g_strconcat(start, "/", NULL);
    char *known = g_strconcat(server, "/.well-known/caldav", NULL), *nextcloud = resolve(slashed, "remote.php/dav/");
    const char *tries[] = { start, known, nextcloud };
    GPtrArray *found = NULL;
    for (guint i = 0; i < G_N_ELEMENTS(tries) && tries[i]; i++) {
        GError *e = NULL;
        found = dav(h, "PROPFIND", tries[i], "0", xml, at, &e);
        if (found && found->len && dav_entry(found->pdata[0]))
            break;
        if (!found && !not_there(e)) {
            g_propagate_error(error, e);
            break;
        }
        g_clear_error(&e);
        g_clear_pointer(&found, g_ptr_array_unref);
        g_clear_pointer(at, g_free);
    }
    g_free(nextcloud);
    g_free(known);
    g_free(slashed);
    g_free(server);
    return found;
}

/* iCloud keeps an account's calendars on another server than the one typed
 * (pNN-caldav.icloud.com). The password follows them there when the typed
 * server itself names that home in a private reply; on_authenticate still
 * keeps it off plain http. */
static gboolean
trusted_home(const char *origin, const char *named_by)
{
    GUri *from = named_by ? g_uri_parse(named_by, G_URI_FLAGS_ENCODED, NULL) : NULL;
    char *by = named_by ? cc_secret_server(named_by) : NULL;
    gboolean ok = from && g_strcmp0(by, origin) == 0 && private_channel(from);
    g_free(by);
    if (from)
        g_uri_unref(from);
    return ok;
}

static gboolean
discover(Http *h, const char *start, GError **error)
{
    char *xml = propfind(DISCOVERY_PROPS), *at = NULL;
    GPtrArray *found = find_entry(h, start, xml, &at, error);
    const CcDavResponse *top = found && found->len ? found->pdata[0] : NULL;
    gboolean any = FALSE;
    char *origin = cc_secret_server(start);
    if (top && top->calendar) {
        any = top->events && print_calendar(origin, at, top);
    } else if (top) {
        char *home = NULL, *named_by = NULL;
        if (cc_dav_prop(top, "calendar-home-set")) {
            home = resolve(at, cc_dav_prop(top, "calendar-home-set"));
            named_by = g_strdup(at);
        } else if (cc_dav_prop(top, "current-user-principal")) {
            char *principal = resolve(at, cc_dav_prop(top, "current-user-principal")), *pat = NULL;
            GPtrArray *p = principal ? dav(h, "PROPFIND", principal, "0", xml, &pat, error) : NULL;
            if (p && p->len && cc_dav_prop(p->pdata[0], "calendar-home-set")) {
                home = resolve(pat, cc_dav_prop(p->pdata[0], "calendar-home-set"));
                named_by = g_steal_pointer(&pat);
            }
            if (p)
                g_ptr_array_unref(p);
            g_free(pat);
            g_free(principal);
        }
        if (home && trusted_home(origin, named_by)) {
            g_free(h->server);
            h->server = cc_secret_server(home);
            g_free(origin);
            origin = cc_secret_server(home);
        }
        g_free(named_by);
        char *hat = NULL;
        GPtrArray *cals = home ? dav(h, "PROPFIND", home, "1", xml, &hat, error) : NULL;
        for (guint i = 0; cals && i < cals->len; i++) {
            CcDavResponse *r = cals->pdata[i];
            if (r->calendar && r->events && print_calendar(origin, hat, r))
                any = TRUE;
        }
        if (cals)
            g_ptr_array_unref(cals);
        g_free(hat);
        g_free(home);
    }
    if (found)
        g_ptr_array_unref(found);
    g_free(origin);
    g_free(at);
    g_free(xml);
    if (!any && error && !*error)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("%s: no calendar of events there"), start);
    return any;
}

/* ---- events by UID --------------------------------------------------------- */

typedef struct {
    GString *text; /* the VEVENTs of one UID */
    GPtrArray *tzids;
    char *hash;
} Item;

static void
item_free(Item *it)
{
    g_string_free(it->text, TRUE);
    g_ptr_array_unref(it->tzids);
    g_free(it->hash);
    g_free(it);
}

static void
add_tzid(icalparameter *p, void *data)
{
    GPtrArray *tzids = data;
    const char *id = icalparameter_get_tzid(p);
    if (id && !g_ptr_array_find_with_equal_func(tzids, id, g_str_equal, NULL))
        g_ptr_array_add(tzids, g_strdup(id));
}

/* The VEVENTs of a document by UID (those without one under ""), and its
 * VTIMEZONEs by TZID into zones. */
static GHashTable *
group(icalcomponent *cal, GHashTable *zones)
{
    GHashTable *items = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)item_free);
    for (icalcomponent *c = icalcomponent_get_first_component(cal, ICAL_ANY_COMPONENT); c;
         c = icalcomponent_get_next_component(cal, ICAL_ANY_COMPONENT)) {
        char *text = icalcomponent_as_ical_string_r(c);
        if (icalcomponent_isa(c) == ICAL_VTIMEZONE_COMPONENT) {
            icalproperty *p = icalcomponent_get_first_property(c, ICAL_TZID_PROPERTY);
            if (p && !g_hash_table_contains(zones, icalproperty_get_tzid(p)))
                g_hash_table_insert(zones, g_strdup(icalproperty_get_tzid(p)), g_strdup(text));
        } else if (icalcomponent_isa(c) == ICAL_VEVENT_COMPONENT) {
            const char *uid = icalcomponent_get_uid(c) ? icalcomponent_get_uid(c) : "";
            Item *it = g_hash_table_lookup(items, uid);
            if (!it) {
                it = g_new0(Item, 1);
                it->text = g_string_new(NULL);
                it->tzids = g_ptr_array_new_with_free_func(g_free);
                g_hash_table_insert(items, g_strdup(uid), it);
            }
            g_string_append(it->text, text);
            icalcomponent_foreach_tzid(c, add_tzid, it->tzids);
        }
        free(text);
    }
    GHashTableIter i;
    gpointer v;
    g_hash_table_iter_init(&i, items);
    while (g_hash_table_iter_next(&i, NULL, &v)) {
        Item *it = v;
        it->hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, it->text->str, it->text->len);
    }
    return items;
}

/* A VCALENDAR of the items, with the zones they name. */
static char *
document(GPtrArray *items, GHashTable *zones)
{
    GString *s = g_string_new(CAL_HEAD);
    GHashTable *done = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < items->len; i++) {
        Item *it = items->pdata[i];
        for (guint j = 0; j < it->tzids->len; j++) {
            const char *z = g_hash_table_lookup(zones, it->tzids->pdata[j]);
            if (z && g_hash_table_add(done, it->tzids->pdata[j]))
                g_string_append(s, z);
        }
    }
    for (guint i = 0; i < items->len; i++)
        g_string_append_len(s, ((Item *)items->pdata[i])->text->str, ((Item *)items->pdata[i])->text->len);
    g_string_append(s, CAL_TAIL);
    g_hash_table_unref(done);
    return g_string_free(s, FALSE);
}

/* A VCALENDAR every line of which libical read, or NULL: the lines it
 * cannot read would be lost when the event goes back to the server. */
static icalcomponent *
parse_calendar(const char *text)
{
    icalproperty_set_allow_empty_properties(true); /* as the store reads */
    icalcomponent *c = icalparser_parse_string(text);
    if (c && (icalcomponent_isa(c) != ICAL_VCALENDAR_COMPONENT || icalcomponent_count_errors(c) > 0)) {
        icalcomponent_free(c);
        c = NULL;
    }
    return c;
}

/* ---- state ----------------------------------------------------------------- */

static char *
state_dir(void)
{
    return g_build_filename(g_get_user_state_dir(), "big-wm-clock-calendar", NULL);
}

/* 0.1 kept a calendar's replaced changes as conflicts/<id>-<stamp>.ics;
 * they move into the calendar's own directory, where the review finds them.
 * Call with the run's lock. */
static void
move_old_conflicts(GPtrArray *calendars)
{
    static const char tail[] = "-YYYYmmdd-HHMMSS.ics";
    char *top = g_build_filename(g_get_user_state_dir(), "big-wm-clock-calendar", "conflicts", NULL);
    GDir *d = g_dir_open(top, 0, NULL);
    for (const char *name; d && (name = g_dir_read_name(d));) {
        const size_t n = strlen(name), stamp_at = n - (sizeof tail - 2);
        if (n < sizeof tail || !g_str_has_suffix(name, ".ics") || name[stamp_at - 1] != '-' ||
            name[stamp_at + 8] != '-')
            continue;
        char *id = g_strndup(name, stamp_at - 1);
        if (cc_calendars_find(calendars, id)) {
            char *dir = cc_calendars_conflicts_dir(id);
            char *from = g_build_filename(top, name, NULL), *to = g_build_filename(dir, name + stamp_at, NULL);
            if (g_mkdir_with_parents(dir, 0700) != 0 || g_rename(from, to) != 0)
                g_printerr(_("Could not move %s to %s: %s\n"), from, to, g_strerror(errno));
            g_free(to);
            g_free(from);
            g_free(dir);
        }
        g_free(id);
    }
    if (d)
        g_dir_close(d);
    g_free(top);
}

typedef struct {
    char *href, *etag, *uid, *hash;
} Resource;

static void
resource_free(Resource *r)
{
    g_free(r->href);
    g_free(r->etag);
    g_free(r->uid);
    g_free(r->hash);
    g_free(r);
}

static Resource *
resource_new(const char *href, const char *etag, const char *uid, const char *hash)
{
    Resource *r = g_new0(Resource, 1);
    r->href = g_strdup(href);
    r->etag = g_strdup(etag ? etag : "");
    r->uid = g_strdup(uid ? uid : "");
    r->hash = g_strdup(hash ? hash : "");
    return r;
}

static GPtrArray *
read_resources(GKeyFile *kf)
{
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)resource_free);
    char **groups = g_key_file_get_groups(kf, NULL);
    for (char **g = groups; *g; g++) {
        if (!g_str_has_prefix(*g, RESOURCE))
            continue;
        char *href = g_key_file_get_string(kf, *g, "Href", NULL), *etag = g_key_file_get_string(kf, *g, "ETag", NULL);
        char *uid = g_key_file_get_string(kf, *g, "Uid", NULL), *hash = g_key_file_get_string(kf, *g, "Hash", NULL);
        if (href && etag)
            g_ptr_array_add(out, resource_new(href, etag, uid, hash));
        g_free(href);
        g_free(etag);
        g_free(uid);
        g_free(hash);
    }
    g_strfreev(groups);
    return out;
}

static void
write_resources(GKeyFile *kf, GPtrArray *list)
{
    char **groups = g_key_file_get_groups(kf, NULL);
    for (char **g = groups; *g; g++)
        if (g_str_has_prefix(*g, RESOURCE))
            g_key_file_remove_group(kf, *g, NULL);
    g_strfreev(groups);
    for (guint i = 0; i < list->len; i++) {
        Resource *r = list->pdata[i];
        char *g = g_strdup_printf(RESOURCE "%u", i);
        g_key_file_set_string(kf, g, "Href", r->href);
        g_key_file_set_string(kf, g, "ETag", r->etag);
        g_key_file_set_string(kf, g, "Uid", r->uid);
        g_key_file_set_string(kf, g, "Hash", r->hash);
        g_free(g);
    }
}

/* Program state: atomic, not durable (a lost state means a fresh start). */
static gboolean
save_state(GKeyFile *kf, const char *path, GError **error)
{
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    gsize n;
    char *text = g_key_file_to_data(kf, &n, NULL);
    gboolean ok = g_file_set_contents_full(path, text, n, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
    g_free(text);
    return ok;
}

/* Still in the calendar list; call with the writers' lock. A calendar
 * deleted while this run had it is not written back. */
static gboolean
still_listed(const char *id)
{
    char *conf = cc_calendars_path(), *dir = cc_calendars_dir();
    GPtrArray *list = cc_calendars_load(conf, dir, NULL);
    gboolean there = list && cc_calendars_find(list, id);
    if (list)
        g_ptr_array_unref(list);
    g_free(dir);
    g_free(conf);
    return there;
}

/* ---- downloads ------------------------------------------------------------- */

/* Replaces a calendar's file with a download, unless it holds that text. */
static gboolean
keep_download(CcStore *store, const CcCalendar *c, const char *text, gsize n, GError **error)
{
    int lock = cc_store_lock(store, error);
    gboolean ok = lock >= 0;
    if (ok && still_listed(c->id)) {
        char *path = cc_store_path(store, c->id), *now = NULL;
        gsize had = 0;
        if (!g_file_get_contents(path, &now, &had, NULL) || had != n || memcmp(now, text, n) != 0)
            ok = cc_store_replace(store, c->id, text, n, FALSE, error);
        g_free(now);
        g_free(path);
    }
    if (lock >= 0)
        close(lock);
    return ok;
}

static gboolean
sync_subscription(Http *h, CcStore *store, const CcCalendar *c, GKeyFile *state, GError **error)
{
    char *url = secret_password_lookup_sync(cc_secret_schema(), NULL, error, "kind", CC_SECRET_SUBSCRIPTION,
                                            "calendar", c->id, NULL);
    if (!url) {
        if (error && !*error)
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("The address of “%s” is not in the keyring"),
                        c->name);
        return FALSE;
    }
    if (g_str_has_prefix(url, "webcal://") || g_str_has_prefix(url, "webcals://")) {
        char *https = g_strconcat("https://", strstr(url, "://") + 3, NULL);
        secret_password_free(url);
        url = https;
    } else {
        char *copy = g_strdup(url);
        secret_password_free(url);
        url = copy;
    }
    char *etag = g_key_file_get_string(state, "Calendar", "ETag", NULL);
    Reply r;
    gboolean ok = request(h, "GET", url, NULL, NULL, NULL, NULL, etag && *etag ? etag : NULL, &r, error);
    g_free(etag);
    g_free(url);
    if (!ok)
        return FALSE;
    if (r.status == 200) {
        gsize n;
        const char *text = g_bytes_get_data(r.body, &n);
        ok = keep_download(store, c, text, n, error);
        if (ok)
            g_key_file_set_string(state, "Calendar", "ETag", r.etag ? r.etag : "");
    } else if (r.status != 304) {
        status_error(h, &r, error);
        ok = FALSE;
    }
    reply_clear(&r);
    return ok;
}

/* ---- CalDAV ---------------------------------------------------------------- */

typedef struct {
    char *href, *etag, *uid;
    Item *item; /* NULL: no event (a task, say) or unreadable */
    gboolean unreadable; /* not iCalendar, or an event without a UID */
} Fetched;

static void
fetched_free(Fetched *f)
{
    g_free(f->href);
    g_free(f->etag);
    g_free(f->uid);
    if (f->item)
        item_free(f->item);
    g_free(f);
}

typedef struct {
    char *href, *etag; /* DELETE when body is NULL */
    char *body, *uid, *hash;
    gboolean create;
} Change;

static void
change_free(Change *c)
{
    g_free(c->href);
    g_free(c->etag);
    g_free(c->body);
    g_free(c->uid);
    g_free(c->hash);
    g_free(c);
}

static char *
path_of_url(const char *url)
{
    GUri *u = g_uri_parse(url, G_URI_FLAGS_ENCODED, NULL);
    char *p = g_strdup(u ? g_uri_get_path(u) : url);
    if (u)
        g_uri_unref(u);
    return p;
}

/* The collection's token in a reply about it, or NULL. */
static char *
collection_token(const CcDavResponse *r)
{
    const char *token = cc_dav_prop(r, "sync-token");
    if (!token || !*token)
        token = cc_dav_prop(r, "getctag");
    return token && *token ? g_strdup(token) : NULL;
}

/* The collection's token alone (Depth 0); *token NULL when it has none. */
static gboolean
probe_collection(Http *h, const char *base, char **at_out, char **token, GError **error)
{
    char *xml = propfind(TOKEN_PROPS), *at = NULL;
    GPtrArray *list = dav(h, "PROPFIND", base, "0", xml, &at, error);
    g_free(xml);
    if (!list)
        return FALSE;
    *token = NULL;
    for (guint i = 0; i < list->len && !*token; i++) {
        CcDavResponse *r = list->pdata[i];
        char *url = resolve(at, r->href);
        if (url && same_collection(url, at))
            *token = collection_token(r);
        g_free(url);
    }
    g_ptr_array_unref(list);
    *at_out = at;
    return TRUE;
}

/* The resources of the collection: address → ETag; *at: the collection's
 * address after redirections; *token: its token, or NULL. */
static GHashTable *
list_collection(Http *h, const char *base, char **at_out, char **token, GError **error)
{
    char *xml = propfind("<d:resourcetype/><d:getetag/>" TOKEN_PROPS), *at = NULL;
    GPtrArray *list = dav(h, "PROPFIND", base, "1", xml, &at, error);
    g_free(xml);
    if (!list)
        return NULL;
    GHashTable *server = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    *token = NULL;
    for (guint i = 0; i < list->len; i++) {
        CcDavResponse *r = list->pdata[i];
        const char *etag = cc_dav_prop(r, "getetag");
        char *url = resolve(at, r->href);
        if (url && same_collection(url, at) && !*token)
            *token = collection_token(r);
        if (url && !same_collection(url, at) && !inside(at, url)) {
            g_printerr(_("%s: outside the calendar, left alone\n"), url);
            g_free(url);
        } else if (url && etag && *etag && !r->collection && !r->gone && !same_collection(url, at)) {
            g_hash_table_replace(server, url, g_strdup(etag));
        } else {
            g_free(url);
        }
    }
    g_ptr_array_unref(list);
    *at_out = at;
    return server;
}

/* The resources remembered, on a scheduled run, when the collection's token
 * is the one stored after its last listing of less than a day ago and some
 * are remembered, none waiting for its ETag (no file means none: the run
 * starts over); NULL otherwise, with an error only when the server could not
 * be asked. */
static GHashTable *
unchanged_collection(Http *h, const char *base, GKeyFile *state, gboolean scheduled, GPtrArray *known, char **at,
                     char **token, GError **error)
{
    char *last = scheduled ? g_key_file_get_string(state, "Calendar", "Token", NULL) : NULL;
    /* a listing dated ahead, by a clock set back since, does not count */
    const gint64 age = g_get_real_time() / G_USEC_PER_SEC - g_key_file_get_int64(state, "Calendar", "Listed", NULL);
    gboolean tagged = last != NULL && age >= 0 && age < LIST_EVERY_S;
    for (guint i = 0; i < known->len && tagged; i++)
        tagged = *((Resource *)known->pdata[i])->etag != '\0';
    GHashTable *server = NULL;
    if (tagged && known->len && probe_collection(h, base, at, token, error)) {
        if (g_strcmp0(*token, last) == 0 && same_collection(*at, base)) {
            server = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
            for (guint i = 0; i < known->len; i++) {
                Resource *r = known->pdata[i];
                g_hash_table_replace(server, g_strdup(r->href), g_strdup(r->etag));
            }
        } else {
            g_clear_pointer(at, g_free);
            g_clear_pointer(token, g_free);
        }
    }
    g_free(last);
    return server;
}

/* Whether next remembers exactly the resources listed, each with its ETag. */
static gboolean
remembered_all(GHashTable *server, GHashTable *next)
{
    if (g_hash_table_size(server) != g_hash_table_size(next))
        return FALSE;
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, server);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        const Resource *r = g_hash_table_lookup(next, k);
        if (!r || g_strcmp0(r->etag, v) != 0)
            return FALSE;
    }
    return TRUE;
}

/* The calendar data of the addresses, by calendar-multiget in batches. */
static gboolean
fetch(Http *h, const char *base, GPtrArray *urls, GHashTable *zones, GPtrArray *out, GError **error)
{
    for (guint from = 0; from < urls->len; from += BATCH) {
        GString *xml = g_string_new(XML_HEAD "<c:calendar-multiget " NAMESPACES
                                             "><d:prop><d:getetag/><c:calendar-data/></d:prop>");
        for (guint i = from; i < urls->len && i < from + BATCH; i++) {
            char *path = path_of_url(urls->pdata[i]), *esc = g_markup_escape_text(path, -1);
            g_string_append_printf(xml, "<d:href>%s</d:href>", esc);
            g_free(esc);
            g_free(path);
        }
        g_string_append(xml, "</c:calendar-multiget>");
        char *at = NULL;
        GPtrArray *got = dav(h, "REPORT", base, "1", xml->str, &at, error);
        g_string_free(xml, TRUE);
        if (!got)
            return FALSE;
        for (guint i = 0; i < got->len; i++) {
            CcDavResponse *r = got->pdata[i];
            const char *data = cc_dav_prop(r, "calendar-data"), *etag = cc_dav_prop(r, "getetag");
            if (!data || !etag)
                continue;
            Fetched *f = g_new0(Fetched, 1);
            f->href = resolve(at, r->href);
            f->etag = g_strdup(etag);
            icalcomponent *cal = parse_calendar(data);
            f->unreadable = !cal;
            if (cal) {
                GHashTable *items = group(cal, zones);
                GHashTableIter it;
                gpointer k, v;
                g_hash_table_iter_init(&it, items);
                /* one UID per resource (RFC 4791 4.1) */
                if (g_hash_table_iter_next(&it, &k, &v)) {
                    f->unreadable = !*(char *)k;
                    if (*(char *)k) {
                        f->uid = k;
                        f->item = v;
                        g_hash_table_iter_steal(&it);
                    }
                }
                g_hash_table_unref(items);
                icalcomponent_free(cal);
            }
            if (f->href && inside(base, f->href)) {
                g_ptr_array_add(out, f);
            } else {
                g_printerr(_("%s: outside the calendar, left alone\n"), f->href ? f->href : r->href);
                fetched_free(f);
            }
        }
        g_ptr_array_unref(got);
        g_free(at);
    }
    return TRUE;
}

static void
remember(GHashTable *next, const char *href, const char *etag, const char *uid, const char *hash)
{
    g_hash_table_replace(next, g_strdup(href), resource_new(href, etag, uid, hash));
}

/* The local file, the server's changes merged; under the writers' lock. */
static gboolean
merge(CcStore *store, const CcCalendar *c, const char *base, GHashTable *server, GPtrArray *known,
      GPtrArray *fetched, GHashTable *zones, GHashTable *next, GPtrArray *changes, char **conflicts,
      guint *unreadable, GError **error)
{
    char *path = cc_store_path(store, c->id), *text = NULL;
    GError *e = NULL;
    guint remembered = known->len;
    if (!g_file_get_contents(path, &text, NULL, &e)) {
        if (!g_error_matches(e, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            g_propagate_error(error, e);
            g_free(path);
            return FALSE;
        }
        g_clear_error(&e);
        text = g_strdup(CAL_HEAD CAL_TAIL);
        /* a missing file deleted nothing here: without the resources
         * remembered, the events left unfetched come back on the next run */
        remembered = 0;
    }
    icalcomponent *cal = parse_calendar(text);
    g_free(text);
    if (!cal) {
        g_set_error(error, CC_STORE_ERROR, CC_STORE_ERROR_PARSE,
                    _("%s has lines this program cannot read; it is left unchanged"), path);
        g_free(path);
        return FALSE;
    }
    GHashTable *local = group(cal, zones);
    icalcomponent_free(cal);
    g_free(path);

    GHashTable *by_uid = g_hash_table_new(g_str_hash, g_str_equal), *refetched = g_hash_table_new(g_str_hash, g_str_equal);
    GHashTable *by_href = g_hash_table_new(g_str_hash, g_str_equal), *done = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < remembered; i++) {
        Resource *r = known->pdata[i];
        if (*r->uid)
            g_hash_table_insert(by_uid, r->uid, r);
        g_hash_table_insert(by_href, r->href, r);
    }
    GPtrArray *keep = g_ptr_array_new(), *lost = g_ptr_array_new();
    gboolean rewrite = FALSE;

    /* changed or new on the server */
    for (guint i = 0; i < fetched->len; i++) {
        Fetched *f = fetched->pdata[i];
        g_hash_table_add(refetched, f->href);
        if (f->unreadable) {
            /* the last version that could be read stays, on both sides, and
             * the old ETag fetches this one again next time */
            Resource *was = g_hash_table_lookup(by_href, f->href);
            g_printerr(_("%s: an event this calendar cannot read, left as it was\n"), f->href);
            (*unreadable)++;
            if (was)
                remember(next, was->href, was->etag, was->uid, was->hash);
            Item *l = was && *was->uid ? g_hash_table_lookup(local, was->uid) : NULL;
            if (l)
                g_ptr_array_add(keep, l);
            if (was && *was->uid)
                g_hash_table_add(done, was->uid);
            continue;
        }
        if (!f->item) {
            remember(next, f->href, f->etag, "", "");
            continue;
        }
        Resource *s = g_hash_table_lookup(by_uid, f->uid);
        Item *l = g_hash_table_lookup(local, f->uid);
        gboolean differs = !l || !g_str_equal(l->hash, f->item->hash);
        if (l && differs && (!s || !g_str_equal(l->hash, s->hash)))
            g_ptr_array_add(lost, l);
        g_ptr_array_add(keep, f->item);
        rewrite = rewrite || differs;
        remember(next, f->href, f->etag, f->uid, f->item->hash);
        g_hash_table_add(done, f->uid);
    }
    /* unchanged or deleted on the server */
    for (guint i = 0; i < remembered; i++) {
        Resource *s = known->pdata[i];
        if (g_hash_table_contains(refetched, s->href))
            continue;
        gboolean there = g_hash_table_contains(server, s->href);
        if (!*s->uid || g_hash_table_contains(done, s->uid)) {
            if (there && !*s->uid)
                remember(next, s->href, s->etag, "", "");
            continue;
        }
        g_hash_table_add(done, s->uid);
        Item *l = g_hash_table_lookup(local, s->uid);
        gboolean edited = l && !g_str_equal(l->hash, s->hash);
        if (l && (there || edited))
            g_ptr_array_add(keep, l);
        rewrite = rewrite || (l && !there && !edited);
        if (there)
            remember(next, s->href, s->etag, s->uid, s->hash);
        if (edited || (!l && there)) {
            Change *ch = g_new0(Change, 1);
            ch->href = g_strdup(s->href);
            ch->etag = g_strdup(s->etag);
            ch->uid = g_strdup(s->uid);
            ch->create = !there;
            if (l) {
                GPtrArray *one = g_ptr_array_new();
                g_ptr_array_add(one, l);
                ch->body = document(one, zones);
                ch->hash = g_strdup(l->hash);
                g_ptr_array_unref(one);
            }
            g_ptr_array_add(changes, ch);
        }
    }
    /* new here */
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, local);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        if (g_hash_table_contains(done, k))
            continue;
        g_ptr_array_add(keep, v);
        if (!*(char *)k)
            continue; /* no UID: kept here only */
        Change *ch = g_new0(Change, 1);
        char *name = g_uri_escape_string(k, "@", FALSE);
        ch->href = g_strconcat(base, name, ".ics", NULL);
        g_free(name);
        ch->uid = g_strdup(k);
        ch->create = TRUE;
        GPtrArray *one = g_ptr_array_new();
        g_ptr_array_add(one, v);
        ch->body = document(one, zones);
        ch->hash = g_strdup(((Item *)v)->hash);
        g_ptr_array_unref(one);
        g_ptr_array_add(changes, ch);
    }

    gboolean ok = TRUE;
    if (lost->len) {
        GDateTime *now = g_date_time_new_now_local();
        char *dir = cc_calendars_conflicts_dir(c->id), *stamp = g_date_time_format(now, "%Y%m%d-%H%M%S");
        g_date_time_unref(now);
        g_mkdir_with_parents(dir, 0700);
        g_free(*conflicts);
        *conflicts = NULL;
        /* a second pass of the same run can find more in the same second */
        for (int n = 1; !*conflicts || g_file_test(*conflicts, G_FILE_TEST_EXISTS); n++) {
            char *name = n == 1 ? g_strconcat(stamp, ".ics", NULL) : g_strdup_printf("%s-%d.ics", stamp, n);
            g_free(*conflicts);
            *conflicts = g_build_filename(dir, name, NULL);
            g_free(name);
        }
        char *doc = document(lost, zones);
        /* the only copy of those changes */
        ok = g_file_set_contents_full(*conflicts, doc, -1, G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE,
                                      0600, error);
        g_free(doc);
        g_free(stamp);
        g_free(dir);
    }
    if (ok && rewrite) {
        char *doc = document(keep, zones);
        ok = cc_store_replace(store, c->id, doc, strlen(doc), TRUE, error);
        g_free(doc);
    }
    g_ptr_array_unref(lost);
    g_ptr_array_unref(keep);
    g_hash_table_unref(done);
    g_hash_table_unref(by_href);
    g_hash_table_unref(refetched);
    g_hash_table_unref(by_uid);
    g_hash_table_unref(local);
    return ok;
}

static gboolean
send_changes(Http *h, GPtrArray *changes, GHashTable *next, gboolean *untagged, GError **error)
{
    gboolean ok = TRUE;
    for (guint i = 0; i < changes->len; i++) {
        Change *ch = changes->pdata[i];
        Reply r;
        GError *e = NULL;
        gboolean sent;
        if (ch->body)
            sent = request(h, "PUT", ch->href, NULL, "text/calendar; charset=utf-8", ch->body,
                           ch->create ? NULL : ch->etag, ch->create ? "*" : NULL, &r, &e);
        else
            sent = request(h, "DELETE", ch->href, NULL, NULL, NULL, ch->etag, NULL, &r, &e);
        if (!sent) {
            if (ok)
                g_propagate_error(error, e);
            else
                g_clear_error(&e);
            ok = FALSE;
            continue;
        }
        if (r.status == 412) {
            /* changed there meanwhile: the next run fetches it again and
             * keeps this change as a conflict, even when the server's ETag
             * did not move (a weak one, say) */
            Resource *was = g_hash_table_lookup(next, ch->href);
            if (was) {
                g_free(was->etag);
                was->etag = g_strdup("");
            }
        } else if (!ch->body && (SOUP_STATUS_IS_SUCCESSFUL(r.status) || r.status == 404)) {
            g_hash_table_remove(next, ch->href);
        } else if (ch->body && SOUP_STATUS_IS_SUCCESSFUL(r.status)) {
            /* no ETag: the server may have changed the event (RFC 4791 5.3.4) */
            remember(next, ch->href, r.etag ? r.etag : "", ch->uid, ch->hash);
            *untagged = *untagged || !r.etag;
        } else {
            if (ok)
                status_error(h, &r, error);
            ok = FALSE;
        }
        reply_clear(&r);
    }
    return ok;
}

static gboolean
sync_caldav(Http *h, CcStore *store, const CcCalendar *c, GKeyFile *state, gboolean scheduled, char **conflicts,
            gboolean *untagged, GError **error)
{
    char *base = g_str_has_suffix(c->url, "/") ? g_strdup(c->url) : g_strconcat(c->url, "/", NULL), *at = NULL;
    char *path = cc_store_path(store, c->id), *token = NULL;
    GPtrArray *known = g_file_test(path, G_FILE_TEST_EXISTS) ? read_resources(state)
                                                             : g_ptr_array_new_with_free_func((GDestroyNotify)resource_free);
    g_free(path);
    GHashTable *server = unchanged_collection(h, base, state, scheduled, known, &at, &token, error);
    const gboolean listed = !server && !*error;
    if (listed)
        server = list_collection(h, base, &at, &token, error);
    if (!server) {
        g_ptr_array_unref(known);
        g_free(base);
        return FALSE;
    }
    /* PROPFIND follows a redirection anywhere; the writes that would follow
     * it stay on the account's server */
    char *from = cc_secret_server(base), *to = cc_secret_server(at);
    if (!from || !to || !g_str_equal(from, to)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("“%s” moved to another server (%s)"), c->name,
                    to ? to : at);
        g_free(from);
        g_free(to);
        g_hash_table_unref(server);
        g_ptr_array_unref(known);
        g_free(token);
        g_free(at);
        g_free(base);
        return FALSE;
    }
    g_free(from);
    g_free(to);
    /* a collection that moved (a redirection): its resources, the ones
     * remembered and the new ones are all under the address it moved to */
    const gboolean moved = !same_collection(at, base);
    if (moved) {
        char *now_at = g_str_has_suffix(at, "/") ? g_strdup(at) : g_strconcat(at, "/", NULL);
        for (guint i = 0; i < known->len; i++) {
            Resource *r = known->pdata[i];
            if (g_str_has_prefix(r->href, base)) {
                char *href = g_strconcat(now_at, r->href + strlen(base), NULL);
                g_free(r->href);
                r->href = href;
            }
        }
        g_free(base);
        base = now_at;
    }
    g_free(at);
    GHashTable *etags = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < known->len; i++)
        g_hash_table_insert(etags, ((Resource *)known->pdata[i])->href, ((Resource *)known->pdata[i])->etag);
    GPtrArray *urls = g_ptr_array_new_with_free_func(g_free);
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, server);
    while (g_hash_table_iter_next(&it, &k, &v))
        if (g_strcmp0(g_hash_table_lookup(etags, k), v) != 0)
            g_ptr_array_add(urls, g_strdup(k));
    g_hash_table_unref(etags);

    GHashTable *zones = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    GHashTable *next = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)resource_free);
    GPtrArray *fetched = g_ptr_array_new_with_free_func((GDestroyNotify)fetched_free);
    GPtrArray *changes = g_ptr_array_new_with_free_func((GDestroyNotify)change_free);
    guint unreadable = 0;
    gboolean gone = FALSE;
    gboolean ok = fetch(h, base, urls, zones, fetched, error);
    if (ok) {
        int lock = cc_store_lock(store, error);
        ok = lock >= 0;
        gone = ok && !still_listed(c->id);
        if (ok && !gone)
            ok = merge(store, c, base, server, known, fetched, zones, next, changes, conflicts, &unreadable, error);
        if (lock >= 0)
            close(lock);
    }
    if (ok && !gone) {
        ok = send_changes(h, changes, next, untagged, error);
        GPtrArray *list = g_hash_table_get_values_as_ptr_array(next);
        write_resources(state, list);
        g_ptr_array_unref(list);
        /* the token stands for the listing only while every resource listed
         * is remembered with its ETag: after a change sent, an event left
         * unread or not fetched, or a redirection, the next run lists */
        if (ok && token && !moved && !changes->len && !unreadable && remembered_all(server, next)) {
            g_key_file_set_string(state, "Calendar", "Token", token);
            if (listed)
                g_key_file_set_int64(state, "Calendar", "Listed", g_get_real_time() / G_USEC_PER_SEC);
        } else {
            g_key_file_remove_key(state, "Calendar", "Token", NULL);
        }
    }
    if (ok && unreadable) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                    ngettext("%u event on the server could not be read", "%u events on the server could not be read",
                             unreadable),
                    unreadable);
        ok = FALSE;
    }
    g_ptr_array_unref(changes);
    g_ptr_array_unref(fetched);
    g_hash_table_unref(next);
    g_hash_table_unref(zones);
    g_ptr_array_unref(urls);
    g_ptr_array_unref(known);
    g_hash_table_unref(server);
    g_free(token);
    g_free(base);
    return ok;
}

/* ---- accounts signed in with OAuth ----------------------------------------- */

/* Whether the calendar's account signs in with OAuth instead of a password,
 * and to which provider. */
static gboolean
signs_in(const CcCalendar *c, CcOAuthProvider *provider)
{
    if (c->kind == CC_KIND_MICROSOFT) {
        *provider = CC_OAUTH_MICROSOFT;
        return TRUE;
    }
    char *server = c->kind == CC_KIND_CALDAV && c->url ? cc_secret_server(c->url) : NULL;
    gboolean google = g_strcmp0(server, cc_oauth_server(CC_OAUTH_GOOGLE)) == 0;
    g_free(server);
    *provider = CC_OAUTH_GOOGLE;
    return google;
}

static void
forget_bearer(Http *h)
{
    if (h->bearer)
        explicit_bzero(h->bearer, strlen(h->bearer));
    g_clear_pointer(&h->bearer, g_free);
    g_clear_pointer(&h->bearer_account, g_free);
}

static gboolean
built_in(CcOAuthProvider provider, GError **error)
{
    if (*cc_oauth_client_id(provider))
        return TRUE;
    /* TRANSLATORS: %s is Google or Microsoft */
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, _("This build cannot sign in to %s: it has no client ID"),
                cc_oauth_name(provider));
    return FALSE;
}

/* A token request (its form wiped after). The account's credentials stay
 * off the token endpoint. */
static gboolean
tokens(Http *h, CcOAuthProvider provider, char *form, gboolean sign_in, CcOAuthTokens *t, GError **error)
{
    *t = (CcOAuthTokens){ 0 };
    if (!built_in(provider, error)) {
        cc_oauth_wipe(form);
        return FALSE;
    }
    Http plain = { .session = h->session };
    Reply r;
    gboolean ok = request(&plain, "POST", cc_oauth_token_url(provider), NULL, "application/x-www-form-urlencoded", form,
                          NULL, NULL, &r, error);
    cc_oauth_wipe(form);
    if (ok) {
        ok = cc_oauth_tokens_read(provider, r.status, r.body, sign_in, t, error);
        gsize n;
        guint8 *reply = g_bytes_unref_to_data(g_steal_pointer(&r.body), &n);
        explicit_bzero(reply, n);
        g_free(reply);
        reply_clear(&r);
    }
    return ok;
}

static gboolean
keep_refresh_token(CcOAuthProvider provider, const char *server, const char *user, const char *name,
                   const char *token, GError **error)
{
    /* TRANSLATORS: the keyring item's label; Google or Microsoft, then the account */
    char *label = g_strdup_printf(_("%s sign-in of %s"), cc_oauth_name(provider), name);
    gboolean ok = secret_password_store_sync(cc_secret_schema(), SECRET_COLLECTION_DEFAULT, label, token, NULL, error,
                                             "kind", CC_SECRET_CALDAV, "server", server, "user", user, NULL);
    g_free(label);
    return ok;
}

/* The account's refresh token (h->password) for an access token, which
 * goes to its server as a bearer; the refresh token never does. A new
 * refresh token in the reply replaces the stored one (RFC 6749 6). */
static gboolean
access_token(Http *h, CcOAuthProvider provider, const char *name, GError **error)
{
    CcOAuthTokens t;
    gboolean ok = tokens(h, provider, cc_oauth_refresh_form(provider, h->password), FALSE, &t, error);
    if (ok && t.refresh && !g_str_equal(t.refresh, h->password))
        ok = keep_refresh_token(provider, h->server, h->user, name, t.refresh, error);
    g_clear_pointer(&h->password, secret_password_free);
    if (ok) {
        h->bearer = g_strconcat("Bearer ", t.access, NULL);
        h->bearer_account = g_strconcat(h->server, "\t", h->user, NULL);
    }
    cc_oauth_tokens_clear(&t);
    return ok;
}

/* ---- Microsoft Graph ------------------------------------------------------- */

#define GRAPH_PAGES 200 /* pages of a listing before it is refused */
/* the JSON of a whole listing: three years of a busy work calendar, 2 to 3 KB
 * an occurrence, stay well under it */
#define GRAPH_MAX_BODY (128 << 20)
#define GRAPH_TOP "500"  /* items per page */
#define GRAPH_EVENT_FIELDS                                                                                        \
    "subject,body,location,start,end,isAllDay,isCancelled,isReminderOn,reminderMinutesBeforeStart,onlineMeeting," \
    "lastModifiedDateTime"
/* the notes as plain text, the way DESCRIPTION holds them */
#define GRAPH_PREFER "outlook.body-content-type=\"text\""

/* The items of a listing, page after page, all from the account's server;
 * NULL with an error. */
static GPtrArray *
graph_list(Http *h, const char *first, const char *name, GError **error)
{
    GPtrArray *items = g_ptr_array_new_with_free_func((GDestroyNotify)json_node_unref);
    char *url = g_strdup(first);
    gsize size = 0;
    for (int page = 0; url && items; page++) {
        Reply r;
        JsonParser *parser = json_parser_new();
        char *at = cc_secret_server(url);
        if (page == GRAPH_PAGES) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE, _("%s: the listing is over %d pages"), name,
                        GRAPH_PAGES);
            g_clear_pointer(&items, g_ptr_array_unref);
        } else if (g_strcmp0(at, h->server) != 0) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("“%s” moved to another server (%s)"), name,
                        at ? at : url);
            g_clear_pointer(&items, g_ptr_array_unref);
        } else if (!request(h, "GET", url, NULL, NULL, NULL, NULL, NULL, &r, error)) {
            g_clear_pointer(&items, g_ptr_array_unref);
        } else {
            g_clear_pointer(&url, g_free);
            size += g_bytes_get_size(r.body);
            char *answered = cc_secret_server(r.url); /* a redirection may leave the server */
            JsonArray *value = NULL;
            if (g_strcmp0(answered, h->server) != 0)
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("“%s” moved to another server (%s)"), name,
                            answered ? answered : r.url);
            else if (r.status != 200)
                status_error(h, &r, error);
            else if (size > GRAPH_MAX_BODY)
                g_set_error(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE, _("%s: the answer is over %d MiB"), name,
                            GRAPH_MAX_BODY >> 20);
            else
                value = cc_graph_page(parser, r.body, &url, error);
            for (guint i = 0; value && i < json_array_get_length(value); i++)
                g_ptr_array_add(items, json_array_dup_element(value, i));
            if (!value)
                g_clear_pointer(&items, g_ptr_array_unref);
            g_free(answered);
            reply_clear(&r);
        }
        g_free(at);
        g_object_unref(parser);
        if (!items)
            g_clear_pointer(&url, g_free);
    }
    return items;
}

static gboolean
graph_calendars(Http *h, GError **error)
{
    char *url = g_strconcat(h->server, "/v1.0/me/calendars?$select=id,name,hexColor,isSharedWithMe&$top=" GRAPH_TOP,
                            NULL);
    GPtrArray *items = graph_list(h, url, cc_oauth_name(CC_OAUTH_MICROSOFT), error);
    g_free(url);
    guint n = 0;
    for (guint i = 0; items && i < items->len; i++) {
        JsonNode *item = items->pdata[i];
        char *line = JSON_NODE_HOLDS_OBJECT(item) ? cc_graph_calendar_line(json_node_get_object(item), h->server)
                                                  : NULL;
        if (line)
            printf("%s\n", line);
        n += line != NULL;
        g_free(line);
    }
    if (items && !n)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("The account has no calendars"));
    if (items)
        g_ptr_array_unref(items);
    return n > 0;
}

/* The days a calendar keeps: from a year back to two years ahead. */
static char *
graph_view(const char *calendar)
{
    GDateTime *now = g_date_time_new_now_local();
    GDateTime *today = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
                                             g_date_time_get_day_of_month(now), 0, 0, 0);
    GDateTime *from = g_date_time_add_years(today, -1), *to = g_date_time_add_years(today, 2);
    GDateTime *from_utc = g_date_time_to_utc(from), *to_utc = g_date_time_to_utc(to);
    char *a = g_date_time_format(from_utc, "%Y-%m-%dT%H:%M:%SZ"), *b = g_date_time_format(to_utc, "%Y-%m-%dT%H:%M:%SZ");
    char *url = g_strdup_printf("%s/calendarView?startDateTime=%s&endDateTime=%s&$select=" GRAPH_EVENT_FIELDS
                                "&$top=" GRAPH_TOP,
                                calendar, a, b);
    g_free(b);
    g_free(a);
    g_date_time_unref(to_utc);
    g_date_time_unref(from_utc);
    g_date_time_unref(to);
    g_date_time_unref(from);
    g_date_time_unref(today);
    g_date_time_unref(now);
    return url;
}

static int
by_uid(gconstpointer a, gconstpointer b)
{
    icalcomponent *const *x = a, *const *y = b;
    return g_strcmp0(icalcomponent_get_uid(*x), icalcomponent_get_uid(*y));
}

/* The calendar's events in the range, as one file in the order of their
 * ids: a listing that did not change leaves the file as it is. */
static gboolean
sync_graph(Http *h, CcStore *store, const CcCalendar *c, GError **error)
{
    char *url = graph_view(c->url);
    h->prefer = GRAPH_PREFER;
    GPtrArray *items = graph_list(h, url, c->name, error);
    h->prefer = NULL;
    g_free(url);
    GPtrArray *events = g_ptr_array_new_with_free_func((GDestroyNotify)icalcomponent_free);
    gboolean ok = items != NULL;
    for (guint i = 0; ok && i < items->len; i++) {
        JsonNode *item = items->pdata[i];
        GError *e = NULL;
        icalcomponent *ev = cc_graph_event(JSON_NODE_HOLDS_OBJECT(item) ? json_node_get_object(item) : NULL, &e);
        if (ev)
            g_ptr_array_add(events, ev);
        ok = !e;
        if (e)
            g_propagate_error(error, e);
    }
    if (ok) {
        g_ptr_array_sort(events, by_uid);
        GString *text = g_string_new(CAL_HEAD);
        for (guint i = 0; i < events->len; i++) {
            char *ev = icalcomponent_as_ical_string_r(events->pdata[i]);
            g_string_append(text, ev);
            g_free(ev);
        }
        g_string_append(text, CAL_TAIL);
        ok = keep_download(store, c, text->str, text->len, error);
        g_string_free(text, TRUE);
    }
    g_ptr_array_unref(events);
    if (items)
        g_ptr_array_unref(items);
    return ok;
}

/* ---- signing in ------------------------------------------------------------ */

/* The address of the consent page on the first line, once the listener for
 * the browser's return is up; after the sign-in, the account (its keyring
 * item's server and user, and its name), then its calendars, as --discover
 * lists them. The refresh token goes to the keyring. */
static gboolean
sign_in(Http *h, CcOAuthProvider provider, GError **error)
{
    if (!built_in(provider, error))
        return FALSE;
    CcOAuthSignIn *s = cc_oauth_sign_in_new(provider, error);
    if (!s)
        return FALSE;
    printf("%s\n", cc_oauth_sign_in_url(s));
    fflush(stdout);
    char *form = cc_oauth_sign_in_wait(s, error);
    cc_oauth_sign_in_free(s);
    CcOAuthTokens t = { 0 };
    gboolean ok = form && tokens(h, provider, form, TRUE, &t, error);
    if (ok) {
        h->server = g_strdup(cc_oauth_server(provider));
        /* named before it is stored: a caller that stops this run forgets it */
        printf("%s\t%s\t%s\n", h->server, t.user, t.name);
        fflush(stdout);
        ok = keep_refresh_token(provider, h->server, t.user, t.name, t.refresh, error);
    }
    if (ok) {
        h->bearer = g_strconcat("Bearer ", t.access, NULL);
        if (provider == CC_OAUTH_GOOGLE) {
            char *principal = cc_google_principal(t.user);
            ok = discover(h, principal, error);
            g_free(principal);
        } else {
            ok = graph_calendars(h, error);
        }
    }
    cc_oauth_tokens_clear(&t);
    return ok;
}

/* ---- the program ----------------------------------------------------------- */

static gboolean
sync_calendar(Http *h, CcStore *store, const CcCalendar *c, gboolean scheduled)
{
    char *path = cc_calendars_sync_state(c->id);
    GKeyFile *state = g_key_file_new();
    GError *e = NULL;
    if (!g_key_file_load_from_file(state, path, G_KEY_FILE_NONE, &e)) {
        if (!g_error_matches(e, G_FILE_ERROR, G_FILE_ERROR_NOENT))
            g_printerr(_("%s: %s; starting over\n"), path, e->message);
        g_clear_error(&e);
    }
    g_clear_pointer(&h->server, g_free);
    g_clear_pointer(&h->user, g_free);
    g_clear_pointer(&h->password, secret_password_free);
    h->plain_refused = FALSE;
    /* the session reuses an account's credentials on the same server */
    soup_auth_manager_clear_cached_credentials(
        SOUP_AUTH_MANAGER(soup_session_get_feature(h->session, SOUP_TYPE_AUTH_MANAGER)));
    h->shown = c->kind == CC_KIND_SUBSCRIPTION ? c->url : NULL;
    CcOAuthProvider provider;
    gboolean oauth = signs_in(c, &provider);
    gboolean ok = TRUE;
    char *conflicts = NULL;
    if ((c->kind == CC_KIND_CALDAV && c->user && *c->user) || c->kind == CC_KIND_MICROSOFT) {
        h->server = c->url ? cc_secret_server(c->url) : NULL;
        h->user = g_strdup(c->user ? c->user : "");
    }
    /* an access token serves the account's other calendars of this run */
    char *account = oauth ? g_strconcat(h->server ? h->server : "", "\t", h->user, NULL) : NULL;
    if (g_strcmp0(h->bearer_account, account) != 0)
        forget_bearer(h);
    g_free(account);
    if (h->user && !h->bearer) {
        const char *name = c->account_name ? c->account_name : h->user;
        h->password = secret_password_lookup_sync(cc_secret_schema(), NULL, &e, "kind", CC_SECRET_CALDAV, "server",
                                                  h->server ? h->server : "", "user", h->user, NULL);
        if (!h->password && !e && oauth)
            g_set_error(&e, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                        _("The sign-in of %s is not in the keyring; sign in again"), name);
        else if (!h->password && !e)
            g_set_error(&e, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("The password of %s is not in the keyring"), h->user);
        ok = h->password != NULL;
        if (ok && oauth)
            ok = access_token(h, provider, name, &e);
    }
    if (ok && !(c->url && *c->url) && (c->kind == CC_KIND_CALDAV || c->kind == CC_KIND_MICROSOFT)) {
        g_set_error(&e, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, _("“%s” has no address"), c->name);
        ok = FALSE;
    }
    gboolean untagged = FALSE;
    if (ok && c->kind == CC_KIND_CALDAV) {
        ok = sync_caldav(h, store, c, state, scheduled, &conflicts, &untagged, &e);
        /* a PUT answered without an ETag: a second pass takes the server's
         * version and ETag now, before a change here would read as a conflict */
        if (ok && untagged)
            ok = sync_caldav(h, store, c, state, scheduled, &conflicts, &untagged, &e);
    } else if (ok && c->kind == CC_KIND_MICROSOFT) {
        ok = sync_graph(h, store, c, &e);
    } else if (ok) {
        ok = sync_subscription(h, store, c, state, &e);
    }
    if (ok) {
        /* a failed run is due again at once: the dock-app retries it sooner */
        g_key_file_set_int64(state, "Calendar", "Synced", g_get_real_time() / G_USEC_PER_SEC);
        g_key_file_remove_key(state, "Calendar", "Error", NULL);
    } else {
        g_printerr("%s: %s\n", c->name, e->message);
        g_key_file_set_string(state, "Calendar", "Error", e->message);
        g_clear_error(&e);
    }
    if (conflicts) {
        g_printerr(_("%s: changes made here and on the server; yours are kept in %s\n"), c->name, conflicts);
        g_free(conflicts);
    }
    int lock = cc_store_lock(store, &e);
    if (lock >= 0 && still_listed(c->id))
        save_state(state, path, &e);
    if (lock >= 0)
        close(lock);
    if (e) {
        g_printerr("%s\n", e->message);
        g_clear_error(&e);
    }
    g_key_file_unref(state);
    g_free(path);
    return ok;
}

/* Whether the calendar's refresh interval has passed since its last run; a
 * minute early counts, for a timer that fires a little before. */
static gboolean
due(const CcCalendar *c)
{
    char *path = cc_calendars_sync_state(c->id);
    GKeyFile *kf = g_key_file_new();
    gint64 synced = g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)
                        ? g_key_file_get_int64(kf, "Calendar", "Synced", NULL)
                        : 0;
    g_key_file_unref(kf);
    g_free(path);
    return g_get_real_time() / G_USEC_PER_SEC >= synced + (gint64)c->refresh_minutes * 60 - 60;
}

/* One run at a time: a second waits, since it may carry a change the
 * first one read before it was made. -1 when the lock cannot be taken. */
static int
lock_run(void)
{
    char *dir = state_dir(), *path = g_build_filename(dir, "sync.lock", NULL);
    g_mkdir_with_parents(dir, 0700);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) {
        close(fd);
        fd = -1;
    }
    g_free(path);
    g_free(dir);
    return fd;
}

int
main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    bindtextdomain(GETTEXT_PACKAGE, LOCALEDIR);
    bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
    textdomain(GETTEXT_PACKAGE);
    g_set_application_name(_("Calendar")); /* the title of the sign-in's page in the browser */
    char *discover_url = NULL, *user = NULL;
    gboolean only_due = FALSE, google = FALSE, microsoft = FALSE;
    const GOptionEntry options[] = {
        { "due", 0, 0, G_OPTION_ARG_NONE, &only_due, N_("Only the calendars whose refresh interval has passed"),
          NULL },
        { "discover", 0, 0, G_OPTION_ARG_STRING, &discover_url,
          N_("List the calendars of a CalDAV account (password on standard input)"), N_("ADDRESS") },
        { "user", 0, 0, G_OPTION_ARG_STRING, &user, N_("The account's user name"), N_("NAME") },
        { "google", 0, 0, G_OPTION_ARG_NONE, &google,
          N_("Sign in to a Google account in the browser and list its calendars"), NULL },
        { "microsoft", 0, 0, G_OPTION_ARG_NONE, &microsoft,
          N_("Sign in to a Microsoft account in the browser and list its calendars"), NULL },
        { NULL },
    };
    GOptionContext *ctx = g_option_context_new(N_("[CALENDAR…]"));
    g_option_context_set_translation_domain(ctx, GETTEXT_PACKAGE);
    g_option_context_set_summary(ctx, _("Downloads the subscribed calendars and syncs the CalDAV ones."));
    g_option_context_add_main_entries(ctx, options, GETTEXT_PACKAGE);
    GError *e = NULL;
    if (!g_option_context_parse(ctx, &argc, &argv, &e)) {
        g_printerr("%s\n", e->message);
        return 2;
    }
    g_option_context_free(ctx);

    Http h = { .session = soup_session_new() };
    soup_session_set_timeout(h.session, 30);
    soup_session_set_user_agent(h.session, "big-wm-calendar/" CC_VERSION);
    int status = 0;
    if (google || microsoft) {
        if (!sign_in(&h, google ? CC_OAUTH_GOOGLE : CC_OAUTH_MICROSOFT, &e)) {
            g_printerr("%s\n", e->message);
            g_clear_error(&e);
            status = 1;
        }
    } else if (discover_url) {
        if (user && *user) {
            GString *pw = g_string_new(NULL);
            int ch;
            while ((ch = getchar()) != EOF && ch != '\n')
                g_string_append_c(pw, (char)ch);
            h.server = cc_secret_server(discover_url);
            h.user = g_strdup(user);
            h.password = g_string_free(pw, FALSE);
        }
        if (!discover(&h, discover_url, &e)) {
            g_printerr("%s\n", e->message);
            g_clear_error(&e);
            status = 1;
        }
    } else {
        int lock = lock_run();
        if (lock < 0) {
            g_printerr(_("Could not take the sync lock: %s\n"), g_strerror(errno));
            g_object_unref(h.session);
            return 1;
        }
        char *conf = cc_calendars_path(), *dir = cc_calendars_dir();
        GPtrArray *calendars = cc_calendars_load(conf, dir, &e);
        if (!calendars) {
            g_printerr("%s\n", e->message);
            g_clear_error(&e);
            status = 1;
        }
        if (calendars)
            move_old_conflicts(calendars);
        CcStore *store = cc_store_new(dir);
        for (guint i = 0; calendars && i < calendars->len; i++) {
            CcCalendar *c = calendars->pdata[i];
            gboolean asked = argc < 2;
            for (int a = 1; a < argc; a++)
                asked = asked || g_str_equal(argv[a], c->id);
            if (asked && c->kind != CC_KIND_LOCAL && (!only_due || due(c)) &&
                !sync_calendar(&h, store, c, only_due))
                status = 1;
        }
        cc_store_free(store);
        if (calendars)
            g_ptr_array_unref(calendars);
        g_free(dir);
        g_free(conf);
        close(lock);
    }
    g_free(h.server);
    g_free(h.user);
    if (h.password)
        explicit_bzero(h.password, strlen(h.password));
    g_free(h.password);
    forget_bearer(&h);
    g_object_unref(h.session);
    g_free(discover_url);
    g_free(user);
    return status;
}
