#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""big-wm-calendar-sync against a small CalDAV server in this process.

The server keeps the part of RFC 4791 the sync uses: PROPFIND (discovery and
the collection's ETags), REPORT calendar-multiget, GET, and PUT and DELETE
with If-Match and If-None-Match. Changes "on the server" are made through it
the way another client would. The keyring tests run gnome-keyring in a
private D-Bus session; the others run with no session bus at all. The Google
and Microsoft tests run a build of the sync that takes their addresses from
the environment: this server stands in for the consent page's return, the
token endpoint, the CalDAV server and Microsoft Graph.
"""

import gzip
import http.server
import json
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request
from base64 import b64encode, urlsafe_b64encode
from hashlib import sha1, sha256
from html import escape, unescape
from pathlib import Path

SYNC = sys.argv.pop(1)
SYNC_OAUTH = sys.argv.pop(1)

HOME = "/dav/home/"
CAL = HOME + "cal/"
OLD = HOME + "old/"  # where the calendar was: redirected to CAL
TASKS = HOME + "tasks/"
NEXTCLOUD = "/cloud/remote.php/dav/"


def event(uid, summary, start="20261215T100000Z"):
    return (
        f"BEGIN:VEVENT\r\nUID:{uid}\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:{start}\r\n"
        f"SUMMARY:{summary}\r\nEND:VEVENT\r\n"
    )


def calendar(*events):
    return (
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\n"
        + "".join(events)
        + "END:VCALENDAR\r\n"
    )


def summaries(text):
    """UID → SUMMARY of the VEVENTs of an iCalendar text."""
    out = {}
    for block in re.findall(r"BEGIN:VEVENT\r?\n(.*?)END:VEVENT", text, re.DOTALL):
        uid = re.search(r"^UID:(.*?)\r?$", block, re.MULTILINE).group(1)
        out[uid] = re.search(r"^SUMMARY:(.*?)\r?$", block, re.MULTILINE).group(1)
    return out


class Server(http.server.ThreadingHTTPServer):
    def __init__(self, host="127.0.0.1"):
        super().__init__((host, 0), Handler)
        self.items = {}  # path → (etag, text)
        self.feed = None  # (etag, text) at /feed.ics
        self.log = []  # (method, path)
        self.asked = []  # path of every request, answered or refused
        self.auth = None  # "user:password"
        self.bearer = None  # the access token every CalDAV request must carry
        self.authorizations = []  # Authorization of every CalDAV request, or None
        self.tokens = []  # the token endpoint's requests, as forms
        self.token = None  # form → (status, reply) of the token endpoint
        self.hold = None  # an Event every PROPFIND waits for
        self.depths = []  # the Depth of every PROPFIND of the calendar
        self.token_prop = None  # "sync-token" or "getctag": the calendar has one
        self.base = f"http://{host}:{self.server_address[1]}"
        self.untagged = False  # PUT answered without an ETag (RFC 4791 5.3.4)
        self.foreign = []  # hrefs the collection lists outside itself
        self.calendar_href = CAL  # the calendar as the home lists it
        self.refuse_put = False  # every PUT with If-Match answered 412
        self.put_elsewhere = None  # address a PUT is redirected to
        self.on_report = None  # called before a REPORT is answered
        self.on_listing = None  # called before the calendar's listing is answered
        self.on_feed = None  # called before the feed is answered
        self.graph = None  # path → (status, reply) of Microsoft Graph under /v1.0/
        self.graph_headers = []  # the headers of every Graph request answered
        self.moved_to = ""  # server OLD is redirected to
        self.home_at = ""  # server the principal places the home on
        self.well_known = True  # False: only Nextcloud's address under /cloud answers
        self.well_known_to = ""  # server the well-known address is redirected to

    def put(self, path, text):
        self.items[path] = (f'"{sha1(text.encode()).hexdigest()[:12]}"', text)


def response(href, props, status="200 OK"):
    return (
        f"<d:response><d:href>{escape(href)}</d:href><d:propstat><d:prop>{props}</d:prop>"
        f"<d:status>HTTP/1.1 {status}</d:status></d:propstat></d:response>"
    )


def multistatus(body):
    return (
        '<?xml version="1.0"?><d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav" '
        'xmlns:a="http://apple.com/ns/ical/" xmlns:cs="http://calendarserver.org/ns/">'
        f"{body}</d:multistatus>"
    )


CALENDAR_PROPS = (
    "<d:resourcetype><d:collection/><c:calendar/></d:resourcetype><d:displayname>Work</d:displayname>"
    "<a:calendar-color>#FF0000FF</a:calendar-color><c:supported-calendar-component-set>"
    '<c:comp name="VEVENT"/></c:supported-calendar-component-set>'
)
TASKS_PROPS = (
    "<d:resourcetype><d:collection/><c:calendar/></d:resourcetype><c:supported-calendar-component-set>"
    '<c:comp name="VTODO"/></c:supported-calendar-component-set>'
)


class Handler(http.server.BaseHTTPRequestHandler):
    server: Server
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n).decode() if n else ""

    def send(self, code, text="", headers=()):
        data = text if isinstance(text, bytes) else text.encode()
        self.send_response(code)
        for k, v in headers:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def moved(self):
        if not self.path.startswith(OLD):
            return False
        self.body()
        location = self.server.moved_to + CAL + self.path[len(OLD) :]
        self.send(308, headers=[("Location", location)])
        return True

    def allowed(self):
        self.server.asked.append(self.path)
        self.server.authorizations.append(self.headers.get("Authorization"))
        if self.moved():
            return False
        bearer = self.server.bearer
        if bearer and self.headers.get("Authorization") != "Bearer " + bearer:
            # a client holding a password would answer this with it
            self.body()
            self.send(401, headers=[("WWW-Authenticate", 'Basic realm="test"')])
            return False
        auth = self.server.auth
        if (
            auth
            and self.headers.get("Authorization")
            != "Basic " + b64encode(auth.encode()).decode()
        ):
            self.body()
            self.send(401, headers=[("WWW-Authenticate", 'Basic realm="test"')])
            return False
        self.server.log.append((self.command, self.path))
        return True

    def do_PROPFIND(self):
        if self.server.hold:
            self.server.hold.wait(30)
        if not self.allowed():
            return
        self.body()
        depth = self.headers.get("Depth", "0")
        if self.path == "/.well-known/caldav" and self.server.well_known:
            self.send(301, headers=[("Location", self.server.well_known_to + "/dav/")])
        elif self.path == "/dav/" and self.server.well_known or self.path == NEXTCLOUD:
            principal = "<d:current-user-principal><d:href>/dav/principal/</d:href></d:current-user-principal>"
            self.send(207, multistatus(response(self.path, principal)))
        elif self.path == "/dav/principal/" or re.fullmatch(
            r"/caldav/v2/[^/]+/user", self.path
        ):
            home = f"<c:calendar-home-set><d:href>{self.server.home_at}{HOME}</d:href></c:calendar-home-set>"
            self.send(207, multistatus(response(self.path, home)))
        elif self.path == HOME:
            body = response(HOME, "<d:resourcetype><d:collection/></d:resourcetype>")
            if depth == "1":
                body += response(self.server.calendar_href, CALENDAR_PROPS)
                body += response(TASKS, TASKS_PROPS)
            self.send(207, multistatus(body))
        elif self.path == CAL:
            self.server.depths.append(depth)
            props = CALENDAR_PROPS
            if self.server.token_prop:
                # changes with any change of the collection (RFC 6578 4)
                state = repr(sorted(self.server.items.items())).encode()
                token = "http://example.com/sync/" + sha1(state).hexdigest()
                ns = "d" if self.server.token_prop == "sync-token" else "cs"
                props += f"<{ns}:{self.server.token_prop}>{token}</{ns}:{self.server.token_prop}>"
            body = response(CAL, props)
            if depth == "1":
                if self.server.on_listing:
                    self.server.on_listing()
                for path, (etag, _) in sorted(self.server.items.items()):
                    body += response(
                        path, f"<d:resourcetype/><d:getetag>{escape(etag)}</d:getetag>"
                    )
                for href in self.server.foreign:
                    body += response(
                        href, '<d:resourcetype/><d:getetag>"x"</d:getetag>'
                    )
            self.send(207, multistatus(body))
        else:
            self.send(404)

    def do_REPORT(self):
        if not self.allowed():
            return
        if self.server.on_report:
            self.server.on_report()
        body = ""
        for href in re.findall(r"<d:href>(.*?)</d:href>", self.body()):
            path = unescape(href)
            if path in self.server.items:
                etag, text = self.server.items[path]
                props = f"<d:getetag>{escape(etag)}</d:getetag><c:calendar-data>{escape(text)}</c:calendar-data>"
                body += response(path, props)
            else:
                body += f"<d:response><d:href>{escape(path)}</d:href><d:status>HTTP/1.1 404 Not Found</d:status></d:response>"
        self.send(207, multistatus(body))

    def do_GET(self):
        if not self.allowed():
            return
        if self.path.startswith("/v1.0/") and self.server.graph:
            self.server.graph_headers.append(self.headers)
            status, reply = self.server.graph(self.path)
            if 300 <= status < 400:  # reply: where to
                self.send(status, headers=[("Location", reply)])
                return
            data, headers = (
                json.dumps(reply).encode(),
                [("Content-Type", "application/json")],
            )
            if "gzip" in self.headers.get("Accept-Encoding", ""):
                data = gzip.compress(data)
                headers.append(("Content-Encoding", "gzip"))
            self.send(status, data, headers)
            return
        feed = self.server.feed
        if self.path == "/feed.ics" and self.server.on_feed:
            self.server.on_feed()
        if self.path == "/feed.ics" and feed:
            if self.headers.get("If-None-Match") == feed[0]:
                self.send(304)
            else:
                self.send(
                    200, feed[1], [("ETag", feed[0]), ("Content-Type", "text/calendar")]
                )
        elif self.path in self.server.items:
            etag, text = self.server.items[self.path]
            self.send(200, text, [("ETag", etag)])
        else:
            self.send(404)

    def do_PUT(self):
        if not self.allowed():
            return
        text = self.body()
        if self.server.put_elsewhere and self.path.startswith(CAL):
            location = self.server.put_elsewhere + self.path[len(CAL) :]
            self.send(307, headers=[("Location", location)])
            return
        have = self.server.items.get(self.path)
        if self.server.refuse_put and self.headers.get("If-Match"):
            self.send(412)
            return
        if (self.headers.get("If-None-Match") == "*" and have) or (
            self.headers.get("If-Match")
            and (not have or have[0] != self.headers["If-Match"])
        ):
            self.send(412)
            return
        self.server.put(self.path, text)
        etag = (
            [] if self.server.untagged else [("ETag", self.server.items[self.path][0])]
        )
        self.send(204 if have else 201, headers=etag)

    def do_POST(self):
        form = dict(urllib.parse.parse_qsl(self.body()))
        if self.path != "/token" or not self.server.token:
            self.send(404)
            return
        self.server.tokens.append(form)
        status, reply = self.server.token(form)
        self.send(status, json.dumps(reply), [("Content-Type", "application/json")])

    def do_DELETE(self):
        if not self.allowed():
            return
        have = self.server.items.get(self.path)
        if not have:
            self.send(404)
        elif self.headers.get("If-Match") and have[0] != self.headers["If-Match"]:
            self.send(412)
        else:
            del self.server.items[self.path]
            self.send(204)


class Base(unittest.TestCase):
    def setUp(self):
        self.server = Server()
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.dir = Path(tempfile.mkdtemp(prefix="cc-sync-"))
        self.addCleanup(shutil.rmtree, self.dir)
        self.env = dict(
            os.environ,
            HOME=str(self.dir),
            XDG_CONFIG_HOME=str(self.dir / "config"),
            XDG_DATA_HOME=str(self.dir / "data"),
            XDG_STATE_HOME=str(self.dir / "state"),
            XDG_RUNTIME_DIR=str(self.dir / "run"),
            DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
            LC_ALL="C.UTF-8",
        )
        self.calendars = self.dir / "data" / "big-wm-clock-calendar" / "calendars"
        self.local = self.calendars / "work.ics"
        self.conflicts = (
            self.dir / "state" / "big-wm-clock-calendar" / "conflicts" / "work"
        )
        self.state = self.dir / "state" / "big-wm-clock-calendar" / "sync" / "work.ini"
        (self.dir / "config" / "big-wm").mkdir(parents=True)
        (self.dir / "run").mkdir(mode=0o700)

    def other_server(self, host="127.0.0.1"):
        other = Server(host)
        threading.Thread(target=other.serve_forever, daemon=True).start()
        self.addCleanup(other.server_close)
        self.addCleanup(other.shutdown)
        return other

    def configure(self, text):
        (self.dir / "config" / "big-wm" / "calendars.conf").write_text(
            text, encoding="utf-8"
        )

    def caldav(self, user=""):
        self.configure(
            f"[Calendar work]\nName=Work\nKind=caldav\nUrl={self.server.base}{CAL}\nUser={user}\n"
        )

    def sync(self, *args, stdin=None, ok=True, program=SYNC):
        self.server.log.clear()
        self.server.asked.clear()
        self.server.authorizations.clear()
        p = subprocess.run(
            [program, *args],
            env=self.env,
            input=stdin,
            capture_output=True,
            encoding="utf-8",
            timeout=60,
            check=False,
        )
        if ok and p.returncode != 0:
            self.fail(f"sync failed ({p.returncode}): {p.stderr} {self.server.log}")
        return p

    def due_sync(self):
        """A scheduled run, with the calendar's refresh interval passed."""
        self.set_state("Synced", 0)
        return self.sync("--due")

    def set_state(self, key, value):
        if self.state.exists():
            text = self.state.read_text(encoding="utf-8")
            text = re.sub(rf"(?m)^{key}=.*$", f"{key}={value}", text)
            self.state.write_text(text, encoding="utf-8")

    def read_local(self):
        return summaries(self.local.read_text(encoding="utf-8"))

    def edit_local(self, change):
        self.local.write_text(
            change(self.local.read_text(encoding="utf-8")), encoding="utf-8"
        )

    def on_server(self):
        return {
            p.rsplit("/", 1)[1]: next(iter(summaries(t).values()))
            for p, (_, t) in self.server.items.items()
        }

    def methods(self):
        return sorted({m for m, _ in self.server.log})


class SyncTest(Base):
    def test_old_conflicts_moved(self):
        """Guards: persisted format: changes 0.1 kept beside the calendars' directories reach the review."""
        top = self.conflicts.parent
        top.mkdir(parents=True)
        kept = calendar(event("d", "D-local")).encode()
        (top / "work-20261201-101010.ics").write_bytes(kept)
        (top / "gone-20261201-101010.ics").write_bytes(kept)
        self.caldav()
        self.sync()
        self.assertEqual((self.conflicts / "20261201-101010.ics").read_bytes(), kept)
        self.assertEqual(
            sorted(p.name for p in top.iterdir()), ["gone-20261201-101010.ics", "work"]
        )

    def test_two_way(self):
        s = self.server
        for uid, summary in (("a", "A1"), ("b", "B1"), ("d", "D1")):
            s.put(CAL + uid + ".ics", calendar(event(uid, summary)))
        self.caldav()
        self.sync()
        self.assertEqual(self.read_local(), {"a": "A1", "b": "B1", "d": "D1"})

        # nothing changed: one listing, the file left alone
        before = self.local.stat().st_mtime_ns
        self.sync()
        self.assertEqual(self.methods(), ["PROPFIND"])
        self.assertEqual(self.local.stat().st_mtime_ns, before)

        # both sides change; d on both
        s.put(CAL + "a.ics", calendar(event("a", "A2")))
        del s.items[CAL + "b.ics"]
        s.put(CAL + "d.ics", calendar(event("d", "D-server")))
        self.edit_local(
            lambda t: t.replace("SUMMARY:D1", "SUMMARY:D-local").replace(
                "END:VCALENDAR", event("c", "C1") + "END:VCALENDAR"
            )
        )
        p = self.sync()
        self.assertEqual(self.read_local(), {"a": "A2", "c": "C1", "d": "D-server"})
        self.assertEqual(
            self.on_server(), {"a.ics": "A2", "c.ics": "C1", "d.ics": "D-server"}
        )
        kept = list(self.conflicts.iterdir())
        self.assertEqual(len(kept), 1)
        self.assertEqual(
            summaries(kept[0].read_text(encoding="utf-8")), {"d": "D-local"}
        )
        self.assertIn(str(kept[0]), p.stderr)

        # deleted here
        self.edit_local(
            lambda t: re.sub(
                r"BEGIN:VEVENT\r?\nUID:a\r?\n.*?END:VEVENT\r?\n", "", t, flags=re.DOTALL
            )
        )
        self.sync()
        self.assertIn("DELETE", self.methods())
        self.assertNotIn("a.ics", self.on_server())

        # changed here, deleted on the server: sent again
        self.edit_local(lambda t: t.replace("SUMMARY:C1", "SUMMARY:C2"))
        del s.items[CAL + "c.ics"]
        self.sync()
        self.assertEqual(self.on_server(), {"c.ics": "C2", "d.ics": "D-server"})
        self.assertEqual(self.read_local(), {"c": "C2", "d": "D-server"})

    def test_unchanged_collection(self):
        """A scheduled run does not list a calendar whose token stays the same."""
        for prop in ("sync-token", "getctag"):
            with self.subTest(prop):
                s = self.server
                s.items.clear()
                s.token_prop = prop
                s.put(CAL + "a.ics", calendar(event("a", "A1")))
                s.put(CAL + "b.ics", calendar(event("b", "B1")))
                self.caldav()
                self.local.unlink(missing_ok=True)
                self.state.unlink(missing_ok=True)
                self.due_sync()
                self.assertEqual(self.read_local(), {"a": "A1", "b": "B1"})

                s.depths.clear()
                before = self.local.stat().st_mtime_ns
                self.due_sync()
                self.assertEqual(s.depths, ["0"])
                self.assertEqual(self.methods(), ["PROPFIND"])
                self.assertEqual(self.local.stat().st_mtime_ns, before)

                # asked for by the person: listed whatever the token
                s.depths.clear()
                self.sync()
                self.assertEqual(s.depths, ["1"])

                # changed on the server: a new token, the listing, the change
                s.put(CAL + "a.ics", calendar(event("a", "A2")))
                s.depths.clear()
                self.due_sync()
                self.assertEqual(s.depths, ["0", "1"])
                self.assertEqual(self.read_local(), {"a": "A2", "b": "B1"})

                # changed here under the same token: sent, then listed once
                self.edit_local(lambda t: t.replace("SUMMARY:B1", "SUMMARY:B2"))
                self.due_sync()
                self.assertIn("PUT", self.methods())
                self.assertEqual(self.on_server(), {"a.ics": "A2", "b.ics": "B2"})
                s.depths.clear()
                self.due_sync()
                self.assertEqual(s.depths, ["1"])
                s.depths.clear()
                self.due_sync()
                self.assertEqual(s.depths, ["0"])
                self.assertEqual(self.read_local(), {"a": "A2", "b": "B2"})

                # a day after the last listing, or a listing dated in the
                # future by a clock set back since: listed again
                for listed in (
                    time.time() - 24 * 60 * 60,
                    time.time() + 365 * 24 * 60 * 60,
                ):
                    self.set_state("Listed", int(listed))
                    s.depths.clear()
                    self.due_sync()
                    self.assertEqual(s.depths, ["1"])
                    s.depths.clear()
                    self.due_sync()
                    self.assertEqual(s.depths, ["0"])

    def test_token_after_unfetched_event(self):
        """Guards: persisted data: a listed event the server did not send is fetched on the next run."""
        s = self.server
        s.token_prop = "sync-token"
        s.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.caldav()
        self.due_sync()
        s.put(CAL + "b.ics", calendar(event("b", "B1")))
        kept = s.items[CAL + "b.ics"]

        def lost_once():
            del s.items[CAL + "b.ics"]
            s.on_report = None

        s.on_report = lost_once
        self.due_sync()
        s.items[CAL + "b.ics"] = kept
        self.due_sync()
        self.assertEqual(self.read_local(), {"a": "A1", "b": "B1"})

    def test_moved_collection_token(self):
        """A calendar reached through a redirection is listed without a probe first."""
        s = self.server
        s.token_prop = "sync-token"
        s.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.configure(f"[Calendar work]\nName=Work\nKind=caldav\nUrl={s.base}{OLD}\n")
        self.due_sync()
        s.depths.clear()
        self.due_sync()
        self.assertEqual(s.depths, ["1"])
        self.assertEqual(self.read_local(), {"a": "A1"})

    def test_file_lost(self):
        """Guards: persisted data: a missing local file is never read as everything deleted here."""
        for uid in "ab":
            self.server.put(CAL + uid + ".ics", calendar(event(uid, uid.upper())))
        self.caldav()
        self.sync()
        self.local.unlink()
        self.sync()
        self.assertNotIn("DELETE", self.methods())
        self.assertEqual(self.on_server(), {"a.ics": "A", "b.ics": "B"})
        self.assertEqual(self.read_local(), {"a": "A", "b": "B"})

    def test_file_lost_while_listing(self):
        """Guards: persisted data: a local file removed during a run deletes nothing on the server."""
        for uid in "ab":
            self.server.put(CAL + uid + ".ics", calendar(event(uid, uid.upper())))
        self.caldav()
        self.sync()

        def lost_once():
            self.local.unlink()
            self.server.on_listing = None

        self.server.on_listing = lost_once
        self.sync()
        self.assertNotIn("DELETE", self.methods())
        self.sync()
        self.assertEqual(self.on_server(), {"a.ics": "A", "b.ics": "B"})
        self.assertEqual(self.read_local(), {"a": "A", "b": "B"})

    def test_untagged_put(self):
        """Guards: persisted data: an edit after a PUT without an ETag is no conflict."""
        self.server.untagged = True
        self.server.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.caldav()
        self.sync()
        self.edit_local(
            lambda t: t.replace("END:VCALENDAR", event("b", "B1") + "END:VCALENDAR")
        )
        self.sync()
        self.edit_local(lambda t: t.replace("SUMMARY:B1", "SUMMARY:B2"))
        self.sync()
        self.assertEqual(self.on_server(), {"a.ics": "A1", "b.ics": "B2"})
        self.assertEqual(self.read_local(), {"a": "A1", "b": "B2"})
        self.assertFalse(self.conflicts.exists())
        # deleted here after an untagged PUT: deleted there too
        self.edit_local(
            lambda t: re.sub(
                r"BEGIN:VEVENT\r?\nUID:b\r?\n.*?END:VEVENT\r?\n", "", t, flags=re.DOTALL
            )
        )
        self.sync()
        self.assertEqual(self.on_server(), {"a.ics": "A1"})
        self.assertEqual(self.read_local(), {"a": "A1"})

    def test_outside_collection(self):
        """Guards: security refusal: hrefs outside the collection are never fetched, sent or deleted."""
        self.server.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.server.foreign = [
            "/dav/other/x.ics",
            "http://example.invalid/dav/home/cal/y.ics",
        ]
        self.caldav()
        p = self.sync()
        self.assertEqual(self.read_local(), {"a": "A1"})
        self.assertEqual(self.methods(), ["PROPFIND", "REPORT"])
        self.assertIn("/dav/other/x.ics", p.stderr)
        self.assertIn("example.invalid", p.stderr)

    def test_unreadable_event(self):
        """Guards: persisted data: an event the server sends unreadable leaves the last good copy."""
        self.server.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.caldav()
        self.sync()
        self.server.put(CAL + "a.ics", "BEGIN:VCALENDAR\r\ngarbage")
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("could not be read", p.stderr)
        self.assertEqual(self.read_local(), {"a": "A1"})
        self.assertEqual(self.methods(), ["PROPFIND", "REPORT"])
        # tried again: the fixed event comes
        self.server.put(CAL + "a.ics", calendar(event("a", "A2")))
        self.sync()
        self.assertEqual(self.read_local(), {"a": "A2"})

    def test_collection_moved(self):
        """Guards: persisted data: events of a calendar that moved are fetched, sent and kept."""
        self.server.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.configure(
            f"[Calendar work]\nName=Work\nKind=caldav\nUrl={self.server.base}{OLD}\n"
        )
        self.sync()
        self.assertEqual(self.read_local(), {"a": "A1"})
        self.edit_local(
            lambda t: t.replace("END:VCALENDAR", event("b", "B1") + "END:VCALENDAR")
        )
        self.sync()
        self.assertEqual(self.on_server(), {"a.ics": "A1", "b.ics": "B1"})
        self.sync()
        self.assertEqual(self.read_local(), {"a": "A1", "b": "B1"})

    def test_collection_moved_elsewhere(self):
        """Guards: security refusal: a calendar moved to another server gets no writes there."""
        self.server.moved_to = f"http://localhost:{self.server.server_address[1]}"
        self.configure(
            f"[Calendar work]\nName=Work\nKind=caldav\nUrl={self.server.base}{OLD}\n"
        )
        self.local.parent.mkdir(parents=True)
        self.local.write_text(calendar(event("b", "B1")), encoding="utf-8")
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("localhost", p.stderr)
        self.assertEqual(self.methods(), ["PROPFIND"])

    def test_put_refused(self):
        """Guards: persisted data: an edit the server keeps refusing ends as a conflict copy."""
        self.server.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.caldav()
        self.sync()
        self.server.refuse_put = True
        self.edit_local(lambda t: t.replace("SUMMARY:A1", "SUMMARY:A2"))
        self.sync()
        self.sync()
        self.assertEqual(self.read_local(), {"a": "A1"})
        (copy,) = self.conflicts.iterdir()
        self.assertEqual(summaries(copy.read_text(encoding="utf-8")), {"a": "A2"})

    def test_put_redirected_elsewhere(self):
        """Guards: security refusal: a PUT is never sent on to another server."""
        self.server.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.caldav()
        self.sync()
        port = self.server.server_address[1]
        self.server.put_elsewhere = f"http://localhost:{port}/elsewhere/"
        self.edit_local(lambda t: t.replace("SUMMARY:A1", "SUMMARY:A2"))
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("307", p.stderr)
        self.assertNotIn(
            "PUT", [m for m, path in self.server.log if path.startswith("/elsewhere/")]
        )
        self.assertEqual(self.on_server(), {"a.ics": "A1"})

    def test_damaged_lines(self):
        """Guards: persisted data: an event with lines libical cannot read is never sent back stripped."""
        text = calendar(event("a", "A1")).replace(
            "SUMMARY:A1", "SUMMARY:A1\r\nCREATED:garbage"
        )
        self.server.put(CAL + "a.ics", text)
        self.caldav()
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("could not be read", p.stderr)
        self.assertEqual(self.methods(), ["PROPFIND", "REPORT"])
        self.assertEqual(self.server.items[CAL + "a.ics"][1], text)
        # a failed run is due again
        self.assertNotIn("Synced", self.state.read_text(encoding="utf-8"))

    def test_empty_values(self):
        """Guards: regression: an event with an empty value another client wrote is synced."""
        text = calendar(event("a", "A1")).replace(
            "SUMMARY:A1", "SUMMARY:A1\r\nLOCATION:\r\nX-OTHER:"
        )
        self.server.put(CAL + "a.ics", text)
        self.caldav()
        self.sync()
        self.assertEqual(self.read_local(), {"a": "A1"})
        self.assertIn("X-OTHER:", self.local.read_text(encoding="utf-8"))

    def test_deleted_during_sync(self):
        """Guards: persisted data: a calendar deleted while a run has it does not come back."""
        self.server.put(CAL + "a.ics", calendar(event("a", "A1")))
        self.caldav()
        self.server.on_report = lambda: self.configure("")
        self.sync()
        self.assertFalse(self.local.exists())
        self.assertFalse(self.state.exists())

    def test_discovery(self):
        self.server.auth = "ana:secret"
        p = self.sync(
            "--discover", self.server.base + "/", "--user", "ana", stdin="secret\n"
        )
        self.assertEqual(p.stdout, f"{self.server.base}{CAL}\tWork\t#FF0000\n")
        self.assertIn(("PROPFIND", "/.well-known/caldav"), self.server.log)
        p = self.sync(
            "--discover",
            self.server.base + "/",
            "--user",
            "ana",
            stdin="wrong\n",
            ok=False,
        )
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        # a refused password ends the search: the error is the server's answer
        self.assertEqual(set(self.server.asked), {"/"})
        self.assertIn("401", p.stderr)

    def test_discovery_nextcloud_subdirectory(self):
        self.server.auth = "ana:secret"
        self.server.well_known = False
        p = self.sync(
            "--discover", self.server.base + "/cloud", "--user", "ana", stdin="secret\n"
        )
        self.assertEqual(p.stdout, f"{self.server.base}{CAL}\tWork\t#FF0000\n")
        self.assertIn(("PROPFIND", NEXTCLOUD), self.server.log)

    def calendar_home_on(self, host):
        """Discovery where the account's server places the home on another one, as iCloud does."""
        other = self.other_server(host)
        other.auth = self.server.auth = "ana:secret"
        self.server.home_at = other.base
        p = self.sync(
            "--discover",
            self.server.base + "/",
            "--user",
            "ana",
            stdin="secret\n",
            ok=False,
        )
        return other, p

    def test_discovery_home_elsewhere(self):
        other, p = self.calendar_home_on("127.0.0.1")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout, f"{other.base}{CAL}\tWork\t#FF0000\n")
        self.assertIn(("PROPFIND", HOME), other.log)

    def test_discovery_home_elsewhere_plain(self):
        """Guards: security refusal: the password follows a home on another server only privately."""
        other, p = self.calendar_home_on("127.0.0.2")
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertEqual(other.log, [])

    def test_discovery_home_named_elsewhere(self):
        """Guards: security refusal: only the account's own server moves it to another one."""
        other = self.other_server()
        self.server.auth = "ana:secret"
        self.server.well_known_to = other.base
        p = self.sync(
            "--discover",
            self.server.base + "/",
            "--user",
            "ana",
            stdin="secret\n",
            ok=False,
        )
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertIn(("PROPFIND", HOME), other.log)

    def test_discovery_other_server(self):
        """Guards: security refusal: the password never follows a calendar the home lists on another server."""
        self.server.auth = "ana:secret"
        port = self.server.server_address[1]
        self.server.calendar_href = f"http://localhost:{port}{CAL}"
        p = self.sync(
            "--discover",
            self.server.base + "/",
            "--user",
            "ana",
            stdin="secret\n",
            ok=False,
        )
        self.assertEqual(p.returncode, 1)
        self.assertEqual(p.stdout, "")
        self.assertIn("another server", p.stderr)


