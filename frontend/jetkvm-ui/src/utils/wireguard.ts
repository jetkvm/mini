export interface WireguardPeer {
  name?: string;
  public_key: string;
  preshared_key?: string;
  endpoint?: string;
  allowed_ips: string[];
  persistent_keepalive: number;
}

export interface WireguardSettings {
  enabled: boolean;
  private_key?: string;
  addresses: string[];
  listen_port?: number;
  mtu?: number;
  peers: WireguardPeer[];
}

export interface WireguardPeerStatus {
  name?: string;
  publicKey: string;
  endpoint?: string;
  secondsSinceHandshake?: number;
  rxBytes: number;
  txBytes: number;
  unresolvedHost?: string;
  unanswered?: boolean;
}

export interface WireguardStatus {
  enabled: boolean;
  up: boolean;
  publicKey?: string;
  listenPort?: number;
  error?: string;
  peers: WireguardPeerStatus[];
}

const RECENT_HANDSHAKE_SEC = 180;

export function plainError(error: string, peers: number): string {
  const text = peers === 1 ? error.replace(/^peer 1: /i, "") : error;
  return text.charAt(0).toUpperCase() + text.slice(1);
}

export function peerTitle(peer: {
  name?: string;
  endpoint?: string;
  allowed_ips?: string[];
}): string | undefined {
  return peer.name || peer.endpoint?.replace(/:\d+$/, "") || peer.allowed_ips?.[0];
}

export type PeerState =
  | { kind: "connected" }
  | { kind: "connecting" }
  | { kind: "waiting" }
  | { kind: "no-answer" }
  | { kind: "not-found"; host: string }
  | { kind: "last-seen"; seconds: number };

export function peerState(
  status: WireguardPeerStatus | undefined,
  dials: boolean,
): PeerState | undefined {
  if (!status) return undefined;
  if (status.unresolvedHost) return { kind: "not-found", host: status.unresolvedHost };
  const seconds = status.secondsSinceHandshake;
  if (seconds !== undefined && seconds < RECENT_HANDSHAKE_SEC) return { kind: "connected" };
  if (status.unanswered) return { kind: "no-answer" };
  if (seconds !== undefined) return { kind: "last-seen", seconds };
  return dials ? { kind: "connecting" } : { kind: "waiting" };
}
