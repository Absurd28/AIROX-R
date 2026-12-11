#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Soak test: steady requests against the board, then a summary.

    python3 ports/esp8266/scripts/soak.py http://<board-ip> --minutes 30 --rate 2

Cycles through the site's pages (gzip, plain, conditional, 404, status), checks
each status code, and every minute samples /api/status for free heap and
uptime. A board restart (uptime going backwards) counts as a failure.
Standard library only. Exit code 0 when there were no errors and no restarts.
"""
import argparse
import http.client
import json
import statistics
import time
import urllib.parse

CYCLE = [
    ("/", {"Accept-Encoding": "gzip"}, 200),
    ("/style.css", {"Accept-Encoding": "gzip"}, 200),
    ("/favicon.svg", {}, 200),
    ("/", {}, 200),
    ("/no-such-page", {}, 404),
    ("/api/status", {}, 200),
]


def get(host, port, path, headers):
    conn = http.client.HTTPConnection(host, port, timeout=10)
    try:
        conn.request("GET", path, headers=headers)
        r = conn.getresponse()
        body = r.read()
        return r.status, dict((k.lower(), v) for k, v in r.getheaders()), body
    finally:
        conn.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("base")
    ap.add_argument("--minutes", type=float, default=30)
    ap.add_argument("--rate", type=float, default=2, help="requests per second")
    a = ap.parse_args()
    u = urllib.parse.urlsplit(a.base)
    host, port = u.hostname, u.port or 80

    etags = {}
    latencies, errors = [], []
    heap, last_uptime, restarts = [], None, 0
    start = time.monotonic()
    end = start + a.minutes * 60
    next_sample = start
    n = 0
    while time.monotonic() < end:
        due = start + n / a.rate
        delay = due - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        path, headers, want = CYCLE[n % len(CYCLE)]
        headers = dict(headers)
        key = (path, headers.get("Accept-Encoding"))  # each encoding has its own ETag
        # Every other pass, revalidate with the ETag we saw last time.
        if (n // len(CYCLE)) % 2 == 1 and key in etags and want == 200:
            headers["If-None-Match"] = etags[key]
            want = 304
        n += 1
        t0 = time.monotonic()
        try:
            st, h, body = get(host, port, path, headers)
        except OSError as e:
            errors.append(f"{time.monotonic() - start:7.1f}s {path}: {e!r}")
            continue
        latencies.append((time.monotonic() - t0) * 1000)
        if "etag" in h and "If-None-Match" not in headers:
            etags[key] = h["etag"]
        if st != want:
            errors.append(f"{time.monotonic() - start:7.1f}s {path}: status {st}, wanted {want}")

        if time.monotonic() >= next_sample:
            next_sample += 60
            try:
                _, _, body = get(host, port, "/api/status", {})
                s = json.loads(body)
                heap.append(s["free_heap"])
                if last_uptime is not None and s["uptime_s"] < last_uptime:
                    restarts += 1
                    errors.append(f"{time.monotonic() - start:7.1f}s board restarted (uptime {s['uptime_s']})")
                last_uptime = s["uptime_s"]
                print(f"{(time.monotonic() - start) / 60:5.1f} min: {n} requests, {len(errors)} errors, "
                      f"free heap {s['free_heap']}, uptime {s['uptime_s']} s", flush=True)
            except (OSError, ValueError, KeyError) as e:
                errors.append(f"{time.monotonic() - start:7.1f}s status sample: {e!r}")

    lat = sorted(latencies)
    print(f"\nrequests  {n} in {(time.monotonic() - start) / 60:.1f} min")
    print(f"errors    {len(errors)}")
    for e in errors[:20]:
        print("  " + e)
    if lat:
        print(f"latency   median {statistics.median(lat):.0f} ms, p95 {lat[int(len(lat) * 0.95) - 1]:.0f} ms, "
              f"max {lat[-1]:.0f} ms")
    if heap:
        print(f"free heap min {min(heap)}, max {max(heap)}, first {heap[0]}, last {heap[-1]}")
    print(f"restarts  {restarts}")
    return 1 if errors or restarts else 0


if __name__ == "__main__":
    raise SystemExit(main())
