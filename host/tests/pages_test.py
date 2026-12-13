#!/usr/bin/env python3
"""The cell screen and the phone page in a real browser, against a made-up cell.

  - START: the number sent is the one of the moment the press began (button down,
    or Enter or Space down), a click that began no press sends nothing, and a
    press is used once.
  - Sign-out: always names a visit: this phone's own, or the one the list shows
    for that name when the button is pressed. Where there is none, nothing is sent.

Needs playwright and Chrome (pip install playwright); without it this says so and
stops. No QNX machine is used: this program plays the cell's screen server.
"""
import json
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

try:
    from playwright.sync_api import sync_playwright
except ImportError as e:
    print("skipped:", e)
    sys.exit(0)

HERE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "dashboard")
state = {"start": "a1b2c3d4", "inside": "0", "visits": "", "sent": [], "dt": 0}


def frame(t):
    t += state["dt"]
    return {"v": 1, "t": t, "hsaved": 1, "pre": None, "history": [],
            "cell": {"inside": state["inside"], "visits": state["visits"], "camera": "none", "driver": "told",
                     "record": "written", "last": "1 ok", "ack": []},
            "ctl": {"pid": 5, "prio": 60, "driver": True, "hold": 8 | (16 if state["inside"] != "0" else 0),
                    "backend": 0, "start": [0, 0, 0, state["start"]], "q": [0, 0.9, -1.9], "qm": [0, 0.9, -1.9],
                    "grip": 0, "tip": [130, 0, 40], "tipm": [130, 0, 40], "hand": [130, 0, 40]},
            "safe": {"hb": t}, "cmd": {}}


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path in ("/", "/me", "/index.html"):
            page = "index.html" if self.path != "/me" else "me.html"
            body = open(os.path.join(HERE, page), "rb").read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            try:
                while True:
                    self.wfile.write(b"data: " + json.dumps(frame(int(time.monotonic() * 1000))).encode() + b"\n\n")
                    self.wfile.flush()
                    time.sleep(0.1)
            except OSError:
                pass
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        state["sent"].append(self.path + " " + self.rfile.read(n).decode())
        self.send_response(200)
        self.send_header("Content-Length", "2")
        self.end_headers()
        self.wfile.write(b"ok")


srv = ThreadingHTTPServer(("127.0.0.1", 0), H)
srv.daemon_threads = True
threading.Thread(target=srv.serve_forever, daemon=True).start()
URL = f"http://127.0.0.1:{srv.server_address[1]}"
bad = 0


def check(text, ok, extra=""):
    global bad
    bad += not ok
    print(("ok    " if ok else "FAIL  ") + text, extra)


