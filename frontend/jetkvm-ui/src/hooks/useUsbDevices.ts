import { useCallback, useLayoutEffect, useRef } from "react";
import { createStore, type StoreApi, useStore } from "zustand";

import notifications from "@/notifications";
import type { UsbDeviceConfig } from "@components/UsbDeviceSetting";
import { type PointerType, useMouseStore, useRTCStore } from "@hooks/stores";
import { useHostMediaStore } from "@hooks/useHostMedia";
import { useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages.js";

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

export function parsePointerType(value: unknown): PointerType | null {
  return value === "mouse" || value === "pen" || value === "touch" ? value : null;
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

// Four media jobs can queue. Each USB configuration can take up to six seconds.
const USB_WRITE_TIMEOUT_MS = 30_000;

const deviceNames = {
  absolute_mouse: "absoluteMouse",
  relative_mouse: "relativeMouse",
  audio: "audio",
  camera: "camera",
  microphone: "microphone",
};

type UsbDevice = keyof typeof deviceNames;

export const sameUsbDevices = (a: UsbDeviceConfig, b: UsbDeviceConfig) =>
  (Object.keys(a) as (keyof UsbDeviceConfig)[]).every(key => a[key] === b[key]);

export function useUsbDevices(onApplied?: (set: UsbDeviceConfig) => void) {
  const { request } = useJsonRpc();
  const channel = useRTCStore(state => state.rpcDataChannel);
  const pending = writesFor(channel);
  const { busy, revision } = useStore(pending);
  const latest = useRef<typeof onApplied | null>(null);
  useLayoutEffect(() => {
    latest.current = onApplied;
    return () => {
      latest.current = null;
    };
  }, [onApplied]);

  const update = useCallback(
    async (intent: UsbDeviceConfig | UsbDevice, saved?: UsbDeviceConfig) => {
      const connected = () =>
        channel?.readyState === "open" && useRTCStore.getState().rpcDataChannel === channel;
      if (!connected() || pending.getState().busy || latest.current === null) return;

      const read = async () => {
        const response = await request("getUsbDevices", {});
        if (!connected()) return null;
        const config =
          typeof response === "object" && "result" in response
            ? parseUsbDevices(response.result)
            : null;
        if (!config) notifications.error(m.usb_device_failed_load({ error: m.unknown_error() }));
        return config;
      };
      pending.setState({ busy: true });
      let invalidate = false;
      let previous: UsbDeviceConfig | null | undefined = saved;
      try {
        if (typeof intent === "string") {
          previous = await read();
          if (!previous || latest.current === null) return;
          if (previous[intent]) {
            syncUsbDevices(previous);
            latest.current?.(previous);
            return;
          }
        }
        const reply =
          typeof intent === "string"
            ? await request(
                "setUsbDeviceState",
                { device: deviceNames[intent], enabled: true },
                USB_WRITE_TIMEOUT_MS,
              )
            : await request("setUsbDevices", { devices: intent }, USB_WRITE_TIMEOUT_MS);
        if (!connected() || reply === "unsent") return;
        if (reply !== "timeout" && "error" in reply) {
          notifications.error(
            m.usb_device_failed_set({ error: String(reply.error.data || reply.error.message) }),
          );
          return;
        }

        // A missing reply can still mean the device persisted the change. Never replay it.
        invalidate = true;
        const devices = typeof intent === "string" || reply === "timeout" ? await read() : intent;
        if (!devices) return;
        syncUsbDevices(devices);
        if (typeof intent === "string" ? devices[intent] : sameUsbDevices(intent, devices)) {
          latest.current?.(devices);
        } else {
          invalidate = !previous || !sameUsbDevices(previous, devices);
          notifications.error(m.usb_device_failed_set({ error: m.unknown_error() }));
        }
      } finally {
        pending.setState(state => ({
          busy: false,
          revision: invalidate ? state.revision + 1 : state.revision,
        }));
      }
    },
    [channel, pending, request],
  );

  const apply = useCallback(
    (devices: UsbDeviceConfig, saved?: UsbDeviceConfig) => void update(devices, saved),
    [update],
  );
  const enable = useCallback((device: UsbDevice) => void update(device), [update]);
  const setPointerType = useCallback(
    async (type: PointerType, onSet: () => void) => {
      const connected = () =>
        channel?.readyState === "open" && useRTCStore.getState().rpcDataChannel === channel;
      if (!connected() || pending.getState().busy) return;
      pending.setState({ busy: true });
      let changed = false;
      try {
        let reply = await request("setUsbPointerType", { type }, USB_WRITE_TIMEOUT_MS);
        if (!connected() || reply === "unsent") return;
        let current: PointerType | null = type;
        if (reply === "timeout") {
          reply = await request("getUsbPointerType", {});
          if (!connected()) return;
          current =
            typeof reply === "object" && "result" in reply ? parsePointerType(reply.result) : null;
        }
        if (typeof reply === "object" && "error" in reply) {
          notifications.error(
            m.usb_device_failed_set({ error: String(reply.error.data || reply.error.message) }),
          );
          return;
        }
        changed = true;
        if (current !== type) {
          notifications.error(m.usb_device_failed_set({ error: m.unknown_error() }));
          return;
        }
        const mouse = useMouseStore.getState();
        mouse.setPointerType(type);
        mouse.setMice({ ...mouse.mice, absolute: true });
        onSet();
      } finally {
        pending.setState(state => ({
          busy: false,
          revision: changed ? state.revision + 1 : state.revision,
        }));
      }
    },
    [channel, pending, request],
  );
  return { busy, revision, apply, enable, setPointerType };
}
