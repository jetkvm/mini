import { useCallback, useEffect, useRef, useState } from "react";
import { LuCopy, LuTrash2 } from "react-icons/lu";
import { Link } from "react-router";

import { Button } from "@components/Button";
import { GridCard } from "@components/Card";
import { Checkbox } from "@components/Checkbox";
import { ConfirmDialog } from "@components/ConfirmDialog";
import LoadingSpinner from "@components/LoadingSpinner";
import { SettingsItem } from "@components/SettingsItem";
import { SettingsPageHeader } from "@components/SettingsPageheader";
import { TextAreaWithLabel } from "@components/TextArea";
import { useCopyToClipboard } from "@components/useCopyToClipBoard";
import { type TailscaleStatus, useCapability, useRTCStore } from "@hooks/stores";
import { useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages.js";
import type { LocalDevice } from "@routes/devices.$id";
import api from "@/api";
import { isOnDevice } from "@/main";
import notifications from "@/notifications";
import { DEVICE_API } from "@/ui.config";
import { formatters } from "@/utils";
import {
  peerState,
  peerTitle,
  plainError,
  type WireguardPeerStatus,
  type WireguardSettings,
  type WireguardStatus,
} from "@/utils/wireguard";

const STATUS_POLL_CONNECTED_MS = 5000;
const STATUS_POLL_WAITING_MS = 1000;
const LOAD_RETRY_MS = 3000;

const errorText = (error: unknown) => (error instanceof Error ? error.message : String(error));

export default function SettingsWireguardRoute() {
  const { send } = useJsonRpc();
  const { copy } = useCopyToClipboard();
  const hasTailscale = useCapability("tailscale");
  const rpcDataChannel = useRTCStore(state => state.rpcDataChannel);

  const [settings, setSettings] = useState<WireguardSettings | null>(null);
  const [status, setStatus] = useState<WireguardStatus | null>(null);
  const [pasteText, setPasteText] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [ipv6LeftOut, setIpv6LeftOut] = useState(false);
  const [confirmRemove, setConfirmRemove] = useState(false);
  const [noPassword, setNoPassword] = useState(false);
  const [tailscaleOn, setTailscaleOn] = useState(false);
  const [loads, setLoads] = useState(0);
  const fileInput = useRef<HTMLInputElement>(null);

  const call = useCallback(
    <T,>(method: string, params: unknown = {}) =>
      new Promise<T>((resolve, reject) => {
        void send(method, params, resp => {
          if ("error" in resp) {
            const { data, message } = resp.error;
            reject(new Error(typeof data === "string" ? data : message));
            return;
          }
          resolve(resp.result as T);
        }).then(sent => {
          if (!sent) reject(new Error(m.advanced_usb_debugging_not_connected()));
        });
      }),
    [send],
  );

  const refreshStatus = useCallback(() => {
    call<WireguardStatus>("getWireguardStatus")
      .then(setStatus)
      .catch(() => undefined);
  }, [call]);

  useEffect(() => setBusy(false), [rpcDataChannel]);

  useEffect(() => {
    if (!rpcDataChannel) return;
    let cancelled = false;
    let retry: ReturnType<typeof setTimeout> | undefined;
    call<WireguardSettings>("getWireguardSettings")
      .then(read => {
        if (!cancelled) setSettings(read);
      })
      .catch(e => {
        if (cancelled) return;
        if (loads === 0) notifications.error(m.wireguard_load_failed({ error: errorText(e) }));
        retry = setTimeout(() => setLoads(count => count + 1), LOAD_RETRY_MS);
      });
    refreshStatus();
    if (hasTailscale) {
      call<TailscaleStatus>("getTailscaleStatus")
        .then(tailscale => setTailscaleOn(tailscale.enabled ?? false))
        .catch(() => undefined);
    }
    return () => {
      cancelled = true;
      clearTimeout(retry);
    };
  }, [call, hasTailscale, loads, refreshStatus, rpcDataChannel]);

  const connected =
    status?.peers.some(peer => peerState(peer, true)?.kind === "connected") ?? false;
  const polling = status?.enabled ?? true;
  useEffect(() => {
    if (!polling) return;
    const timer = setInterval(
      refreshStatus,
      connected ? STATUS_POLL_CONNECTED_MS : STATUS_POLL_WAITING_MS,
    );
    return () => clearInterval(timer);
  }, [polling, connected, refreshStatus]);

  useEffect(() => {
    if (!isOnDevice) return;
    api
      .GET(`${DEVICE_API}/device`)
      .then(res => res.json() as Promise<LocalDevice>)
      .then(device => setNoPassword(device.authMode === "noPassword"))
      .catch(() => setNoPassword(false));
  }, []);

  const apply = useCallback(
    async (next: WireguardSettings) => {
      setBusy(true);
      setError("");
      try {
        await call("setWireguardSettings", { settings: next });
      } catch (e) {
        setError(plainError(errorText(e), next.peers.length));
        setBusy(false);
        return false;
      }
      try {
        const [savedSettings, newStatus] = await Promise.all([
          call<WireguardSettings>("getWireguardSettings"),
          call<WireguardStatus>("getWireguardStatus"),
        ]);
        setSettings(savedSettings);
        setStatus(newStatus);
      } catch {
        setSettings(null);
        setLoads(count => count + 1);
      } finally {
        setBusy(false);
      }
      return true;
    },
    [call],
  );

  const addConfig = useCallback(
    async (text: string) => {
      setBusy(true);
      setError("");
      try {
        const { ipv6_left_out, ...parsed } = await call<
          WireguardSettings & { ipv6_left_out: boolean }
        >("parseWireguardConfig", { text });
        if (!(await apply({ ...parsed, enabled: true }))) return;
        setIpv6LeftOut(ipv6_left_out);
        setPasteText(null);
      } catch (e) {
        setError(m.wireguard_import_failed({ error: plainError(errorText(e), 0) }));
        setBusy(false);
      }
    },
    [call, apply],
  );

  const header = (
    <SettingsPageHeader title={m.wireguard_title()} description={m.wireguard_description()} />
  );

  if (settings === null || status === null) {
    return (
      <div className="space-y-4">
        {header}
        <div className="flex items-center justify-center py-8">
          <LoadingSpinner className="h-6 w-6 text-blue-500" />
        </div>
      </div>
    );
  }

  const blocked = tailscaleOn && !settings.enabled;
  const blockedNotice = blocked && (
    <Notice
      text={m.wireguard_tailscale_on()}
      to="../tailscale"
      link={m.wireguard_open_tailscale()}
    />
  );
  const errorLine = error && (
    <p
      role="alert"
      data-testid="wireguard-error"
      className="text-sm text-red-600 dark:text-red-400"
    >
      {error}
    </p>
  );

  if (settings.peers.length === 0) {
    return (
      <div className="space-y-4">
        {header}
        {blockedNotice}
        <GridCard>
          <div className="space-y-3 p-4 text-black dark:text-white">
            <input
              ref={fileInput}
              type="file"
              accept=".conf,.txt,text/plain"
              className="hidden"
              data-testid="wireguard-file"
              onChange={e => {
                const file = e.target.files?.[0];
                e.target.value = "";
                if (!file) return;
                file
                  .text()
                  .then(addConfig)
                  .catch(() => setError(m.wireguard_import_file_failed()));
              }}
            />
            {pasteText === null ? (
              <>
                <p className="text-sm text-slate-600 dark:text-slate-400">
                  {m.wireguard_add_file_description()}
                </p>
                <div className="flex flex-wrap items-center gap-2">
                  <Button
                    size="SM"
                    theme="primary"
                    type="button"
                    text={m.wireguard_add_file()}
                    data-testid="wireguard-add-file"
                    loading={busy}
                    disabled={blocked}
                    onClick={() => fileInput.current?.click()}
                  />
                  <Button
                    size="SM"
                    theme="light"
                    type="button"
                    text={m.wireguard_paste()}
                    data-testid="wireguard-paste"
                    disabled={busy || blocked}
                    onClick={() => {
                      setError("");
                      setPasteText("");
                    }}
                  />
                </div>
              </>
            ) : (
              <>
                <TextAreaWithLabel
                  data-testid="wireguard-paste-text"
                  aria-label={m.wireguard_import_label()}
                  label={m.wireguard_import_label()}
                  rows={10}
                  className="font-mono text-xs"
                  placeholder={"[Interface]\nPrivateKey = …\nAddress = 10.8.0.5/24\n\n[Peer]\n…"}
                  value={pasteText}
                  onChange={e => setPasteText(e.target.value)}
                  spellCheck={false}
                  autoComplete="off"
                  autoFocus
                />
                <div className="flex items-center gap-x-2">
                  <Button
                    size="SM"
                    theme="primary"
                    type="button"
                    text={m.wireguard_connect()}
                    data-testid="wireguard-connect"
                    loading={busy}
                    disabled={pasteText.trim() === ""}
                    onClick={() => addConfig(pasteText)}
                  />
                  <Button
                    size="SM"
                    theme="light"
                    type="button"
                    text={m.cancel()}
                    disabled={busy}
                    onClick={() => {
                      setError("");
                      setPasteText(null);
                    }}
                  />
                </div>
              </>
            )}
            {errorLine}
          </div>
        </GridCard>
      </div>
    );
  }

  const peerStatus = new Map(status.peers.map(peer => [peer.publicKey, peer]));

  return (
    <div className="space-y-4">
      {header}
      {blockedNotice}
      {settings.enabled && noPassword && (
        <Notice text={m.wireguard_no_password()} to="../access" link={m.wireguard_set_password()} />
      )}
      {ipv6LeftOut && <Notice text={m.wireguard_ipv6_left_out()} />}

      <GridCard>
        <div className="space-y-4 p-4 text-black dark:text-white">
          <SettingsItem title={m.wireguard_enable_title()}>
            <Checkbox
              aria-label={m.wireguard_enable_title()}
              data-testid="wireguard-enabled"
              checked={settings.enabled}
              disabled={busy || blocked}
              onChange={e => void apply({ ...settings, enabled: e.target.checked })}
            />
          </SettingsItem>
          {errorLine}
          {settings.enabled && status.error && (
            <p
              role="status"
              data-testid="wireguard-tunnel-error"
              className="text-sm text-amber-700 dark:text-amber-400"
            >
              {status.error}
            </p>
          )}

          <div className="divide-y divide-slate-800/10 border-y border-slate-800/10 dark:divide-slate-300/20 dark:border-slate-300/20">
            {settings.peers.map((peer, index) => (
              <PeerRow
                key={peer.public_key}
                title={peerTitle(peer) ?? m.wireguard_peer_title({ number: index + 1 })}
                status={settings.enabled ? peerStatus.get(peer.public_key) : undefined}
                dials={Boolean(peer.endpoint)}
              />
            ))}
            <CopyRow
              label={m.wireguard_address_title()}
              value={settings.addresses[0]?.split("/")[0]}
              onCopy={copy}
            />
            <CopyRow
              label={m.wireguard_public_key_title()}
              value={status.publicKey}
              onCopy={copy}
            />
          </div>

          <Button
            size="SM"
            theme="light"
            type="button"
            text={m.wireguard_remove()}
            data-testid="wireguard-remove"
            LeadingIcon={LuTrash2}
            disabled={busy}
            onClick={() => setConfirmRemove(true)}
          />
        </div>
      </GridCard>

      <ConfirmDialog
        open={confirmRemove}
        onClose={() => setConfirmRemove(false)}
        title={m.wireguard_remove_confirm_title()}
        description={m.wireguard_remove_confirm_description()}
        variant="danger"
        confirmText={m.wireguard_remove()}
        onConfirm={() => {
          setConfirmRemove(false);
          setIpv6LeftOut(false);
          void apply({ enabled: false, addresses: [], peers: [] });
        }}
      />
    </div>
  );
}

function Notice({ text, to, link }: { text: string; to?: string; link?: string }) {
  return (
    <p role="status" className="text-sm text-amber-700 dark:text-amber-400">
      {text}{" "}
      {to && (
        <Link to={to} relative="path" className="font-medium underline">
          {link}
        </Link>
      )}
    </p>
  );
}

function CopyRow({
  label,
  value,
  onCopy,
}: {
  label: string;
  value?: string;
  onCopy: (text: string) => Promise<boolean>;
}) {
  if (!value) return null;
  return (
    <div className="flex items-center justify-between gap-x-4 py-1.5">
      <span className="shrink-0 text-sm text-slate-600 dark:text-slate-400">{label}</span>
      <span className="flex min-w-0 items-center gap-x-1">
        <span className="truncate font-mono text-[13px] font-medium select-all">{value}</span>
        <Button
          size="XS"
          theme="blank"
          type="button"
          aria-label={m.tailscale_copy({ value: label })}
          LeadingIcon={LuCopy}
          onClick={async () => {
            if (await onCopy(value)) notifications.success(m.tailscale_copied({ value }));
            else notifications.error(m.tailscale_copy_failed());
          }}
        />
      </span>
    </div>
  );
}

function PeerRow({
  title,
  status,
  dials,
}: {
  title: string;
  status?: WireguardPeerStatus;
  dials: boolean;
}) {
  const tone = {
    green: "bg-green-100 text-green-700 dark:bg-green-900/30 dark:text-green-400",
    amber: "bg-amber-100 text-amber-700 dark:bg-amber-900/30 dark:text-amber-400",
    slate: "bg-slate-100 text-slate-600 dark:bg-slate-700 dark:text-slate-400",
  };
  const state = peerState(status, dials);
  let badge: { className: string; label: string; hint?: string } | undefined;
  switch (state?.kind) {
    case "connected":
      badge = { className: tone.green, label: m.wireguard_status_connected() };
      break;
    case "connecting":
      badge = { className: tone.slate, label: m.wireguard_status_connecting() };
      break;
    case "waiting":
      badge = { className: tone.slate, label: m.wireguard_peer_not_connected() };
      break;
    case "no-answer":
      badge = {
        className: tone.amber,
        label: m.wireguard_peer_no_answer(),
        hint: m.wireguard_peer_no_answer_hint(),
      };
      break;
    case "not-found":
      badge = {
        className: tone.amber,
        label: m.wireguard_peer_not_found(),
        hint: m.wireguard_peer_not_found_hint({ host: state.host }),
      };
      break;
    case "last-seen":
      badge = {
        className: tone.slate,
        label: m.wireguard_peer_last_seen({
          time: formatters.timeAgo(new Date(Date.now() - state.seconds * 1000)) ?? "",
        }),
      };
      break;
  }

  return (
    <div data-testid="wireguard-peer" className="py-2">
      <div className="flex items-center justify-between gap-x-4">
        <span className="min-w-0 truncate text-sm font-semibold">{title}</span>
        {badge && (
          <span
            data-testid="wireguard-peer-status"
            className={`shrink-0 rounded-full px-2 py-0.5 text-xs font-medium ${badge.className}`}
          >
            {badge.label}
          </span>
        )}
      </div>
      {badge?.hint && (
        <p className="text-xs break-all text-slate-600 dark:text-slate-400">{badge.hint}</p>
      )}
    </div>
  );
}
