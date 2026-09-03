#!/usr/bin/env python3
"""yacs-win32 -- tests/protocol_smoke.py

A stdlib-only mock YACS server plus a reference client that walks the
exact protocol sequence implemented in src/yacsapi.c and src/sio.c:

  1. GET  /                     -> extract CAPTCHA data-URI + identifier
  2. POST /auth (form)          -> handoff page with data-token
     (bad captcha -> 302 /?failed=Reason, as the real server does)
  3. Engine.IO handshake: GET /socket.io/?EIO=4&transport=polling
  4. Namespace connect: POST "40{nick,token}"
  5. Long-poll GET -> engine.io ping, "40" connect ack
  6. POST "42[\"msg_send\",...]" -> server broadcasts msg_deliver
  7. REST /channels /messages/<id> /fellows /api/me with Basic auth

Run: python3 tests/protocol_smoke.py
"""
import base64
import json
import re
import threading
import time
import urllib.request
import urllib.parse
import urllib.error
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# 1x1 transparent PNG
PNG = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNg"
    "YGBgAAAABQABh6FO1AAAAABJRU5ErkJggg==")
B64_PNG = base64.b64encode(PNG).decode()

IDENT = "test-identifier-uuid"
TOKEN = "test-token-abc"
NICK = "alice"
GOOD_CAPTCHA = "1234"

sio_state = {
    "sid": "SID123",
    "connected": False,
    "pollers": [],
}


def sio_push(pkt):
    with sio_state["cond"]:
        sio_state["pending"].append(pkt)
        sio_state["cond"].notify_all()


