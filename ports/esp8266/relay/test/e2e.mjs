// SPDX-License-Identifier: Apache-2.0
// End-to-end test of the relay: runs the real Worker under `wrangler dev`
// (workerd, locally) and a fake board, then checks every case in the plan.
//   cd ports/esp8266/relay && npm run e2e
import { spawn } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { connectBoard, importTestKey } from "./fake_board.mjs";

const V = JSON.parse(readFileSync(new URL("../../tests/relay_vectors.json", import.meta.url), "utf8"));
const SITE = new URL("../../site/", import.meta.url);
const PORT = 8799;
const BASE = `http://127.0.0.1:${PORT}`;
const WS = `ws://127.0.0.1:${PORT}/_device`;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

let failures = 0;
function check(ok, what) {
  console.log(`${ok ? "PASS" : "FAIL"} ${what}`);
  if (!ok) failures += 1;
}

const state = mkdtempSync(join(tmpdir(), "airoxr-relay-"));
const wrangler = spawn(
  process.execPath,
  [new URL("../node_modules/wrangler/bin/wrangler.js", import.meta.url).pathname.replace(/^\/([A-Za-z]:)/, "$1"),
    "dev", "--ip", "127.0.0.1", "--port", String(PORT), "--persist-to", state,
    "--var", `DEVICE_PUBKEY:${V.ecdsa.public_key}`, "--show-interactive-dev-session=false", "--log-level", "warn"],
  { cwd: new URL("..", import.meta.url), stdio: ["ignore", "pipe", "pipe"] },
);
let log = "";
wrangler.stdout.on("data", (d) => (log += d));
wrangler.stderr.on("data", (d) => (log += d));

async function waitReady() {
  for (let i = 0; i < 120; i++) {
    try {
      await fetch(`${BASE}/api/status`);
      return;
    } catch {
      await sleep(500);
    }
  }
  throw new Error("wrangler dev did not start:\n" + log);
}

const text = async (r) => new TextDecoder().decode(await r.arrayBuffer());
const file = (name) => readFileSync(new URL(name, SITE), "utf8");

