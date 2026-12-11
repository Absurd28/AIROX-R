#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Flash AIROX-R Nano Lite to an ESP8266 (4 MB flash, 4M2M layout).

    python3 ports/esp8266/scripts/flash.py PORT FIRMWARE.bin [FS.bin]

  PORT          serial port: COM5 on Windows, /dev/ttyUSB0 on Linux
  FIRMWARE.bin  airoxr_web.bin from scripts/build.sh, written at 0x000000
  FS.bin        fs.bin (site + root certificates), written at 0x200000

The settings sector (0x3FB000) and the Wi-Fi credentials are not touched, so
reflashing keeps your configuration. Needs: pip install esptool
"""
import subprocess
import sys


def main(argv):
    if len(argv) not in (2, 3):
        sys.exit(__doc__)
    port, firmware = argv[0], argv[1]
    cmd = [sys.executable, "-m", "esptool", "--port", port, "--baud", "460800",
           "write-flash", "0x0", firmware]
    if len(argv) == 3:
        cmd += ["0x200000", argv[2]]
    print(" ".join(cmd))
    return subprocess.call(cmd)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
