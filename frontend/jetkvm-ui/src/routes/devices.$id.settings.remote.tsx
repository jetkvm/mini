import { useEffect, useState } from "react";
import { LuChevronRight, LuCloud, LuShield, LuWaypoints } from "react-icons/lu";
import { Link } from "react-router";

import Card from "@components/Card";
import { SettingsPageHeader } from "@components/SettingsPageheader";
import { SettingsSectionHeader } from "@components/SettingsSectionHeader";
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
  send: ReturnType<typeof useJsonRpc>["send"],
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
    function refresh() {
      const update = (value: Summary) => {
        if (cancelled) return;
        setSummary(value);
        timer = setTimeout(refresh, 5000);
      };
      void send(method, {}, resp => {
        update(
          "error" in resp ? { status: m.remote_access_unavailable() } : summarize(resp.result as T),
        );
      }).then(sent => {
        if (!sent) update({ status: m.remote_access_unavailable() });
      });
    }
    refresh();
    return () => {
      cancelled = true;
      clearTimeout(timer);
    };
  }, [send, method, summarize, supported]);
  return summary;
}

export default function SettingsRemoteRoute() {
  const { send } = useJsonRpc();
  const hasTailscale = useCapability("tailscale");
  const hasWireguard = useCapability("wireguard");
  const cloud = useStatus(send, "getCloudState", cloudSummary);
  const tailscale = useStatus(send, "getTailscaleStatus", tailscaleSummary, hasTailscale);
  const wireguard = useStatus(send, "getWireguardStatus", wireguardSummary, hasWireguard);

  const providers = [
    {
      id: "cloud",
      title: m.access_provider_jetkvm(),
      icon: LuCloud,
      description: m.welcome_remote_cloud(),
      summary: cloud,
    },
    {
      id: "tailscale",
      title: m.tailscale_title(),
      icon: LuWaypoints,
      description: m.tailscale_page_description(),
      summary: tailscale,
      supported: hasTailscale,
    },
    {
      id: "wireguard",
      title: m.wireguard_title(),
      icon: LuShield,
      description: m.wireguard_description(),
      summary: wireguard,
      supported: hasWireguard,
    },
  ].filter(provider => provider.supported !== false);

  function section(setup: boolean) {
    const rows = providers.filter(provider => !!provider.summary?.setup === setup);
    if (!rows.length) return null;
    return (
      <section className="space-y-2">
        <SettingsSectionHeader
          title={setup ? m.remote_access_available() : m.remote_access_connections()}
        />
        <Card className="divide-y divide-slate-200 dark:divide-slate-700">
          {rows.map(({ id, title, icon: Icon, description, summary }) => (
            <Link
              key={id}
              to={`../${id}`}
              aria-label={title}
              aria-describedby={`${id}-detail`}
              className="flex items-center gap-3 p-4 text-sm hover:bg-slate-50 dark:hover:bg-slate-700"
            >
              <Icon className="size-5 shrink-0" />
              <div className="min-w-0 flex-1">
                <div className="font-semibold">{title}</div>
                <div
                  id={`${id}-detail`}
                  className="flex flex-wrap items-center justify-between gap-x-3 gap-y-1 text-xs text-slate-600 dark:text-slate-300"
                >
                  <span className="wrap-anywhere">{summary?.detail || description}</span>
                  <span className="inline-flex items-center gap-1.5 font-medium">
                    {!setup && (
                      <span
                        className={`size-2 rounded-full ${summary?.connected ? "bg-green-500" : "bg-slate-400"}`}
                      />
                    )}
                    {summary?.status ?? m.loading()}
                  </span>
                </div>
              </div>
              <LuChevronRight className="size-4 shrink-0" />
            </Link>
          ))}
        </Card>
      </section>
    );
  }
  return (
    <div className="space-y-4">
      <SettingsPageHeader
        title={m.remote_access_title()}
        description={m.remote_access_description()}
      />
      {section(false)}
      {section(true)}
    </div>
  );
}
