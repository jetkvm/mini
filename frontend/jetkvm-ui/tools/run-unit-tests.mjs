import { spawn } from "node:child_process";
import { readdirSync } from "node:fs";
import { fileURLToPath } from "node:url";

const ui = fileURLToPath(new URL("..", import.meta.url));
const limitSeconds = 120;
const tests = readdirSync(`${ui}/tests`)
  .filter(name => name.endsWith(".mjs"))
  .sort();

function run(name) {
  return new Promise(resolve => {
    const start = Date.now();
    const child = spawn(process.execPath, [`tests/${name}`], {
      cwd: ui,
      stdio: ["ignore", "pipe", "pipe"],
    });
    let output = "";
    child.stdout.on("data", data => (output += data));
    child.stderr.on("data", data => (output += data));
    let timedOut = false;
    const timer = setTimeout(() => {
      timedOut = true;
      child.kill("SIGKILL");
    }, limitSeconds * 1000);
    child.on("close", (code, signal) => {
      clearTimeout(timer);
      const seconds = ((Date.now() - start) / 1000).toFixed(1);
      resolve({ name, code, signal, timedOut, seconds, output });
    });
  });
}

const results = await Promise.all(tests.map(run));
const failed = [];
for (const { name, code, signal, timedOut, seconds, output } of results) {
  if (code === 0) {
    console.log(`ok   ${name} (${seconds} s)`);
  } else {
    failed.push(name);
    const reason = timedOut ? `no exit after ${limitSeconds} s` : `exit ${code ?? signal}`;
    console.log(`FAIL ${name} (${reason})`);
  }
  console.log(output);
}

if (failed.length > 0) {
  console.log(`${failed.length} of ${tests.length} unit tests failed: ${failed.join(", ")}`);
  process.exit(1);
}
console.log(`${tests.length} unit tests passed`);
