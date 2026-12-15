import { useCallback, useEffect, useRef, useState } from "react";
import { type LocalAccess, useCapability, useRTCStore } from "@hooks/stores";
import { useLoaderData, useNavigate, type LoaderFunction } from "react-router";
import { ShieldCheckIcon } from "@heroicons/react/24/outline";

import { useDeviceUiNavigation } from "@hooks/useAppNavigation";
import { JsonRpcRequest, JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { GridCard } from "@components/Card";
import { Button, LinkButton } from "@components/Button";
import { Checkbox } from "@components/Checkbox";
import { ConfirmDialog } from "@components/ConfirmDialog";
import { InputFieldWithLabel } from "@components/InputField";
import { SelectMenuBasic } from "@components/SelectMenuBasic";
import { SettingsItem } from "@components/SettingsItem";
import { SettingsPageHeader } from "@components/SettingsPageheader";
import { SettingsSectionHeader } from "@components/SettingsSectionHeader";
import { NestedSettingsGroup } from "@components/NestedSettingsGroup";
import { TextAreaWithLabel } from "@components/TextArea";
import api from "@/api";
import notifications from "@/notifications";
import { DEVICE_API } from "@/ui.config";
import { isOnDevice } from "@/main";
import { m } from "@localizations/messages.js";

import { LocalDevice } from "./devices.$id";
import { CloudState } from "./adopt";

export interface TLSState {
  mode: "self-signed" | "custom" | "disabled";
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
  const navigate = useNavigate();

  const [localAccess, setLocalAccess] = useState<LocalAccess | null>(null);
  const [confirmLocalAccessOff, setConfirmLocalAccessOff] = useState(false);
  const [isSavingLocalAccess, setIsSavingLocalAccess] = useState(false);
  const localAccessEvents = useRef(0);

  const onEvent = useCallback((event: JsonRpcRequest) => {
    if (event.method !== "localAccess") return;
    localAccessEvents.current++;
    setLocalAccess(event.params as LocalAccess);
  }, []);

  const { send } = useJsonRpc(onEvent);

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

  const [isAdopted, setAdopted] = useState(false);
  const adoptionChannel = useRef<RTCDataChannel | null>(null);
  const [deviceId, setDeviceId] = useState<string | null>(null);
  const [cloudApiUrl, setCloudApiUrl] = useState("");
  const [cloudAppUrl, setCloudAppUrl] = useState("");

  // Use a simple string identifier for the selected provider
  const [selectedProvider, setSelectedProvider] = useState<string>("jetkvm");
  const [tlsMode, setTlsMode] = useState<string>("unknown");
  const tls = useCapability("tls");
  const [tlsCert, setTlsCert] = useState<string>("");
  const [tlsKey, setTlsKey] = useState<string>("");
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

  const getCloudState = useCallback(() => {
    send("getCloudState", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      const cloudState = resp.result as CloudState;
      setAdopted(cloudState.connected);
      setCloudApiUrl(cloudState.url);

      if (cloudState.appUrl) setCloudAppUrl(cloudState.appUrl);

      // Find if the API URL matches any of our predefined providers
      const isAPIJetKVMProd = cloudState.url === "https://api.jetkvm.com";
      const isAppJetKVMProd = cloudState.appUrl === "https://app.jetkvm.com";

      if (isAPIJetKVMProd && isAppJetKVMProd) {
        setSelectedProvider("jetkvm");
      } else {
        setSelectedProvider("custom");
      }
    });
  }, [send]);

  const getTLSState = useCallback(() => {
    send("getTLSState", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      const tlsState = resp.result as TLSState;

      setTlsMode(tlsState.mode);
      if (tlsState.certificate) setTlsCert(tlsState.certificate);
      if (tlsState.privateKey) setTlsKey(tlsState.privateKey);
    });
  }, [send]);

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

  const deregisterDevice = () => {
    send("deregisterDevice", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) {
        notifications.error(
          m.access_failed_deregister({ error: resp.error.data || m.unknown_error() }),
        );
        return;
      }

      getCloudState();
      // In cloud mode, we need to navigate to the device overview page, as we don't have a connection anymore
      if (!isOnDevice) navigate("/");
      return;
    });
  };

  const onCloudAdoptClick = useCallback(
    (cloudApiUrl: string, cloudAppUrl: string) => {
      if (!deviceId) {
        notifications.error(m.access_no_device_id());
        return;
      }
      if (adoptionChannel.current?.readyState === "open") return;
      adoptionChannel.current = useRTCStore.getState().rpcDataChannel;

      const fail = (message: string) => {
        adoptionChannel.current = null;
        notifications.error(message);
      };
      const failUnsent = (sent: Promise<boolean>) => {
        void sent.then(isSent => {
          if (!isSent) fail(m.access_adopt_connection_lost());
        });
      };

      failUnsent(
        send(
          "setCloudUrl",
          { apiUrl: cloudApiUrl, appUrl: cloudAppUrl },
          (resp: JsonRpcResponse) => {
            if ("error" in resp) {
              fail(
                m.access_failed_update_cloud_url({ error: resp.error.data || m.unknown_error() }),
              );
              return;
            }

            failUnsent(
              send("startCloudAdoption", {}, (resp: JsonRpcResponse) => {
                if ("error" in resp) {
                  fail(m.register_device_error({ error: resp.error.data || m.unknown_error() }));
                  return;
                }

                const returnTo = new URL(window.location.href);
                returnTo.pathname = "/adopt";
                returnTo.search = "";
                returnTo.hash = "";
                returnTo.searchParams.set("state", resp.result as string);
                window.location.href =
                  cloudAppUrl +
                  "/signup?deviceId=" +
                  deviceId +
                  `&returnTo=${encodeURIComponent(returnTo.toString())}`;
              }),
            );
          },
        ),
      );
    },
    [deviceId, send],
  );

  // Handle provider selection change
  const handleProviderChange = (value: string) => {
    setSelectedProvider(value);

    // If selecting a predefined provider, update both URLs
    if (value === "jetkvm") {
      setCloudApiUrl("https://api.jetkvm.com");
      setCloudAppUrl("https://app.jetkvm.com");
    } else {
      if (cloudApiUrl || cloudAppUrl) return;
      setCloudApiUrl("");
      setCloudAppUrl("");
    }
  };

  // Function to update TLS state - accepts a mode parameter
  const updateTlsState = useCallback(
    (mode: string, cert?: string, key?: string) => {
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
      });
    },
    [send],
  );

  // Handle TLS mode change
  const handleTlsModeChange = (value: string) => {
    setTlsMode(value);

    // For "disabled" and "self-signed" modes, immediately apply the settings
    if (value !== "custom") {
      updateTlsState(value);
    }
  };

  const handleTlsCertChange = (value: string) => {
    setTlsCert(value);
  };

  const handleTlsKeyChange = (value: string) => {
    setTlsKey(value);
  };

  // Update the custom TLS settings button click handler
  const handleCustomTlsUpdate = () => {
    updateTlsState(tlsMode, tlsCert, tlsKey);
  };

  // Fetch device ID and cloud state on component mount
  useEffect(() => {
    getCloudState();
    if (tls) getTLSState();
    if (extraHostnames) getExtraHostnames();

    send("getDeviceID", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      setDeviceId(resp.result as string);
    });
  }, [send, getCloudState, getTLSState, tls, getExtraHostnames, extraHostnames]);

  return (
    <div className="space-y-4">
      <SettingsPageHeader title={m.access_title()} description={m.access_description()} />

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
          <div className="space-y-4">
            <SettingsSectionHeader
              title={m.access_local_title()}
              description={m.access_local_description()}
            />
            <>
              {tls && (
                <SettingsItem
                  title={m.access_https_mode_title()}
                  badge="Experimental"
                  description={m.access_https_description()}
                >
                  <SelectMenuBasic
                    size="SM"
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
            </>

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
              <>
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
              </>
            )}
          </div>
          <div className="h-px w-full bg-slate-800/10 dark:bg-slate-300/20" />
        </>
      )}

      <div className="space-y-4">
        <SettingsSectionHeader title="Remote" description={m.access_remote_description()} />

        <div className="space-y-4">
          {!isAdopted && (
            <>
              <SettingsItem
                title={m.access_cloud_provider_title()}
                description={m.access_cloud_provider_description()}
              >
                <SelectMenuBasic
                  size="SM"
                  value={selectedProvider}
                  onChange={e => handleProviderChange(e.target.value)}
                  options={[
                    { value: "jetkvm", label: m.access_provider_jetkvm() },
                    { value: "custom", label: m.access_provider_custom() },
                  ]}
                />
              </SettingsItem>

              {selectedProvider === "custom" && (
                <NestedSettingsGroup className="mt-4">
                  <div className="flex items-end gap-x-2">
                    <InputFieldWithLabel
                      size="SM"
                      label={m.access_cloud_api_url_label()}
                      value={cloudApiUrl}
                      onChange={e => setCloudApiUrl(e.target.value)}
                      placeholder="https://api.example.com"
                    />
                  </div>
                  <div className="flex items-end gap-x-2">
                    <InputFieldWithLabel
                      size="SM"
                      label={m.access_cloud_app_url_label()}
                      value={cloudAppUrl}
                      onChange={e => setCloudAppUrl(e.target.value)}
                      placeholder="https://app.example.com"
                    />
                  </div>
                </NestedSettingsGroup>
              )}
            </>
          )}

          {/* Show security info for JetKVM Cloud */}
          {selectedProvider === "jetkvm" && (
            <GridCard>
              <div className="flex items-start gap-x-4 p-4">
                <ShieldCheckIcon className="mt-1 h-8 w-8 shrink-0 text-blue-600 dark:text-blue-500" />
                <div className="space-y-3">
                  <div className="space-y-2">
                    <h3 className="text-base font-bold text-slate-900 dark:text-white">
                      {m.access_cloud_security_title()}
                    </h3>
                    <div>
                      <ul className="list-disc space-y-1 pl-5 text-xs text-slate-700 dark:text-slate-300">
                        <li>{m.access_security_encryption()}</li>
                        <li>{m.access_security_zero_trust()}</li>
                        <li>{m.access_security_oidc()}</li>
                        <li>{m.access_security_streams()}</li>
                      </ul>
                    </div>

                    <div className="text-xs text-slate-700 dark:text-slate-300">
                      {m.access_security_open_source()}{" "}
                      <a
                        href="https://github.com/jetkvm"
                        target="_blank"
                        rel="noopener noreferrer"
                        className="font-medium text-blue-600 hover:text-blue-800 dark:text-blue-500 dark:hover:text-blue-400"
                      >
                        {m.access_github_link()}
                      </a>
                      .
                    </div>
                  </div>
                  <hr className="block w-full border-slate-800/20 dark:border-slate-300/20" />

                  <div>
                    <LinkButton
                      to="https://jetkvm.com/docs/networking/remote-access"
                      size="SM"
                      theme="light"
                      text={m.access_learn_security()}
                    />
                  </div>
                </div>
              </div>
            </GridCard>
          )}

          {!isAdopted ? (
            <div className="flex items-end gap-x-2">
              <Button
                onClick={() => onCloudAdoptClick(cloudApiUrl, cloudAppUrl)}
                size="SM"
                theme="primary"
                text={m.access_adopt_kvm()}
              />
            </div>
          ) : (
            <div>
              <div className="space-y-2">
                <p className="text-sm text-slate-600 dark:text-slate-300">
                  {m.access_adopted_message()}
                </p>
                <div>
                  <Button
                    size="SM"
                    theme="light"
                    text={m.access_deregister()}
                    className="text-red-600"
                    onClick={() => {
                      if (deviceId) {
                        if (window.confirm(m.access_confirm_deregister())) {
                          deregisterDevice();
                        }
                      } else {
                        notifications.error(m.access_no_device_id());
                      }
                    }}
                  />
                </div>
              </div>
            </div>
          )}
        </div>
      </div>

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
          <p className="font-semibold text-slate-950 dark:text-white">
            {m.access_local_access_dialog_way_back()}
          </p>
          <p className="text-slate-700 dark:text-slate-300">
            {m.access_local_access_dialog_way_back_where()}:{" "}
            <span className="font-medium text-slate-950 dark:text-white">
              {m.access_local_access_dialog_way_back_path()}
            </span>
          </p>
        </div>
      </ConfirmDialog>
    </div>
  );
}

SettingsAccessIndexRoute.loader = loader;
