import { useCallback, useEffect, useMemo, useRef, useState } from "react";

import { isOnDevice } from "@/main";
import notifications from "@/notifications";
import { callJsonRpc } from "@/utils/jsonrpc";
import AgentAccessSettings, {
  AgentAddress,
  AgentClientId,
  AgentRole,
  AgentToken,
} from "@components/AgentAccessSettings";
import { type mDNSMode, useCapability } from "@hooks/stores";

interface ApiAccessState {
  enabled: boolean;
  tokens: {
    id: string;
    name: string;
    role: AgentRole;
    client: AgentClientId;
    lastUsedAt: string | null;
    expiresAt: string | null;
  }[];
}

interface TLSState {
  mode: string;
  applied?: boolean;
  forceHttps?: boolean;
}

interface TailscaleStatus {
  running: boolean;
  self?: { dnsName: string; tailscaleIPs: string[] | null };
}

const refreshMs = 3000;

async function rpc<T>(method: string, params?: Record<string, unknown>): Promise<T> {
  const response = await callJsonRpc<T>({ method, params });
  if (response.error) {
    const detail = response.error.data;
    throw new Error(typeof detail === "string" && detail ? detail : response.error.message);
  }
  return response.result;
}

const date = (value: string | null) => (value ? new Date(value) : null);

export default function AgentAccessSection() {
  const [access, setAccess] = useState<ApiAccessState | null>(null);
  const [mdns, setMdns] = useState<mDNSMode>("unknown");
  const hasTailscale = useCapability("tailscale");
  const hasTls = useCapability("tls");
  const [tlsState, setTlsState] = useState<TLSState | null>(null);
  const [tailscale, setTailscale] = useState<TailscaleStatus | null>(null);
  const [network, setNetwork] = useState<{
    hostname?: string;
    ipv4_address?: string;
    ipv6_address?: string;
  }>({});
  const hostname = network.hostname;
  const ipv4 = network.ipv4_address;
  const ipv6 = network.ipv6_address;

  const lastRequest = useRef(0);
  const refresh = useCallback(async () => {
    const request = ++lastRequest.current;
    try {
      const next = await rpc<ApiAccessState>("getApiAccess");
      if (request === lastRequest.current) setAccess(next);
    } catch (error) {
      console.warn("Failed to read the API access state", error);
    }
  }, []);

  const change = useCallback(
    async (method: string, params: Record<string, unknown>) => {
      try {
        await rpc(method, params);
      } catch (error) {
        notifications.error(error instanceof Error ? error.message : String(error));
      }
      await refresh();
    },
    [refresh],
  );

  useEffect(() => {
    void refresh();
    const timer = setInterval(() => void refresh(), refreshMs);
    rpc<{ mdns_mode: mDNSMode }>("getNetworkSettings")
      .then(settings => setMdns(settings.mdns_mode))
      .catch(() => setMdns("unknown"));
    rpc<{ hostname?: string; ipv4_address?: string; ipv6_address?: string }>("getNetworkState")
      .then(setNetwork)
      .catch(() => setNetwork({}));
    if (hasTailscale)
      void rpc<TailscaleStatus>("getTailscaleStatus")
        .then(setTailscale)
        .catch(() => setTailscale(null));
    return () => clearInterval(timer);
  }, [refresh, hasTailscale]);

  const tlsPending = tlsState?.forceHttps && tlsState.mode !== "disabled" && !tlsState.applied;
  const shouldReadTls = hasTls && (!tlsState || tlsPending);
  useEffect(() => {
    if (!shouldReadTls) return;
    let active = true;
    let reading = false;
    const read = async () => {
      if (reading) return;
      reading = true;
      try {
        const state = await rpc<TLSState>("getTLSState");
        if (active) setTlsState(state);
      } catch {
        // Retry without hiding token management or discarding a known state.
      } finally {
        reading = false;
      }
    };
    void read();
    const timer = setInterval(() => void read(), refreshMs);
    return () => {
      active = false;
      clearInterval(timer);
    };
  }, [shouldReadTls]);

  const forceHttps = tlsState?.forceHttps && tlsState.applied && tlsState.mode !== "disabled";
  const scheme = forceHttps ? "https" : "http";

  const addresses = useMemo(() => {
    const list: AgentAddress[] = [];
    if (hasTls && !tlsState) return list;
    if (hostname && mdns !== "disabled" && mdns !== "unknown") {
      list.push({ network: "local", url: `${scheme}://${hostname}.local` });
    }
    if (ipv4) {
      list.push({ network: "local", url: `${scheme}://${ipv4.split("/")[0]}` });
    } else if (ipv6) {
      list.push({ network: "local", url: `${scheme}://[${ipv6.split("/")[0]}]` });
    }
    if (tailscale?.running && tailscale.self) {
      const host =
        tailscale.self.dnsName.replace(/\.$/, "") || tailscale.self.tailscaleIPs?.[0] || "";
      if (host) list.push({ network: "tailscale", url: `${scheme}://${host}` });
    }
    const browser = `${scheme}://${window.location.hostname}`;
    if (isOnDevice && !list.some(address => address.url === browser)) {
      list.unshift({ network: "local", url: browser });
    }
    return list;
  }, [hostname, ipv4, ipv6, mdns, tailscale, scheme, hasTls, tlsState]);

  const defaultAddress = useMemo(() => {
    if (addresses.length === 0) return "";
    if (isOnDevice) return `${scheme}://${window.location.hostname}`;
    return (
      addresses.find(address => address.network === "tailscale")?.url ??
      addresses.find(address => /^https?:\/\/[\d.]+$/.test(address.url))?.url ??
      addresses[0]?.url ??
      ""
    );
  }, [addresses, scheme]);

  const tokens = useMemo<AgentToken[]>(
    () =>
      (access?.tokens ?? []).map(token => ({
        id: token.id,
        name: token.name,
        role: token.role,
        client: token.client,
        lastUsedAt: date(token.lastUsedAt),
        expiresAt: date(token.expiresAt),
      })),
    [access],
  );

  if (!access) return null;

  return (
    <AgentAccessSettings
      enabled={access.enabled}
      tokens={tokens}
      addresses={addresses}
      defaultAddress={defaultAddress}
      hostname={hostname}
      throughCloud={!isOnDevice}
      onEnabledChange={enabled => void change("setApiAccessEnabled", { enabled })}
      onCreate={async (name, role, client, expiresInDays) => {
        try {
          const created = await rpc<{ id: string; token: string }>("createApiToken", {
            name,
            role,
            client,
            expiresInDays: expiresInDays ?? 0,
          });
          await refresh();
          return { id: created.id, secret: created.token };
        } catch (error) {
          notifications.error(error instanceof Error ? error.message : String(error));
          return null;
        }
      }}
      onRevoke={id => void change("revokeApiToken", { id })}
    />
  );
}