def init_pollers():
    sio_state["pending"] = []
    sio_state["cond"] = threading.Condition()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    # ---------- helpers ----------

    def _send(self, code, body=b"", ctype="text/html", headers=None):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if body:
            self.wfile.write(body)

    def _send_json(self, code, obj):
        self._send(code, json.dumps(obj).encode(), "application/json")

    def _authed(self):
        hdr = self.headers.get("Authorization", "")
        if not hdr.startswith("Basic "):
            return False
        try:
            user = base64.b64decode(hdr[6:]).decode()
        except Exception:
            return False
        return user == f"{NICK}:{TOKEN}"

    # ---------- routes ----------

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        q = urllib.parse.parse_qs(parsed.query)

        if parsed.path == "/":
            html = (f'<form method="post" action="/auth">'
                    f'<img class="captcha-img" src="data:image/png;base64,{B64_PNG}">'
                    f'<input type="hidden" name="identifier" value="{IDENT}">'
                    f'<input name="captcha"></form>')
            self._send(200, html.encode())
        elif parsed.path == "/socket.io/":
            self._sio_get(q)
        elif parsed.path == "/channels":
            if not self._authed():
                return self._send(401, b"unauthorized")
            self._send_json(200, [
                {"id": 1, "name": "General", "is_admin": False},
                {"id": 2, "name": "Admin Room", "is_admin": True},
            ])
        elif re.fullmatch(r"/messages/(\d+)", parsed.path):
            if not self._authed():
                return self._send(401, b"unauthorized")
            cid = int(parsed.path.rsplit("/", 1)[1])
            count = int(q.get("count", ["50"])[0])
            offset = int(q.get("offset", ["0"])[0])
            msgs = [{"id": 100 - i, "author": "bob",
                     "datetime": 1700000000000 + i,
                     "body": f"[b]Hello[/b] in channel {cid}",
                     "attachments": []} for i in range(count)]
            self._send_json(200, msgs[offset:offset + count])
        elif parsed.path == "/fellows":
            if not self._authed():
                return self._send(401, b"unauthorized")
            self._send_json(200, {"fellows": ["bob", "carol"]})
        elif parsed.path == "/api/me":
            if not self._authed():
                return self._send(401, b"unauthorized")
            self._send_json(200, {"user": {"nick": NICK, "role": "user",
                                           "timeout": 10000}})
        else:
            self._send(404, b"not found")

    def do_POST(self):
        parsed = urllib.parse.urlparse(self.path)
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)

        if parsed.path == "/auth":
            form = urllib.parse.parse_qs(body.decode())
            if (form.get("captcha", [""])[0] == GOOD_CAPTCHA
                    and form.get("identifier", [""])[0] == IDENT
                    and form.get("nick", [""])[0] == NICK):
                html = (f'<div id="handoff" data-nick="{NICK}" '
                        f'data-token="{TOKEN}"></div>')
                self._send(200, html.encode())
            else:
                self._send(302, b"", headers={
                    "Location": "/?failed=Wrong+Captcha+Code"})
        elif parsed.path == "/socket.io/":
            pkt = body.decode()
            if pkt.startswith("40"):
                sio_state["connected"] = True
                sio_push("40" + json.dumps({"sid": sio_state["sid"]}))
                self._send(200, b"ok", "text/plain")
            elif pkt.startswith("42["):
                arr = json.loads(pkt[2:])
                if arr[0] == "heartbeat":
                    self._send(200, b"ok", "text/plain")
                elif arr[0] == "msg_send":
                    msg = {"id": 777, "author": arr[1]["author"],
                           "datetime": 1700000099999,
                           "body": arr[1]["body"], "attachments": []}
                    sio_push('42["msg_deliver",' + json.dumps(msg) + "]")
                    self._send(200, b"ok", "text/plain")
                elif arr[0] == "sw_channel":
                    self._send(200, b"ok", "text/plain")
                else:
                    self._send(400, b"bad event")
            else:
                self._send(400, b"bad packet")
        else:
            self._send(404, b"not found")

    # ---------- socket.io polling ----------

    def _sio_get(self, q):
        if "sid" not in q:
            # handshake / open packet
            self._send(200, ('0' + json.dumps({
                "sid": sio_state["sid"],
                "pingInterval": 25000,
                "pingTimeout": 20000,
                "upgrades": [],
            })).encode(), "text/plain")
            return

        if not sio_state["connected"]:
            # engine.io ping right after handshake
            self._send(200, b"2", "text/plain")
            return

        # long poll: wait up to 5s for queued packets
        deadline = time.time() + 5.0
        with sio_state["cond"]:
            while not sio_state["pending"] and time.time() < deadline:
                sio_state["cond"].wait(0.2)
            pending = sio_state["pending"]
            sio_state["pending"] = []
        if pending:
            self._send(200, "\x1e".join(pending).encode(), "text/plain")
        else:
            self._send(200, b"", "text/plain")  # poll timeout, no data


# ---------------- reference client ----------------

def http(method, url, data=None, headers=None, timeout=10):
    req = urllib.request.Request(url, data=data, method=method)
    for k, v in (headers or {}).items():
        req.add_header(k, v)
    opener = urllib.request.build_opener(NoRedirect)
    try:
        resp = opener.open(req, timeout=timeout)
        return resp.status, resp.read(), resp.geturl()
    except urllib.error.HTTPError as e:
        return e.code, e.read(), e.headers.get("Location", "")


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a, **kw):
        return None


