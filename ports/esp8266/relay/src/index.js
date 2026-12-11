// SPDX-License-Identifier: Apache-2.0
// Public relay for the AIROX-R Nano Lite web server on an ESP8266.
//
// The board opens one outgoing WebSocket to /_device and proves who it is by
// signing a fresh challenge with its ECDSA P-256 key (public half in the
// DEVICE_PUBKEY var). Visitors' GET/HEAD requests go to one Durable Object,
// which forwards them to the board one at a time and streams the answer back.
// The last good copy of every page is kept in the object's SQLite storage and
// served, marked "x-served-by: cloudflare-cache", while the board is offline.
import { DurableObject } from "cloudflare:workers";
import {
  T, cleanPath, decodeFromBoard, encodeAuthOk, encodeChallenge, encodeRequest,
  hexToBytes, importDeviceKey, verifyAuth,
} from "./proto.js";

const REQUEST_TIMEOUT_MS = 10_000;
const AUTH_TIMEOUT_MS = 10_000;
const MAX_QUEUE = 8;
const MAX_BODY = 512 * 1024;
const RATE_PER_MINUTE = 60;
const STATUS_SAVE_MS = 5 * 60_000; // keep /api/status's offline copy fresh without many writes
const STATUS_PATH = "/api/status";

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const stub = env.RELAY.get(env.RELAY.idFromName("device"));
    if (url.pathname === "/_device") {
      if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") {
        return new Response("WebSocket only\n", { status: 426, headers: { Upgrade: "websocket" } });
      }
      return stub.fetch(request);
    }
    if (request.method !== "GET" && request.method !== "HEAD") {
      return new Response("Method Not Allowed\n", { status: 405, headers: { Allow: "GET, HEAD" } });
    }
    return stub.fetch(request);
  },
};

function hex(bytes) {
  return Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
}

async function gunzip(bytes) {
  const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream("gzip"));
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

