import { useEffect, useState } from "react";

import notifications from "@/notifications";
import { Button } from "@components/Button";
import Card from "@components/Card";
import { ConfirmDialog } from "@components/ConfirmDialog";
import { SettingsItem } from "@components/SettingsItem";
import { useRTCStore } from "@hooks/stores";
import { useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages";

interface AccessPoint {
  available: boolean;
  enabled: boolean;
  active: boolean;
  stations: number;
  // Seconds until an access point that this page started ends because no
  // device joined it; 0 when it has no such end.
  ends_in_seconds: number;
  ssid: string;
  password: string;
  address: string;
  error: string;
}

function status(accessPoint: AccessPoint) {
  if (!accessPoint.enabled) return accessPoint.error || m.wifi_ap_status_off();
  if (!accessPoint.active) return m.wifi_ap_status_starting();
  if (accessPoint.ends_in_seconds > 0) {
    return m.wifi_ap_status_waiting({ minutes: Math.ceil(accessPoint.ends_in_seconds / 60) });
  }
  if (accessPoint.stations === 0) return m.wifi_ap_status_none();
  if (accessPoint.stations === 1) return m.wifi_ap_status_one();
  return m.wifi_ap_status_many({ count: accessPoint.stations });
}

/*
 * Hotspot mode of a Wi-Fi device (access point mode in the firmware): the
 * device runs its own Wi-Fi network in place of joining one. Turning the mode on or off takes the device off
 * the network that this page reached it through, so each change is confirmed
 * and the page closes its session with the reply.
 */
export default function WifiAccessPointCard() {
  const { send } = useJsonRpc();
  const channel = useRTCStore(state => state.rpcDataChannel);
  const [accessPoint, setAccessPoint] = useState<AccessPoint | null>(null);
  const [confirming, setConfirming] = useState(false);
  const [pending, setPending] = useState(false);

  useEffect(() => {
    // A request of the channel before this one gets no answer any more.
    setPending(false);
    if (channel?.readyState !== "open") return;
    let active = true;
    const refresh = () =>
      send("getWifiAccessPoint", {}, response => {
        // Firmware without the mode answers with an error.
        if (active && "result" in response) setAccessPoint(response.result as AccessPoint);
      });
    refresh();
    const timer = setInterval(refresh, 5000);
    return () => {
      active = false;
      clearInterval(timer);
    };
  }, [channel, send]);

  if (!accessPoint?.available) return null;
  const { enabled } = accessPoint;
  const change = () => {
    setPending(true);
    const sent = send("setWifiAccessPoint", { enabled: !enabled }, response => {
      setPending(false);
      setConfirming(false);
      if ("error" in response) {
        notifications.error(response.error.message);
        return;
      }
      setAccessPoint(current =>
        current ? { ...current, enabled: !enabled, active: false } : current,
      );
      notifications.success(
        enabled ? m.wifi_ap_turned_off() : m.wifi_ap_turned_on({ ssid: accessPoint.ssid }),
      );
      // Complete the WebSocket close handshake while the network is still up
      // (see WifiBandCard).
      window.dispatchEvent(new Event("jetkvm-network-reconnect"));
    });
    // A request that was not sent has no answer that ends the wait.
    void sent.then(isSent => {
      if (!isSent) setPending(false);
    });
  };

  const rows = [
    [m.wifi_ap_name(), accessPoint.ssid],
    [m.wifi_ap_password(), accessPoint.password],
    [m.wifi_ap_address(), `http://${accessPoint.address || "192.168.4.1"}`],
  ];
  return (
    <div className="space-y-4" data-testid="wifi-access-point-settings">
      <div className="flex items-center justify-between gap-x-8">
        <SettingsItem title={m.wifi_ap_title()} description={m.wifi_ap_description()} />
        <Button
          type="button"
          size="SM"
          theme={enabled ? "light" : "primary"}
          text={enabled ? m.wifi_ap_turn_off() : m.wifi_ap_turn_on()}
          disabled={pending || channel?.readyState !== "open"}
          onClick={() => setConfirming(true)}
        />
      </div>
      <Card>
        <div className="w-full divide-y divide-slate-700/30 dark:divide-slate-600/30">
          {rows.map(([label, value]) => (
            <div key={label} className="flex items-center justify-between gap-x-4 p-3">
              <p className="text-sm text-slate-600 dark:text-slate-400">{label}</p>
              <p className="truncate font-mono text-sm font-semibold text-slate-900 select-all dark:text-slate-100">
                {value}
              </p>
            </div>
          ))}
          <div className="p-3">
            <p
              className="text-sm text-slate-600 dark:text-slate-400"
              data-testid="wifi-access-point-status"
            >
              {status(accessPoint)}
            </p>
          </div>
        </div>
      </Card>
      <ConfirmDialog
        open={confirming}
        onClose={() => setConfirming(false)}
        title={enabled ? m.wifi_ap_off_title() : m.wifi_ap_on_title()}
        description={
          enabled
            ? m.wifi_ap_off_description()
            : m.wifi_ap_on_description({ ssid: accessPoint.ssid })
        }
        confirmText={enabled ? m.wifi_ap_turn_off() : m.wifi_ap_turn_on()}
        isConfirming={pending}
        onConfirm={change}
      />
    </div>
  );
}
