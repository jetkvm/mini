import { useCallback, useEffect, useState } from "react";

import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { useMouseStore } from "@hooks/stores";
import { useHostMediaStore } from "@hooks/useHostMedia";
import { m } from "@localizations/messages.js";
import type { UsbDeviceConfig } from "@components/UsbDeviceSetting";
import notifications from "@/notifications";

export function parseUsbDevices(value: unknown): UsbDeviceConfig | null {
  if (!value || typeof value !== "object") return null;
  // Firmware before camera and microphone support omits both fields.
  const devices = { camera: false, microphone: false, ...value } as UsbDeviceConfig;
  const fields: (keyof UsbDeviceConfig)[] = [
    "keyboard",
    "absolute_mouse",
    "relative_mouse",
    "mass_storage",
    "serial_console",
    "audio",
    "camera",
    "microphone",
  ];
  return fields.every(key => typeof devices[key] === "boolean") ? devices : null;
}

export function syncUsbDevices(
  devices: Pick<UsbDeviceConfig, "absolute_mouse" | "relative_mouse" | "camera" | "microphone">,
) {
  const media = useHostMediaStore.getState();
  if (!devices.camera) media.stopCamera();
  if (!devices.microphone) media.stopMicrophone();
  useMouseStore
    .getState()
    .setMice({ absolute: devices.absolute_mouse, relative: devices.relative_mouse });
}

export function useUsbDevices(onApplied?: (set: UsbDeviceConfig) => void) {
  const { send } = useJsonRpc();
  const [busy, setBusy] = useState(false);
  useEffect(() => setBusy(false), [send]);

  const fail = useCallback((resp: JsonRpcResponse) => {
    setBusy(false);
    if ("error" in resp) {
      notifications.error(
        m.usb_device_failed_set({ error: String(resp.error.data || m.unknown_error()) }),
      );
    }
  }, []);

  const done = useCallback(
    (set: UsbDeviceConfig) => {
      setBusy(false);
      syncUsbDevices(set);
      onApplied?.(set);
    },
    [onApplied],
  );

  const unsent = useCallback((sent: boolean) => {
    if (!sent) setBusy(false);
  }, []);

  const apply = useCallback(
    (set: UsbDeviceConfig) => {
      setBusy(true);
      void send("setUsbDevices", { devices: set }, (resp: JsonRpcResponse) => {
        if ("error" in resp) return fail(resp);
        done(set);
      }).then(unsent);
    },
    [send, fail, done, unsent],
  );

  const change = useCallback(
    (change: Partial<UsbDeviceConfig>) => {
      setBusy(true);
      void send("getUsbDevices", {}, (resp: JsonRpcResponse) => {
        if ("error" in resp) return fail(resp);
        const current = parseUsbDevices(resp.result);
        if (!current) {
          setBusy(false);
          notifications.error(m.usb_device_failed_load({ error: m.unknown_error() }));
          return;
        }
        const keys = Object.keys(change) as (keyof UsbDeviceConfig)[];
        if (keys.every(key => current[key] === change[key])) return done(current);
        apply({ ...current, ...change });
      }).then(unsent);
    },
    [send, fail, done, unsent, apply],
  );

  return { busy, apply, change };
}
