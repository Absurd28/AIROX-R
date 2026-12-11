// SPDX-License-Identifier: Apache-2.0
// Re-exports for the test helpers, plus the one decoder only a board needs.
export { T, hexToBytes, signedMessage } from "../src/proto.js";

export function decodeChallengeForTest(m) {
  if (m.length !== 34 || m[0] !== 0x10) throw new RangeError("bad challenge");
  return { version: m[1], nonce: m.subarray(2) };
}
