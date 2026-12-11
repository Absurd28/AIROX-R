#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A minimal SNTP server (RFC 4330) for the simulated Zephyr node's clock.

Answers each client request with this computer's time. Test use only: on a
robot, point CONFIG_AIROXR_BASE_SNTP_SERVER at a real NTP server.

  sntp_server.py PORT        (listens on 127.0.0.1:PORT, UDP)
"""
import socket
import struct
import sys
import time

NTP_EPOCH_OFFSET = 2208988800  # 1900-01-01 to 1970-01-01, in seconds


def ntp_time(t: float) -> bytes:
    sec = int(t) + NTP_EPOCH_OFFSET
    frac = int((t - int(t)) * (1 << 32)) & 0xFFFFFFFF
    return struct.pack("!II", sec, frac)


def main() -> int:
    port = int(sys.argv[1])
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", port))
    print(f"sntp_server: listening on 127.0.0.1:{port}", flush=True)
    while True:
        data, peer = sock.recvfrom(512)
        if len(data) < 48:
            continue
        received = time.time()
        version = (data[0] >> 3) & 0x7
        reply = bytearray(48)
        reply[0] = (0 << 6) | (version << 3) | 4   # no leap warning, server mode
        reply[1] = 1                                # stratum 1
        reply[2] = data[2]                          # poll interval, echoed
        reply[3] = 0xEC                             # precision, about 2^-20 s
        reply[12:16] = b"LOCL"                      # reference id
        reply[16:24] = ntp_time(received)           # reference time
        reply[24:32] = data[40:48]                  # originate = client's transmit
        reply[32:40] = ntp_time(received)           # receive
        reply[40:48] = ntp_time(time.time())        # transmit
        sock.sendto(bytes(reply), peer)
        print(f"sntp_server: answered {peer[0]}:{peer[1]}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
