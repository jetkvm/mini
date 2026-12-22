import { fileURLToPath } from "node:url";

import { chromium, expect } from "@playwright/test";
import { rolldown } from "rolldown";

const entry = fileURLToPath(new URL("./usb-device-settings-entry.tsx", import.meta.url));
const src = fileURLToPath(new URL("../src", import.meta.url));
const mocks = {
  "react-router": "export const useNavigation = () => ({state: 'idle'}); export const Link = 'a';",
  "@hooks/stores": `
    import { create } from "zustand";
    window.reads = [];
    window.writes = [];
    window.partials = [];
    window.pointers = [];
    window.acks = [];
    window.soundAcks = [];
    window.soundReads = 0;
    class Channel extends EventTarget {
      readyState = "open";
      send(data) {
        const {id, method, params} = JSON.parse(data);
        if (window.drop) {
          window.dropped = method;
          throw new Error("Cannot send");
        }
        const reply = response => useRTCStore.getState().rpcDataChannel.dispatchEvent(
          new MessageEvent("message", { data: JSON.stringify({jsonrpc:"2.0", id, ...response}) }),
        );
        if (method === "getUsbDevices") {
          if (window.media) reply({result: window.media});
          else window.reads.push(reply);
        }
        if (method === "setUsbDevices") {
          window.writes.push(params.devices);
          window.acks.push(reply);
        }
        if (method === "setUsbDeviceState") {
          window.partials.push(params);
          window.acks.push(reply);
        }
        if (method === "setUsbPointerType") {
          window.pointers.push(params);
          window.acks.push(reply);
        }
        if (method === "getUsbPointerType") window.reads.push(reply);
        if (method === "getCameraState" || method === "getMicrophoneState") {
          reply({result:{enabled:false,active:false}});
        }
        if (method === "getAudioConfig") {
          window.soundReads++;
          reply({result: { enabled: false }});
        }
        if (method === "setAudioConfig") window.soundAcks.push(reply);
      }
    }
    export const useRTCStore = create(() => ({rpcDataChannel: new Channel(), failsafe:false}));
    window.reconnect = () => useRTCStore.setState({rpcDataChannel: new Channel()});
    export const useFailsafeModeStore = () => ({isFailsafeMode:useRTCStore(s=>s.failsafe)});
    window.toggleFailsafe = () => useRTCStore.setState(s => ({failsafe:!s.failsafe}));
    const setUsbSerialConsoleEnabled = () => {};
    export const useUiStore = () => ({ setUsbSerialConsoleEnabled });
    export const useCapability = () => false;
    export const useMouseStore = { getState: () => ({
      mice: window.mice,
      setMice(value) { window.mice=value; },
      setPointerType(value) { window.pointerType=value; },
    }) };
  `,
  "@hooks/useHostMedia": `
    import { create } from "zustand";
    export const mediaDevicesAvailable = () => false;
    export const useHostMediaStore = create(set => ({
      speakerSound: null, stopCamera() {}, stopMicrophone() {},
      setSpeakerSound: speakerSound => set({speakerSound}),
    }));
  `,
  "@localizations/messages.js": "export const m = new Proxy({}, {get: (_, key) => () => key})",
  "@/notifications": "export default { error() {}, success() {} }",
};

