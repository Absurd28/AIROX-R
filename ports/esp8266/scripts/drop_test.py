#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Wi-Fi drop test: tell the board (serial shell `drop`) to cut Wi-Fi for 5 s,
then time how long until the LAN site and the public relay are served by the
board again. Passes if both recover within 60 s.

    python3 ports/esp8266/scripts/drop_test.py COM5 http://<board-ip> https://<worker>.workers.dev
Needs pyserial.
"""
import sys
import time
import urllib.error
import urllib.request

import serial


def served_by(url):
    try:
        with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "airoxr-drop/1"}), timeout=15) as r:
            r.read()
            return r.status, r.headers.get("x-served-by")
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get("x-served-by")
    except OSError:
        return None, None


def main(port, lan, public):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.05
    s.dtr = s.rts = False  # do not reset the board
    s.open()
    t0 = time.monotonic()
    s.write(b"drop\r")
    lan_back = pub_back = None
    seen_cache = False
    log = b""
    while time.monotonic() - t0 < 90 and (lan_back is None or pub_back is None):
        log += s.read(4096)
        # Time each success when its answer arrives, not when the pass started.
        if lan_back is None and time.monotonic() - t0 > 6:
            st, _ = served_by(lan + "/api/status")
            if st == 200:
                lan_back = time.monotonic() - t0
        st, by = served_by(public + "/")
        t = time.monotonic() - t0
        if by == "cloudflare-cache":
            seen_cache = True
        if pub_back is None and t > 6 and st == 200 and by == "esp8266":
            pub_back = t
        print(f"{t:5.1f}s  public {st} {by}  lan {'up' if lan_back else '-'}", flush=True)
        time.sleep(1)
    log += s.read(4096)
    s.close()
    print("\n--- board log ---")
    print(log.decode("ascii", "replace").strip())
    print("\n--- result ---")
    print(f"LAN back after     {lan_back:.1f} s" if lan_back else "LAN did NOT come back within 90 s")
    print(f"public back after  {pub_back:.1f} s" if pub_back else "public did NOT come back within 90 s")
    print(f"offline copy served while down: {'yes' if seen_cache else 'no (board was back before a request landed)'}")
    ok = lan_back is not None and pub_back is not None and lan_back < 60 and pub_back < 60
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1], sys.argv[2].rstrip("/"), sys.argv[3].rstrip("/")))