async function main() {
  await waitReady();
  const key = await importTestKey(V);

  // 1. No board yet, nothing saved.
  let r = await fetch(`${BASE}/`);
  check(r.status === 503 && r.headers.get("x-served-by") === "relay", `no board, no copy -> 503 (got ${r.status})`);
  r = await fetch(`${BASE}/_device`);
  check(r.status === 426, `plain GET /_device -> 426 (got ${r.status})`);

  // 2. Bad signature is refused.
  const bad = connectBoard(WS, { key: null });
  check((await bad.ready) === false && bad.closed?.code === 4001, `bad signature -> closed 4001 (got ${JSON.stringify(bad.closed)})`);

  // 3. Replay: a valid AUTH from one connection, resent on another.
  let captured;
  const first = connectBoard(WS, { key, onAuth: (a) => (captured = a) });
  check((await first.ready) === true, "good signature -> AUTH_OK");
  first.ws.close();
  await sleep(300);
  const replay = connectBoard(WS, { authOverride: captured });
  check((await replay.ready) === false && replay.closed?.code === 4001, `replayed AUTH -> closed 4001 (got ${JSON.stringify(replay.closed)})`);

  // 4. Connected board serves the site.
  const board = connectBoard(WS, { key });
  check((await board.ready) === true, "board connected and authenticated");
  for (const [path, name, type] of [["/", "index.html", "text/html"], ["/style.css", "style.css", "text/css"], ["/favicon.svg", "favicon.svg", "image/svg+xml"]]) {
    r = await fetch(BASE + path);
    const body = await text(r);
    check(r.status === 200 && r.headers.get("x-served-by") === "esp8266", `GET ${path} -> 200 from esp8266 (got ${r.status} ${r.headers.get("x-served-by")})`);
    check(body === file(name), `GET ${path} body equals site/${name}`);
    check((r.headers.get("content-type") ?? "").startsWith(type), `GET ${path} type ${type}`);
    const etag = r.headers.get("etag") ?? "";
    check(etag.startsWith('W/"'), `GET ${path} weak ETag ${etag}`);
    const r2 = await fetch(BASE + path, { headers: { "If-None-Match": etag } });
    check(r2.status === 304, `GET ${path} If-None-Match -> 304 (got ${r2.status})`);
  }
  r = await fetch(`${BASE}/missing-page`);
  check(r.status === 404 && (await text(r)) === file("404.html"), `GET /missing-page -> 404 page (got ${r.status})`);
  r = await fetch(`${BASE}/a%20b`);
  check(r.status === 404, `invalid path /a%20b -> 404 (got ${r.status})`);
  r = await fetch(`${BASE}/.version`);
  check(r.status === 404, `hidden file /.version -> 404 (got ${r.status})`);
  r = await fetch(`${BASE}/`, { method: "HEAD" });
  check(r.status === 200 && (await r.arrayBuffer()).byteLength === 0, `HEAD / -> 200, no body (got ${r.status})`);
  r = await fetch(`${BASE}/`, { method: "POST", body: "x" });
  check(r.status === 405 && (r.headers.get("allow") ?? "").includes("GET"), `POST / -> 405 (got ${r.status})`);
  r = await fetch(`${BASE}/api/status`);
  const s = await r.json();
  check(r.status === 200 && s.name === "AIROX-R Nano-lite" && r.headers.get("cache-control") === "no-store", "/api/status relayed, no-store");

  // 5. A second board with the right key replaces the first.
  const second = connectBoard(WS, { key });
  check((await second.ready) === true, "second board authenticates");
  await sleep(300);
  check(board.closed?.code === 4000, `first board closed 4000 "replaced" (got ${JSON.stringify(board.closed)})`);
  r = await fetch(`${BASE}/`);
  check(r.status === 200 && r.headers.get("x-served-by") === "esp8266", "site still served after the switch");

  // 6. Board goes offline: last good copies, marked.
  second.ws.close();
  await sleep(500);
  r = await fetch(`${BASE}/`);
  check(r.status === 200 && r.headers.get("x-served-by") === "cloudflare-cache" && (await text(r)) === file("index.html"),
    `offline: / from cloudflare-cache (got ${r.status} ${r.headers.get("x-served-by")})`);
  r = await fetch(`${BASE}/api/status`);
  check(r.status === 200 && r.headers.get("x-served-by") === "cloudflare-cache", "offline: /api/status copy -> page shows the offline note");
  r = await fetch(`${BASE}/never-fetched.css`);
  check(r.status === 503, `offline, no copy -> 503 (got ${r.status})`);

  // 7. Slow board: timeout after 10 s falls back to the copy; queue limit.
  const slow = connectBoard(WS, { key, delayMs: 12_000 });
  check((await slow.ready) === true, "slow board connected");
  const t0 = Date.now();
  const many = await Promise.all(Array.from({ length: 10 }, () => fetch(`${BASE}/`).then((x) => [x.status, x.headers.get("x-served-by"), x.headers.get("x-relay-reason")])));
  const secs = (Date.now() - t0) / 1000;
  const busy = many.filter((m) => m[2] === "busy").length;
  const timedOut = many.filter((m) => m[2] === "timeout").length;
  check(busy >= 1, `queue of 8: ${busy} of 10 refused as busy, served from the copy`);
  check(timedOut >= 1 && secs < 13, `every visitor answered within 10 s of arriving -> copy (${timedOut} timed out, ${secs.toFixed(1)} s)`);
  check(many.every((m) => m[0] === 200 && m[1] === "cloudflare-cache"), "every slow/busy visitor still got the page");
  await sleep(500);
  check(slow.closed?.code === 4003, `unresponsive board disconnected 4003 (got ${JSON.stringify(slow.closed)})`);
  const t1 = Date.now();
  r = await fetch(`${BASE}/`);
  check(r.status === 200 && r.headers.get("x-served-by") === "cloudflare-cache" && Date.now() - t1 < 2000,
    `next visitor gets the copy at once (${Date.now() - t1} ms), not after another 10 s`);
  slow.ws.close();
  await sleep(300);

  // 8. Rate limit: 60 per minute per IP (run last; it blocks this IP for a minute).
  const fast = connectBoard(WS, { key });
  await fast.ready;
  let limited = 0;
  for (let i = 0; i < 70; i++) {
    const x = await fetch(`${BASE}/favicon.svg`);
    await x.arrayBuffer();
    if (x.status === 429) limited += 1;
  }
  check(limited > 0, `rate limit -> ${limited} of 70 got 429`);
  fast.ws.close();
}

try {
  await main();
} catch (e) {
  console.error(e);
  failures += 1;
} finally {
  wrangler.kill();
  await sleep(500);
  rmSync(state, { recursive: true, force: true });
}
console.log(`\n${failures === 0 ? "all e2e checks passed" : `${failures} e2e checks FAILED`}`);
if (failures) console.log("--- wrangler log ---\n" + log.slice(-4000));
process.exit(failures ? 1 : 0);