with sync_playwright() as p:
    try:
        b = p.chromium.launch(channel="chrome")
    except Exception:
        b = p.chromium.launch()
    errs = []

    # ---- START ----
    pg = b.new_page()
    pg.on("pageerror", lambda e: errs.append(str(e)))
    pg.goto(URL + "/")
    pg.wait_for_timeout(600)
    pg.evaluate("document.getElementById('start').style.pointerEvents = 'auto'")

    def sent():
        out, state["sent"] = state["sent"], []
        return out

    def next_number(n):
        state["start"] = n
        pg.wait_for_timeout(400)         # the page has seen it

    box = pg.locator("#start").bounding_box()
    x, y = box["x"] + box["width"] / 2, box["y"] + box["height"] / 2
    sent()
    pg.mouse.move(x, y)
    pg.mouse.down()
    next_number("ffff0000")              # the driver moved on while the button was held
    pg.mouse.up()
    pg.wait_for_timeout(200)
    check("button: the number of the press beginning", sent() == ["/cmd rearm a1b2c3d4"])
    pg.mouse.click(x, y)
    pg.wait_for_timeout(200)
    check("a new press takes the new number", sent() == ["/cmd rearm ffff0000"])
    pg.evaluate("document.getElementById('start').click()")
    pg.wait_for_timeout(200)
    check("a click with no press sends nothing", sent() == [])
    pg.mouse.click(x, y)
    pg.evaluate("document.getElementById('start').click()")
    pg.wait_for_timeout(200)
    check("a press is used once", sent() == ["/cmd rearm ffff0000"])
    pg.focus("#start")
    pg.keyboard.down(" ")
    next_number("12345678")
    pg.keyboard.up(" ")
    pg.wait_for_timeout(200)
    check("space: the number of the key going down", sent() == ["/cmd rearm ffff0000"])
    pg.keyboard.down("Enter")
    pg.keyboard.up("Enter")
    pg.wait_for_timeout(200)
    check("enter", sent() == ["/cmd rearm 12345678"])
    pg.keyboard.down(" ")
    next_number("87654321")
    pg.keyboard.down(" ")                # key repeat while held
    pg.keyboard.up(" ")
    pg.wait_for_timeout(200)
    check("holding the key does not renew the number", sent() == ["/cmd rearm 12345678"])
    next_number("")                      # held for people: the arm shows no number
    pg.mouse.click(x, y)
    pg.wait_for_timeout(200)
    check("no number shown: the press goes without one (the driver refuses it)", sent() == ["/cmd rearm"])
    pg.evaluate("document.getElementById('start').click()")
    pg.wait_for_timeout(200)
    check("  and a click with no press still sends nothing", sent() == [])
    pg.close()

    # ---- sign-out ----
    state["inside"] = "3 maya vera ravi"
    state["visits"] = "- aaaa1111 bbbb2222"

    def phone(me=None, visit=None):
        ph = b.new_page()
        ph.on("pageerror", lambda e: errs.append("me " + str(e)))
        ph.goto(URL + "/me")
        if me:
            ph.evaluate(f"sessionStorage.setItem('me', '{me}'); sessionStorage.setItem('visit', '{visit}')")
            ph.reload()
        ph.wait_for_timeout(700)
        return ph

    def out(ph, name, code="1234"):
        if ph.is_visible("#name"):
            if ph.inner_text("#do") != "I'm out":
                ph.click("#swap")
            ph.fill("#name", name)
        ph.fill("#code", code)
        ph.click("#do")
        ph.wait_for_timeout(400)

    ph = phone()
    sent()
    out(ph, "vera")
    got = sent()
    check("another phone: the visit the list shows", len(got) == 1 and got[0].startswith("/people out vera 1234 ") and
          got[0].endswith(" aaaa1111") and len(got[0].split()) == 6, str(got))
    out(ph, "maya")
    check("no visit on the list: nothing is sent", sent() == [] and "visit" in ph.inner_text("#answer"),
          ph.inner_text("#answer"))
    ph.close()
    ph = phone("ravi", "cccc3333")
    out(ph, "ravi")
    got = sent()
    check("own phone: its own visit", len(got) == 1 and got[0].endswith(" cccc3333"), str(got))
    ph.close()

    # The visit is the one shown when the button goes DOWN, not when it comes up.
    ph = phone()
    state["visits"] = "- aaaa1111 bbbb2222"
    ph.wait_for_timeout(300)
    ph.click("#swap") if ph.inner_text("#do") != "I'm out" else None
    ph.fill("#name", "vera")
    ph.fill("#code", "1234")
    bx = ph.locator("#do").bounding_box()
    sent()
    ph.mouse.move(bx["x"] + 20, bx["y"] + 20)
    ph.mouse.down()
    state["visits"] = "- dddd4444 bbbb2222"      # she left and came back while the button was held
    ph.wait_for_timeout(400)
    ph.mouse.up()
    ph.wait_for_timeout(300)
    got = sent()
    check("the visit of the button going down", len(got) == 1 and got[0].endswith(" aaaa1111"), str(got))
    state["visits"] = "- aaaa1111 bbbb2222"
    ph.wait_for_timeout(300)
    ph.fill("#name", "vera")
    ph.fill("#code", "1234")
    ph.press("#code", "Enter")
    ph.wait_for_timeout(300)
    got = sent()
    check("enter in the code field", len(got) == 1 and got[0].endswith(" aaaa1111"), str(got))
    ph.close()

    # An older message is dropped, however old; only five in a row that rise are a restart of the machine.
    state["inside"] = "1 maya"
    state["visits"] = "aaaa1111"
    ph = phone()
    check("the list is shown", "Maya" in ph.inner_text("#now"), ph.inner_text("#now"))
    state["inside"], state["visits"], state["dt"] = "0", "", -70000
    ph.wait_for_timeout(250)
    check("a message 70 s older is not taken at once", "Maya" in ph.inner_text("#now"), ph.inner_text("#now"))
    ph.wait_for_timeout(1500)
    check("a run of five that rise is a restart", "Nobody" in ph.inner_text("#now"), ph.inner_text("#now"))
    state["dt"] = 0
    ph.close()
    check("no page errors", not errs, str(errs))
    b.close()
sys.exit(1 if bad else 0)
