// SPDX-License-Identifier: Apache-2.0
// Check a signature from the board's `sign <nonce>` shell command with the
// relay's own verifier:  node test/check_board_sig.mjs <pubkey hex> <nonce hex> <signature hex>
import { hexToBytes, importDeviceKey, verifyAuth } from "../src/proto.js";

const [pub, nonce, sig] = process.argv.slice(2);
if (!sig) {
  console.error("usage: node test/check_board_sig.mjs <pubkey hex> <nonce hex> <signature hex>");
  process.exit(2);
}
const key = await importDeviceKey(pub);
const good = await verifyAuth(key, hexToBytes(nonce), hexToBytes(sig));
const bad = hexToBytes(sig);
bad[0] ^= 1;
const flipped = await verifyAuth(key, hexToBytes(nonce), bad);
console.log(`board signature ${good ? "VERIFIES" : "does NOT verify"}; with one bit flipped it ${flipped ? "still verifies (BAD)" : "is refused"}`);
process.exit(good && !flipped ? 0 : 1);
