#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Install the build tools into a private folder (nothing system-wide):
# arduino-cli 1.6.0 and Espressif's Arduino ESP8266 core 3.1.2.
#   ports/esp8266/scripts/setup-toolchain.sh
# Needs: Linux x86_64 (or WSL), curl, tar, python3. Safe to run again.
set -euo pipefail

WORK="${AIROXR_ESP8266_WORK:-$HOME/.cache/airoxr-esp8266}"
CLI_VERSION=1.6.0
CORE_VERSION=3.1.2
A="$WORK/arduino"
mkdir -p "$A/bin" "$A/data" "$A/dl" "$A/user"

if [ ! -x "$A/bin/arduino-cli" ]; then
    url="https://github.com/arduino/arduino-cli/releases/download/v${CLI_VERSION}/arduino-cli_${CLI_VERSION}_Linux_64bit.tar.gz"
    echo "downloading $url"
    curl -fsSL "$url" | tar -xz -C "$A/bin" arduino-cli
fi

cat >"$A/cli.yaml" <<EOF
directories:
  data: $A/data
  downloads: $A/dl
  user: $A/user
board_manager:
  additional_urls:
    - https://arduino.esp8266.com/stable/package_esp8266com_index.json
EOF

CLI="$A/bin/arduino-cli --config-file $A/cli.yaml"
$CLI core update-index
$CLI core install "esp8266:esp8266@${CORE_VERSION}"
$CLI version
$CLI core list
echo "toolchain ready in $A"