class Proxy(http.server.ThreadingHTTPServer):
    """A proxy that asks every request for a password and keeps what it gets."""

    def __init__(self):
        super().__init__(("127.0.0.1", 0), ProxyHandler)
        self.got = []  # Proxy-Authorization of each request, or None


class ProxyHandler(http.server.BaseHTTPRequestHandler):
    server: Proxy
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def handle_one_request(self):
        self.raw_requestline = self.rfile.readline(65537)
        if not self.raw_requestline or not self.parse_request():
            self.close_connection = True
            return
        self.server.got.append(self.headers.get("Proxy-Authorization"))
        n = int(self.headers.get("Content-Length") or 0)
        self.rfile.read(n)
        self.send_response(407)
        self.send_header("Proxy-Authenticate", 'Basic realm="proxy"')
        self.send_header("Content-Length", "0")
        self.end_headers()


def stop(process):
    process.terminate()
    process.wait(timeout=10)


@unittest.skipUnless(
    shutil.which("gnome-keyring-daemon") and shutil.which("dbus-daemon"),
    "no gnome-keyring",
)
class KeyringBase(Base):
    """Runs gnome-keyring in a private D-Bus session."""

    def setUp(self):
        super().setUp()
        # no service directories: the bus must not start a keyring of its own,
        # which would ask for a password on a display the test lacks
        config = self.dir / "bus.conf"
        config.write_text(
            "<busconfig><type>session</type><listen>unix:dir="
            + str(self.dir)
            + "</listen>"
            "<auth>EXTERNAL</auth><policy context='default'><allow send_destination='*' eavesdrop='true'/>"
            "<allow eavesdrop='true'/><allow own='*'/></policy></busconfig>",
            encoding="utf-8",
        )
        bus = subprocess.Popen(
            [
                "dbus-daemon",
                "--config-file=" + str(config),
                "--nofork",
                "--print-address=1",
            ],
            stdout=subprocess.PIPE,
            encoding="utf-8",
            env=self.env,
        )
        self.addCleanup(stop, bus)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = bus.stdout.readline().strip()
        # its own control directory, never the session's; the password
        # creates the login keyring without a prompt
        keyring = subprocess.Popen(
            [
                "gnome-keyring-daemon",
                "--foreground",
                "--unlock",
                "--components=secrets",
                "--control-directory=" + self.env["XDG_RUNTIME_DIR"],
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=self.env,
        )
        keyring.stdin.write(b"test")
        keyring.stdin.close()
        self.addCleanup(stop, keyring)
        owner = [
            "dbus-send", "--print-reply=literal", "--dest=org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus.NameHasOwner", "string:org.freedesktop.secrets",
        ]  # fmt: skip
        deadline = time.monotonic() + 10
        while (
            "true"
            not in subprocess.run(
                owner, check=False, env=self.env, capture_output=True, encoding="utf-8"
            ).stdout
        ):
            if time.monotonic() > deadline:
                self.fail("the test keyring did not take org.freedesktop.secrets")
            time.sleep(0.05)

    SCHEMA = (
        "import sys, gi\n"
        "gi.require_version('Secret', '1')\n"
        "from gi.repository import Secret\n"
        "s = Secret.Schema.new('io.github.big_windowmaker.ClockCalendar', Secret.SchemaFlags.NONE,\n"
        "    {k: Secret.SchemaAttributeType.STRING for k in ('kind', 'server', 'user', 'calendar')})\n"
    )

    def store(self, secret, **attributes):
        code = self.SCHEMA + (
            "a = dict(arg.split('=', 1) for arg in sys.argv[2:])\n"
            "assert Secret.password_store_sync(s, a, Secret.COLLECTION_DEFAULT, 'test', sys.argv[1], None)\n"
        )
        args = [f"{k}={v}" for k, v in attributes.items()]
        subprocess.run(
            [sys.executable, "-I", "-c", code, secret, *args],
            env=self.env,
            check=True,
            timeout=30,
        )

    def lookup(self, **attributes):
        code = self.SCHEMA + (
            "a = dict(arg.split('=', 1) for arg in sys.argv[1:])\n"
            "print(Secret.password_lookup_sync(s, a, None) or '', end='')\n"
        )
        args = [f"{k}={v}" for k, v in attributes.items()]
        return subprocess.run(
            [sys.executable, "-I", "-c", code, *args],
            env=self.env,
            check=True,
            timeout=30,
            capture_output=True,
            encoding="utf-8",
        ).stdout


class KeyringTest(KeyringBase):
    """Passwords and subscription addresses come from the keyring."""

    def test_password(self):
        self.server.auth = "ana:secret"
        self.server.put(CAL + "a.ics", calendar(event("a", "A")))
        self.caldav(user="ana")
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("ana", p.stderr)
        self.store("secret", kind="caldav", server=self.server.base, user="ana")
        self.sync()
        self.assertEqual(self.read_local(), {"a": "A"})

    def test_proxy_gets_no_password(self):
        """Guards: security refusal: the account's password never goes to a proxy that asks for one."""
        proxy = Proxy()
        threading.Thread(target=proxy.serve_forever, daemon=True).start()
        self.addCleanup(proxy.server_close)
        self.addCleanup(proxy.shutdown)
        address = f"http://127.0.0.1:{proxy.server_address[1]}"
        self.env.update(http_proxy=address, https_proxy=address, no_proxy="")
        self.server.auth = "ana:secret"
        self.caldav(user="ana")
        self.store("secret", kind="caldav", server=self.server.base, user="ana")
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertTrue(proxy.got, "the sync did not go through the proxy")
        self.assertEqual(set(proxy.got), {None})

    def test_subscription(self):
        self.server.feed = ('"f1"', calendar(event("h", "Holiday", "20261225")))
        self.configure(
            "[Calendar feed]\nName=Holidays\nKind=subscription\nUrl=127.0.0.1\n"
        )
        self.store(self.server.base + "/feed.ics", kind="subscription", calendar="feed")
        self.sync()
        feed = self.calendars / "feed.ics"
        self.assertEqual(summaries(feed.read_text(encoding="utf-8")), {"h": "Holiday"})
        before = feed.stat().st_mtime_ns
        self.sync()
        self.assertEqual(feed.stat().st_mtime_ns, before)
        self.server.feed = ('"f2"', "this is not iCalendar")
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertEqual(summaries(feed.read_text(encoding="utf-8")), {"h": "Holiday"})

    def test_subscription_deleted_during_sync(self):
        """Guards: regression: a subscription deleted while its feed downloads ends the run."""
        self.server.feed = ('"f1"', calendar(event("h", "Holiday", "20261225")))
        self.configure(
            "[Calendar feed]\nName=Holidays\nKind=subscription\nUrl=127.0.0.1\n"
        )
        self.store(self.server.base + "/feed.ics", kind="subscription", calendar="feed")
        self.server.on_feed = lambda: self.configure("")
        self.sync()
        self.assertFalse((self.calendars / "feed.ics").exists())
        self.assertFalse(
            (
                self.dir / "state" / "big-wm-clock-calendar" / "sync" / "feed.ini"
            ).exists()
        )

    def test_subscription_address_hidden(self):
        """Guards: security refusal: a subscription's address, often a token, stays out of messages."""
        self.configure(
            "[Calendar feed]\nName=Holidays\nKind=subscription\nUrl=127.0.0.1\n"
        )
        self.store(
            self.server.base + "/private-TOKEN123/feed.ics",
            kind="subscription",
            calendar="feed",
        )
        p = self.sync(ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("404", p.stderr)
        state = self.dir / "state" / "big-wm-clock-calendar" / "sync" / "feed.ini"
        for text in (p.stderr, state.read_text(encoding="utf-8")):
            self.assertNotIn("TOKEN123", text)


def b64url(data):
    return urlsafe_b64encode(data).rstrip(b"=").decode()


def id_token(**claims):
    """An ID token as a token endpoint returns it; nothing here checks its signature."""
    parts = ({"alg": "RS256"}, claims)
    return ".".join(b64url(json.dumps(p).encode()) for p in parts) + ".c2ln"


STATE = object()  # stands for the sign-in's own state in a return
EMAIL = "ana@gmail.com"
CLIENT = "test-client"
SECRET = "test-secret"  # set here: a packager's build has its own
CALENDAR_SCOPE = "https://www.googleapis.com/auth/calendar"


class GoogleTest(KeyringBase):
    """Signing in to Google and syncing with an access token (RFC 6749, 7636, 8252)."""

    def setUp(self):
        super().setUp()
        base = self.server.base
        self.env.update(
            CC_GOOGLE_CLIENT_ID=CLIENT,
            CC_GOOGLE_CLIENT_SECRET=SECRET,
            CC_GOOGLE_ACCOUNTS=base + "/auth",
            CC_GOOGLE_TOKEN=base + "/token",
            CC_GOOGLE_CALDAV=base,
        )
        self.server.token = self.token
        self.consent = {}  # the consent page's query
        self.claims = {
            "iss": "https://accounts.google.com",
            "aud": CLIENT,
            "email": EMAIL,
        }
        self.scope = (
            f"openid {CALENDAR_SCOPE} https://www.googleapis.com/auth/userinfo.email"
        )
        self.refresh = "RT1"  # the refresh token the endpoint accepts

    def token(self, form):
        granted = {"token_type": "Bearer", "expires_in": 3599, "scope": self.scope}
        if form.get("grant_type") == "authorization_code":
            verifier = form.get("code_verifier", "")
            if (
                form.get("code") == "the-code"
                and form.get("client_id") == CLIENT
                and form.get("client_secret") == SECRET
                and form.get("redirect_uri") == self.consent.get("redirect_uri")
                and b64url(sha256(verifier.encode()).digest())
                == self.consent.get("code_challenge")
            ):
                granted.update(
                    access_token="AT1",
                    refresh_token="RT1",
                    id_token=id_token(**self.claims),
                )
                return 200, granted
        elif (
            form.get("grant_type") == "refresh_token"
            and form.get("refresh_token") == self.refresh
        ):
            return 200, dict(granted, access_token="AT2")
        return 400, {
            "error": "invalid_grant",
            "error_description": "Token has been expired or revoked.",
        }

    def sign_in(self, *returns):
        """Runs --google and plays the browser coming back with each query (STATE: the
        sign-in's own state); the exit status, output, errors and each return's status."""
        p = subprocess.Popen(
            [SYNC_OAUTH, "--google"],
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            encoding="utf-8",
        )
        self.addCleanup(lambda: p.poll() is None and p.kill())
        url = p.stdout.readline().strip()
        self.assertTrue(url.startswith(self.server.base + "/auth?"), url)
        self.consent = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(url).query))
        statuses = []
        for query in returns:
            query = {
                k: self.consent["state"] if v is STATE else v for k, v in query.items()
            }
            address = (
                self.consent["redirect_uri"] + "/?" + urllib.parse.urlencode(query)
            )
            try:
                with urllib.request.urlopen(address, timeout=30) as reply:
                    statuses.append(reply.status)
            except urllib.error.HTTPError as refused:
                statuses.append(refused.code)
                refused.close()
        out, err = p.communicate(timeout=60)
        return p.returncode, out.splitlines(), err, statuses

    def stored(self):
        return self.lookup(kind="caldav", server=self.server.base, user=EMAIL)

    def test_sign_in_and_sync(self):
        self.server.bearer = "AT1"
        status, out, err, statuses = self.sign_in(
            {
                "state": "forged",
                "code": "stolen",
            },  # another page's return: refused, the sign-in goes on
            {"state": STATE, "code": "the-code"},
        )
        self.assertEqual((status, statuses), (0, [400, 200]), err)
        self.assertEqual(self.consent["client_id"], CLIENT)
        self.assertEqual(self.consent["response_type"], "code")
        self.assertEqual(self.consent["code_challenge_method"], "S256")
        self.assertIn(CALENDAR_SCOPE, self.consent["scope"].split())
        self.assertRegex(self.consent["redirect_uri"], r"^http://127\.0\.0\.1:\d+$")
        self.assertEqual(
            out,
            [
                f"{self.server.base}\t{EMAIL}\t{EMAIL}",
                f"{self.server.base}{CAL}\tWork\t#FF0000",
            ],
        )
        self.assertIn(("PROPFIND", "/caldav/v2/ana%40gmail.com/user"), self.server.log)
        self.assertEqual(
            [t["grant_type"] for t in self.server.tokens], ["authorization_code"]
        )
        self.assertEqual(self.stored(), "RT1")

        self.server.bearer = "AT2"
        self.server.put(CAL + "a.ics", calendar(event("a", "A")))
        self.caldav(user=EMAIL)
        self.sync(program=SYNC_OAUTH)
        self.assertEqual(self.read_local(), {"a": "A"})
        self.assertEqual(
            self.server.tokens[-1],
            {
                "client_id": CLIENT,
                "client_secret": SECRET,
                "grant_type": "refresh_token",
                "refresh_token": "RT1",
            },
        )
        self.assertNotIn("RT1", str(self.server.authorizations))

    def test_account_named_before_search(self):
        """Guards: security refusal: the account is named before its calendars are searched, so a dialog
        closed during the search still forgets the stored token."""
        self.server.hold = threading.Event()
        self.addCleanup(self.server.hold.set)
        p = subprocess.Popen(
            [SYNC_OAUTH, "--google"],
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            encoding="utf-8",
        )
        self.addCleanup(lambda: p.poll() is None and p.kill())
        url = p.stdout.readline().strip()
        consent = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(url).query))
        self.consent = consent
        query = urllib.parse.urlencode({"state": consent["state"], "code": "the-code"})
        with urllib.request.urlopen(consent["redirect_uri"] + "/?" + query, timeout=30):
            pass
        ready, _, _ = select.select([p.stdout], [], [], 30)
        self.assertTrue(ready, "the account line waits for the search")
        self.assertEqual(p.stdout.readline(), f"{self.server.base}\t{EMAIL}\t{EMAIL}\n")
        self.server.hold.set()
        p.communicate(timeout=60)

    def test_sign_in_canceled(self):
        status, out, err, statuses = self.sign_in(
            {"state": STATE, "error": "access_denied"}
        )
        self.assertEqual((status, statuses, out), (1, [400], []))
        self.assertIn("canceled", err)
        self.assertEqual(self.server.tokens, [])
        self.assertEqual(self.stored(), "")

    def test_sign_in_reply_refused(self):
        """Guards: security refusal: a reply for another app or without the calendars stores nothing."""
        changes = {
            "another app": ("claims", "aud", "other-client"),
            "another issuer": ("claims", "iss", "https://accounts.example.com"),
            "no address": ("claims", "email", ""),
            "calendars not allowed": ("scope", None, "openid email"),
        }
        for name, (what, key, value) in changes.items():
            with self.subTest(name):
                self.claims = {
                    "iss": "https://accounts.google.com",
                    "aud": CLIENT,
                    "email": EMAIL,
                }
                self.scope = f"openid {CALENDAR_SCOPE}"
                if what == "claims":
                    self.claims[key] = value
                else:
                    self.scope = value
                status, out, err, _ = self.sign_in({"state": STATE, "code": "the-code"})
                self.assertEqual((status, out), (1, []), err)
                self.assertEqual(self.stored(), "")

    def test_sign_in_strays(self):
        """Guards: security refusal: returns with another state cannot keep the listener open."""
        status, out, _, statuses = self.sign_in(
            *[{"state": "forged", "code": "x"}] * 10
        )
        self.assertEqual((status, statuses, out), (1, [400] * 10, []))
        self.assertEqual(self.server.tokens, [])

    def test_refresh_refused(self):
        self.store("RT-old", kind="caldav", server=self.server.base, user=EMAIL)
        self.caldav(user=EMAIL)
        p = self.sync(program=SYNC_OAUTH, ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("sign in again", p.stderr)
        self.assertEqual(self.server.log, [])
        self.assertIn("sign in again", self.state.read_text(encoding="utf-8"))

    def test_bearer_stays_home(self):
        """Guards: security refusal: the access token never follows a redirection to another server."""
        other = self.other_server()
        self.store("RT1", kind="caldav", server=self.server.base, user=EMAIL)
        self.server.moved_to = other.base
        self.configure(
            f"[Calendar work]\nName=Work\nKind=caldav\nUrl={self.server.base}{OLD}\nUser={EMAIL}\n"
        )
        p = self.sync(program=SYNC_OAUTH, ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertTrue(other.authorizations, "the redirection was not followed")
        self.assertEqual(set(other.authorizations), {None})

    def test_refresh_token_never_a_password(self):
        """Guards: security refusal: a server asking for a password never gets the refresh token."""
        self.server.bearer = "another token"
        self.store("RT1", kind="caldav", server=self.server.base, user=EMAIL)
        self.caldav(user=EMAIL)
        p = self.sync(program=SYNC_OAUTH, ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("401", p.stderr)
        self.assertEqual(set(self.server.authorizations), {"Bearer AT2"})


MS_CLIENT = "ms-test-client"
MS_USER = "ana@outlook.com"
# the ID token's object id: the keyring user
MS_OID = "00000000-0000-0000-66f3-3332eca7ea81"
WORK_OID = "5b1c3a52-7e0e-4bd4-9f43-1c2f0b6c8a10"
# the subject differs per client ID, so it never keys the account
MS_SUBJECT = "AAAAAAAAAAAAAAAAAAAAAIkzqFVrSaSaFHy782bbtaQ"
MS_ISSUER = (
    "https://login.microsoftonline.com/9188040d-6c67-4c5b-b112-36a304b66dad/v2.0"
)
MS_CALENDAR_ID = "AAMk+id/1="  # Graph ids are base64: escaped in the address
MS_CALENDAR = "/v1.0/me/calendars/AAMk%2Bid%2F1%3D"


def graph_event(id, start, end, all_day=False, **fields):
    """An occurrence of a calendar view as Graph lists it, in UTC."""
    return {
        "id": id,
        "start": {"dateTime": start + ".0000000", "timeZone": "UTC"},
        "end": {"dateTime": end + ".0000000", "timeZone": "UTC"},
        "isAllDay": all_day,
        "isCancelled": False,
        **fields,
    }


def vevents(text):
    """UID → the lines of its VEVENT, unfolded (RFC 5545 3.1)."""
    text = re.sub(r"\r\n[ \t]", "", text)
    out = {}
    for block in re.findall(r"BEGIN:VEVENT\r\n(.*?)END:VEVENT", text, re.DOTALL):
        lines = block.split("\r\n")
        uid = next(line[4:] for line in lines if line.startswith("UID:"))
        out[uid] = [line for line in lines if line and not line.startswith("UID:")]
    return out


class MicrosoftTest(KeyringBase):
    """Signing in to Microsoft and reading its calendars from Microsoft Graph."""

    def setUp(self):
        super().setUp()
        base = self.server.base
        self.env.update(
            CC_MICROSOFT_CLIENT_ID=MS_CLIENT,
            CC_MICROSOFT_AUTHORIZE=base + "/ms/authorize",
            CC_MICROSOFT_TOKEN=base + "/token",
            CC_MICROSOFT_GRAPH=base,
            TZ="Pacific/Auckland",
        )
        self.server.token = self.token
        self.server.graph = self.graph
        self.consent = {}
        self.claims = {
            "iss": MS_ISSUER,
            "aud": MS_CLIENT,
            "preferred_username": MS_USER,
            "oid": MS_OID,
            "sub": MS_SUBJECT,
        }
        # as Microsoft documents it: URL-encoded
        self.scope = "https%3A%2F%2Fgraph.microsoft.com%2FCalendars.Read%20https%3A%2F%2Fgraph.microsoft.com%2FUser.Read"
        self.issued = "RT1"  # the refresh token a sign-in gets
        self.refresh = "RT1"  # the refresh token the endpoint accepts
        self.rotated = "RT2"  # the one a refresh replaces it with
        self.pages = [[]]  # the calendar view's pages of events
        self.view_status = 200

    def token(self, form):
        granted = {"token_type": "Bearer", "expires_in": 3599, "scope": self.scope}
        if form.get("grant_type") == "authorization_code":
            verifier = form.get("code_verifier", "")
            if (
                form.get("code") == "the-code"
                and form.get("client_id") == MS_CLIENT
                and "client_secret" not in form
                and form.get("redirect_uri") == self.consent.get("redirect_uri")
                and b64url(sha256(verifier.encode()).digest())
                == self.consent.get("code_challenge")
            ):
                return 200, dict(
                    granted,
                    access_token="AT1",
                    refresh_token=self.issued,
                    id_token=id_token(**self.claims),
                )
        elif (
            form.get("grant_type") == "refresh_token"
            and form.get("refresh_token") == self.refresh
        ):
            return 200, dict(granted, access_token="AT2", refresh_token=self.rotated)
        return 400, {
            "error": "invalid_grant",
            "error_description": "AADSTS700082: The refresh token has expired.",
        }

    def graph(self, path):
        url = urllib.parse.urlsplit(path)
        query = dict(urllib.parse.parse_qsl(url.query))
        if url.path == "/v1.0/me/calendars":
            return 200, {
                "value": [
                    {"id": MS_CALENDAR_ID, "name": "Calendar", "hexColor": "#FF8C00"},
                    {"id": "cal2", "name": "Tab\tName", "hexColor": ""},
                    {"name": "no id"},
                    {"id": "boss", "name": "Shared", "isSharedWithMe": True},
                ]
            }
        if url.path == MS_CALENDAR + "/calendarView":
            if self.view_status != 200:
                return self.view_status, {"error": {"code": "TooManyRequests"}}
            page = int(query.get("$skiptoken", "0"))
            reply = {"value": self.pages[page]}
            if page + 1 < len(self.pages):
                reply["@odata.nextLink"] = (
                    f"{self.server.base}{MS_CALENDAR}/calendarView?$skiptoken={page + 1}"
                )
            return 200, reply
        return 404, {"error": {"code": "ErrorItemNotFound"}}

    def sign_in(self, *returns, host="127.0.0.1"):
        """Runs --microsoft and plays the browser coming back with each query (STATE: the
        sign-in's own state) at host; the exit status, output, errors and each return's status."""
        p = subprocess.Popen(
            [SYNC_OAUTH, "--microsoft"],
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            encoding="utf-8",
        )
        self.addCleanup(lambda: p.poll() is None and p.kill())
        url = p.stdout.readline().strip()
        self.assertTrue(url.startswith(self.server.base + "/ms/authorize?"), url)
        self.consent = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(url).query))
        port = urllib.parse.urlsplit(self.consent["redirect_uri"]).port
        statuses = []
        for query in returns:
            query = {
                k: self.consent["state"] if v is STATE else v for k, v in query.items()
            }
            try:
                with urllib.request.urlopen(
                    f"http://{host}:{port}/?" + urllib.parse.urlencode(query),
                    timeout=30,
                ) as reply:
                    statuses.append(reply.status)
            except urllib.error.HTTPError as refused:
                statuses.append(refused.code)
                refused.close()
        out, err = p.communicate(timeout=60)
        return p.returncode, out.splitlines(), err, statuses

    def stored(self):
        return self.lookup(kind="caldav", server=self.server.base, user=MS_OID)

    def microsoft(self):
        self.configure(
            f"[Calendar work]\nName=Work\nKind=microsoft\nUrl={self.server.base}{MS_CALENDAR}\n"
            f"User={MS_OID}\nAccountName={MS_USER}\n"
        )

    def test_sign_in_lists_calendars(self):
        self.server.bearer = "AT1"
        self.scope = "openid+profile+offline_access+https%3A%2F%2Fgraph.microsoft.com%2FCalendars.Read"
        status, out, err, statuses = self.sign_in(
            {
                "state": "forged",
                "code": "stolen",
            },  # over IPv6: the redirect names localhost
            {"state": STATE, "code": "the-code"},
            host="[::1]",
        )
        self.assertEqual((status, statuses), (0, [400, 200]), err)
        self.assertEqual(self.consent["client_id"], MS_CLIENT)
        self.assertEqual(self.consent["code_challenge_method"], "S256")
        self.assertEqual(self.consent["prompt"], "select_account")
        self.assertRegex(self.consent["redirect_uri"], r"^http://localhost:\d+$")
        scopes = self.consent["scope"].split()
        for scope in (
            "openid",
            "offline_access",
            "https://graph.microsoft.com/Calendars.Read",
        ):
            self.assertIn(scope, scopes)
        base = self.server.base
        self.assertEqual(
            out,
            [
                f"{base}\t{MS_OID}\t{MS_USER}",
                f"{base}{MS_CALENDAR}\tCalendar\t#FF8C00",
                f"{base}/v1.0/me/calendars/cal2\tTab Name\t",
            ],
        )
        self.assertEqual(self.stored(), "RT1")

    def test_accounts_sharing_a_name(self):
        """Guards: persisted data: a personal and a work account with one address keep their own
        sign-ins."""
        self.server.bearer = "AT1"
        first = self.sign_in({"state": STATE, "code": "the-code"})
        self.claims["oid"], self.issued = WORK_OID, "RT-work"
        second = self.sign_in({"state": STATE, "code": "the-code"})
        self.assertEqual((first[0], second[0]), (0, 0), second[2])
        self.assertEqual(second[1][0], f"{self.server.base}\t{WORK_OID}\t{MS_USER}")
        self.assertEqual(self.stored(), "RT1")
        self.assertEqual(
            self.lookup(kind="caldav", server=self.server.base, user=WORK_OID),
            "RT-work",
        )

    def test_sign_in_reply_refused(self):
        """Guards: security refusal: a reply for another app, from another issuer, without an account
        name or without the calendars stores nothing."""
        changes = {
            "another app": ("aud", "other-client"),
            "another issuer": ("iss", "https://login.example.com/9188040d/v2.0"),
            "an issuer with a path": (
                "iss",
                "https://login.microsoftonline.com/a/b/v2.0",
            ),
            "no account name": ("preferred_username", ""),
            "no account id": ("oid", ""),
            "a name breaking the output": ("preferred_username", "ana\tevil"),
            "calendars not allowed": ("scope", "openid profile offline_access"),
        }
        for name, (key, value) in changes.items():
            with self.subTest(name):
                self.claims = {
                    "iss": MS_ISSUER,
                    "aud": MS_CLIENT,
                    "preferred_username": MS_USER,
                    "oid": MS_OID,
                    "sub": MS_SUBJECT,
                }
                self.scope = "Calendars.Read"
                if key == "scope":
                    self.scope = value
                else:
                    self.claims[key] = value
                status, out, err, _ = self.sign_in({"state": STATE, "code": "the-code"})
                self.assertEqual((status, out), (1, []), err)
                self.assertEqual(self.stored(), "")

    def test_events_read(self):
        self.store("RT1", kind="caldav", server=self.server.base, user=MS_OID)
        self.server.bearer = "AT2"
        self.microsoft()
        self.pages = [
            [
                graph_event(
                    "e1", "2026-12-15T13:00:00", "2026-12-15T13:30:00",
                    subject="Standup", body={"contentType": "text", "content": "Notes\r\nline 2\r\n"},
                    location={"displayName": "Room 1"}, onlineMeeting={"joinUrl": "https://teams.example/l/1"},
                    isReminderOn=True, reminderMinutesBeforeStart=15, lastModifiedDateTime="2026-12-01T10:00:00Z",
                ),
                # midnight UTC, as Graph documents an all-day event
                graph_event("e2", "2026-12-24T00:00:00", "2026-12-26T00:00:00", True, subject="Holidays"),
                # midnight in Auckland (UTC+13), this computer's zone
                graph_event("e3", "2026-12-09T11:00:00", "2026-12-10T11:00:00", True, subject="Here"),
                # midnight in Tokyo (UTC+9): the nearest midnight
                graph_event("e4", "2026-12-30T15:00:00", "2026-12-31T15:00:00", True, subject="Tokyo"),
                # midnight in Tonga (UTC+13) while Auckland is at UTC+12: 13 hours ahead
                graph_event("e6", "2026-07-09T11:00:00", "2026-07-10T11:00:00", True, subject="Tonga"),
                graph_event("e5", "2026-12-16T13:00:00", "2026-12-16T14:00:00", subject="Off", isCancelled=True),
            ],
            [graph_event("e0", "2026-12-14T09:00:00", "2026-12-14T10:00:00", subject="Second page")],
        ]  # fmt: skip
        self.sync(program=SYNC_OAUTH)
        events = vevents(self.local.read_bytes().decode())
        # in id order
        self.assertEqual(list(events), ["e0", "e1", "e2", "e3", "e4", "e6"])
        self.assertEqual(
            events["e1"],
            [
                "DTSTAMP:20261201T100000Z",
                "DTSTART:20261215T130000Z",
                "DTEND:20261215T133000Z",
                "SUMMARY:Standup",
                "LOCATION:Room 1",
                "URL:https://teams.example/l/1",
                "DESCRIPTION:Notes\\nline 2",
                "BEGIN:VALARM",
                "ACTION:DISPLAY",
                "TRIGGER:-PT900S",
                "DESCRIPTION:Standup",
                "END:VALARM",
            ],
        )
        days = {
            uid: [line for line in lines if line.startswith("DT")]
            for uid, lines in events.items()
        }
        # without lastModifiedDateTime, the start stamps the event
        self.assertEqual(
            days["e2"],
            [
                "DTSTAMP:20261224T000000Z",
                "DTSTART;VALUE=DATE:20261224",
                "DTEND;VALUE=DATE:20261226",
            ],
        )
        self.assertEqual(
            days["e3"][1:], ["DTSTART;VALUE=DATE:20261210", "DTEND;VALUE=DATE:20261211"]
        )
        self.assertEqual(
            days["e4"][1:], ["DTSTART;VALUE=DATE:20261231", "DTEND;VALUE=DATE:20270101"]
        )
        self.assertEqual(
            days["e6"][1:], ["DTSTART;VALUE=DATE:20260710", "DTEND;VALUE=DATE:20260711"]
        )

        self.assertEqual(
            self.server.tokens[-1],
            {
                "client_id": MS_CLIENT,
                "grant_type": "refresh_token",
                "refresh_token": "RT1",
            },
        )
        self.assertEqual(set(self.server.authorizations), {"Bearer AT2"})
        for headers in self.server.graph_headers:
            self.assertEqual(headers["Prefer"], 'outlook.body-content-type="text"')
            self.assertIn("gzip", headers["Accept-Encoding"])
        first = urllib.parse.urlsplit(self.server.asked[0])
        query = dict(urllib.parse.parse_qsl(first.query))
        now = time.time()
        start = time.mktime(time.strptime(query["startDateTime"], "%Y-%m-%dT%H:%M:%SZ"))
        end = time.mktime(time.strptime(query["endDateTime"], "%Y-%m-%dT%H:%M:%SZ"))
        self.assertAlmostEqual((now - start) / 86400, 365, delta=2)
        self.assertAlmostEqual((end - now) / 86400, 730, delta=2)
        self.assertIn("isAllDay", query["$select"].split(","))

        # the rotated refresh token replaces the stored one; the same listing leaves the file
        self.assertEqual(self.stored(), "RT2")
        self.refresh, self.rotated = "RT2", "RT2"
        inode = self.local.stat().st_ino
        self.sync(program=SYNC_OAUTH)
        self.assertEqual(self.local.stat().st_ino, inode)
        self.assertEqual(self.server.tokens[-1]["refresh_token"], "RT2")

    def test_listing_refused(self):
        """A failed listing leaves the calendar as it was and names why."""
        big = {"contentType": "text", "content": "x" * (4 << 20)}
        cases = {
            "throttled": (429, [[]], "429"),
            "a time in another zone": (
                200,
                [[dict(graph_event("x", "2026-12-15T13:00:00", "2026-12-15T14:00:00"),
                       start={"dateTime": "2026-12-15T13:00:00", "timeZone": "Pacific Standard Time"})]],
                "UTC",
            ),
            "an event without an id": (200, [[{"subject": "no id"}]], "without an id"),
            # each page under the limit of one answer, all of them over it
            "pages over 128 MiB": (
                200,
                [[graph_event(f"e{i}", "2026-12-15T13:00:00", "2026-12-15T14:00:00", body=big)] for i in range(33)],
                "over 128 MiB",
            ),
        }  # fmt: skip
        for name, (status, pages, why) in cases.items():
            with self.subTest(name):
                self.local.parent.mkdir(parents=True, exist_ok=True)
                self.local.write_text(calendar(event("kept", "Kept")), encoding="utf-8")
                self.store("RT1", kind="caldav", server=self.server.base, user=MS_OID)
                self.refresh, self.rotated = "RT1", "RT1"
                self.microsoft()
                self.view_status, self.pages = status, pages
                p = self.sync(program=SYNC_OAUTH, ok=False)
                self.assertEqual(p.returncode, 1)
                self.assertIn(why, p.stderr)
                self.assertEqual(self.read_local(), {"kept": "Kept"})

    def test_refresh_refused(self):
        self.store("RT-old", kind="caldav", server=self.server.base, user=MS_OID)
        self.microsoft()
        p = self.sync(program=SYNC_OAUTH, ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("sign in again", p.stderr)
        self.assertEqual(self.server.graph_headers, [])

    def test_next_page_stays_home(self):
        """Guards: security refusal: a next page on another server is never asked for, and the
        calendar keeps its events."""
        other = self.other_server()
        other.graph = lambda path: (200, {"value": []})
        self.store("RT1", kind="caldav", server=self.server.base, user=MS_OID)
        self.microsoft()
        self.pages = [[]]
        base_graph = self.graph

        def leaking(path):
            status, reply = base_graph(path)
            if "calendarView" in path:
                reply["@odata.nextLink"] = (
                    f"{other.base}{MS_CALENDAR}/calendarView?$skiptoken=1"
                )
            return status, reply

        self.server.graph = leaking
        self.local.parent.mkdir(parents=True, exist_ok=True)
        self.local.write_text(calendar(event("kept", "Kept")), encoding="utf-8")
        p = self.sync(program=SYNC_OAUTH, ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("another server", p.stderr)
        self.assertEqual(other.authorizations, [])
        self.assertEqual(self.read_local(), {"kept": "Kept"})

    def test_listing_stays_home(self):
        """Guards: security refusal: a listing redirected to another server is not taken for the
        calendar's, and the calendar keeps its events."""
        other = self.other_server()
        other.graph = lambda path: (200, {"value": []})
        self.store("RT1", kind="caldav", server=self.server.base, user=MS_OID)
        self.microsoft()
        base_graph = self.graph
        self.server.graph = lambda path: (
            (307, other.base + path) if "calendarView" in path else base_graph(path)
        )
        self.local.parent.mkdir(parents=True, exist_ok=True)
        self.local.write_text(calendar(event("kept", "Kept")), encoding="utf-8")
        p = self.sync(program=SYNC_OAUTH, ok=False)
        self.assertEqual(p.returncode, 1)
        self.assertIn("another server", p.stderr)
        self.assertFalse(any(other.authorizations))  # followed, without the bearer
        self.assertEqual(self.read_local(), {"kept": "Kept"})


if __name__ == "__main__":
    unittest.main(verbosity=2)
