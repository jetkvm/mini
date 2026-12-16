import { useCallback, useEffect, useState } from "react";

import { useJsonRpc } from "@hooks/useJsonRpc";
import { useCapability, useRTCStore, useUiStore } from "@hooks/stores";
import {
  parseUsbDevices,
  sameUsbDevices,
  syncUsbDevices,
  useUsbDevices,
} from "@hooks/useUsbDevices";
import { m } from "@localizations/messages.js";
import { SettingsItem } from "@components/SettingsItem";
import Checkbox from "@components/Checkbox";
import { Button } from "@components/Button";
import { SelectMenuBasic } from "@components/SelectMenuBasic";
import { SettingsSectionHeader } from "@components/SettingsSectionHeader";
import Fieldset from "@components/Fieldset";
import notifications from "@/notifications";

export interface USBConfig {
  vendor_id: string;
  product_id: string;
  serial_number: string;
  manufacturer: string;
  product: string;
}

export interface UsbDeviceConfig {
  keyboard: boolean;
  absolute_mouse: boolean;
  relative_mouse: boolean;
  mass_storage: boolean;
  serial_console: boolean;
  audio: boolean;
  camera: boolean;
  microphone: boolean;
}

export const defaultUsbDeviceConfig: UsbDeviceConfig = {
  keyboard: true,
  absolute_mouse: true,
  relative_mouse: true,
  mass_storage: true,
  serial_console: false,
  audio: true,
  camera: true,
  microphone: true,
};

const usbWithoutCameraAndMic = { ...defaultUsbDeviceConfig, camera: false, microphone: false };

const usbPresets = [
  {
    label: m.usb_config_default(),
    value: "default",
    config: defaultUsbDeviceConfig,
  },
  {
    label: m.usb_device_without_camera_and_mic(),
    value: "without_camera_and_mic",
    config: usbWithoutCameraAndMic,
  },
  {
    label: m.usb_device_keyboard_only(),
    value: "keyboard_only",
    config: {
      keyboard: true,
      absolute_mouse: false,
      relative_mouse: false,
      mass_storage: false,
      serial_console: false,
      audio: false,
      camera: false,
      microphone: false,
    },
  },
  {
    label: m.usb_device_custom(),
    value: "custom",
  },
];

interface UsbDraft {
  channel: RTCDataChannel | null;
  revision: number;
  saved: UsbDeviceConfig;
  devices: UsbDeviceConfig;
}

