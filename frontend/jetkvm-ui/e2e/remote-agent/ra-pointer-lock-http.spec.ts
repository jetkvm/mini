import { test } from "../helpers/test";
import { pointerLockTests } from "./pointer-lock";

test.use({ channel: "chromium" });

pointerLockTests(false);