const bundle = await rolldown({
  input: entry,
  onLog(level, log, handler) {
    if (log.code !== "MODULE_LEVEL_DIRECTIVE") handler(level, log);
  },
  transform: { define: { "process.env.NODE_ENV": '"production"', "import.meta": "{}" } },
  resolve: { alias: { "@": src, "@hooks": src + "/hooks", "@components": src + "/components" } },
  plugins: [
    {
      name: "usb-settings-test",
      resolveId(source) {
        if (source === entry || Object.hasOwn(mocks, source)) return source;
      },
      load(id) {
        if (Object.hasOwn(mocks, id)) return mocks[id];
        if (id === entry)
          return `
        import { createRoot } from "react-dom/client";
        import HostMediaPopover from "@components/popovers/HostMediaPopover";
        import { UsbDeviceSetting } from "@components/UsbDeviceSetting";
        import { useUsbDevices } from "@hooks/useUsbDevices";
        import { useRTCStore } from "@hooks/stores";
        import { useState } from "react";
        window.applied = [];
        function Other() {
          window.other = useUsbDevices(() => window.applied.push("other"));
          return null;
        }
        function Form() {
          const failsafe = useRTCStore(state => state.failsafe);
          const [show, setShow] = useState(true);
          window.hideSettings = () => setShow(false);
          const [media, setMedia] = useState(false);
          window.openMedia = devices => {
            window.media = devices;
            setMedia(true);
          };
          window.usb = useUsbDevices(() => window.applied.push(failsafe));
          const [other, setOther] = useState(true);
          window.showOther = setOther;
          return <>
            {other && <Other />}
            {media && <HostMediaPopover />}
            {show ? <UsbDeviceSetting /> : <output data-other={other}>{String(window.usb.busy)}</output>}
          </>;
        }
        createRoot(document.getElementById("root")).render(<Form />);
      `;
      },
    },
  ],
});
const { output } = await bundle.generate({ format: "iife" });
await bundle.close();
const browser = await chromium.launch({ executablePath: process.env.CHROME_BIN });
try {
  const page = await browser.newPage();
  page.on("pageerror", error => console.error(error));
  await page.clock.install();
  await page.setContent('<div id="root"></div>');
  await page.addScriptTag({ content: output[0].code });
  const reply = response => page.evaluate(value => window.reads.shift()(value), response);
  const retry = page.getByTestId("usb-device-retry");
  const expectPending = async () => {
    await page.waitForFunction(() => window.reads.length === 1);
    await expect(page.locator("select,button,input")).toHaveCount(0);
  };
  await expectPending();
  await page.clock.fastForward(11_000);
  await expect(retry).toBeVisible();
  await reply({ result: {} });
  await retry.click();
  await expectPending();
  for (const response of [
    { error: { message: "Failed to read USB" } },
    { result: { keyboard: true } },
  ]) {
    await reply(response);
    await expect(retry).toBeVisible();
    await expect(page.locator("select,input,button")).toHaveCount(1);
    await retry.click();
    await expectPending();
  }
  expect(await page.evaluate(() => window.writes)).toEqual([]);
  const saved = {
    keyboard: true,
    absolute_mouse: false,
    relative_mouse: true,
    serial_console: false,
    audio: false,
    mass_storage: false,
  };
  await reply({ result: saved });
  await expect(page.getByTestId("usb-device-microphone")).not.toBeChecked();
  await page.getByTestId("usb-device-camera").check();
  const update = page.getByTestId("usb-device-update");
  const camera = { ...saved, microphone: false, camera: true };
  const microphone = { ...saved, microphone: true, camera: false };
  const expectDraft = async () => {
    await expect(update).toBeEnabled();
    await expect(page.getByTestId("usb-device-camera")).toBeChecked();
    await expect(page.getByTestId("usb-device-microphone")).not.toBeChecked();
    expect(await page.evaluate(() => window.reads.length)).toBe(0);
  };
  await update.click();
  await expect(update).toBeDisabled();
  await page.evaluate(() => window.acks.shift()({ error: { message: "Rejected layout" } }));
  await expectDraft();
  expect(await page.evaluate(() => window.writes.shift())).toEqual(camera);
  await page.evaluate(() => {
    window.drop = true;
  });
  await update.click();
  await expectDraft();
  expect(await page.evaluate(() => window.dropped)).toBe("setUsbDevices");
  await page.evaluate(() => {
    window.drop = false;
  });
  await update.click();
  await expect(update).toBeDisabled();
  await page.clock.fastForward(31_000);
  await page.waitForFunction(() => window.reads.length === 1);
  await reply({ result: saved });
  await expectDraft();
  await page.evaluate(() => window.acks.shift()({ result: null }));
  await expectDraft();
  expect(await page.evaluate(() => window.writes.shift())).toEqual(camera);
  await page.evaluate(() => window.other.enable("relative_mouse"));
  await expect(update).toBeDisabled();
  await reply({ result: saved });
  await expectDraft();
  expect(await page.evaluate(() => window.applied.pop())).toBe("other");
  await update.click();
  await page.evaluate(() => window.toggleFailsafe());
  await expect(update).toBeDisabled();
  await page.evaluate(() => window.usb.enable("microphone"));
  expect(await page.evaluate(() => window.reads.length)).toBe(0);
  const acknowledge = () => page.evaluate(() => window.acks.shift()({ result: null }));
  await acknowledge();
  await expect(update).toHaveCount(0);
  expect(await page.evaluate(() => window.reads.length)).toBe(0);
  await expectPending();
  await reply({ error: { message: "Failed to reload" } });
  await expect(retry).toBeVisible();
  await expect(page.getByTestId("usb-device-update")).toHaveCount(0);
  await retry.click();
  await expectPending();
  await reply({ result: saved });
  await expect(page.getByTestId("usb-device-camera")).not.toBeChecked();
  await page.evaluate(value => window.other.apply(value), microphone);
  await expect(update).toBeDisabled();
  await acknowledge();
  await expectPending();
  await reply({ result: microphone });
  await expect(page.getByTestId("usb-device-microphone")).toBeChecked();
  expect(await page.evaluate(() => window.writes.pop())).toEqual(microphone);
  expect(await page.evaluate(() => window.applied.pop())).toBe("other");
  await page.evaluate(() => window.reconnect());
  await expectPending();
  await reply({ result: camera });
  await expectDraft();
  const busy = page.locator("output");
  await page.evaluate(() => window.hideSettings());
  await expect(busy).toHaveText("false");
  await page.evaluate(() => window.usb.enable("microphone"));
  await reply({ result: { camera: true } });
  expect(await page.evaluate(() => window.writes)).toEqual([camera]);

  await page.evaluate(value => {
    window.usb.enable("microphone");
    window.usb.apply(value);
    window.other.apply(value);
  }, camera);
  await expect(busy).toHaveText("true");
  await reply({ result: saved });
  await page.evaluate(() => window.toggleFailsafe());
  await expect(busy).toHaveText("true");
  await page.evaluate(() => window.usb.enable("camera"));
  expect(await page.evaluate(() => window.reads.length)).toBe(0);
  expect(await page.evaluate(() => window.writes)).toEqual([camera]);
  expect(await page.evaluate(() => window.partials.shift())).toEqual({
    device: "microphone",
    enabled: true,
  });
  await acknowledge();
  await expect(busy).toHaveText("true");
  await reply({ result: { ...microphone, relative_mouse: false, absolute_mouse: true } });
  expect(await page.evaluate(() => window.mice)).toEqual({ absolute: true, relative: false });
  await expect(busy).toHaveText("false");
  expect(await page.evaluate(() => window.applied)).toEqual([false]);

  await page.evaluate(() => window.usb.enable("camera"));
  await expect(busy).toHaveText("true");
  await page.evaluate(() => window.reconnect());
  await expect(busy).toHaveText("false");
  await page.evaluate(value => window.usb.apply(value), microphone);
  await reply({ result: saved });
  await expect(busy).toHaveText("true");
  expect(await page.evaluate(() => window.writes)).toEqual([camera, microphone]);
  await page.evaluate(() => window.reconnect());
  await expect(busy).toHaveText("false");
  await page.evaluate(value => window.usb.apply(value), camera);
  await acknowledge();
  await expect(busy).toHaveText("true");
  expect(await page.evaluate(() => window.applied)).toEqual([false]);
  await acknowledge();
  await expect(busy).toHaveText("false");
  expect(await page.evaluate(() => window.applied)).toEqual([false, false]);

  await page.evaluate(value => {
    window.drop = true;
    window.usb.apply(value);
  }, microphone);
  await expect(busy).toHaveText("false");
  await page.evaluate(value => {
    window.drop = false;
    window.usb.apply(value);
  }, microphone);
  await expect(busy).toHaveText("true");
  await page.evaluate(() => window.acks.shift()({ error: { message: "Failed to write" } }));
  await expect(busy).toHaveText("false");
  await page.evaluate(() => window.other.enable("camera"));
  await expect(busy).toHaveText("true");
  await page.evaluate(() => window.showOther(false));
  await expect(busy).toHaveAttribute("data-other", "false");
  await reply({ result: saved });
  await expect(busy).toHaveText("false");
  expect(await page.evaluate(() => window.acks.length)).toBe(0);

  await page.evaluate(() => window.showOther(true));
  await expect(busy).toHaveAttribute("data-other", "true");
  await page.evaluate(value => window.other.apply(value), microphone);
  await expect(busy).toHaveText("true");
  await page.evaluate(() => window.showOther(false));
  await expect(busy).toHaveAttribute("data-other", "false");
  await page.evaluate(value => window.usb.apply(value), camera);
  expect(await page.evaluate(() => window.acks.length)).toBe(1);
  await acknowledge();
  await expect(busy).toHaveText("false");
  expect(await page.evaluate(() => window.applied)).toEqual([false, false]);

  await page.evaluate(value => window.usb.apply(value), microphone);
  await expect(busy).toHaveText("true");
  await page.clock.fastForward(31_000);
  await page.waitForFunction(() => window.reads.length === 1);
  await acknowledge();
  await expect(busy).toHaveText("true");
  expect(await page.evaluate(() => window.applied)).toEqual([false, false]);
  await reply({ result: microphone });
  await expect(busy).toHaveText("false");
  expect(await page.evaluate(() => window.applied)).toEqual([false, false, false]);

  await page.evaluate(() => window.usb.enable("absolute_mouse"));
  await reply({ result: saved });
  expect(await page.evaluate(() => window.partials.shift())).toEqual({
    device: "absoluteMouse",
    enabled: true,
  });
  await page.clock.fastForward(31_000);
  await page.waitForFunction(() => window.reads.length === 1);
  await page.clock.fastForward(11_000);
  await expect(busy).toHaveText("false");

  await page.evaluate(value => window.usb.apply(value), camera);
  await expect(busy).toHaveText("true");
  await acknowledge();
  await reply({ result: { ...saved, absolute_mouse: true } });
  await expect(busy).toHaveText("true");
  expect(await page.evaluate(() => window.applied)).toEqual([false, false, false]);
  await acknowledge();
  await expect(busy).toHaveText("false");

  await page.evaluate(value => window.openMedia(value), { ...saved, audio: true });
  const speaker = page.getByTestId("host-media-speaker-turn-on");
  const cameraButton = page.getByTestId("host-media-camera-turn-on");
  const microphoneButton = page.getByTestId("host-media-microphone-turn-on");
  await speaker.click();
  await expect(cameraButton).toBeDisabled();
  await expect(microphoneButton).toBeDisabled();
  await page.evaluate(() => window.reconnect());
  await expect(cameraButton).toBeEnabled();
  await expect(microphoneButton).toBeEnabled();
  await speaker.click();
  await page.evaluate(() => window.soundAcks.shift()({ result: null }));
  await expect(cameraButton).toBeDisabled();
  await expect(microphoneButton).toBeDisabled();
  await page.evaluate(() => window.soundAcks.shift()({ error: { message: "Failed" } }));
  await expect(cameraButton).toBeEnabled();
  await expect(microphoneButton).toBeEnabled();

  const soundReads = await page.evaluate(() => window.soundReads);
  await speaker.click();
  await page.clock.fastForward(11_000);
  await expect(cameraButton).toBeEnabled();
  expect(await page.evaluate(() => window.soundReads)).toBe(soundReads + 1);
  await speaker.click();
  await page.evaluate(() => window.soundAcks.shift()({ result: null }));
  await expect(microphoneButton).toBeDisabled();
  await page.evaluate(() => window.soundAcks.shift()({ result: null }));
  await expect(microphoneButton).toBeEnabled();
  await cameraButton.click();
  expect(await page.evaluate(() => window.partials.shift())).toEqual({
    device: "camera",
    enabled: true,
  });
  await page.evaluate(() => {
    window.media = { ...window.media, camera: true, relative_mouse: false };
  });
  await acknowledge();
  await expect(microphoneButton).toBeEnabled();
  expect(await page.evaluate(() => window.mice)).toEqual({ absolute: false, relative: false });

  const choosePointer = type =>
    page.evaluate(value => {
      window.pointerSet = false;
      void window.usb.setPointerType(value, () => {
        window.pointerSet = true;
      });
    }, type);
  const pointer = () => page.evaluate(() => [window.pointerSet, window.pointerType]);
  await choosePointer("touch");
  await expect(busy).toHaveText("true");
  expect(await page.evaluate(() => window.pointers)).toEqual([{ type: "touch" }]);
  await acknowledge();
  await expect(busy).toHaveText("false");
  expect(await pointer()).toEqual([true, "touch"]);
  expect(await page.evaluate(() => window.mice)).toEqual({ absolute: true, relative: false });

  await choosePointer("pen");
  await page.evaluate(() => window.acks.shift()({ error: { message: "Failed to write" } }));
  await expect(busy).toHaveText("false");
  expect(await pointer()).toEqual([false, "touch"]);

  await choosePointer("pen");
  await page.clock.fastForward(31_000);
  await page.waitForFunction(() => window.reads.length === 1);
  await reply({ result: "pen" });
  await expect(busy).toHaveText("false");
  expect(await pointer()).toEqual([true, "pen"]);
} finally {
  await browser.close();
}
