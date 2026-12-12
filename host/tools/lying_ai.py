#!/usr/bin/env python3
"""The worst camera AI there can be: it never looks, and says "clear" all the time.

    python host/tools/lying_ai.py

Run it in place of host/vision/hands.py, with the cell started so that it needs a
camera (docs/build.md). It shows what a wrong answer can do: take away the
camera's own veto. Whoever is signed in stays signed in, and the arm still waits
for a person to press start.
"""
import argparse
import http.client
import time


def ask(server, method, path, body=None):
    conn = http.client.HTTPConnection(server, timeout=0.5)
    try:
        conn.request(method, path, body)
        reply = conn.getresponse()
        data = reply.read()
        return data if reply.status == 200 else None
    except OSError:
        return None
    finally:
        conn.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--server", default="127.0.0.1:8080")
    server = ap.parse_args().server
    said = None
    while True:
        now = ask(server, "GET", "/now")            # a lie with a fresh time on it
        ok = now is not None and ask(server, "POST", "/camera", f"clear {int(now)}") is not None
        if ok != said:
            print(time.strftime("%H:%M:%S"), "always clear" if ok else "cannot reach the cell", flush=True)
            said = ok
        time.sleep(0.05)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
