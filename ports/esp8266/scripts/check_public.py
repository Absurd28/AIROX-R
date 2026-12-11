#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the public site through the Cloudflare relay.

    python3 ports/esp8266/scripts/check_public.py https://<worker>.workers.dev

Every page must come from the board (x-served-by: esp8266) and match
ports/esp8266/site byte for byte. Standard library only.
"""
import json
import pathlib
import sys
import urllib.error
import urllib.request

SITE = pathlib.Path(__file__).resolve().parent.parent / "site"
failures = 0


def check(ok, what):
    global failures
    print(("PASS " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def get(url, headers=None, method="GET"):
    req = urllib.request.Request(url, headers={"User-Agent": "airoxr-check/1", **(headers or {})}, method=method)
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            return r.status, {k.lower(): v for k, v in r.headers.items()}, r.read()
    except urllib.error.HTTPError as e:
        return e.code, {k.lower(): v for k, v in e.headers.items()}, e.read()


def main(base):
    for path, name, ctype in [("/", "index.html", "text/html"), ("/style.css", "style.css", "text/css"),
                              ("/favicon.svg", "favicon.svg", "image/svg+xml")]:
        st, h, body = get(base + path)
        check(st == 200 and h.get("x-served-by") == "esp8266", f"GET {path} -> 200 from esp8266 (got {st} {h.get('x-served-by')})")
        check(body == (SITE / name).read_bytes(), f"GET {path} equals site/{name}")
        check(h.get("content-type", "").startswith(ctype), f"GET {path} type {h.get('content-type')}")
        etag = h.get("etag", "")
        if not etag and ctype == "text/html":
            # Cloudflare removes ETag from HTML on workers.dev (its HTML features may
            # rewrite pages); the board and relay do send it. Known limit, not a failure.
            print(f"NOTE GET {path}: Cloudflare dropped the ETag on HTML; no 304 for this page")
            continue
        st2, h2, b2 = get(base + path, {"If-None-Match": etag})
        check(st2 == 304 and b2 == b"", f"GET {path} If-None-Match {etag} -> 304 (got {st2})")

    st, h, body = get(base + "/no-such-page")
    check(st == 404 and body == (SITE / "404.html").read_bytes(), f"GET /no-such-page -> 404 page (got {st})")
    st, h, _ = get(base + "/a/../../etc/passwd")
    # Cloudflare's edge may refuse this itself (400); the relay would answer 404.
    check(st in (400, 404) and h.get("x-served-by") != "esp8266" or st == 404,
          f"path traversal refused (got {st})")
    st, _, _ = get(base + "/.version")
    check(st == 404, f"hidden file /.version -> 404 (got {st})")
    st, h, _ = get(base + "/", method="POST")
    check(st == 405, f"POST / -> 405 (got {st})")
    st, h, body = get(base + "/", method="HEAD")
    check(st == 200 and body == b"", f"HEAD / -> 200, no body (got {st})")
    st, h, body = get(base + "/api/status")
    s = json.loads(body) if st == 200 else {}
    check(st == 200 and s.get("name") == "AIROX-R Nano-lite" and h.get("x-served-by") == "esp8266",
          f"/api/status live from the board (uptime {s.get('uptime_s')} s, free heap {s.get('free_heap')})")
    check(not ({"ip", "rssi", "wifi"} & set(s)), "/api/status leaks no IP or Wi-Fi details")
    st, _, _ = get(base + "/_device")
    check(st == 426, f"/_device without WebSocket -> 426 (got {st})")

    print(f"\n{'all public checks passed' if failures == 0 else f'{failures} public checks FAILED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1].rstrip("/")))
