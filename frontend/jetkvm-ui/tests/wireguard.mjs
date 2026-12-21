import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { stripTypeScriptTypes } from "node:module";
import { test } from "node:test";

const source = readFileSync(new URL("../src/utils/wireguard.ts", import.meta.url), "utf8");
const { peerState, peerTitle, plainError } = await import(
  `data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(source)).toString("base64")}`
);

test("an error of the only server does not name it as peer 1", () => {
  assert.equal(plainError("peer 1: public key is bad", 1), "Public key is bad");
  assert.equal(plainError("peer 1: public key is bad", 2), "Peer 1: public key is bad");
  assert.equal(plainError("peer 12: public key is bad", 1), "Peer 12: public key is bad");
});

test("a peer is named by its name, else by the host of its endpoint, else by its first range", () => {
  assert.equal(peerTitle({ name: "Office", endpoint: "vpn.example.com:51820" }), "Office");
  assert.equal(peerTitle({ name: "", endpoint: "vpn.example.com:51820" }), "vpn.example.com");
  assert.equal(peerTitle({ allowed_ips: ["10.8.0.7/32"] }), "10.8.0.7/32");
  assert.equal(peerTitle({ allowed_ips: [] }), undefined);
});

test("a name that does not resolve wins, then a recent handshake", () => {
  const base = { publicKey: "k", rxBytes: 0, txBytes: 0 };
  assert.equal(peerState(undefined, true), undefined);
  assert.deepEqual(
    peerState({ ...base, unresolvedHost: "vpn.example.com", secondsSinceHandshake: 5 }, true),
    { kind: "not-found", host: "vpn.example.com" },
  );
  assert.deepEqual(peerState({ ...base, secondsSinceHandshake: 179, unanswered: true }, true), {
    kind: "connected",
  });
  assert.deepEqual(peerState({ ...base, secondsSinceHandshake: 180, unanswered: true }, true), {
    kind: "no-answer",
  });
  assert.deepEqual(peerState({ ...base, secondsSinceHandshake: 900 }, true), {
    kind: "last-seen",
    seconds: 900,
  });
  assert.deepEqual(peerState(base, true), { kind: "connecting" });
  assert.deepEqual(peerState(base, false), { kind: "waiting" });
});
