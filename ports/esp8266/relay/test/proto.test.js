// SPDX-License-Identifier: Apache-2.0
import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import {
  T, cleanPath, decodeFromBoard, encodeChallenge, encodeRequest, hexToBytes, importDeviceKey,
  signedMessage, verifyAuth,
} from "../src/proto.js";

const V = JSON.parse(readFileSync(new URL("../../tests/relay_vectors.json", import.meta.url), "utf8"));
const hex = (b) => Buffer.from(b).toString("hex");

describe("messages match the C++ side byte for byte", () => {
  it("CHALLENGE", () => {
    expect(hex(encodeChallenge(hexToBytes(V.challenge.nonce)))).toBe(V.challenge.hex);
  });
  it("REQUEST", () => {
    const r = V.request;
    const m = encodeRequest({ id: r.id, method: r.method, gzip: r.gzip, path: r.path, ifNoneMatch: r.if_none_match });
    expect(hex(m)).toBe(r.hex);
  });
  it("AUTH", () => {
    const m = decodeFromBoard(hexToBytes(V.auth.hex));
    expect(m.type).toBe(T.AUTH);
    expect(hex(m.signature)).toBe(V.auth.signature);
    expect(m.firmware).toBe(V.auth.firmware);
  });
  it("RESP_HEAD", () => {
    const h = V.resp_head;
    expect(decodeFromBoard(hexToBytes(h.hex))).toEqual({
      type: T.RESP_HEAD, id: h.id, status: h.status, gzip: h.gzip, length: h.length,
      contentType: h.content_type, etag: h.etag,
    });
  });
  it("RESP_BODY and RESP_END", () => {
    const b = decodeFromBoard(hexToBytes(V.resp_body.hex));
    expect(b.id).toBe(7);
    expect(new TextDecoder().decode(b.body)).toBe("hello");
    expect(decodeFromBoard(hexToBytes(V.resp_end.hex))).toEqual({ type: T.RESP_END, id: 7 });
  });
  it("signed message", () => {
    expect(hex(signedMessage(hexToBytes(V.ecdsa.nonce)))).toBe(V.ecdsa.signed_message);
  });
});

describe("malformed board messages are refused", () => {
  const head = hexToBytes(V.resp_head.hex);
  it("truncated", () => expect(() => decodeFromBoard(head.subarray(0, head.length - 1))).toThrow(RangeError));
  it("trailing byte", () => expect(() => decodeFromBoard(Uint8Array.of(...head, 0))).toThrow(RangeError));
  it("unknown type", () => expect(() => decodeFromBoard(Uint8Array.of(0x7f, 0, 0, 0, 0))).toThrow(RangeError));
  it("relay-only type from the board", () => expect(() => decodeFromBoard(hexToBytes(V.challenge.hex))).toThrow(RangeError));
  it("empty", () => expect(() => decodeFromBoard(new Uint8Array(0))).toThrow(RangeError));
  it("over-long string", () => {
    const m = Uint8Array.of(0x01, ...new Uint8Array(64), 200, ...new Uint8Array(200));
    expect(() => decodeFromBoard(m)).toThrow(RangeError);
  });
  it("bad UTF-8", () => {
    const m = Uint8Array.of(0x01, ...new Uint8Array(64), 2, 0xc3, 0x28);
    expect(() => decodeFromBoard(m)).toThrow();
  });
  it("encoder refuses an over-long path", () => {
    expect(() => encodeRequest({ id: 1, method: "GET", gzip: true, path: "/" + "a".repeat(200), ifNoneMatch: "" })).toThrow(RangeError);
  });
});

describe("ECDSA P-256 device authentication", () => {
  const nonce = hexToBytes(V.ecdsa.nonce);
  const sig = hexToBytes(V.ecdsa.signature);
  it("accepts the right signature", async () => {
    const key = await importDeviceKey(V.ecdsa.public_key);
    expect(await verifyAuth(key, nonce, sig)).toBe(true);
  });
  it("refuses a flipped bit", async () => {
    const key = await importDeviceKey(V.ecdsa.public_key);
    const bad = sig.slice();
    bad[10] ^= 1;
    expect(await verifyAuth(key, nonce, bad)).toBe(false);
  });
  it("refuses the signature for another nonce (replay)", async () => {
    const key = await importDeviceKey(V.ecdsa.public_key);
    const other = nonce.slice();
    other[0] ^= 0xff;
    expect(await verifyAuth(key, other, sig)).toBe(false);
  });
  it("refuses a wrong-size signature", async () => {
    const key = await importDeviceKey(V.ecdsa.public_key);
    expect(await verifyAuth(key, nonce, sig.subarray(0, 63))).toBe(false);
  });
  it("refuses a malformed public key", async () => {
    await expect(importDeviceKey("")).rejects.toThrow();
    await expect(importDeviceKey("02" + "00".repeat(32))).rejects.toThrow();
  });
});

describe("path rules match the board's sanitize_path", () => {
  it.each(["/", "/index.html", "/style.css", "/a/b-c_d.txt", "/api/status"])("allows %s", (p) => {
    expect(cleanPath(p)).toBe(p);
  });
  it.each(["", "x", "/..", "/a/../b", "//x", "/.version", "/a/.git", "/a b", "/%41", "/a?b", "/" + "a".repeat(96)])(
    "refuses %j", (p) => expect(cleanPath(p)).toBeNull(),
  );
});
