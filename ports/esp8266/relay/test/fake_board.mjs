// SPDX-License-Identifier: Apache-2.0
// A stand-in for the ESP8266: connects to the relay, answers the challenge,
// and serves ports/esp8266/site the way the firmware does (gzip, ETag, 404).
import { readFileSync, existsSync } from "node:fs";
import { gzipSync } from "node:zlib";
import { T, decodeChallengeForTest, hexToBytes, signedMessage } from "./wire.mjs";

const SITE = new URL("../../site/", import.meta.url);
const TYPES = { html: "text/html", css: "text/css", svg: "image/svg+xml", js: "application/javascript", json: "application/json" };

function u32(n) {
  const b = new Uint8Array(4);
  new DataView(b.buffer).setUint32(0, n, true);
  return b;
}
function str(s) {
  const b = new TextEncoder().encode(s);
  return Uint8Array.of(b.length, ...b);
}
const cat = (...parts) => {
  const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
  let o = 0;
  for (const p of parts) {
    out.set(p, o);
    o += p.length;
  }
  return out;
};

export async function importTestKey(vectors) {
  const pub = hexToBytes(vectors.ecdsa.public_key);
  const b64 = (b) => Buffer.from(b).toString("base64url");
  return crypto.subtle.importKey(
    "jwk",
    { kty: "EC", crv: "P-256", d: b64(hexToBytes(vectors.ecdsa.private_scalar)), x: b64(pub.subarray(1, 33)), y: b64(pub.subarray(33)) },
    { name: "ECDSA", namedCurve: "P-256" }, false, ["sign"],
  );
}

/**
 * opts.key: CryptoKey to sign with (null = send garbage).
 * opts.authOverride: send these AUTH bytes instead (replay test).
 * opts.delayMs: wait before answering each request.
 * opts.onAuth(bytes): sees the AUTH message it sent.
 */
export function connectBoard(url, opts = {}) {
  const ws = new WebSocket(url);
  ws.binaryType = "arraybuffer";
  const state = { ws, authed: false, closed: null, requests: 0 };
  state.ready = new Promise((resolve) => {
    ws.addEventListener("message", async (ev) => {
      if (typeof ev.data === "string") return;
      const m = new Uint8Array(ev.data);
      if (m[0] === T.CHALLENGE) {
        const { nonce } = decodeChallengeForTest(m);
        let auth;
        if (opts.authOverride) {
          auth = opts.authOverride;
        } else {
          const sig = opts.key
            ? new Uint8Array(await crypto.subtle.sign({ name: "ECDSA", hash: "SHA-256" }, opts.key, signedMessage(nonce)))
            : new Uint8Array(64).fill(7);
          auth = cat(Uint8Array.of(T.AUTH), sig, str("fake-0.1.0"));
        }
        opts.onAuth?.(auth);
        ws.send(auth);
      } else if (m[0] === T.AUTH_OK) {
        state.authed = true;
        resolve(true);
      } else if (m[0] === T.REQUEST) {
        state.requests += 1;
        if (opts.delayMs) await new Promise((r) => setTimeout(r, opts.delayMs));
        if (ws.readyState === WebSocket.OPEN) serve(ws, m);
      }
    });
    ws.addEventListener("close", (ev) => {
      state.closed = { code: ev.code, reason: ev.reason };
      resolve(false);
    });
  });
  return state;
}

function serve(ws, m) {
  const v = new DataView(m.buffer, m.byteOffset);
  const id = v.getUint32(1, true);
  const method = m[5];
  const gzip = (m[6] & 1) !== 0;
  const pl = m[7];
  const path = new TextDecoder().decode(m.subarray(8, 8 + pl));
  const il = m[8 + pl];
  const inm = new TextDecoder().decode(m.subarray(9 + pl, 9 + pl + il));

  let status = 200;
  let body;
  let type;
  if (path === "/api/status") {
    body = new TextEncoder().encode(JSON.stringify({ name: "AIROX-R Nano-lite", version: "fake", uptime_s: 1, requests: 1, free_heap: 40000, site: "test", boots: 1 }));
    type = "application/json";
  } else {
    let file = path.endsWith("/") ? path + "index.html" : path;
    let url = new URL("." + file, SITE);
    if (!existsSync(url)) {
      status = 404;
      file = "/404.html";
      url = new URL("./404.html", SITE);
    }
    body = readFileSync(url);
    type = TYPES[file.split(".").pop()] ?? "application/octet-stream";
  }
  if (gzip) body = gzipSync(body, { level: 9 });
  const etag = `"74657374-${body.length.toString(16)}"`;
  if (status === 200 && inm && inm.replace(/^W\//, "") === etag) {
    ws.send(cat(Uint8Array.of(T.RESP_HEAD), u32(id), Uint8Array.of(0x30, 0x01, gzip ? 1 : 0), u32(0), str(type), str(etag)));
    ws.send(cat(Uint8Array.of(T.RESP_END), u32(id)));
    return;
  }
  ws.send(cat(Uint8Array.of(T.RESP_HEAD), u32(id), Uint8Array.of(status & 0xff, status >> 8, gzip ? 1 : 0), u32(body.length), str(type), str(etag)));
  if (method === 0) {
    for (let o = 0; o < body.length; o += 1024) ws.send(cat(Uint8Array.of(T.RESP_BODY), u32(id), body.subarray(o, o + 1024)));
  }
  ws.send(cat(Uint8Array.of(T.RESP_END), u32(id)));
}
