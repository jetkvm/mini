import { KeyboardIcon } from "@solar-icons/react/bold/keyboard";
import { MicrophoneIcon } from "@solar-icons/react/bold/microphone";
import { VideocameraIcon } from "@solar-icons/react/bold/videocamera";
import { type ComponentProps, useCallback, useEffect, useRef, useState } from "react";
import { Navigate, Outlet, useLoaderData, useNavigate, useOutletContext } from "react-router";
import type { LoaderFunction } from "react-router";

import { Button } from "@components/Button";
import { FeatureTiles } from "@components/FeatureTiles";
import { FlowPage } from "@components/FlowPage";
import { InlineError } from "@components/InlineError";
import InputField from "@components/InputField";
import { LinkCard, LinkCards } from "@components/LinkCard";
import { CloudArt, TailnetArt } from "@components/LinkCardArt";
import LoadingSpinner from "@components/LoadingSpinner";
import { ThemeSwitch } from "@components/ThemeSwitch";
import UpdatingStatusCard from "@components/UpdatingStatusCard";
import {
  type NetworkSettings,
  type NetworkState,
  useDeviceStore,
  useRTCStore,
} from "@hooks/stores";
import { useDeviceUpdate } from "@hooks/useDeviceUpdate";
import { type JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import usePhoneLayout from "@hooks/usePhoneLayout";
import { useTailscaleStatus } from "@hooks/useTailscaleStatus";
import api from "@/api";
import { DEVICE_API } from "@/ui.config";
import { cloudAdoptUrl } from "@/utils";
import { m } from "@localizations/messages.js";

import type { CloudState } from "./adopt";
import type { TLSState } from "./devices.$id.settings.access._index";
import type { DeviceStatus } from "./welcome-local";

type LinkState = "connecting" | "open" | "failed";

interface WelcomeContext {
  sku: string;
  update: ReturnType<typeof useDeviceUpdate>;
  link: LinkState;
}

function Page(props: ComponentProps<typeof FlowPage>) {
  return <FlowPage action={<ThemeSwitch />} {...props} />;
}

function Waiting({ link }: { link: "connecting" | "failed" }) {
  const navigate = useNavigate();
  if (link === "connecting") {
    return (
      <div className="flex items-center gap-x-2.5 text-sm leading-5 text-ink-muted">
        <LoadingSpinner className="size-4 text-accent-ink" />
        {m.welcome_connecting()}
      </div>
    );
  }
  return (
    <>
      <p className="text-[15px] leading-6 text-pretty text-ink-muted">
        {m.welcome_connection_failed()}
      </p>
      <Button
        size="LG"
        theme="primary"
        fullWidth
        textAlign="center"
        text={m.continue()}
        onClick={() => navigate("/")}
      />
    </>
  );
}

const step = (current: number) => ({ current, total: 4 });

const errorText = (resp: JsonRpcResponse) =>
  "error" in resp
    ? typeof resp.error.data === "string" && resp.error.data
      ? resp.error.data
      : resp.error.message
    : null;

const loader: LoaderFunction = async () =>
  api.GET(`${DEVICE_API}/device/status`).then(res => res.json() as Promise<DeviceStatus>);

const lostStates: (RTCPeerConnectionState | null)[] = ["failed", "closed", "disconnected"];

export default function WelcomeStepsRoute() {
  const { sku } = useLoaderData() as DeviceStatus;
  const { setupPeerConnection } = useOutletContext<{ setupPeerConnection: () => Promise<void> }>();
  const update = useDeviceUpdate(true);
  const open = useRTCStore(state => state.rpcDataChannel !== null);
  const lost = useRTCStore(state => lostStates.includes(state.peerConnectionState)) && !open;
  const [late, setLate] = useState(false);
  const [attempt, setAttempt] = useState(0);
  const retries = useRef(0);

  useEffect(() => {
    if (open) {
      retries.current = 0;
      return;
    }
    const timer = window.setTimeout(() => setLate(true), 10000);
    return () => {
      window.clearTimeout(timer);
      setLate(false);
    };
  }, [open, attempt]);

  useEffect(() => {
    if (!lost) return;
    const reconnect = () => {
      if (document.visibilityState !== "visible" || retries.current >= 3) return;
      retries.current += 1;
      setAttempt(count => count + 1);
      void setupPeerConnection();
    };
    const returned = () => {
      retries.current = 0;
      reconnect();
    };
    const timer = window.setTimeout(reconnect, 500);
    document.addEventListener("visibilitychange", returned);
    return () => {
      window.clearTimeout(timer);
      document.removeEventListener("visibilitychange", returned);
    };
  }, [lost, setupPeerConnection]);

  const link: LinkState = open ? "open" : late ? "failed" : "connecting";

  return <Outlet context={{ sku: sku ?? "jetkvm", update, link } satisfies WelcomeContext} />;
}

WelcomeStepsRoute.loader = loader;

const hostnamePattern = /^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?$/i;
const validHostname = (name: string) => hostnamePattern.test(name) && name.slice(2, 4) !== "--";

export function WelcomeNameRoute() {
  const { sku, link } = useOutletContext<WelcomeContext>();
  const navigate = useNavigate();
  const isPhone = usePhoneLayout();
  const { send } = useJsonRpc();
  const [settings, setSettings] = useState<NetworkSettings | null>(null);
  const [current, setCurrent] = useState("");
  const [name, setName] = useState("");
  const [invalid, setInvalid] = useState(false);
  const [saving, setSaving] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const pending = useRef<string | null>(null);

  const load = useCallback(() => {
    setError(null);
    void send("getNetworkSettings", {}, resp => {
      if ("error" in resp) {
        setError(errorText(resp));
        return;
      }
      const loaded = resp.result as NetworkSettings;
      const show = (hostname: string) => {
        setCurrent(hostname);
        setName(hostname);
        setSettings(loaded);
      };
      if (loaded.hostname) {
        show(loaded.hostname);
        return;
      }
      void send("getNetworkState", {}, state => {
        if ("error" in state) setError(errorText(state));
        else show((state.result as NetworkState).hostname ?? "");
      });
    });
  }, [send]);

  useEffect(() => {
    if (link === "open" && !settings) load();
  }, [link, settings, load]);

  useEffect(() => {
    if (link !== "open") {
      setSaving(false);
      return;
    }
    const wanted = pending.current;
    if (wanted === null) return;
    pending.current = null;
    void send("getNetworkSettings", {}, resp => {
      if (!("error" in resp) && (resp.result as NetworkSettings).hostname === wanted)
        navigate("/welcome/remote");
    });
  }, [link, send, navigate]);

  const save = () => {
    const hostname = name.trim();
    if (hostname === current) {
      navigate("/welcome/remote");
      return;
    }
    if (!validHostname(hostname)) {
      setInvalid(true);
      return;
    }
    setSaving(true);
    setError(null);
    const stop = (failure?: string | null) => {
      pending.current = null;
      setSaving(false);
      if (failure) setError(m.welcome_name_failed({ error: failure }));
    };
    const sent = (ok: boolean) => {
      if (!ok) stop();
    };
    void send("getNetworkSettings", {}, latest => {
      if ("error" in latest) {
        stop(errorText(latest));
        return;
      }
      pending.current = hostname;
      const next = { ...(latest.result as NetworkSettings), hostname };
      void send("setNetworkSettings", { settings: next }, resp => {
        const failure = errorText(resp);
        if (failure) {
          stop(failure);
          return;
        }
        pending.current = null;
        navigate("/welcome/remote");
      }).then(sent);
    }).then(sent);
  };

  return (
    <Page
      title={m.welcome_name_title()}
      description={m.welcome_name_description()}
      step={step(1)}
      sku={sku}
    >
      {link !== "open" ? (
        <Waiting link={link} />
      ) : settings ? (
        <form
          className="space-y-4"
          onSubmit={event => {
            event.preventDefault();
            save();
          }}
        >
          <InputField
            size="LG"
            aria-label={m.network_hostname_title()}
            value={name}
            onChange={event => {
              setName(event.target.value);
              setInvalid(false);
            }}
            autoFocus={!isPhone}
            autoComplete="off"
            autoCapitalize="none"
            autoCorrect="off"
            spellCheck={false}
            data-1p-ignore
            error={invalid ? m.welcome_name_invalid() : null}
          />
          {error && <InlineError text={error} />}
          <div className="flex flex-col items-center gap-2">
            <Button
              size="LG"
              theme="primary"
              fullWidth
              textAlign="center"
              type="submit"
              text={m.continue()}
              loading={saving}
              disabled={!name.trim()}
            />
            <Button
              size="SM"
              theme="subtle"
              text={m.welcome_name_later()}
              disabled={saving}
              onClick={() => navigate("/welcome/remote")}
            />
          </div>
        </form>
      ) : error ? (
        <InlineError text={error} onRetry={load} />
      ) : (
        <LoadingSpinner className="size-5 text-accent-ink" />
      )}
    </Page>
  );
}

export function WelcomeRemoteRoute() {
  const { sku, link } = useOutletContext<WelcomeContext>();
  const navigate = useNavigate();
  const { status, refresh, send } = useTailscaleStatus();
  const [cloud, setCloud] = useState<CloudState | null>(null);
  const [deviceId, setDeviceId] = useState("");
  const [connecting, setConnecting] = useState(false);
  const [adopting, setAdopting] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const loginTab = useRef<Window | null>(null);

  const refreshCloud = useCallback(() => {
    void send("getCloudState", {}, resp => {
      if (!("error" in resp)) setCloud(resp.result as CloudState);
    });
  }, [send]);

  useEffect(() => {
    refreshCloud();
    void send("getDeviceID", {}, resp => {
      if (!("error" in resp)) setDeviceId(resp.result as string);
    });
  }, [refreshCloud, send]);

  useEffect(() => {
    const onFocus = () => {
      refresh();
      refreshCloud();
    };
    window.addEventListener("focus", onFocus);
    return () => window.removeEventListener("focus", onFocus);
  }, [refresh, refreshCloud]);

  useEffect(() => {
    if (!status?.enabled || status.running) return;
    const timer = window.setInterval(refresh, 3000);
    return () => window.clearInterval(timer);
  }, [status?.enabled, status?.running, refresh]);
  const authURL = status?.authURL;
  useEffect(() => {
    const tab = loginTab.current;
    if (!authURL || !tab) return;
    loginTab.current = null;
    if (!tab.closed) tab.location.href = authURL;
  }, [authURL]);

  const connectTailscale = () => {
    const tab = window.open("", "_blank");
    if (tab) tab.opener = null;
    loginTab.current = tab;
    setConnecting(true);
    setError(null);

    const done = (resp: JsonRpcResponse) => {
      setConnecting(false);
      const failure = errorText(resp);
      if (failure) {
        setError(failure);
        loginTab.current?.close();
        loginTab.current = null;
      }
      refresh();
    };
    void send("setTailscaleConfig", { enabled: true, authKey: "" }, done).then(sent => {
      if (!sent) {
        loginTab.current?.close();
        loginTab.current = null;
        setConnecting(false);
        setError(m.unknown_error());
      }
    });
  };

  const adoptCloud = () => {
    if (!cloud) return;
    const tab = window.open("", "_blank");
    if (tab) tab.opener = null;
    setAdopting(true);
    setError(null);

    void send("startCloudAdoption", {}, resp => {
      setAdopting(false);
      if ("error" in resp) {
        setError(errorText(resp));
        tab?.close();
        return;
      }
      const url = cloudAdoptUrl(cloud.appUrl, deviceId, resp.result as string);
      if (tab && !tab.closed) tab.location.href = url;
      else window.location.href = url;
    }).then(sent => {
      if (!sent) {
        tab?.close();
        setAdopting(false);
        setError(m.unknown_error());
      }
    });
  };

  const tailscaleOn = Boolean(status?.running && status.self);
  const cloudOn = Boolean(cloud?.connected);

  const tailscaleCard = () => {
    if (!status?.installed) return null;
    const card = { title: m.tailscale_title(), art: <TailnetArt /> };
    if (tailscaleOn)
      return (
        <LinkCard
          {...card}
          description={
            status.self?.dnsName || status.self?.tailscaleIPs?.[0] || m.tailscale_title()
          }
          state="done"
        />
      );
    if (status.backendState === "NeedsMachineAuth")
      return (
        <LinkCard {...card} description={m.welcome_remote_tailscale_approval()} state="waiting" />
      );
    if (authURL)
      return (
        <LinkCard
          {...card}
          title={m.tailscale_login_title()}
          description={m.welcome_remote_tailscale_waiting()}
          href={authURL}
        />
      );
    return (
      <LinkCard
        {...card}
        description={m.welcome_remote_tailscale()}
        onClick={connectTailscale}
        loading={connecting}
        testId="welcome-tailscale"
      />
    );
  };

  const cloudCard = () => {
    if (!cloud) return null;
    const card = { title: m.welcome_remote_cloud_title(), art: <CloudArt /> };
    if (cloudOn)
      return <LinkCard {...card} description={m.welcome_remote_cloud_connected()} state="done" />;
    if (!deviceId) return null;
    return (
      <LinkCard
        {...card}
        description={m.welcome_remote_cloud()}
        onClick={adoptCloud}
        loading={adopting}
        testId="welcome-cloud"
      />
    );
  };

  const connected = tailscaleOn || cloudOn;

  return (
    <Page
      title={m.welcome_remote_title()}
      description={m.welcome_remote_description()}
      step={step(2)}
      sku={sku}
    >
      {link === "open" ? (
        <>
          <LinkCards>
            {tailscaleCard()}
            {cloudCard()}
          </LinkCards>
          {error && <InlineError text={error} />}
          <div className="flex flex-col items-center">
            {connected ? (
              <Button
                size="LG"
                theme="primary"
                fullWidth
                textAlign="center"
                text={m.continue()}
                onClick={() => navigate("/welcome/update")}
              />
            ) : (
              <Button
                size="SM"
                theme="subtle"
                text={m.welcome_not_now()}
                onClick={() => navigate("/welcome/update")}
              />
            )}
          </div>
        </>
      ) : (
        <Waiting link={link} />
      )}
    </Page>
  );
}

export function WelcomeHttpsRoute() {
  const { sku, link } = useOutletContext<WelcomeContext>();
  const navigate = useNavigate();
  const { send } = useJsonRpc();
  const [tls, setTls] = useState<TLSState | null>(null);
  const [saving, setSaving] = useState<TLSState["mode"] | null>(null);
  const [error, setError] = useState<string | null>(null);

  const supportsTls = useDeviceStore(state => state.capabilities?.has("tls"));
  const cancel = useRef<() => void>(() => {});
  const call = useCallback(
    (mode: TLSState["mode"] | null, done?: () => void) => {
      cancel.current();
      setSaving(mode);
      setError(null);
      let active = true;
      let retry: number | undefined;
      const failed = m.access_failed_update_tls({ error: m.unknown_error() });
      const stop = (message?: string) => {
        if (!active) return;
        cancel.current();
        setSaving(null);
        if (message) setError(message);
      };
      const deadline = window.setTimeout(() => stop(failed), 15000);
      cancel.current = () => {
        active = false;
        window.clearTimeout(deadline);
        window.clearTimeout(retry);
      };
      const checkSent = (sent: boolean) => {
        if (!sent) stop(m.access_adopt_connection_lost());
      };
      const readState = () => {
        void send("getTLSState", {}, resp => {
          if (!active) return;
          if ("error" in resp) return stop(errorText(resp) ?? failed);
          const state = resp.result as TLSState;
          if (state.applied === false) {
            retry = window.setTimeout(readState, 400);
            return;
          }
          setTls(state);
          if (mode && state.mode !== mode) return stop(failed);
          stop();
          done?.();
        }).then(checkSent);
      };
      if (!mode) return readState();
      void send("setTLSState", { state: { mode } }, resp => {
        if (!active) return;
        if ("error" in resp) return stop(errorText(resp) ?? failed);
        // Mini waits one second after the reply before changing the listener.
        // Older firmware only reports the configured mode.
        retry = window.setTimeout(readState, 1500);
      }).then(checkSent);
    },
    [send],
  );

  const read = useCallback(() => call(null), [call]);
  useEffect(() => {
    const pending = cancel;
    setTls(null);
    if (link === "open" && supportsTls) read();
    return () => pending.current();
  }, [read, link, supportsTls]);

  if (link === "open" && supportsTls === false) return <Navigate to="/" replace />;
  if (link === "open" && supportsTls === undefined) {
    return (
      <Page title={m.welcome_connecting()} sku={sku}>
        <LoadingSpinner className="size-5 text-accent-ink" />
      </Page>
    );
  }

  const on = tls !== null && tls.mode !== "disabled";
  const host = window.location.hostname;
  const here = window.location.protocol === "https:";
  const openSecure = () => {
    if (here) navigate("/");
    else window.location.assign(`https://${host}/`);
  };

  const turnOn = () => call("self-signed", openSecure);
  const selfSigned = !on || !here;

  return (
    <Page
      title={on ? m.welcome_https_on_title() : m.welcome_https_title()}
      description={on ? m.welcome_https_on_description() : m.welcome_https_description()}
      step={step(3)}
      sku={sku}
      footer={
        link !== "open" || !selfSigned
          ? undefined
          : on
            ? m.welcome_https_on_self_signed()
            : m.welcome_https_self_signed()
      }
    >
      <FeatureTiles
        features={[
          {
            icon: VideocameraIcon,
            title: m.host_media_camera(),
            description: m.welcome_https_camera(),
          },
          {
            icon: MicrophoneIcon,
            title: m.host_media_microphone(),
            description: m.welcome_https_microphone(),
          },
          {
            icon: KeyboardIcon,
            title: m.welcome_https_shortcuts_title(),
            description: m.welcome_https_shortcuts(),
          },
        ]}
      />
      {link !== "open" ? (
        <Waiting link={link} />
      ) : on ? (
        <>
          {error && <InlineError text={error} />}
          <div className="flex flex-col items-center gap-2">
            <Button
              size="LG"
              theme="primary"
              fullWidth
              textAlign="center"
              text={here ? m.continue() : m.welcome_https_open()}
              disabled={saving !== null}
              onClick={openSecure}
            />
            {!here && (
              <Button
                size="SM"
                theme="subtle"
                text={m.welcome_https_turn_off()}
                loading={saving !== null}
                onClick={() => call("disabled")}
              />
            )}
          </div>
        </>
      ) : (
        <>
          {error && <InlineError text={error} onRetry={tls === null ? read : undefined} />}
          <div className="flex flex-col items-center gap-2">
            <Button
              size="LG"
              theme="primary"
              fullWidth
              textAlign="center"
              text={m.welcome_https_title()}
              loading={saving !== null}
              disabled={tls === null}
              onClick={turnOn}
            />
            <Button
              size="SM"
              theme="subtle"
              text={m.welcome_not_now()}
              disabled={saving !== null}
              onClick={() => navigate("/")}
            />
          </div>
        </>
      )}
    </Page>
  );
}

export function WelcomeUpdateRoute() {
  const { sku, update, link } = useOutletContext<WelcomeContext>();
  const navigate = useNavigate();
  const {
    view,
    start,
    checkError,
    startError,
    otaState,
    appVersion,
    systemVersion,
    nextApp,
    nextSystem,
  } = update;

  const waiting = view === "idle" || view === "checking";
  if (waiting && link === "failed") return <Navigate to="/" replace />;
  if (view === "upToDate" || view === "updated" || checkError)
    return <Navigate to="/welcome/https" replace />;

  if (waiting) {
    return (
      <Page title={m.welcome_update_checking()} sku={sku}>
        <LoadingSpinner className="size-5 text-accent-ink" />
      </Page>
    );
  }

  if (view === "updating") {
    const active = update.parts.length > 0 && !update.rebooting;
    return (
      <Page
        title={m.general_update_updating_title()}
        description={m.general_update_updating_description()}
        sku={sku}
      >
        {active ? (
          <div className="space-y-4 rounded-xl bg-surface p-4">
            {update.parts.map(({ label, id, part }) => (
              <UpdatingStatusCard key={id} label={label} part={part} testIdPrefix={id} />
            ))}
          </div>
        ) : (
          <div className="flex items-center gap-x-2.5 text-sm leading-5 text-ink-muted">
            <LoadingSpinner className="size-4 text-accent-ink" />
            {update.rebooting ? m.general_update_rebooting() : m.general_update_status_fetching()}
          </div>
        )}
      </Page>
    );
  }

  const failed = view === "failed";
  const failure = startError ?? otaState.error;
  const version = nextApp ?? nextSystem ?? "";
  const current = nextApp ? appVersion : systemVersion;

  return (
    <Page
      title={failed ? m.general_update_error_title() : m.welcome_update_title({ version })}
      description={failed ? undefined : m.welcome_update_description({ version: current ?? "" })}
      sku={sku}
    >
      {failed && failure && <InlineError text={failure} />}
      <div className="flex flex-col items-center gap-2">
        {!failed && (
          <Button
            size="LG"
            theme="primary"
            fullWidth
            textAlign="center"
            text={m.general_update_now_button()}
            onClick={start}
            disabled={link !== "open"}
            data-testid="update-now-button"
          />
        )}
        {failed ? (
          <Button
            size="LG"
            theme="primary"
            fullWidth
            textAlign="center"
            text={m.continue()}
            onClick={() => navigate("/welcome/https")}
          />
        ) : (
          <Button
            size="SM"
            theme="subtle"
            text={m.welcome_not_now()}
            onClick={() => navigate("/welcome/https")}
          />
        )}
      </div>
    </Page>
  );
}
