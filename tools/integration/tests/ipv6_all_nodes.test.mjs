import assert from 'node:assert/strict';
import { test } from 'node:test';
import { connectHost } from '../lib/host.mjs';
import { connect, until } from '../lib/mini.mjs';

const PROBES = 5;

// argv: interface, host MAC, host link-local, Mini MAC, Mini link-local.
// Sends ICMPv6 echo requests to the Mini's link-local address, first in
// frames to the Mini's MAC address, then in frames to 33:33:00:00:00:01, and
// prints the replies of each as "<unicast> <all-nodes>". A multicast echo
// request gets no answer from lwIP, so the IPv6 destination stays unicast.
const PROBE = String.raw`
import os, select, socket, struct, sys, time
iface, host_mac, host_ip, mini_mac, mini_ip, count = sys.argv[1:7]
mac = lambda text: bytes.fromhex(text.replace(':', ''))
host_mac, mini_mac = mac(host_mac), mac(mini_mac)
src = socket.inet_pton(socket.AF_INET6, host_ip)
dst = socket.inet_pton(socket.AF_INET6, mini_ip)
def checksum(data):
    total = sum(struct.unpack('!%dH' % (len(data) // 2), data))
    while total >> 16:
        total = (total & 0xffff) + (total >> 16)
    return ~total & 0xffff
def frame(l2, ident, seq):
    icmp = struct.pack('!BBHHH', 128, 0, 0, ident, seq) + bytes(16)
    icmp = icmp[:2] + struct.pack('!H', checksum(src + dst + struct.pack('!I3xB', len(icmp), 58) + icmp)) + icmp[4:]
    return l2 + host_mac + b'\x86\xdd' + struct.pack('!IHBB', 6 << 28, len(icmp), 58, 64) + src + dst + icmp
sock = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x86dd))
sock.bind((iface, 0))
ident = os.getpid() & 0xffff
answers = []
for variant, l2 in enumerate((mini_mac, mac('33:33:00:00:00:01'))):
    got = 0
    for n in range(int(count)):
        seq = variant * 256 + n
        sock.send(frame(l2, ident, seq))
        end = time.time() + 1
        while time.time() < end and select.select([sock], [], [], max(0, end - time.time()))[0]:
            packet = sock.recv(2048)
            if packet[6:12] == mini_mac and len(packet) >= 62 and packet[20] == 58 and packet[54] == 129 \
                    and struct.unpack('!HH', packet[58:62]) == (ident, seq):
                got += 1
                break
    answers.append(got)
print(*answers)
`;

// Routers send their advertisements to ff02::1. A Mini that drops frames to
// 33:33:00:00:00:01 takes no address from them, unless the router answers its
// solicitations by unicast.
test('the Mini answers an IPv6 packet in a frame to the all-nodes group', { timeout: 120_000 }, async t => {
  const mini = await connect();
  // close() stores the network settings as found.
  t.after(() => mini.close());
  if (!(await mini.rpc('getDeviceCapabilities')).includes('ipv6')) return t.skip('the Mini has no IPv6 setting');
  const { interface_name: link, ipv4_address: own } = await mini.rpc('getNetworkState');
  // An access point can hold back multicast frames to a Wi-Fi station.
  if (link !== 'eth0') return t.skip(`covers the Ethernet MAC's address filter; the Mini is on ${link}`);
  if (!mini.remoteHost) return t.skip('needs a host on the Mini\'s link; the bench file names none (JETKVM_REMOTE_HOST)');
  const host = await connectHost(mini);
  if (host.system !== 'linux') return t.skip(`needs a Linux host for a raw packet socket; the host of this bench is ${host.system}`);
  assert.match(own ?? '', /^\d+\.\d+\.\d+\.\d+$/, 'the Mini has no IPv4 address');
  const route = await host.exec(`ip -o route get ${own}`);
  if (/ via /.test(route)) return t.skip(`the host reaches the Mini through a router: ${route.trim()}`);
  const iface = route.match(/ dev (\S+)/)?.[1];
  assert.ok(iface, `no interface in the host's route to the Mini: ${route.trim()}`);
  const rights = await host.exec('sudo -n python3 -c "" 2>/dev/null && echo yes || echo no');
  if (rights.trim() !== 'yes') return t.skip('needs python3 under passwordless sudo on the host for a raw packet socket');
  const hostMac = (await host.exec(`cat /sys/class/net/${iface}/address`)).trim();
  const hostLinkLocal = (await host.exec(`ip -o -6 addr show dev ${iface} scope link`)).match(/inet6 (fe80:[0-9a-f:]+)\//)?.[1];
  if (!hostLinkLocal) return t.skip(`the host has no IPv6 link-local address on ${iface}`);

  const found = await mini.rpc('getNetworkSettings');
  if (found.ipv6_mode === 'disabled') await mini.rpc('setNetworkSettings', { settings: { ...found, ipv6_mode: 'link_local' } });
  const state = await until(() => mini.rpc('getNetworkState'), now => now.ipv6_link_local, 30);
  const args = [iface, hostMac, hostLinkLocal, state.mac_address, state.ipv6_link_local, PROBES];
  const [unicast, allNodes] = (await host.exec(`sudo -n python3 - ${args.join(' ')}`, { input: PROBE, timeoutMs: 60_000 }))
    .trim().split(' ').map(Number);
  t.diagnostic(`the Mini (${state.mac_address}, ${state.ipv6_link_local}) gave ${unicast}/${PROBES} answers in frames to its MAC address, ${allNodes}/${PROBES} in frames to 33:33:00:00:00:01`);
  assert.ok(unicast > 0, 'the Mini answered no echo request in a frame to its own MAC address, so the probe does not reach it');
  assert.ok(allNodes > 0, 'the Mini drops frames to 33:33:00:00:00:01, where router advertisements arrive');
});
