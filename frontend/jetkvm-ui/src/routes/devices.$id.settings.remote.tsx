import { useEffect, useState } from "react";
import { CaretRightIcon } from "@phosphor-icons/react/CaretRight";
import { ShieldNetworkIcon } from "@solar-icons/react/linear/shield-network";
import { Link } from "react-router";

import { JetKVMMarkIcon, TailscaleIcon } from "@components/Icons";
import { SettingsPageHeader } from "@components/SettingsPageheader";
import { SettingsSection } from "@components/SettingsSection";
import { type TailscaleStatus, useCapability } from "@hooks/stores";
import { useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages.js";
import { peerState, type WireguardStatus } from "@/utils/wireguard";

import type { CloudState } from "./adopt";

interface Summary {
  status: string;
  detail?: string;
  setup?: boolean;
  connected?: boolean;
}

function cloudSummary(cloud: CloudState): Summary {
  if (!cloud.connected) return { setup: true, status: m.remote_access_set_up() };
  return {
    status:
      cloud.online === undefined
        ? m.remote_access_registered()
        : cloud.online
          ? m.peer_connection_connected()
          : m.peer_connection_disconnected(),
    connected: cloud.online,
    detail: cloud.appUrl,
  };
}

function tailscaleSummary(tailscale: TailscaleStatus): Summary {
  if (tailscale.running)
    return {
      status: m.tailscale_connected(),
      detail: tailscale.self?.dnsName || tailscale.self?.tailscaleIPs[0],
      connected: true,
    };
  if (!tailscale.enabled)
    return tailscale.loggedIn || tailscale.authKeySet
      ? { status: m.tailscale_stopped() }
      : { setup: true, status: m.remote_access_set_up() };
  if (tailscale.backendState === "NeedsLogin") return { status: m.tailscale_needs_login() };
  if (tailscale.backendState === "NeedsMachineAuth")
    return { status: m.tailscale_needs_approval() };
  return { status: m.tailscale_connecting() };
}

function wireguardSummary(wireguard: WireguardStatus): Summary {
  if (!wireguard.enabled)
    return wireguard.publicKey
      ? { status: m.wireguard_status_off() }
      : { setup: true, status: m.remote_access_set_up() };
  if (wireguard.error) return { status: m.remote_access_unavailable(), detail: wireguard.error };
  const states = wireguard.peers.map(peer => peerState(peer, !!peer.endpoint)?.kind);
  const peer = wireguard.peers[states.indexOf("connected")];
  if (wireguard.up && peer)
    return {
      status: m.wireguard_status_connected(),
      detail: peer.name || peer.endpoint,
      connected: true,
    };
  if (states.includes("not-found")) return { status: m.wireguard_peer_not_found() };
  if (states.includes("no-answer")) return { status: m.wireguard_peer_no_answer() };
  if (wireguard.up && !states.includes("connecting"))
    return { status: m.wireguard_peer_not_connected() };
  return { status: m.wireguard_status_connecting() };
}

function useStatus<T>(
  request: ReturnType<typeof useJsonRpc>["request"],
  method: string,
  summarize: (value: T) => Summary,
  supported = true,
) {
  const [summary, setSummary] = useState<Summary>();
  useEffect(() => {
    setSummary(undefined);
    if (!supported) return;
    let cancelled = false;
    let timer: ReturnType<typeof setTimeout>;
    async function refresh() {
      const response = await request(method, {});
      if (cancelled) return;
      setSummary(
        typeof response === "string" || "error" in response
          ? { status: m.remote_access_unavailable() }
          : summarize(response.result as T),
      );
      timer = setTimeout(refresh, 5000);
    }
    void refresh();
    return () => {
      cancelled = true;
      clearTimeout(timer);
    };
  }, [request, method, summarize, supported]);
  return summary;
}

export default function SettingsRemoteRoute() {
  const { request } = useJsonRpc();
  const hasTailscale = useCapability("tailscale");
  const hasWireguard = useCapability("wireguard");
  const cloud = useStatus(request, "getCloudState", cloudSummary);
  const tailscale = useStatus(request, "getTailscaleStatus", tailscaleSummary, hasTailscale);
  const wireguard = useStatus(request, "getWireguardStatus", wireguardSummary, hasWireguard);

  const providers = [
    {
      id: "cloud",
      title: m.access_provider_jetkvm(),
      icon: JetKVMMarkIcon,
      description: m.welcome_remote_cloud(),
      summary: cloud,
    },
    {
      id: "tailscale",
      title: m.tailscale_title(),
      icon: TailscaleIcon,
      description: m.tailscale_page_description(),
      summary: tailscale,
      supported: hasTailscale,
    },
    {
      id: "wireguard",
      title: m.wireguard_title(),
      icon: ShieldNetworkIcon,
      description: m.wireguard_description(),
      summary: wireguard,
      supported: hasWireguard,
    },
  ].filter(provider => provider.supported !== false);

  function section(setup: boolean) {
    const rows = providers.filter(provider => !!provider.summary?.setup === setup);
    if (!rows.length) return null;
    return (
      <SettingsSection
        title={setup ? m.remote_access_available() : m.remote_access_connections()}
        className="overflow-hidden"
      >
        {rows.map(({ id, title, icon: Icon, description, summary }) => (
          <Link
            key={id}
            to={`../${id}`}
            aria-label={title}
            aria-describedby={`${id}-detail ${id}-status`}
            className="flex items-center gap-3 text-sm transition-colors hover:bg-surface-hover focus-visible:outline-2 focus-visible:-outline-offset-2 focus-visible:outline-accent"
          >
            <span className="grid size-9 shrink-0 place-items-center rounded-lg bg-surface-strong text-ink">
              <Icon className="size-5" />
            </span>
            <div className="flex min-w-0 flex-1 flex-col gap-y-1 md:flex-row md:items-center md:justify-between md:gap-x-3">
              <div className="min-w-0 space-y-0.5">
                <div className="text-sm font-medium md:text-[13px]">{title}</div>
                <div
                  id={`${id}-detail`}
                  className="text-[13px] wrap-anywhere text-ink-subtle md:text-[12.5px]"
                >
                  {summary?.detail || description}
                </div>
              </div>
              <span
                id={`${id}-status`}
                className="inline-flex shrink-0 items-center gap-1.5 text-xs font-medium text-ink-muted"
              >
                {!setup && (
                  <span
                    className={`size-2 rounded-full ${summary?.connected ? "bg-green-500" : "bg-slate-400"}`}
                  />
                )}
                {summary?.status ?? m.loading()}
              </span>
            </div>
            <CaretRightIcon className="size-4 shrink-0 text-ink-subtle" />
          </Link>
        ))}
      </SettingsSection>
    );
  }
  return (
    <div className="space-y-5">
      <SettingsPageHeader
        title={m.remote_access_title()}
        description={m.remote_access_description()}
      />
      {section(false)}
      {section(true)}
    </div>
  );
}
