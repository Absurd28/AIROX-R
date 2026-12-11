// SPDX-License-Identifier: Apache-2.0
// Wi-Fi (station with reconnect backoff), the setup access point with a
// captive portal, the LAN web server and mDNS.
#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <MD5Builder.h>
#include <user_interface.h>

#include "health_policy.hpp"
#include "http_path.hpp"
#include "os.h"

namespace os {

namespace {

ESP8266WebServer g_http(80);
DNSServer g_dns;
bool g_setup = false;
bool g_was_connected = false;
bool g_mdns = false;
bool g_ota = false;
uint32_t g_next_try_ms = 0;
uint32_t g_drop_until_ms = 0;
airoxr::web::Backoff g_backoff(1000, 60000);
char g_ap_name[24];
char g_ap_pass[16];
constexpr int kFlashButton = 0;  // GPIO0, the FLASH button on NodeMCU boards
constexpr int kLed = 2;          // GPIO2, lit when LOW

const char kSetupPage[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>AIROX-R setup</title><style>
body{font:16px system-ui,sans-serif;max-width:28rem;margin:2rem auto;padding:0 1rem;background:#f6f7f9;color:#14171c}
label{display:block;margin:.9rem 0 .3rem;font-weight:600}input{width:100%;padding:.6rem;font-size:1rem;box-sizing:border-box;border:1px solid #c5cad3;border-radius:.4rem}
button{margin-top:1.2rem;width:100%;padding:.7rem;font-size:1rem;border:0;border-radius:.4rem;background:#1f5eff;color:#fff}
small{color:#5b6372}</style></head><body>
<h1>AIROX-R setup</h1><p>Connect this web server to your Wi-Fi.</p>
<form method="post" action="/save">
<label for="s">Wi-Fi name</label><input id="s" name="ssid" maxlength="32" required>
<label for="p">Wi-Fi password</label><input id="p" name="pass" type="password" maxlength="63">
<label for="o">OTA update password <small>(optional, 8+ characters)</small></label><input id="o" name="ota" type="password" maxlength="63">
<button type="submit">Save and restart</button></form>
<p><small>Stored on this board only. The ESP8266 cannot encrypt its flash.</small></p>
</body></html>)HTML";

// Copy a request header, bounded by its length. Core 3.1.2's String::clear()
// only zeroes the length, so c_str() and indexOf() on a header the current
// request did not send still see the previous request's text.
void header_copy(const char* name, char* out, size_t n) {
    const String& v = g_http.header(name);
    const size_t len = v.length() < n - 1 ? v.length() : n - 1;
    memcpy(out, v.c_str(), len);
    out[len] = '\0';
}

bool accepts_gzip() {
    char ae[96];
    header_copy("Accept-Encoding", ae, sizeof ae);
    return strstr(ae, "gzip") != nullptr;
}

void serve_site() {
    if (g_http.method() != HTTP_GET && g_http.method() != HTTP_HEAD) {
        g_http.sendHeader("Allow", "GET, HEAD");
        g_http.send(405, "text/plain", "Method Not Allowed\n");
        return;
    }
    ++stats().lan_requests;
    SiteFile f;
    if (!site_open(g_http.uri().c_str(), accepts_gzip(), f)) {
        g_http.send(500, "text/plain", "Site files missing; flash the file system image.\n");
        return;
    }
    g_http.sendHeader("ETag", f.etag);
    g_http.sendHeader("Vary", "Accept-Encoding");
    g_http.sendHeader("Cache-Control", "public, max-age=60");
    g_http.sendHeader("X-Served-By", "esp8266");
    char inm[128];
    header_copy("If-None-Match", inm, sizeof inm);
    if (f.status == 200 && airoxr::web::etag_matches(inm, f.etag)) {
        ++stats().not_modified;
        g_http.send(304);
        f.file.close();
        return;
    }
    if (f.status == 404) {
        ++stats().not_found;
    }
    if (f.gzip) {
        g_http.sendHeader("Content-Encoding", "gzip");
    }
    g_http.setContentLength(f.size);
    g_http.send(f.status, f.type, "");
    if (g_http.method() == HTTP_GET) {
        f.file.sendAll(g_http.client());
    }
    f.file.close();
}

void serve_status() {
    char json[512];
    status_json(json, sizeof json, false);
    g_http.sendHeader("Cache-Control", "no-store");
    g_http.sendHeader("X-Served-By", "esp8266");
    g_http.send(200, "application/json", json);
}

void setup_save() {
    const String ssid = g_http.arg("ssid");
    const String pass = g_http.arg("pass");
    const String ota = g_http.arg("ota");
    if (ssid.length() == 0 || ssid.length() > 32 || pass.length() > 63 ||
        (pass.length() > 0 && pass.length() < 8) || (ota.length() > 0 && ota.length() < 8)) {
        g_http.send(400, "text/plain",
                    "Check the fields: Wi-Fi name 1-32 characters, password empty or 8-63, "
                    "OTA password empty or 8+.\n");
        return;
    }
    if (ota.length() > 0) {
        MD5Builder md5;
        md5.begin();
        md5.add(ota);
        md5.calculate();
        strncpy(config().ota_md5, md5.toString().c_str(), sizeof config().ota_md5 - 1);
        if (!config_save()) {
            g_http.send(500, "text/plain", "Could not save the OTA password.\n");
            return;
        }
    }
    // Answer first: joining the network can move the access point to another
    // channel and cut the phone off before it gets the page.
    g_http.send(200, "text/html",
                "<!doctype html><meta name=viewport content='width=device-width'><p>Saved. The "
                "board restarts and joins your Wi-Fi. You can close this page.</p>");
    g_http.client().flush();
    delay(500);
    WiFi.persistent(true);  // the SDK keeps the credentials in its own flash sector
    WiFi.begin(ssid.c_str(), pass.c_str());
    logf("setup: saved Wi-Fi \"%s\"%s; restarting", ssid.c_str(),
         ota.length() > 0 ? " and an OTA password" : "");
    delay(200);
    restart("setup finished");
}

void captive_redirect() {
    g_http.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/");
    g_http.send(302, "text/plain", "");
}

void start_ota() {
    // LAN-only firmware updates, and only with a password: no password, no OTA.
    if (g_ota || config().ota_md5[0] == '\0') {
        return;
    }
    ArduinoOTA.setHostname(config().host);
    ArduinoOTA.setPasswordHash(config().ota_md5);
    ArduinoOTA.onStart([]() {
        logf("ota: update started (%s)",
             ArduinoOTA.getCommand() == U_FLASH ? "firmware" : "file system");
    });
    ArduinoOTA.onEnd([]() {
        logf("ota: update written; restarting");
        note_planned_restart();
    });
    ArduinoOTA.onError(
        [](ota_error_t e) { logf("ota: update failed (error %d)", static_cast<int>(e)); });
    ArduinoOTA.begin(false);  // our own mDNS responder is already running
    MDNS.enableArduino(8266, true);
    g_ota = true;
    logf("ota: listening on port 8266 (password protected)");
}

void start_mdns() {
    if (!g_mdns && MDNS.begin(config().host)) {
        MDNS.addService("http", "tcp", 80);
        g_mdns = true;
        logf("mdns: http://%s.local", config().host);
    }
    if (g_mdns) {
        start_ota();
    }
}

}  // namespace

bool in_setup_mode() {
    return g_setup;
}
bool wifi_connected() {
    return !g_setup && WiFi.status() == WL_CONNECTED;
}

void net_init() {
    pinMode(kFlashButton, INPUT_PULLUP);
    pinMode(kLed, OUTPUT);
    digitalWrite(kLed, HIGH);
    g_http.collectHeaders("If-None-Match", "Accept-Encoding");

    if (WiFi.SSID().length() == 0) {
        enter_setup_mode("no Wi-Fi saved");
        return;
    }
    WiFi.persistent(false);  // do not rewrite flash on every reconnect
    WiFi.mode(WIFI_STA);
    WiFi.hostname(config().host);
    WiFi.setAutoReconnect(true);
    WiFi.begin();                      // saved credentials
    g_next_try_ms = millis() + 20000;  // give the first join time before retrying
    g_http.on("/api/status", HTTP_GET, serve_status);
    g_http.onNotFound(serve_site);
    g_http.begin();
    logf("wifi: joining \"%s\"", WiFi.SSID().c_str());
}

// The setup network and its password, straight to serial (not into the log
// ring, which would cut it and keep it). Repeated every 30 s in setup mode.
static void print_setup_info() {
    Serial.printf("setup: join Wi-Fi \"%s\" with password %s, then open http://%s/\n", g_ap_name,
                  g_ap_pass, WiFi.softAPIP().toString().c_str());
}

void enter_setup_mode(const char* why) {
    if (g_setup) {
        print_setup_info();
        return;
    }
    g_setup = true;
    snprintf(g_ap_name, sizeof g_ap_name, "AIROX-R-setup-%04X",
             static_cast<unsigned>(ESP.getChipId() & 0xFFFFU));
    static const char kChars[] = "abcdefghjkmnpqrstuvwxyz23456789";  // no 0/o/1/l/i
    for (size_t i = 0; i < 12; ++i) {
        g_ap_pass[i] = kChars[ESP.random() % (sizeof kChars - 1)];
    }
    g_ap_pass[12] = '\0';
    g_http.stop();
    MDNS.close();
    g_mdns = false;
    WiFi.persistent(false);
    WiFi.disconnect();
    WiFi.mode(WIFI_AP);
    WiFi.softAP(g_ap_name, g_ap_pass);
    g_dns.start(53, "*", WiFi.softAPIP());
    // A fresh server: setup routes only.
    g_http.close();
    g_http.on("/", HTTP_GET, []() { g_http.send_P(200, "text/html", kSetupPage); });
    g_http.on("/save", HTTP_POST, setup_save);
    g_http.onNotFound(captive_redirect);
    g_http.begin();
    logf("setup: %s; setup network \"%s\" is up", why, g_ap_name);
    print_setup_info();
}

void net_task(void*) {
    if (g_setup) {
        g_dns.processNextRequest();
    } else if (g_mdns) {
        MDNS.update();
        if (g_ota) {
            ArduinoOTA.handle();
        }
    }
    g_http.handleClient();
}

void wifi_task(void*) {
    if (g_setup) {
        static uint32_t last_print = 0;
        if (millis() - last_print >= 30000) {
            last_print = millis();
            print_setup_info();
        }
        return;
    }
    const uint32_t now = millis();
    const bool up = WiFi.status() == WL_CONNECTED;
    if (up && !g_was_connected) {
        g_was_connected = true;
        g_backoff.reset();
        logf("wifi: connected, IP %s, signal %d dBm", WiFi.localIP().toString().c_str(),
             WiFi.RSSI());
        start_mdns();
    } else if (!up && g_was_connected) {
        g_was_connected = false;
        ++stats().wifi_reconnects;
        logf("wifi: lost the connection");
        g_next_try_ms = now + g_backoff.next(ESP.random());
    }
    if (g_drop_until_ms != 0 && static_cast<int32_t>(now - g_drop_until_ms) >= 0) {
        g_drop_until_ms = 0;
        logf("wifi: test drop over, reconnecting");
        WiFi.begin();
    }
    if (!up && g_drop_until_ms == 0 && static_cast<int32_t>(now - g_next_try_ms) >= 0) {
        const uint32_t wait = g_backoff.next(ESP.random());
        g_next_try_ms = now + wait;
        logf("wifi: reconnect attempt %u, next in %u ms",
             static_cast<unsigned>(g_backoff.attempts()), static_cast<unsigned>(wait));
        WiFi.reconnect();
    }
}

void wifi_drop_for_test() {
    logf("wifi: dropping the connection for 5 s (test)");
    g_drop_until_ms = millis() + 5000;
    // Not WiFi.disconnect(): in core 3.1.2 it also erases the SSID and password
    // from the station config, so nothing could reconnect until a reboot.
    wifi_station_disconnect();
}

void button_task(void*) {
    static uint32_t pressed_since = 0;
    if (digitalRead(kFlashButton) == LOW) {
        if (pressed_since == 0) {
            pressed_since = millis() | 1U;
        } else if (millis() - pressed_since >= 3000 && !g_setup) {
            enter_setup_mode("FLASH button held for 3 s");
        }
    } else {
        pressed_since = 0;
    }
}

}  // namespace os
