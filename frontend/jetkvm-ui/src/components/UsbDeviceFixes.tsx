import { useCallback, useRef, useState } from "react";
import { LuTriangleAlert } from "react-icons/lu";

import { JsonRpcResponse, useJsonRpc } from "@hooks/useJsonRpc";
import { m } from "@localizations/messages.js";
import Card from "@components/Card";
import { Button } from "@components/Button";
import type { UsbDeviceConfig } from "@components/UsbDeviceSetting";
import notifications from "@/notifications";

export interface UsbDeviceChange {
  device: keyof UsbDeviceConfig;
  enabled: boolean;
}

export type UsbDeviceFix = UsbDeviceChange[];

interface UsbDeviceCheck {
  fits: boolean;
  fixes: UsbDeviceFix[];
}

interface UsbDeviceChoice {
  set: UsbDeviceConfig;
  fixes: UsbDeviceFix[];
}

const deviceNames: Partial<Record<keyof UsbDeviceConfig, () => string>> = {
  absolute_mouse: () => m.usb_fix_device_absolute_mouse(),
  relative_mouse: () => m.usb_fix_device_relative_mouse(),
  mass_storage: () => m.usb_fix_device_mass_storage(),
  camera: () => m.usb_fix_device_camera(),
  microphone: () => m.usb_fix_device_microphone(),
};

const deviceName = (change: UsbDeviceChange) => deviceNames[change.device]?.() ?? change.device;

export function useUsbDeviceSwitch(onApplied?: (set: UsbDeviceConfig) => void) {
  const { send } = useJsonRpc();
  const [busy, setBusy] = useState(false);
  const [choice, setChoice] = useState<UsbDeviceChoice | null>(null);
  const latestCheck = useRef(0);

  const fail = useCallback((resp: JsonRpcResponse) => {
    setBusy(false);
    if ("error" in resp) {
      notifications.error(
        m.usb_device_failed_set({ error: String(resp.error.data || m.unknown_error()) }),
      );
    }
  }, []);

  const unsent = useCallback((sent: boolean) => {
    if (!sent) setBusy(false);
  }, []);

  const apply = useCallback(
    (set: UsbDeviceConfig) => {
      latestCheck.current++;
      setBusy(true);
      void send("setUsbDevices", { devices: set }, (resp: JsonRpcResponse) => {
        if ("error" in resp) return fail(resp);
        setBusy(false);
        setChoice(null);
        onApplied?.(set);
      }).then(unsent);
    },
    [send, fail, unsent, onApplied],
  );

  const check = useCallback(
    (set: UsbDeviceConfig, keep: string[], whenFits?: (set: UsbDeviceConfig) => void) => {
      const id = ++latestCheck.current;
      void send("checkUsbDevices", { devices: set, keep }, (resp: JsonRpcResponse) => {
        if (id !== latestCheck.current) return;
        if ("error" in resp) return fail(resp);
        setBusy(false);
        const result = resp.result as UsbDeviceCheck;
        if (!result.fits) return setChoice({ set, fixes: result.fixes });
        setChoice(null);
        whenFits?.(set);
      }).then(unsent);
    },
    [send, fail, unsent],
  );

  const request = useCallback(
    (change: Partial<UsbDeviceConfig>, whenFits: (set: UsbDeviceConfig) => void = apply) => {
      setBusy(true);
      void send("getUsbDevices", {}, (resp: JsonRpcResponse) => {
        if ("error" in resp) return fail(resp);
        check({ ...(resp.result as UsbDeviceConfig), ...change }, Object.keys(change), whenFits);
      }).then(unsent);
    },
    [send, fail, unsent, check, apply],
  );

  const choose = useCallback(
    (fix: UsbDeviceFix) => {
      if (!choice) return;
      apply(fix.reduce((set, c) => ({ ...set, [c.device]: c.enabled }), choice.set));
    },
    [choice, apply],
  );

  const dismiss = useCallback(() => {
    latestCheck.current++;
    setChoice(null);
  }, []);

  return { busy, choice, request, check, apply, choose, dismiss };
}

export function UsbDeviceFixes({
  usb,
  cancel = true,
}: {
  usb: Pick<ReturnType<typeof useUsbDeviceSwitch>, "busy" | "choice" | "choose" | "dismiss">;
  cancel?: boolean;
}) {
  const { choice, busy, choose, dismiss } = usb;
  if (!choice) return null;

  return (
    <Card>
      <div className="space-y-2 p-3" data-testid="usb-device-fixes">
        <div className="flex items-start gap-x-2">
          <LuTriangleAlert className="mt-0.5 h-4 w-4 shrink-0 text-amber-600 dark:text-amber-400" />
          <div className="space-y-0.5">
            <div className="text-sm font-semibold text-black dark:text-white">
              {m.usb_fix_title()}
            </div>
            <div className="text-sm text-slate-700 dark:text-slate-300">
              {choice.fixes.length > 0 ? m.usb_fix_description() : m.usb_fix_none()}
            </div>
          </div>
        </div>
        {choice.fixes.length > 0 && (
          <ul className="divide-y divide-slate-800/10 dark:divide-slate-300/20">
            {choice.fixes.map(fix => {
              const key = fix.map(c => `${c.device}-${c.enabled ? "on" : "off"}`).join("-");
              return (
                <li key={key} className="flex items-center justify-between gap-x-4 py-1.5">
                  <div className="text-sm text-black dark:text-white">
                    {fix.map(c => (
                      <div key={c.device}>{deviceName(c)}</div>
                    ))}
                  </div>
                  <Button
                    size="XS"
                    theme="light"
                    text={m.usb_device_turn_off()}
                    disabled={busy}
                    data-testid={`usb-device-fix-${key}`}
                    onClick={() => choose(fix)}
                  />
                </li>
              );
            })}
          </ul>
        )}
        {cancel && (
          <div className="flex justify-end">
            <Button
              size="XS"
              theme="blank"
              text={m.cancel()}
              disabled={busy}
              data-testid="usb-device-fixes-cancel"
              onClick={dismiss}
            />
          </div>
        )}
      </div>
    </Card>
  );
}
