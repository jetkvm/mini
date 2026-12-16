import { useCallback, useEffect, useRef, useState } from "react";

import { useCapability, useRTCStore, useDeviceStore, useSettingsStore } from "@hooks/stores";
import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { LinkButton } from "@components/Button";
import { SshArt, VersionArt } from "@components/LinkCardArt";
import { LinkCard, LinkCards } from "@components/LinkCard";
import { ConfirmDialog, DialogList } from "@components/ConfirmDialog";
import { SettingsItem } from "@components/SettingsItem";
import { SettingsPageHeader } from "@components/SettingsPageheader";
import { SettingsSection } from "@components/SettingsSection";
import Switch from "@components/Switch";
import { Select } from "@components/Select";
import { isOnDevice } from "@/main";
import notifications from "@/notifications";
import { m } from "@localizations/messages.js";

interface UsbDebuggingState {
  enabled: boolean;
  active: boolean;
}

export default function SettingsDeveloperRoute() {
  const { send } = useJsonRpc();

  const { setDeveloperMode } = useSettingsStore();
  const [defaultLogLevel, setDefaultLogLevel] = useState<string>("WARN");
  const [showLoopbackWarning, setShowLoopbackWarning] = useState(false);
  const [localLoopbackOnly, setLocalLoopbackOnly] = useState(false);
  const settings = useSettingsStore();
  const usbDebugging = useCapability("usb_debugging");
  const [usbDebuggingState, setUsbDebuggingState] = useState<UsbDebuggingState | null>(null);
  // The value the switch asks for, until its restart is confirmed or cancelled.
  const [usbDebuggingRequest, setUsbDebuggingRequest] = useState<boolean | null>(null);
  const [usbDebuggingSaving, setUsbDebuggingSaving] = useState(false);
  // Counts confirmations, so that the answers of one the user closed are ignored.
  const usbDebuggingAttempt = useRef(0);
  useEffect(() => {
    if (!usbDebugging) return;
    send("getUsbDebuggingState", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return;
      setUsbDebuggingState(resp.result as UsbDebuggingState);
    });
  }, [send, usbDebugging]);

  const closeUsbDebuggingConfirm = useCallback(() => {
    usbDebuggingAttempt.current++;
    setUsbDebuggingSaving(false);
    setUsbDebuggingRequest(null);
  }, []);

  // Stores the setting, then restarts so that it takes effect. The device
  // sends willReboot, which shows the rebooting overlay. send() drops a
  // request without an answer when the channel is closed, so the dialog
  // checks the channel first and can always be closed. The answer to the
  // save is shown also after the dialog closed; only the restart waits for
  // an open dialog, and until a restart the note below the switch says so.
  const handleUsbDebuggingConfirm = useCallback(() => {
    if (usbDebuggingRequest === null) return;
    if (useRTCStore.getState().rpcDataChannel?.readyState !== "open") {
      notifications.error(
        m.advanced_error_set_usb_debugging({ error: m.advanced_usb_debugging_not_connected() }),
      );
      return;
    }
    const attempt = ++usbDebuggingAttempt.current;
    const current = () => usbDebuggingAttempt.current === attempt;
    setUsbDebuggingSaving(true);
    send("setUsbDebuggingState", { enabled: usbDebuggingRequest }, (resp: JsonRpcResponse) => {
      if ("error" in resp) {
        if (current()) closeUsbDebuggingConfirm();
        notifications.error(
          m.advanced_error_set_usb_debugging({ error: resp.error.data || m.unknown_error() }),
        );
        return;
      }
      setUsbDebuggingState(resp.result as UsbDebuggingState);
      if (!current()) return;
      send("reboot", { force: true }, (rebootResp: JsonRpcResponse) => {
        if (!current()) return;
        closeUsbDebuggingConfirm();
        if ("error" in rebootResp) {
          notifications.error(
            m.advanced_error_usb_debugging_restart({
              error: rebootResp.error.data || m.unknown_error(),
            }),
          );
        }
      });
    });
  }, [send, usbDebuggingRequest, closeUsbDebuggingConfirm]);
  const shell = useCapability("shell");
  const localLoopback = useCapability("local_loopback");
  const logLevel = useCapability("log_level");
  const deviceAppVersion = useDeviceStore(state => state.appVersion);
  // Both arrive when the RPC channel opens; until then the device may have a shell.
  const reported =
    useDeviceStore(state => state.capabilities !== null) && deviceAppVersion !== null;
  const systemVersion = useDeviceStore(state => state.systemVersion);
  const sshAccess = shell && settings.developerMode && isOnDevice;
  const versionInstall = shell ? settings.developerMode : reported;

  useEffect(() => {
    if (!shell) return;
    send("getDevModeState", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return;
      const result = resp.result as { enabled: boolean };
      setDeveloperMode(result.enabled);
    });
  }, [send, setDeveloperMode, shell]);

  useEffect(() => {
    if (!localLoopback) return;
    send("getLocalLoopbackOnly", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return;
      setLocalLoopbackOnly(resp.result as boolean);
    });
  }, [send, localLoopback]);

  useEffect(() => {
    if (!logLevel) return;
    send("getDefaultLogLevel", {}, (resp: JsonRpcResponse) => {
      if ("error" in resp) return;
      setDefaultLogLevel(resp.result as string);
    });
  }, [send, logLevel]);

  const handleDevModeChange = useCallback(
    (developerMode: boolean) => {
      send("setDevModeState", { enabled: developerMode }, (resp: JsonRpcResponse) => {
        if ("error" in resp) {
          notifications.error(
            m.advanced_error_set_dev_mode({ error: resp.error.data || m.unknown_error() }),
          );
          return;
        }
        setDeveloperMode(developerMode);
      });
    },
    [send, setDeveloperMode],
  );

  const applyLoopbackOnlyMode = useCallback(
    (enabled: boolean) => {
      send("setLocalLoopbackOnly", { enabled }, (resp: JsonRpcResponse) => {
        if ("error" in resp) {
          notifications.error(
            enabled
              ? m.advanced_error_loopback_enable({ error: resp.error.data || m.unknown_error() })
              : m.advanced_error_loopback_disable({ error: resp.error.data || m.unknown_error() }),
          );
          return;
        }
        setLocalLoopbackOnly(enabled);
        if (enabled) {
          notifications.success(m.advanced_success_loopback_enabled());
        } else {
          notifications.success(m.advanced_success_loopback_disabled());
        }
      });
    },
    [send, setLocalLoopbackOnly],
  );

  const handleLoopbackOnlyModeChange = useCallback(
    (enabled: boolean) => {
      // If trying to enable loopback-only mode, show warning first
      if (enabled) {
        setShowLoopbackWarning(true);
      } else {
        // If disabling, just proceed
        applyLoopbackOnlyMode(false);
      }
    },
    [applyLoopbackOnlyMode, setShowLoopbackWarning],
  );

  const confirmLoopbackModeEnable = useCallback(() => {
    applyLoopbackOnlyMode(true);
    setShowLoopbackWarning(false);
  }, [applyLoopbackOnlyMode, setShowLoopbackWarning]);

  return (
    <>
      <SettingsPageHeader title={m.settings_developer()} description={m.developer_description()} />

      {shell && (
        <SettingsSection>
          <SettingsItem
            title={m.advanced_developer_mode_title()}
            description={m.advanced_developer_mode_description()}
          >
            <Switch
              checked={settings.developerMode}
              onChange={e => handleDevModeChange(e.target.checked)}
            />
          </SettingsItem>
        </SettingsSection>
      )}

      {(sshAccess || versionInstall) && (
        <LinkCards>
          {sshAccess && (
            <LinkCard
              to="ssh"
              title={m.advanced_ssh_access_title()}
              description={m.advanced_ssh_access_description()}
              art={<SshArt />}
            />
          )}
          {versionInstall && (
            <LinkCard
              to="version"
              title={m.advanced_version_update_title()}
              description={m.advanced_version_update_description()}
              art={<VersionArt current={deviceAppVersion || systemVersion} />}
            />
          )}
        </LinkCards>
      )}

      <SettingsSection>
        {usbDebugging && usbDebuggingState && (
          <SettingsItem
            title={m.advanced_usb_debugging_title()}
            description={m.advanced_usb_debugging_description()}
          >
            <Switch
              checked={usbDebuggingState.enabled}
              onChange={e => setUsbDebuggingRequest(e.target.checked)}
            />
          </SettingsItem>
        )}
        {usbDebuggingState && usbDebuggingState.enabled !== usbDebuggingState.active && (
          <p className="text-xs text-amber-600 dark:text-amber-500">
            {usbDebuggingState.enabled
              ? m.advanced_usb_debugging_on_after_restart()
              : m.advanced_usb_debugging_off_after_restart()}
          </p>
        )}
      </SettingsSection>
      <ConfirmDialog
        open={usbDebuggingRequest !== null}
        onClose={closeUsbDebuggingConfirm}
        title={
          usbDebuggingRequest
            ? m.advanced_usb_debugging_confirm_on_title()
            : m.advanced_usb_debugging_confirm_off_title()
        }
        description={m.advanced_usb_debugging_confirm_description()}
        variant="warning"
        confirmText={m.advanced_usb_debugging_confirm()}
        isConfirming={usbDebuggingSaving}
        onConfirm={handleUsbDebuggingConfirm}
      />
      {localLoopback && (
        <SettingsSection>
          <SettingsItem
            title={m.advanced_loopback_only_title()}
            description={m.advanced_loopback_only_description()}
          >
            <Switch
              checked={localLoopbackOnly}
              onChange={e => handleLoopbackOnlyModeChange(e.target.checked)}
            />
          </SettingsItem>
        </SettingsSection>
      )}

      <SettingsSection>
        <SettingsItem
          title={m.advanced_troubleshooting_mode_title()}
          description={m.advanced_troubleshooting_mode_description()}
        >
          <Switch
            defaultChecked={settings.debugMode}
            onChange={e => {
              settings.setDebugMode(e.target.checked);
            }}
          />
        </SettingsItem>

        {settings.debugMode && (
          <>
            {logLevel && (
              <SettingsItem
                title={m.advanced_troubleshooting_log_level_title()}
                description={m.advanced_troubleshooting_log_level_description()}
              >
                <Select
                  size="SM"
                  value={defaultLogLevel}
                  options={[
                    { label: m.advanced_log_level_error(), value: "ERROR" },
                    { label: m.advanced_log_level_warning(), value: "WARN" },
                    { label: m.advanced_log_level_info(), value: "INFO" },
                    { label: m.advanced_log_level_debug(), value: "DEBUG" },
                    { label: m.advanced_log_level_trace(), value: "TRACE" },
                  ]}
                  onChange={next => {
                    const level = next;
                    const previousLevel = defaultLogLevel;
                    setDefaultLogLevel(level);
                    send("setDefaultLogLevel", { level }, (resp: JsonRpcResponse) => {
                      if ("error" in resp) {
                        setDefaultLogLevel(previousLevel);
                        notifications.error(
                          m.advanced_error_set_log_level({
                            error: resp.error.data || m.unknown_error(),
                          }),
                        );
                        return;
                      }
                    });
                  }}
                />
              </SettingsItem>
            )}

            <SettingsItem
              title={m.advanced_download_diagnostics_title()}
              description={m.advanced_download_diagnostics_description()}
              action={
                <LinkButton
                  to="/diagnostics"
                  reloadDocument
                  download
                  size="SM"
                  theme="light"
                  text={m.advanced_download_diagnostics_button()}
                />
              }
            />
          </>
        )}
      </SettingsSection>

      <ConfirmDialog
        open={showLoopbackWarning}
        onClose={() => {
          setShowLoopbackWarning(false);
        }}
        title={m.advanced_loopback_warning_title()}
        description={m.advanced_loopback_warning_description()}
        variant="warning"
        confirmText={m.advanced_loopback_warning_confirm()}
        onConfirm={confirmLoopbackModeEnable}
      >
        <DialogList
          title={m.advanced_loopback_warning_before()}
          items={[m.advanced_loopback_warning_ssh(), m.advanced_loopback_warning_cloud()]}
        />
      </ConfirmDialog>
    </>
  );
}
