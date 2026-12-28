import { useCallback, useEffect, useRef, useState } from "react";
import { useLoaderData, type LoaderFunction } from "react-router";

import api from "@/api";
import { isOnDevice } from "@/main";
import notifications from "@/notifications";
import { DEVICE_API } from "@/ui.config";
import { Button } from "@components/Button";
import { Checkbox } from "@components/Checkbox";
import { ConfirmDialog } from "@components/ConfirmDialog";
import { NestedSettingsGroup } from "@components/NestedSettingsGroup";
import { SelectMenuBasic } from "@components/SelectMenuBasic";
import { SettingsItem } from "@components/SettingsItem";
import { SettingsPageHeader } from "@components/SettingsPageheader";
import { SettingsSection } from "@components/SettingsSection";
import { TextAreaWithLabel } from "@components/TextArea";
import { type LocalAccess, useCapability } from "@hooks/stores";
import { useDeviceUiNavigation } from "@hooks/useAppNavigation";
import { JsonRpcRequest, JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages.js";

import { LocalDevice } from "./devices.$id";

export interface TLSState {
  mode: "self-signed" | "custom" | "disabled";
  applied?: boolean;
  forceHttps?: boolean;
  certificate?: string;
  privateKey?: string;
}

const loader: LoaderFunction = async () => {
  if (isOnDevice) {
    const status = await api
      .GET(`${DEVICE_API}/device`)
      .then(res => res.json() as Promise<LocalDevice>);
    return status;
  }
  return null;
};

// The HTTP listener redirects only once HTTPS is ready. Reloading the same
// page lets the device supply the trusted redirect target and keeps path/query.
async function followForceHttps() {
  if (!isOnDevice || window.location.protocol !== "http:") return;
  const page = window.location.href;
  for (let attempt = 0; attempt < 60 && window.location.href === page; attempt++) {
    try {
      const response = await fetch(`${DEVICE_API}/device/status`, {
        redirect: "manual",
        cache: "no-store",
        signal: AbortSignal.timeout(2000),
      });
      if (response.type === "opaqueredirect" && window.location.href === page) {
        window.location.reload();
        return;
      }
    } catch {
      // The HTTPS listener may be starting; HTTP recovery stays available.
    }
    await new Promise(resolve => setTimeout(resolve, 500));
  }
}

const sessionTimeoutChoices = ["0", "5", "15", "30", "60"];

function sessionTimeoutLabel(minutes: string) {
  if (minutes === "0") return m.access_session_timeout_off();
  if (minutes === "60") return m.access_session_timeout_1_hour();
  return m.access_session_timeout_minutes({ minutes });
}

function sessionTimeoutOptions(current: string) {
  const choices = sessionTimeoutChoices.includes(current)
    ? sessionTimeoutChoices
    : [...sessionTimeoutChoices, current].sort((a, b) => Number(a) - Number(b));
  return choices.map(value => ({ value, label: sessionTimeoutLabel(value) }));
}

export default function SettingsAccessIndexRoute() {
  const loaderData = useLoaderData() as LocalDevice | null;

  const { navigateTo } = useDeviceUiNavigation();

  const [localAccess, setLocalAccess] = useState<LocalAccess | null>(null);
  const [confirmLocalAccessOff, setConfirmLocalAccessOff] = useState(false);
  const [isSavingLocalAccess, setIsSavingLocalAccess] = useState(false);
  const localAccessEvents = useRef(0);

  const onEvent = useCallback((event: JsonRpcRequest) => {
    if (event.method !== "localAccess") return;
    localAccessEvents.current++;
    setLocalAccess(event.params as LocalAccess);
  }, []);

  const { send, request } = useJsonRpc(onEvent);

  useEffect(() => {
    setIsSavingLocalAccess(false);
    setConfirmLocalAccessOff(false);
    const eventsBefore = localAccessEvents.current;
    send("getLocalAccess", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp || localAccessEvents.current !== eventsBefore) return;
      setLocalAccess(resp.result as LocalAccess);
    });
  }, [send]);

  const changeLocalAccess = async (enabled: boolean) => {
    setIsSavingLocalAccess(true);
    const sent = await send("setLocalAccess", { enabled }, (resp: JsonRpcResponse) => {
      setIsSavingLocalAccess(false);
      setConfirmLocalAccessOff(false);
      if ("error" in resp) {
        notifications.error(
          m.access_local_access_update_failed({
            error: resp.error.data || resp.error.message || m.unknown_error(),
          }),
        );
        return;
      }
      setLocalAccess(resp.result as LocalAccess);
    });
    if (!sent) {
      setIsSavingLocalAccess(false);
      setConfirmLocalAccessOff(false);
      notifications.error(
        m.access_local_access_update_failed({ error: m.advanced_usb_debugging_not_connected() }),
      );
    }
  };

  const [tlsMode, setTlsMode] = useState<string>("unknown");
  const [tlsActive, setTlsActive] = useState(false);
  const tls = useCapability("tls");
  const [tlsCert, setTlsCert] = useState<string>("");
  const [tlsKey, setTlsKey] = useState<string>("");
  const tlsEditGeneration = useRef(0);
  const [forceHttps, setForceHttps] = useState<boolean | null>(null);
  const [isSavingForceHttps, setIsSavingForceHttps] = useState(false);
  const extraHostnames = useCapability("extra_hostnames");
  const [hostnames, setHostnames] = useState<string>("");
  // Unknown until the device answers; a failed read must not show "Off".
  const [sessionTimeout, setSessionTimeout] = useState<string | null>(null);

  useEffect(() => {
    send("getLocalAuthSessionTimeout", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      setSessionTimeout(String(resp.result as number));
    });
  }, [send]);

  const handleSessionTimeoutChange = (value: string) => {
    send(
      "setLocalAuthSessionTimeout",
      { timeoutMinutes: parseInt(value, 10) },
      (resp: JsonRpcResponse) => {
        if ("error" in resp) {
          notifications.error(
            m.access_session_timeout_update_failed({ error: String(resp.error.data || "") }),
          );
          return;
        }
        setSessionTimeout(value);
        notifications.success(m.access_session_timeout_updated());
      },
    );
  };

  const getTLSState = useCallback(() => {
    const generation = tlsEditGeneration.current;
    send("getTLSState", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      if (generation !== tlsEditGeneration.current) return;
      const tlsState = resp.result as TLSState;

      setTlsMode(tlsState.mode);
      setTlsActive(tlsState.mode !== "disabled" && tlsState.applied !== false);
      setForceHttps(typeof tlsState.forceHttps === "boolean" ? tlsState.forceHttps : null);
      if (tlsState.certificate) setTlsCert(tlsState.certificate);
      if (tlsState.privateKey) setTlsKey(tlsState.privateKey);
    });
  }, [send]);

  const changeForceHttps = async (enabled: boolean) => {
    setIsSavingForceHttps(true);
    const sent = await send(
      "setTLSState",
      { state: { forceHttps: enabled } },
      (resp: JsonRpcResponse) => {
        setIsSavingForceHttps(false);
        if ("error" in resp) {
          notifications.error(
            m.access_failed_update_tls({
              error: resp.error.data || resp.error.message || m.unknown_error(),
            }),
          );
          return;
        }
        setForceHttps(enabled);
        notifications.success(m.access_tls_updated());
        if (enabled) void followForceHttps();
      },
      {
        ms: 10_000,
        onTimeout: () => {
          setIsSavingForceHttps(false);
          notifications.error(m.access_failed_update_tls({ error: m.unknown_error() }));
          // A timeout may mean the setting was applied before the reply was lost.
          setForceHttps(null);
          void request("getTLSState", {}).then(result => {
            if (typeof result === "string" || "error" in result) return;
            const state = result.result as TLSState;
            setForceHttps(typeof state.forceHttps === "boolean" ? state.forceHttps : null);
          });
          if (enabled) void followForceHttps();
        },
      },
    );
    if (!sent) {
      setIsSavingForceHttps(false);
      notifications.error(
        m.access_failed_update_tls({ error: m.advanced_usb_debugging_not_connected() }),
      );
    }
  };

  const getExtraHostnames = useCallback(() => {
    send("getExtraHostnames", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      setHostnames((resp.result as string[]).join("\n"));
    });
  }, [send]);

  const saveExtraHostnames = () => {
    const list = hostnames
      .split("\n")
      .map(name => name.trim())
      .filter(name => name !== "");
    send("setExtraHostnames", { hostnames: list }, (resp: JsonRpcResponse) => {
      if ("error" in resp) {
        notifications.error(
          m.access_failed_update_extra_hostnames({
            error: resp.error.data || resp.error.message || m.unknown_error(),
          }),
        );
        return;
      }
      setHostnames((resp.result as string[]).join("\n"));
      notifications.success(m.access_extra_hostnames_updated());
    });
  };

  // Function to update TLS state - accepts a mode parameter
  const updateTlsState = useCallback(
    (mode: string, cert?: string, key?: string) => {
      const generation = ++tlsEditGeneration.current;
      const state = { mode } as TLSState;
      if (cert && key) {
        state.certificate = cert;
        state.privateKey = key;
      }

      send("setTLSState", { state }, (resp: JsonRpcResponse) => {
        if ("error" in resp) {
          notifications.error(
            m.access_failed_update_tls({ error: resp.error.data || m.unknown_error() }),
          );
          return;
        }

        notifications.success(m.access_tls_updated());
        if (generation !== tlsEditGeneration.current) return;
        if (mode === "disabled") {
          setTlsActive(false);
        } else {
          if (forceHttps) void followForceHttps();
          // TLS is applied asynchronously. Only show the checkbox once the
          // selected HTTPS mode is actually active.
          void (async () => {
            for (let attempt = 0; attempt < 30; attempt++) {
              await new Promise(resolve => setTimeout(resolve, 500));
              if (generation !== tlsEditGeneration.current) return;
              const result = await request("getTLSState", {}, 2000);
              if (generation !== tlsEditGeneration.current) return;
              if (typeof result === "string" || "error" in result) continue;
              const current = result.result as TLSState;
              if (current.mode === mode && current.applied !== false) {
                setTlsActive(true);
                return;
              }
            }
            if (generation === tlsEditGeneration.current) getTLSState();
          })();
        }
      });
    },
    [send, request, forceHttps, getTLSState],
  );

  // Handle TLS mode change
  const handleTlsModeChange = (value: string) => {
    tlsEditGeneration.current++;
    setTlsMode(value);

    // For "disabled" and "self-signed" modes, immediately apply the settings
    if (value !== "custom") {
      updateTlsState(value);
    }
  };

  const handleTlsCertChange = (value: string) => {
    tlsEditGeneration.current++;
    setTlsCert(value);
  };

  const handleTlsKeyChange = (value: string) => {
    tlsEditGeneration.current++;
    setTlsKey(value);
  };

  // Update the custom TLS settings button click handler
  const handleCustomTlsUpdate = () => {
    updateTlsState(tlsMode, tlsCert, tlsKey);
  };

  useEffect(() => {
    if (tls) getTLSState();
    if (extraHostnames) getExtraHostnames();
  }, [getTLSState, tls, getExtraHostnames, extraHostnames]);

  return (
    <div className="space-y-5">
      <SettingsPageHeader title={m.access_title()} description={m.access_description()} />

      <SettingsSection>
        {localAccess && (
          <SettingsItem
            title={m.access_local_access_title()}
            description={
              localAccess.enabled && !localAccess.remoteSession
                ? m.access_local_access_local_session()
                : m.access_local_access_description()
            }
          >
            <Checkbox
              aria-label={m.access_local_access_title()}
              checked={localAccess.enabled}
              disabled={isSavingLocalAccess || (localAccess.enabled && !localAccess.remoteSession)}
              onChange={e => {
                if (e.target.checked) void changeLocalAccess(true);
                else setConfirmLocalAccessOff(true);
              }}
            />
          </SettingsItem>
        )}

        {loaderData?.authMode && (
          <>
            {tls && (
              <SettingsItem
                title={m.access_https_mode_title()}
                badge="Experimental"
                description={m.access_https_description()}
              >
                <SelectMenuBasic
                  size="SM"
                  name="tls-mode-select"
                  value={tlsMode}
                  onChange={e => handleTlsModeChange(e.target.value)}
                  disabled={tlsMode === "unknown"}
                  options={[
                    { value: "disabled", label: m.access_tls_disabled() },
                    { value: "self-signed", label: m.access_tls_self_signed() },
                    { value: "custom", label: m.access_tls_custom() },
                  ]}
                />
              </SettingsItem>
            )}

            {tls && tlsMode === "custom" && (
              <NestedSettingsGroup className="mt-4">
                <SettingsItem
                  title={m.access_tls_certificate_title()}
                  description={m.access_tls_certificate_description()}
                />
                <TextAreaWithLabel
                  label={m.access_certificate_label()}
                  rows={3}
                  placeholder={"-----BEGIN CERTIFICATE-----\n...\n-----END CERTIFICATE-----"}
                  value={tlsCert}
                  onChange={e => handleTlsCertChange(e.target.value)}
                />
                <TextAreaWithLabel
                  label={m.access_private_key_label()}
                  description={m.access_private_key_description()}
                  rows={3}
                  placeholder={"-----BEGIN PRIVATE KEY-----\n...\n-----END PRIVATE KEY-----"}
                  value={tlsKey}
                  onChange={e => handleTlsKeyChange(e.target.value)}
                />
                <div className="flex items-center gap-x-2">
                  <Button
                    size="SM"
                    theme="primary"
                    text={m.access_update_tls_settings()}
                    onClick={handleCustomTlsUpdate}
                  />
                </div>
              </NestedSettingsGroup>
            )}

            {tls && tlsActive && tlsMode !== "disabled" && forceHttps !== null && (
              <SettingsItem
                title={m.access_force_https_title()}
                description={m.access_force_https_description()}
              >
                <Checkbox
                  aria-label={m.access_force_https_title()}
                  checked={forceHttps}
                  disabled={isSavingForceHttps}
                  onChange={e => void changeForceHttps(e.target.checked)}
                />
              </SettingsItem>
            )}

            <SettingsItem
              title={m.access_authentication_mode_title()}
              description={
                loaderData.authMode === "password"
                  ? m.access_auth_mode_password()
                  : m.access_auth_mode_no_password()
              }
            >
              {loaderData.authMode === "password" ? (
                <Button
                  size="SM"
                  theme="light"
                  text={m.access_disable_protection()}
                  onClick={() => {
                    navigateTo("./local-auth", { state: { init: "deletePassword" } });
                  }}
                />
              ) : (
                <Button
                  size="SM"
                  theme="light"
                  text={m.access_enable_password()}
                  onClick={() => {
                    navigateTo("./local-auth", { state: { init: "createPassword" } });
                  }}
                />
              )}
            </SettingsItem>

            {loaderData.authMode === "password" && (
              <SettingsItem
                title={m.access_session_timeout_title()}
                description={m.access_session_timeout_description()}
              >
                <SelectMenuBasic
                  size="SM"
                  value={sessionTimeout ?? ""}
                  disabled={sessionTimeout === null}
                  onChange={e => handleSessionTimeoutChange(e.target.value)}
                  options={
                    sessionTimeout === null
                      ? [{ value: "", label: "" }]
                      : sessionTimeoutOptions(sessionTimeout)
                  }
                />
              </SettingsItem>
            )}

            {loaderData.authMode === "password" && (
              <SettingsItem
                title={m.access_change_password_title()}
                description={m.access_change_password_description()}
              >
                <Button
                  size="SM"
                  theme="light"
                  text={m.access_change_password_button()}
                  onClick={() => {
                    navigateTo("./local-auth", { state: { init: "updatePassword" } });
                  }}
                />
              </SettingsItem>
            )}

            {extraHostnames && (
              <div className="space-y-3">
                <SettingsItem
                  title={m.access_extra_hostnames_title()}
                  description={m.access_extra_hostnames_description()}
                />
                <TextAreaWithLabel
                  label={m.access_extra_hostnames_label()}
                  rows={3}
                  placeholder={"kvm.example.lan"}
                  value={hostnames}
                  onChange={e => setHostnames(e.target.value)}
                />
                <div className="flex items-center gap-x-2">
                  <Button
                    size="SM"
                    theme="primary"
                    text={m.access_extra_hostnames_save()}
                    onClick={saveExtraHostnames}
                  />
                </div>
              </div>
            )}
          </>
        )}
      </SettingsSection>

      <ConfirmDialog
        open={confirmLocalAccessOff}
        onClose={() => setConfirmLocalAccessOff(false)}
        variant="danger"
        title={m.access_local_access_dialog_title()}
        description={m.access_local_access_dialog_description()}
        confirmText={m.access_local_access_dialog_confirm()}
        isConfirming={isSavingLocalAccess}
        onConfirm={() => void changeLocalAccess(false)}
      >
        <div className="space-y-1 pt-2 text-sm">
          <p className="font-semibold text-ink">{m.access_local_access_dialog_way_back()}</p>
          <p className="text-ink-muted">
            {m.access_local_access_dialog_way_back_where()}:{" "}
            <span className="font-medium text-ink">
              {m.access_local_access_dialog_way_back_path()}
            </span>
          </p>
        </div>
      </ConfirmDialog>
    </div>
  );
}

SettingsAccessIndexRoute.loader = loader;
