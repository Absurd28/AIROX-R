#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the board's website over HTTP: pages, gzip, ETags, 404, HEAD, status.

    python3 ports/esp8266/scripts/check_site.py http://<board-ip>

Every served file is compared byte for byte with ports/esp8266/site/.
Standard library only. Exit code 0 when every check passes.
"""
import gzip
import http.client
import json
import pathlib
import sys
import urllib.parse

SITE = pathlib.Path(__file__).resolve().parent.parent / "site"
FILES = {
    "/": ("index.html", "text/html"),
    "/index.html": ("index.html", "text/html"),
    "/style.css": ("style.css", "text/css"),
    "/favicon.svg": ("favicon.svg", "image/svg+xml"),
    "/404.html": ("404.html", "text/html"),
}
failures = 0


def check(ok, what):
    global failures
    print(("PASS " if ok else "FAIL ") + what)
    if not ok:
        failures += 1


def request(base, method, path, headers=None, bare=False):
    """bare=True sends no Accept-Encoding at all (http.client adds 'identity' otherwise)."""
    u = urllib.parse.urlsplit(base)
    conn = http.client.HTTPConnection(u.hostname, u.port or 80, timeout=10)
    if bare:
        conn.putrequest(method, path, skip_accept_encoding=True)
        for k, v in (headers or {}).items():
            conn.putheader(k, v)
        conn.endheaders()
    else:
        conn.request(method, path, headers=headers or {})
    r = conn.getresponse()
    body = r.read()
    conn.close()
    return r.status, {k.lower(): v for k, v in r.getheaders()}, body


def main(base):
    for path, (name, ctype) in FILES.items():
        want = (SITE / name).read_bytes()
        st, h, body = request(base, "GET", path, {"Accept-Encoding": "gzip"})
        check(st == 200, f"GET {path} (gzip) -> 200 (got {st})")
        check(h.get("content-type", "").startswith(ctype), f"{path} type {ctype} (got {h.get('content-type')})")
        check(h.get("content-encoding") == "gzip", f"{path} sent gzipped")
        check(h.get("x-served-by") == "esp8266", f"{path} X-Served-By esp8266")
        check(h.get("vary") == "Accept-Encoding", f"{path} Vary: Accept-Encoding")
        check(gzip.decompress(body) == want if h.get("content-encoding") == "gzip" else False,
              f"{path} gzip body equals site/{name}")
        etag = h.get("etag", "")
        check(etag.startswith('"') and etag.endswith('"'), f"{path} has a quoted ETag ({etag})")

        st, h2, body = request(base, "GET", path)
        check(st == 200 and "content-encoding" not in h2, f"GET {path} (no gzip) -> 200, plain")
        check(body == want, f"{path} plain body equals site/{name}")
        # A strong ETag names exact bytes, so the gzip and plain forms differ.
        check(h2.get("etag", etag) != etag, f"{path} plain ETag {h2.get('etag')} differs from gzip's")

        st, _, body = request(base, "GET", path, {"Accept-Encoding": "gzip", "If-None-Match": etag})
        check(st == 304 and body == b"", f"{path} If-None-Match -> 304, no body (got {st})")
        st, _, _ = request(base, "GET", path, {"If-None-Match": '"stale-1"'})
        check(st == 200, f"{path} stale If-None-Match -> 200 (got {st})")

    # Header values must not leak from one request into the next.
    index = (SITE / "index.html").read_bytes()
    _, h, _ = request(base, "GET", "/", {"Accept-Encoding": "gzip"})
    st, h, body = request(base, "GET", "/", bare=True)
    check(st == 200 and "content-encoding" not in h and body == index,
          "no Accept-Encoding right after a gzip request -> plain")
    plain_etag = h.get("etag", "")
    st, _, _ = request(base, "GET", "/", {"If-None-Match": plain_etag}, bare=True)
    check(st == 304, f"bare If-None-Match {plain_etag} -> 304 (got {st})")
    st, _, body = request(base, "GET", "/", bare=True)
    check(st == 200 and body == index, f"next request without If-None-Match -> 200 (got {st})")

    st, h, body = request(base, "HEAD", "/", {"Accept-Encoding": "gzip"})
    check(st == 200 and body == b"" and int(h.get("content-length", "0")) > 0,
          f"HEAD / -> 200 with Content-Length, no body (got {st}, {h.get('content-length')})")

    not_found = (SITE / "404.html").read_bytes()
    for path in ("/no-such-page", "/a/b/c.txt", "/../etc/passwd", "/%2e%2e/x", "//x", "/.version"):
        st, h, body = request(base, "GET", path)
        check(st == 404 and body == not_found, f"GET {path} -> 404 page (got {st})")

    st, h, _ = request(base, "POST", "/")
    check(st == 405 and "GET" in h.get("allow", ""), f"POST / -> 405 with Allow (got {st})")

    st, h, body = request(base, "GET", "/api/status")
    check(st == 200 and h.get("content-type", "").startswith("application/json"), f"/api/status -> 200 JSON (got {st})")
    try:
        s = json.loads(body)
    except ValueError:
        s = {}
    check(s.get("name") == "AIROX-R Nano-lite" and isinstance(s.get("uptime_s"), int),
          f"/api/status fields: {sorted(s)}")
    check(not ({"ip", "rssi", "wifi", "reset_reason"} & set(s)), "/api/status leaks no IP, RSSI or Wi-Fi")
    check(h.get("cache-control") == "no-store", "/api/status Cache-Control: no-store")

    print(f"\n{'all checks passed' if failures == 0 else f'{failures} checks FAILED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1].rstrip("/")))
