import { useCallback, useLayoutEffect, useRef } from "react";
import { createStore, type StoreApi, useStore } from "zustand";

import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { useMouseStore, useRTCStore } from "@hooks/stores";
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

// A failsafe change replaces send, but outstanding RPCs still belong to the same channel.
interface WriteState {
  busy: boolean;
  revision: number;
}

const writes = new WeakMap<RTCDataChannel, StoreApi<WriteState>>();
const createWriteState = () => createStore<WriteState>(() => ({ busy: false, revision: 0 }));
const idle = createWriteState();

function writesFor(channel: RTCDataChannel | null) {
  if (!channel) return idle;
  let state = writes.get(channel);
  if (!state) {
    state = createWriteState();
    writes.set(channel, state);
  }
  return state;
}

type UsbUpdate = { devices: UsbDeviceConfig } | { change: Partial<UsbDeviceConfig> };

export function useUsbDevices(onApplied?: (set: UsbDeviceConfig) => void) {
  const { send } = useJsonRpc();
  const channel = useRTCStore(state => state.rpcDataChannel);
  const pending = writesFor(channel);
  const { busy, revision } = useStore(pending);
  const latest = useRef<{ send: typeof send; onApplied: typeof onApplied } | null>(null);
  useLayoutEffect(() => {
    latest.current = { send, onApplied };
    return () => {
      latest.current = null;
    };
  }, [send, onApplied]);

  const update = useCallback(
    (update: UsbUpdate) => {
      const connected = () =>
        channel?.readyState === "open" && useRTCStore.getState().rpcDataChannel === channel;
      if (!connected() || pending.getState().busy || !latest.current) return;
      pending.setState({ busy: true });
      const release = () => pending.setState({ busy: false });
      const done = (devices: UsbDeviceConfig, changed: boolean) => {
        try {
          syncUsbDevices(devices);
          latest.current?.onApplied?.(devices);
        } finally {
          if (changed) {
            pending.setState(state => ({ busy: false, revision: state.revision + 1 }));
          } else {
            release();
          }
        }
      };
      const request = (method: string, params: object, success: (value: unknown) => void) => {
        if (!latest.current) return release();
        void latest.current
          .send(method, params, (resp: JsonRpcResponse) => {
            if (!connected()) return release();
            if ("error" in resp) {
              release();
              notifications.error(
                m.usb_device_failed_set({ error: String(resp.error.data || resp.error.message) }),
              );
              return;
            }
            success(resp.result);
          })
          .then(sent => {
            if (!sent) release();
          });
      };
      const apply = (devices: UsbDeviceConfig) =>
        request("setUsbDevices", { devices }, () => done(devices, true));
      if ("devices" in update) return apply(update.devices);
      const { change } = update;
      request("getUsbDevices", {}, result => {
        const current = parseUsbDevices(result);
        if (!current) {
          release();
          notifications.error(m.usb_device_failed_load({ error: m.unknown_error() }));
          return;
        }
        const keys = Object.keys(change) as (keyof UsbDeviceConfig)[];
        if (keys.every(key => current[key] === change[key])) return done(current, false);
        apply({ ...current, ...change });
      });
    },
    [channel, pending],
  );

  const apply = useCallback((devices: UsbDeviceConfig) => update({ devices }), [update]);
  const change = useCallback((change: Partial<UsbDeviceConfig>) => update({ change }), [update]);
  return { busy, revision, apply, change };
}
