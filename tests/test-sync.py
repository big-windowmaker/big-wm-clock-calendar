#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""big-wm-calendar-sync against a small CalDAV server in this process.

The server keeps the part of RFC 4791 the sync uses: PROPFIND (discovery and
the collection's ETags), REPORT calendar-multiget, GET, and PUT and DELETE
with If-Match and If-None-Match. Changes "on the server" are made through it
the way another client would. The keyring tests run gnome-keyring in a
private D-Bus session; the others run with no session bus at all.
"""

import http.server
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from base64 import b64encode
from hashlib import sha1
from html import escape, unescape
from pathlib import Path

SYNC = sys.argv.pop(1)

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
        self.base = f"http://{host}:{self.server_address[1]}"
        self.untagged = False  # PUT answered without an ETag (RFC 4791 5.3.4)
        self.foreign = []  # hrefs the collection lists outside itself
        self.calendar_href = CAL  # the calendar as the home lists it
        self.refuse_put = False  # every PUT with If-Match answered 412
        self.put_elsewhere = None  # address a PUT is redirected to
        self.on_report = None  # called before a REPORT is answered
        self.on_feed = None  # called before the feed is answered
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
        f'xmlns:a="http://apple.com/ns/ical/">{body}</d:multistatus>'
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
        data = text.encode()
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
        if self.moved():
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
        if not self.allowed():
            return
        self.body()
        depth = self.headers.get("Depth", "0")
        if self.path == "/.well-known/caldav" and self.server.well_known:
            self.send(301, headers=[("Location", self.server.well_known_to + "/dav/")])
        elif self.path == "/dav/" and self.server.well_known or self.path == NEXTCLOUD:
            principal = "<d:current-user-principal><d:href>/dav/principal/</d:href></d:current-user-principal>"
            self.send(207, multistatus(response(self.path, principal)))
        elif self.path == "/dav/principal/":
            home = f"<c:calendar-home-set><d:href>{self.server.home_at}{HOME}</d:href></c:calendar-home-set>"
            self.send(207, multistatus(response(self.path, home)))
        elif self.path == HOME:
            body = response(HOME, "<d:resourcetype><d:collection/></d:resourcetype>")
            if depth == "1":
                body += response(self.server.calendar_href, CALENDAR_PROPS)
                body += response(TASKS, TASKS_PROPS)
            self.send(207, multistatus(body))
        elif self.path == CAL:
            body = response(CAL, CALENDAR_PROPS)
            if depth == "1":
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

    def sync(self, *args, stdin=None, ok=True):
        self.server.log.clear()
        self.server.asked.clear()
        p = subprocess.run(
            [SYNC, *args],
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
class KeyringTest(Base):
    """Passwords and subscription addresses come from the keyring."""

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

    def store(self, secret, **attributes):
        code = (
            "import sys, gi\n"
            "gi.require_version('Secret', '1')\n"
            "from gi.repository import Secret\n"
            "s = Secret.Schema.new('io.github.big_windowmaker.ClockCalendar', Secret.SchemaFlags.NONE,\n"
            "    {k: Secret.SchemaAttributeType.STRING for k in ('kind', 'server', 'user', 'calendar')})\n"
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
