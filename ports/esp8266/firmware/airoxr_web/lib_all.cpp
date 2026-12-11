// SPDX-License-Identifier: Apache-2.0
// The portable code in ports/esp8266/lib, compiled into the sketch. The build
// script adds that folder to the include path (arduino-cli only compiles files
// inside the sketch folder).
#include "health_policy.cpp"
#include "http_path.cpp"
#include "relay_proto.cpp"
#include "sched.cpp"
#include "ws_frame.cpp"