def main():
    init_pollers()
    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{srv.server_address[1]}"
    ok = []

    def check(name, cond):
        ok.append(cond)
        print(("PASS" if cond else "FAIL"), name)

    # 1. captcha
    st, body, _ = http("GET", base + "/")
    html = body.decode()
    m = re.search(r'data:image/png;base64,([^"]+)"', html)
    ident = re.search(r'name="identifier" value="([^"]+)"', html).group(1)
    check("captcha data-uri + identifier parsed",
          st == 200 and m and base64.b64decode(m.group(1)) == PNG
          and ident == IDENT)

    # 2a. login failure -> 302 /?failed=
    st, body, final = http("POST", base + "/auth",
                           urllib.parse.urlencode({
                               "nick": NICK, "phrase": "x",
                               "captcha": "0000", "identifier": IDENT,
                           }).encode())
    check("bad captcha -> 302 /?failed=...", st == 302 and
          "failed=" in final)

    # 2b. login success -> data-token
    st, body, _ = http("POST", base + "/auth",
                       urllib.parse.urlencode({
                           "nick": NICK, "phrase": "x",
                           "captcha": GOOD_CAPTCHA, "identifier": IDENT,
                       }).encode())
    tok = re.search(r'data-token="([^"]+)"', body.decode())
    check("login -> handoff data-token", st == 200 and
          tok and tok.group(1) == TOKEN)
    token = tok.group(1)

    auth = {"Authorization": "Basic " +
            base64.b64encode(f"{NICK}:{token}".encode()).decode()}

    # 3. engine.io handshake
    st, body, _ = http("GET", base + "/socket.io/?EIO=4&transport=polling")
    check("handshake open packet", st == 200 and
          body.startswith(b"0") and
          json.loads(body[1:])["sid"] == sio_state["sid"])
    sid = json.loads(body[1:])["sid"]

    # 5a. GET after handshake but before namespace connect -> engine.io ping
    st, body, _ = http("GET",
                       f"{base}/socket.io/?EIO=4&transport=polling&sid={sid}")
    check("long-poll yields engine.io ping '2'", st == 200 and body == b"2")
    http("POST", f"{base}/socket.io/?EIO=4&transport=polling&sid={sid}",
         b"3", {"Content-Type": "text/plain;charset=UTF-8"})

    # 4. namespace connect (moves it here so 5a sees the pre-connect state)
    st, body, _ = http("POST",
                       f"{base}/socket.io/?EIO=4&transport=polling&sid={sid}",
                       f'40{{"nick":"{NICK}","token":"{token}"}}'.encode(),
                       {"Content-Type": "text/plain;charset=UTF-8"})
    check("namespace connect accepted", st == 200)

    # 5b. next long-poll delivers the "40" connect ack
    st, body, _ = http("GET",
                       f"{base}/socket.io/?EIO=4&transport=polling&sid={sid}")
    check("namespace connect ack via long-poll",
          st == 200 and body.startswith(b"40"))

    # 6. msg_send -> msg_deliver broadcast (\x1e separator handling)
    st, body, _ = http("POST",
                       f"{base}/socket.io/?EIO=4&transport=polling&sid={sid}",
                       b'42["msg_send",{"author":"' + NICK.encode() +
                       b'","token":"' + token.encode() +
                       b'","body":"hi","attachments":[]}]',
                       {"Content-Type": "text/plain;charset=UTF-8"})
    check("msg_send accepted", st == 200)
    st, body, _ = http("GET",
                       f"{base}/socket.io/?EIO=4&transport=polling&sid={sid}")
    parts = body.decode().split("\x1e") if body else []
    deliver = [p for p in parts if p.startswith('42["msg_deliver"')]
    check("msg_deliver received (multi-packet body parse)",
          st == 200 and len(deliver) == 1 and
          json.loads(deliver[0][2:])[1]["body"] == "hi")

    # 7. REST
    st, body, _ = http("GET", base + "/channels", headers=auth)
    check("GET /channels (Basic auth)", st == 200 and
          json.loads(body)[0]["id"] == 1)
    st, body, _ = http("GET", base + "/messages/1?count=50&offset=0",
                       headers=auth)
    msgs = json.loads(body)
    check("GET /messages/<id> newest-first",
          st == 200 and msgs[0]["id"] > msgs[1]["id"])
    st, body, _ = http("GET", base + "/fellows", headers=auth)
    check("GET /fellows", st == 200 and
          json.loads(body)["fellows"] == ["bob", "carol"])
    st, body, _ = http("GET", base + "/api/me", headers=auth)
    check("GET /api/me (timeout field for heartbeat)",
          st == 200 and json.loads(body)["user"]["timeout"] == 10000)
    st, body, _ = http("GET", base + "/channels")
    check("REST without auth -> 401", st == 401)

    srv.shutdown()
    print()
    if all(ok):
        print(f"All {len(ok)} protocol checks passed.")
        return 0
    print(f"{ok.count(False)} of {len(ok)} checks FAILED.")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
