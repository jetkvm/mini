import { fileURLToPath } from "node:url";
import { chromium, expect } from "@playwright/test";
import { rolldown } from "rolldown";

const entry = fileURLToPath(new URL("./usb-device-settings-entry.tsx", import.meta.url));
const src = fileURLToPath(new URL("../src", import.meta.url));
const mocks = {
  "react-router": "export const useNavigation = () => ({state: 'idle'}); export const Link = 'a';",
  "@hooks/useJsonRpc": `
    window.reads = [];
    window.writes = [];
    const send = async (method, params, reply) => {
      if (method === "getUsbDevices") window.reads.push(reply);
      if (method === "setUsbDevices") {
        window.writes.push(params.devices);
        reply({result: null});
      }
      return true;
    };
    export const useJsonRpc = () => ({ send });
  `,
  "@hooks/stores": `
    const setUsbSerialConsoleEnabled = () => {};
    export const useUiStore = () => ({ setUsbSerialConsoleEnabled });
    export const useCapability = () => false;
    export const useMouseStore = { getState: () => ({ setMice() {} }) };
  `,
  "@hooks/useHostMedia": `
    export const useHostMediaStore = { getState: () => ({ stopCamera() {}, stopMicrophone() {} }) };
  `,
  "@localizations/messages.js": "export const m = new Proxy({}, {get: (_, key) => () => key})",
  "@/notifications": "export default { error() {}, success() {} }",
  "@/utils": "export const sleep = async () => {}",
};

const bundle = await rolldown({
  input: entry,
  onLog(level, log, handler) {
    if (log.code !== "MODULE_LEVEL_DIRECTIVE") handler(level, log);
  },
  transform: { define: { "process.env.NODE_ENV": '"production"' } },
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
        import { UsbDeviceSetting } from "@components/UsbDeviceSetting";
        import { useUsbDevices } from "@hooks/useUsbDevices";
        function Form() {
          window.change = useUsbDevices().change;
          return <UsbDeviceSetting />;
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
  await page.setContent('<div id="root"></div>');
  await page.addScriptTag({ content: output[0].code });
  const reply = response => page.evaluate(value => window.reads.shift()(value), response);
  const retry = page.getByTestId("usb-device-retry");
  const expectPending = async () => {
    await page.waitForFunction(() => window.reads.length === 1);
    await expect(page.locator("select,button,input")).toHaveCount(0);
  };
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
  await page.getByTestId("usb-device-update").click();
  await expectPending();
  await reply({ error: { message: "Failed to reload" } });
  await expect(retry).toBeVisible();
  await expect(page.getByTestId("usb-device-update")).toHaveCount(0);
  await page.evaluate(() => window.change({ microphone: true }));
  await reply({ result: { camera: true } });
  expect(await page.evaluate(() => window.writes)).toEqual([
    { ...saved, microphone: false, camera: true },
  ]);
} finally {
  await browser.close();
}