export class DeviceRelay extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    this.pending = new Map(); // request id -> in-flight exchange
    this.queue = []; // jobs waiting for the board
    this.busy = false;
    this.nextId = 1;
    this.rate = new Map(); // client IP -> { minute, count }
    this.statusSavedAt = 0;
    this.keyPromise = null;
    ctx.storage.sql.exec(
      `CREATE TABLE IF NOT EXISTS pages (
         path TEXT PRIMARY KEY, status INTEGER, type TEXT, etag TEXT, body BLOB, saved INTEGER)`,
    );
    // Keep-alive from the board without waking the object.
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
  }

  // ---- the board's connection --------------------------------------------

  async fetch(request) {
    const url = new URL(request.url);
    if (url.pathname === "/_device") return this.acceptBoard();
    return this.visit(request, url);
  }

  acceptBoard() {
    const { 0: client, 1: server } = new WebSocketPair();
    this.ctx.acceptWebSocket(server);
    const nonce = crypto.getRandomValues(new Uint8Array(32));
    server.serializeAttachment({ authed: false, nonce: hex(nonce), since: Date.now() });
    server.send(encodeChallenge(nonce));
    this.ctx.storage.setAlarm(Date.now() + AUTH_TIMEOUT_MS + 1000);
    return new Response(null, { status: 101, webSocket: client });
  }

  async alarm() {
    // Close connections that never authenticated.
    for (const ws of this.ctx.getWebSockets()) {
      const a = ws.deserializeAttachment();
      if (a && !a.authed && Date.now() - a.since >= AUTH_TIMEOUT_MS) ws.close(4002, "auth timeout");
    }
  }

  board() {
    return this.ctx.getWebSockets().find((ws) => ws.deserializeAttachment()?.authed === true) ?? null;
  }

  async webSocketMessage(ws, message) {
    if (typeof message === "string") return; // only "ping", answered by the auto-response
    let m;
    try {
      m = decodeFromBoard(new Uint8Array(message));
    } catch {
      ws.close(1002, "bad message");
      return;
    }
    const a = ws.deserializeAttachment() ?? {};
    if (!a.authed) {
      await this.authenticate(ws, a, m);
      return;
    }
    const x = this.pending.get(m.id);
    if (!x) return; // a request that already timed out
    if (m.type === T.RESP_HEAD) {
      if (x.head || m.length > MAX_BODY) return this.finish(m.id, { error: "bad head" });
      x.head = m;
    } else if (m.type === T.RESP_BODY) {
      if (!x.head) return this.finish(m.id, { error: "body before head" });
      x.size += m.body.length;
      if (x.size > MAX_BODY) return this.finish(m.id, { error: "body too large" });
      x.chunks.push(m.body.slice());
    } else if (m.type === T.RESP_END) {
      if (!x.head) return this.finish(m.id, { error: "end before head" });
      const body = new Uint8Array(x.size);
      let off = 0;
      for (const c of x.chunks) {
        body.set(c, off);
        off += c.length;
      }
      // HEAD answers carry the length but no body.
      if (x.method === "GET" && x.head.status !== 304 && x.size !== x.head.length) {
        return this.finish(m.id, { error: "length mismatch" });
      }
      this.finish(m.id, { head: x.head, body });
    }
  }

  async authenticate(ws, a, m) {
    if (m.type !== T.AUTH || !a.nonce) {
      ws.close(4001, "auth required");
      return;
    }
    const nonce = hexToBytes(a.nonce);
    // The nonce is used once, whatever the outcome.
    ws.serializeAttachment({ authed: false, nonce: null, since: a.since });
    let ok = false;
    try {
      this.keyPromise ??= importDeviceKey(this.env.DEVICE_PUBKEY ?? "");
      ok = await verifyAuth(await this.keyPromise, nonce, m.signature);
    } catch {
      this.keyPromise = null;
      ok = false;
    }
    if (!ok) {
      ws.close(4001, "auth failed");
      return;
    }
    for (const other of this.ctx.getWebSockets()) {
      if (other !== ws && other.deserializeAttachment()?.authed) other.close(4000, "replaced");
    }
    ws.serializeAttachment({ authed: true, firmware: m.firmware, since: Date.now() });
    ws.send(encodeAuthOk());
  }

  async webSocketClose(ws, code, reason) {
    const was = ws.deserializeAttachment()?.authed;
    try {
      ws.close(code, reason);
    } catch {
      // already closed
    }
    if (was) for (const id of [...this.pending.keys()]) this.finish(id, { error: "board disconnected" });
  }

  async webSocketError(ws) {
    await this.webSocketClose(ws, 1011, "error");
  }

  // ---- visitors -----------------------------------------------------------

  limited(request) {
    const ip = request.headers.get("CF-Connecting-IP") ?? "local";
    const minute = Math.floor(Date.now() / 60_000);
    const r = this.rate.get(ip);
    if (!r || r.minute !== minute) {
      if (this.rate.size > 10_000) this.rate.clear();
      this.rate.set(ip, { minute, count: 1 });
      return false;
    }
    r.count += 1;
    return r.count > RATE_PER_MINUTE;
  }

  async visit(request, url) {
    if (this.limited(request)) {
      return new Response("Too many requests; try again in a minute.\n", {
        status: 429, headers: { "Retry-After": "60", "Content-Type": "text/plain; charset=utf-8" },
      });
    }
    const method = request.method === "HEAD" ? "HEAD" : "GET";
    const path = cleanPath(url.pathname);
    if (path === null) return this.notFound(method);
    const inm = (request.headers.get("If-None-Match") ?? "").slice(0, 128);
    const r = await this.ask(path, method, inm);
    if (r.head) return this.answer(path, method, r.head, r.body);
    return this.fallback(path, method, r.error);
  }

  /** Queue one request for the board; resolves with { head, body } or { error }. */
  ask(path, method, ifNoneMatch) {
    if (!this.board()) return Promise.resolve({ error: "offline" });
    if (this.queue.length >= MAX_QUEUE) return Promise.resolve({ error: "busy" });
    return new Promise((resolve) => {
      // The 10 s limit runs from the visitor's arrival, queue time included.
      const job = { path, method, ifNoneMatch, resolve, deadline: Date.now() + REQUEST_TIMEOUT_MS };
      job.timer = setTimeout(() => {
        const i = this.queue.indexOf(job);
        if (i >= 0) {
          this.queue.splice(i, 1);
          resolve({ error: "timeout" });
        }
      }, REQUEST_TIMEOUT_MS);
      this.queue.push(job);
      this.pump();
    });
  }

  pump() {
    if (this.busy || this.queue.length === 0) return;
    const ws = this.board();
    if (!ws) {
      for (const j of this.queue.splice(0)) {
        clearTimeout(j.timer);
        j.resolve({ error: "offline" });
      }
      return;
    }
    const job = this.queue.shift();
    clearTimeout(job.timer);
    const id = this.nextId;
    this.nextId = (this.nextId % 0xffffffff) + 1; // u32, never 0
    this.busy = true;
    this.pending.set(id, {
      method: job.method, head: null, chunks: [], size: 0, resolve: job.resolve,
      timer: setTimeout(() => this.timedOut(id, ws), Math.max(0, job.deadline - Date.now())),
    });
    try {
      ws.send(encodeRequest({ id, method: job.method, gzip: true, path: job.path, ifNoneMatch: job.ifNoneMatch }));
    } catch {
      this.finish(id, { error: "send failed" });
    }
  }

  /**
   * A request got no answer in time. If the board never even started one, its
   * connection is most likely dead (e.g. its Wi-Fi dropped before it could say
   * goodbye): stop using it, so later visitors get the saved copy at once
   * instead of each waiting 10 s. The board reconnects by itself.
   */
  timedOut(id, ws) {
    const x = this.pending.get(id);
    if (x && !x.head) {
      try {
        ws.serializeAttachment({ authed: false, nonce: null, since: Date.now(), dead: true });
        ws.close(4003, "unresponsive");
      } catch {
        // already closed
      }
      this.finish(id, { error: "timeout" });
      for (const j of this.queue.splice(0)) {
        clearTimeout(j.timer);
        j.resolve({ error: "offline" });
      }
      return;
    }
    this.finish(id, { error: "timeout" });
  }

  finish(id, result) {
    const x = this.pending.get(id);
    if (!x) return;
    clearTimeout(x.timer);
    this.pending.delete(id);
    this.busy = false;
    x.resolve(result);
    this.pump();
  }

  async answer(path, method, head, body) {
    const headers = new Headers({ "x-served-by": "esp8266" });
    if (head.etag) headers.set("ETag", `W/${head.etag}`); // we change the encoding, so weak
    headers.set("Cache-Control", path === STATUS_PATH ? "no-store" : "public, max-age=60");
    if (head.status === 304) return new Response(null, { status: 304, headers });
    if (head.contentType) headers.set("Content-Type", head.contentType);
    if (method === "HEAD") return new Response(null, { status: head.status, headers });
    let plain;
    try {
      plain = head.gzip ? await gunzip(body) : body;
    } catch {
      return this.fallback(path, method, "bad gzip");
    }
    if (head.status === 200 || head.status === 404) this.save(path, head, plain);
    return new Response(plain, { status: head.status, headers });
  }

  save(path, head, body) {
    const now = Date.now();
    if (path === STATUS_PATH) {
      if (now - this.statusSavedAt < STATUS_SAVE_MS) return;
      this.statusSavedAt = now;
    } else {
      const old = this.ctx.storage.sql.exec("SELECT etag FROM pages WHERE path = ?", path).toArray()[0];
      if (old && old.etag === head.etag) return; // unchanged: no write
    }
    this.ctx.storage.sql.exec(
      "INSERT OR REPLACE INTO pages (path, status, type, etag, body, saved) VALUES (?, ?, ?, ?, ?, ?)",
      path, head.status, head.contentType, head.etag, body, now,
    );
  }

  fallback(path, method, why) {
    const row = this.ctx.storage.sql.exec("SELECT * FROM pages WHERE path = ?", path).toArray()[0];
    if (!row) {
      return new Response(
        "<!doctype html><meta name=viewport content='width=device-width'><title>Offline</title>" +
          "<p>The ESP8266 that serves this site is offline right now, and this page has no saved copy yet. " +
          "Please try again later.</p>",
        {
          status: 503,
          headers: {
            "Content-Type": "text/html; charset=utf-8", "Retry-After": "60",
            "Cache-Control": "no-store", "x-served-by": "relay", "x-relay-reason": why,
          },
        },
      );
    }
    const headers = new Headers({
      "Content-Type": row.type, "Cache-Control": "no-cache", "x-served-by": "cloudflare-cache",
      "x-relay-reason": why, "Last-Modified": new Date(row.saved).toUTCString(),
    });
    return new Response(method === "HEAD" ? null : row.body, { status: row.status, headers });
  }

  async notFound(method) {
    const r = await this.ask("/404.html", method, "");
    if (r.head && r.head.status === 200) {
      const res = await this.answer("/404.html", method, r.head, r.body);
      return new Response(res.body, { status: 404, headers: res.headers });
    }
    const res = this.fallback("/404.html", method, r.error ?? "not found");
    return new Response(res.body, { status: 404, headers: res.headers });
  }
}
