import { ShieldCheckIcon } from "@heroicons/react/24/outline";
import { useCallback, useEffect, useRef, useState } from "react";
import { useNavigate } from "react-router";

import { isOnDevice } from "@/main";
import notifications from "@/notifications";
import { Button, LinkButton } from "@components/Button";
import Card from "@components/Card";
import { InputFieldWithLabel } from "@components/InputField";
import { NestedSettingsGroup } from "@components/NestedSettingsGroup";
import { SelectMenuBasic } from "@components/SelectMenuBasic";
import { SettingsItem } from "@components/SettingsItem";
import { SettingsPageHeader } from "@components/SettingsPageheader";
import { useRTCStore } from "@hooks/stores";
import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages.js";

import type { CloudState } from "./adopt";

export default function SettingsCloudRoute() {
  const navigate = useNavigate();
  const { send } = useJsonRpc();
  const [isAdopted, setAdopted] = useState(false);
  const adoptionChannel = useRef<RTCDataChannel | null>(null);
  const [deviceId, setDeviceId] = useState<string | null>(null);
  const [cloudApiUrl, setCloudApiUrl] = useState("");
  const [cloudAppUrl, setCloudAppUrl] = useState("");

  const [selectedProvider, setSelectedProvider] = useState<string>("jetkvm");

  const getCloudState = useCallback(() => {
    send("getCloudState", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      const cloudState = resp.result as CloudState;
      setAdopted(cloudState.connected);
      setCloudApiUrl(cloudState.url);

      if (cloudState.appUrl) setCloudAppUrl(cloudState.appUrl);

      const isAPIJetKVMProd = cloudState.url === "https://api.jetkvm.com";
      const isAppJetKVMProd = cloudState.appUrl === "https://app.jetkvm.com";

      if (isAPIJetKVMProd && isAppJetKVMProd) {
        setSelectedProvider("jetkvm");
      } else {
        setSelectedProvider("custom");
      }
    });
  }, [send]);

  const deregisterDevice = () => {
    send("deregisterDevice", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) {
        notifications.error(
          m.access_failed_deregister({ error: resp.error.data || m.unknown_error() }),
        );
        return;
      }

      getCloudState();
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

  const handleProviderChange = (value: string) => {
    setSelectedProvider(value);

    if (value === "jetkvm") {
      setCloudApiUrl("https://api.jetkvm.com");
      setCloudAppUrl("https://app.jetkvm.com");
    } else {
      if (cloudApiUrl || cloudAppUrl) return;
      setCloudApiUrl("");
      setCloudAppUrl("");
    }
  };

  useEffect(() => {
    getCloudState();

    send("getDeviceID", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return console.error(resp.error);
      setDeviceId(resp.result as string);
    });
  }, [send, getCloudState]);

  return (
    <div className="space-y-4">
      <SettingsPageHeader
        onBack={() => navigate("../remote")}
        title={m.access_provider_jetkvm()}
        description={m.access_remote_description()}
      />

      <div className="space-y-4">
        {!isAdopted && (
          <Card className="space-y-3 p-4">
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
          </Card>
        )}

        {selectedProvider === "jetkvm" && (
          <Card>
            <div className="flex items-start gap-x-4 p-4">
              <ShieldCheckIcon className="size-6 shrink-0 text-accent-ink" />
              <div className="space-y-3">
                <div className="space-y-2">
                  <h3 className="text-sm font-semibold text-ink">
                    {m.access_cloud_security_title()}
                  </h3>
                  <div>
                    <ul className="list-disc space-y-1 pl-5 text-xs text-ink-muted">
                      <li>{m.access_security_encryption()}</li>
                      <li>{m.access_security_zero_trust()}</li>
                      <li>{m.access_security_oidc()}</li>
                      <li>{m.access_security_streams()}</li>
                    </ul>
                  </div>

                  <div className="text-xs text-ink-muted">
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
                <hr className="block w-full border-line" />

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
          </Card>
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
          <Card className="p-4">
            <div className="space-y-2">
              <p className="text-[13px] text-ink-subtle">{m.access_adopted_message()}</p>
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
          </Card>
        )}
      </div>
    </div>
  );
}