export function UsbDeviceSetting() {
  const usbSerial = useCapability("usb_serial");
  const { request } = useJsonRpc();
  const { setUsbSerialConsoleEnabled } = useUiStore();
  const channel = useRTCStore(state => state.rpcDataChannel);
  const [draft, setDraft] = useState<UsbDraft | null>();
  const [selectedPreset, setSelectedPreset] = useState("custom");
  const [attempt, setAttempt] = useState(0);
  const reload = useCallback(() => setAttempt(value => value + 1), []);

  const [settling, setSettling] = useState(false);
  const onApplied = useCallback(() => {
    setDraft(undefined);
    setSettling(true);
    notifications.success(m.usb_device_updated());
  }, []);
  const { apply: write, busy, revision } = useUsbDevices(onApplied);
  const apply = useCallback(
    (devices: UsbDeviceConfig) => write(devices, draft?.saved),
    [write, draft?.saved],
  );

  const usbDeviceConfig =
    draft && draft.channel === channel && draft.revision === revision ? draft.devices : undefined;
  const loaded = !!usbDeviceConfig;
  useEffect(() => {
    if (busy || loaded) return;
    if (settling) {
      const timer = window.setTimeout(() => setSettling(false), 2000);
      return () => window.clearTimeout(timer);
    }
    let active = true;
    setDraft(undefined);
    void request("getUsbDevices", {}).then(resp => {
      if (!active) return;
      if (typeof resp === "string") return setDraft(null);
      const config = "error" in resp ? null : parseUsbDevices(resp.result);
      if (!config) {
        setDraft(null);
        const error = "error" in resp ? resp.error.data || resp.error.message : m.unknown_error();
        notifications.error(m.usb_device_failed_load({ error: String(error) }));
        return;
      }
      setDraft({ channel, revision, saved: config, devices: config });
      syncUsbDevices(config);
      setUsbSerialConsoleEnabled(config.serial_console);
      const preset = usbPresets.find(item => item.config && sameUsbDevices(item.config, config));
      setSelectedPreset(preset?.value ?? "custom");
    });
    return () => {
      active = false;
    };
  }, [request, setUsbSerialConsoleEnabled, channel, revision, attempt, busy, settling, loaded]);

  const onUsbConfigItemChange = useCallback(
    (key: keyof UsbDeviceConfig) => (e: React.ChangeEvent<HTMLInputElement>) => {
      const checked = e.target.checked;
      setDraft(prev => prev && { ...prev, devices: { ...prev.devices, [key]: checked } });
    },
    [],
  );

  const handlePresetChange = useCallback(
    (e: React.ChangeEvent<HTMLSelectElement>) => {
      const newPreset = e.target.value;
      const config = usbPresets.find(item => item.value === newPreset)?.config;
      if (config) apply(config);
      else setSelectedPreset("custom");
    },
    [apply],
  );

  if (!usbDeviceConfig) {
    return (
      <SettingsItem title={m.usb_device_classes_title()} loading={draft !== null}>
        {draft === null && (
          <Button
            size="SM"
            theme="light"
            text={m.retry()}
            data-testid="usb-device-retry"
            onClick={reload}
          />
        )}
      </SettingsItem>
    );
  }

  return (
    <Fieldset disabled={busy} className="space-y-4">
      <div className="h-px w-full bg-slate-800/10 dark:bg-slate-300/20" />

      <SettingsSectionHeader
        title={m.usb_device_title()}
        description={m.usb_device_description()}
      />

      <SettingsItem
        loading={busy}
        title={m.usb_device_classes_title()}
        description={m.usb_device_classes_description()}
      >
        <SelectMenuBasic
          size="SM"
          label=""
          className="max-w-[292px]"
          value={selectedPreset}
          fullWidth
          onChange={handlePresetChange}
          options={usbPresets}
        />
      </SettingsItem>

      {selectedPreset === "custom" && (
        <div className="ml-2 border-l border-slate-800/10 pl-4 dark:border-slate-300/20">
          <div className="space-y-4">
            <div className="space-y-4">
              <SettingsItem title={m.usb_device_enable_keyboard_title()}>
                <Checkbox
                  checked={usbDeviceConfig.keyboard}
                  onChange={onUsbConfigItemChange("keyboard")}
                />
              </SettingsItem>
            </div>
            <div className="space-y-4">
              <SettingsItem title={m.usb_device_enable_absolute_mouse_title()}>
                <Checkbox
                  data-testid="usb-device-absolute-mouse"
                  checked={usbDeviceConfig.absolute_mouse}
                  onChange={onUsbConfigItemChange("absolute_mouse")}
                />
              </SettingsItem>
            </div>
            <div className="space-y-4">
              <SettingsItem title={m.usb_device_enable_relative_mouse_title()}>
                <Checkbox
                  data-testid="usb-device-relative-mouse"
                  checked={usbDeviceConfig.relative_mouse}
                  onChange={onUsbConfigItemChange("relative_mouse")}
                />
              </SettingsItem>
            </div>
            <div className="space-y-4">
              <SettingsItem
                title={m.usb_device_enable_mass_storage_title()}
                description={m.usb_device_enable_mass_storage_description()}
              >
                <Checkbox
                  checked={usbDeviceConfig.mass_storage}
                  onChange={onUsbConfigItemChange("mass_storage")}
                />
              </SettingsItem>
            </div>
            <div className="space-y-4">
              <SettingsItem
                title={m.usb_device_enable_audio_title()}
                description={m.usb_device_enable_audio_description()}
              >
                <Checkbox
                  checked={usbDeviceConfig.audio}
                  onChange={onUsbConfigItemChange("audio")}
                />
              </SettingsItem>
            </div>
            <div className="space-y-4">
              <SettingsItem
                badge={m.experimental()}
                title={m.usb_device_enable_camera_title()}
                description={m.usb_device_enable_camera_description()}
              >
                <Checkbox
                  data-testid="usb-device-camera"
                  checked={usbDeviceConfig.camera}
                  onChange={onUsbConfigItemChange("camera")}
                />
              </SettingsItem>
            </div>
            <div className="space-y-4">
              <SettingsItem
                badge={m.experimental()}
                title={m.usb_device_enable_microphone_title()}
                description={m.usb_device_enable_microphone_description()}
              >
                <Checkbox
                  data-testid="usb-device-microphone"
                  checked={usbDeviceConfig.microphone}
                  onChange={onUsbConfigItemChange("microphone")}
                />
              </SettingsItem>
            </div>
            {usbSerial && (
              <div className="space-y-4">
                <SettingsItem
                  title={m.usb_device_enable_serial_console_title()}
                  description={m.usb_device_enable_serial_console_description()}
                >
                  <Checkbox
                    data-testid="usb-device-serial-console"
                    checked={usbDeviceConfig.serial_console}
                    onChange={onUsbConfigItemChange("serial_console")}
                  />
                </SettingsItem>
              </div>
            )}
          </div>
          <div className="mt-6 flex gap-x-2">
            <Button
              size="SM"
              loading={busy}
              theme="primary"
              text={m.usb_device_update_classes()}
              data-testid="usb-device-update"
              onClick={() => apply(usbDeviceConfig)}
            />
            <Button
              size="SM"
              theme="light"
              text={m.usb_device_restore_default()}
              data-testid="usb-device-restore-default"
              onClick={() => apply(defaultUsbDeviceConfig)}
            />
          </div>
        </div>
      )}
    </Fieldset>
  );
}
