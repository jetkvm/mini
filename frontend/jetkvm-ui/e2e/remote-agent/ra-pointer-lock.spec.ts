import { test } from "../helpers/test";
import { pointerLockTests } from "./pointer-lock";

const origin = process.env.JETKVM_URL ? new URL(process.env.JETKVM_URL).origin : "";

test.use({
  channel: "chromium",
  launchOptions: { args: [`--unsafely-treat-insecure-origin-as-secure=${origin}`] },
});

pointerLockTests(true);
