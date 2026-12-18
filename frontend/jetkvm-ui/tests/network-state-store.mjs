// The network state store (src/hooks/stores.ts) fed with getNetworkState
// results and networkState events.
// Run from frontend/jetkvm-ui with Node 22.21.1: node --test tests/network-state-store.mjs
import assert from "node:assert/strict";
import { test } from "node:test";
import { fileURLToPath } from "node:url";

import { rolldown } from "rolldown";

const bundle = await rolldown({
  input: fileURLToPath(new URL("../src/hooks/stores.ts", import.meta.url)),
  resolve: { alias: { "@": fileURLToPath(new URL("../src", import.meta.url)) } },
  transform: {
    define: { "process.env.NODE_ENV": '"production"', "import.meta.env.DEV": "false" },
  },
  logLevel: "silent",
});
const { output } = await bundle.generate({ format: "esm" });
const { useNetworkStateStore } = await import(
  `data:text/javascript;base64,${Buffer.from(output[0].code).toString("base64")}`
);

const LEASE = {
  ip: "192.168.1.50",
  netmask: "255.255.255.0",
  hostname: "jetkvm",
  server_id: "192.168.1.1",
  dhcp_client: "lwip",
  lease: 86400e9,
  routers: ["192.168.1.1"],
  dns_servers: ["192.168.1.1"],
};

function deviceState({ linkLocal, ipv4 }) {
  return {
    ipv4_addresses: ipv4 ? ["192.168.1.50"] : [],
    ipv6_addresses: [],
    interface_name: "ETH_DEF",
    hostname: "jetkvm",
    mac_address: "02:00:00:00:00:01",
    up: true,
    online: ipv4,
    ipv4_ready: ipv4,
    ipv6_ready: !!linkLocal,
    last_updated: "2026-12-09T12:00:00Z",
    ...(linkLocal ? { ipv6_link_local: linkLocal } : {}),
    ...(ipv4 ? { ipv4_address: "192.168.1.50" } : {}),
    dhcp_lease: ipv4 ? LEASE : {},
  };
}

test("a state without the link-local address clears the one the last state had", () => {
  const { setNetworkState } = useNetworkStateStore.getState();
  setNetworkState(deviceState({ linkLocal: "fe80::1", ipv4: true }));
  assert.equal(useNetworkStateStore.getState().ipv6_link_local, "fe80::1");
  setNetworkState(deviceState({ linkLocal: null, ipv4: true }));
  assert.equal(useNetworkStateStore.getState().ipv6_link_local, undefined);
});

test("a state without the IPv4 address clears the one the last state had", () => {
  const { setNetworkState } = useNetworkStateStore.getState();
  setNetworkState(deviceState({ linkLocal: "fe80::1", ipv4: true }));
  setNetworkState(deviceState({ linkLocal: "fe80::1", ipv4: false }));
  assert.equal(useNetworkStateStore.getState().ipv4_address, undefined);
});

test("the lease setters still change the lease after a new state", () => {
  useNetworkStateStore.getState().setNetworkState(deviceState({ linkLocal: null, ipv4: true }));
  const expiry = "2026-12-10T12:00:00Z";
  useNetworkStateStore.getState().setDhcpLease({ ...LEASE, ip: "192.168.1.51" });
  useNetworkStateStore.getState().setDhcpLeaseExpiry(expiry);
  assert.equal(useNetworkStateStore.getState().dhcp_lease.ip, "192.168.1.51");
  assert.equal(useNetworkStateStore.getState().dhcp_lease.lease_expiry, expiry);
});
