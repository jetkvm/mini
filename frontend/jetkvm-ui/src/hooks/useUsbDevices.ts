import { useCallback, useState } from "react";

import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { useMouseStore } from "@hooks/stores";
import { m } from "@localizations/messages.js";
import type { UsbDeviceConfig } from "@components/UsbDeviceSetting";
import notifications from "@/notifications";

export function syncMouseMode(devices: Pick<UsbDeviceConfig, "absolute_mouse" | "relative_mouse">) {
  if (!devices.absolute_mouse && !devices.relative_mouse) return;
  useMouseStore.getState().setMouseMode(devices.relative_mouse ? "relative" : "absolute");
}

export function useUsbDevices(onApplied?: (set: UsbDeviceConfig) => void) {
  const { send } = useJsonRpc();
  const [busy, setBusy] = useState(false);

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
      syncMouseMode(set);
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
        const current = resp.result as UsbDeviceConfig;
        const keys = Object.keys(change) as (keyof UsbDeviceConfig)[];
        if (keys.every(key => current[key] === change[key])) return done(current);
        apply({ ...current, ...change });
      }).then(unsent);
    },
    [send, fail, done, unsent, apply],
  );

  return { busy, apply, change };
}
