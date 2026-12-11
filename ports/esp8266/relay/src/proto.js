// SPDX-License-Identifier: Apache-2.0
// Relay <-> board messages; the C++ side is ports/esp8266/lib/relay_proto.cpp.
// One message per binary WebSocket message, integers little-endian.
//
//   relay -> board  CHALLENGE 0x10  u8 version, 32-byte nonce
//   board -> relay  AUTH      0x01  64-byte ECDSA P-256 signature (r||s) over
//                                   "airoxr-relay-v1" || nonce, then u8 n + firmware
//   relay -> board  AUTH_OK   0x11  (empty)
//   relay -> board  REQUEST   0x12  u32 id, u8 method, u8 flags, u8 n + path, u8 n + if-none-match
//   board -> relay  RESP_HEAD 0x02  u32 id, u16 status, u8 flags, u32 length, u8 n + type, u8 n + etag
//   board -> relay  RESP_BODY 0x03  u32 id, then body bytes
//   board -> relay  RESP_END  0x04  u32 id

export const VERSION = 1;
export const AUTH_CONTEXT = "airoxr-relay-v1";
export const NONCE_SIZE = 32;
export const SIGNATURE_SIZE = 64;
export const MAX_STRING = 128;
export const FLAG_GZIP = 0x01;
export const T = Object.freeze({
  AUTH: 0x01, RESP_HEAD: 0x02, RESP_BODY: 0x03, RESP_END: 0x04,
  CHALLENGE: 0x10, AUTH_OK: 0x11, REQUEST: 0x12,
});
export const METHOD = Object.freeze({ GET: 0, HEAD: 1 });

const enc = new TextEncoder();
const dec = new TextDecoder("utf-8", { fatal: true });

function strBytes(s) {
  const b = enc.encode(s ?? "");
  if (b.length > MAX_STRING) throw new RangeError("string too long");
  return b;
}

export function encodeChallenge(nonce) {
  if (nonce.length !== NONCE_SIZE) throw new RangeError("nonce size");
  const m = new Uint8Array(2 + NONCE_SIZE);
  m[0] = T.CHALLENGE;
  m[1] = VERSION;
  m.set(nonce, 2);
  return m;
}

export function encodeAuthOk() {
  return Uint8Array.of(T.AUTH_OK);
}

export function encodeRequest({ id, method, gzip, path, ifNoneMatch }) {
  const p = strBytes(path);
  const e = strBytes(ifNoneMatch);
  const m = new Uint8Array(1 + 4 + 1 + 1 + 1 + p.length + 1 + e.length);
  const v = new DataView(m.buffer);
  m[0] = T.REQUEST;
  v.setUint32(1, id >>> 0, true);
  m[5] = method === "HEAD" ? METHOD.HEAD : METHOD.GET;
  m[6] = gzip ? FLAG_GZIP : 0;
  m[7] = p.length;
  m.set(p, 8);
  m[8 + p.length] = e.length;
  m.set(e, 9 + p.length);
  return m;
}

/** The bytes the board signs. */
export function signedMessage(nonce) {
  const c = enc.encode(AUTH_CONTEXT);
  const m = new Uint8Array(c.length + nonce.length);
  m.set(c, 0);
  m.set(nonce, c.length);
  return m;
}

class Reader {
  constructor(bytes) {
    this.b = bytes;
    this.v = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    this.p = 0;
  }
  need(k) {
    if (this.p + k > this.b.length) throw new RangeError("truncated");
  }
  u8() { this.need(1); return this.b[this.p++]; }
  u16() { this.need(2); const x = this.v.getUint16(this.p, true); this.p += 2; return x; }
  u32() { this.need(4); const x = this.v.getUint32(this.p, true); this.p += 4; return x; }
  bytes(k) { this.need(k); const x = this.b.subarray(this.p, this.p + k); this.p += k; return x; }
  str() {
    const k = this.u8();
    if (k > MAX_STRING) throw new RangeError("string too long");
    return dec.decode(this.bytes(k));
  }
  rest() { const x = this.b.subarray(this.p); this.p = this.b.length; return x; }
  end() { if (this.p !== this.b.length) throw new RangeError("trailing bytes"); }
}

/**
 * Decode a board -> relay message. Returns { type, ... } or throws RangeError
 * on anything malformed (wrong length, unknown type, bad UTF-8).
 */
export function decodeFromBoard(bytes) {
  const r = new Reader(bytes);
  const type = r.u8();
  let out;
  switch (type) {
    case T.AUTH:
      out = { type, signature: r.bytes(SIGNATURE_SIZE), firmware: r.str() };
      break;
    case T.RESP_HEAD:
      out = {
        type, id: r.u32(), status: r.u16(), gzip: (r.u8() & FLAG_GZIP) !== 0,
        length: r.u32(), contentType: r.str(), etag: r.str(),
      };
      break;
    case T.RESP_BODY:
      return { type, id: r.u32(), body: r.rest() };
    case T.RESP_END:
      out = { type, id: r.u32() };
      break;
    default:
      throw new RangeError(`unknown message type 0x${type.toString(16)}`);
  }
  r.end();
  return out;
}

export function hexToBytes(hex) {
  if (!/^(?:[0-9a-fA-F]{2})*$/.test(hex)) throw new RangeError("bad hex");
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(hex.substr(i * 2, 2), 16);
  return out;
}

/** Import an uncompressed P-256 public key (65 bytes, hex) for ECDSA verify. */
export async function importDeviceKey(hex) {
  const raw = hexToBytes(hex);
  if (raw.length !== 65 || raw[0] !== 0x04) throw new RangeError("DEVICE_PUBKEY must be 65-byte uncompressed P-256 hex");
  return crypto.subtle.importKey("raw", raw, { name: "ECDSA", namedCurve: "P-256" }, false, ["verify"]);
}

/** Verify the board's raw r||s signature over AUTH_CONTEXT || nonce. */
export async function verifyAuth(key, nonce, signature) {
  if (signature.length !== SIGNATURE_SIZE) return false;
  return crypto.subtle.verify({ name: "ECDSA", hash: "SHA-256" }, key, signature, signedMessage(nonce));
}

/**
 * Same rules as the board's sanitize_path (lib/http_path.cpp): "/" then
 * [A-Za-z0-9._/-], at most 96 characters, no "..", "//" or "/.".
 */
export function cleanPath(path) {
  if (typeof path !== "string" || path.length === 0 || path.length > 96 || path[0] !== "/") return null;
  if (!/^[A-Za-z0-9._/-]+$/.test(path)) return null;
  if (path.includes("..") || path.includes("//") || path.includes("/.")) return null;
  return path;
}
