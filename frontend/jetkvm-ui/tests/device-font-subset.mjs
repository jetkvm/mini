import assert from "node:assert/strict";
import { existsSync, readdirSync, readFileSync, statSync } from "node:fs";
import { join, resolve } from "node:path";
import { test } from "node:test";

import { Blob, Face } from "harfbuzzjs";
import decompress from "wawoff2/decompress.js";

const dist = resolve(process.argv[2] || "dist-p4");
if (!existsSync(join(dist, "index.html"))) {
  throw new Error(`no built UI in ${dist}: run npm run build:device -- --outDir dist-p4 first`);
}
const assets = join(dist, "assets/immutable");

async function loadFace(path) {
  return new Face(new Blob(await decompress(readFileSync(path))));
}

async function codePoints(path) {
  return new Set((await loadFace(path)).collectUnicodes());
}

function files(path, pattern) {
  if (!statSync(path).isDirectory()) return pattern.test(path) ? [path] : [];
  return readdirSync(path).flatMap(name => files(join(path, name), pattern));
}

function firstUse(sources) {
  const found = new Map();
  for (const file of sources) {
    for (const character of readFileSync(file, "utf8")) {
      const code = character.codePointAt(0);
      if (!found.has(code)) found.set(code, file);
    }
  }
  return found;
}

function describe(codes, found) {
  return codes
    .map(
      code =>
        `U+${code.toString(16).toUpperCase().padStart(4, "0")} ${String.fromCodePoint(code)} (${found.get(code) ?? "range"})`,
    )
    .join("\n");
}

const shipped = readdirSync(assets).filter(name => name.endsWith(".woff2"));
const full = await codePoints("src/assets/fonts/InterVariable.woff2");

test("the UI ships one Inter file, and the page and the style sheet both load it", () => {
  assert.equal(shipped.length, 1, `woff2 files in ${assets}: ${shipped.join(", ")}`);
  assert.match(shipped[0], /^InterVariable-[\w-]+\.woff2$/);
  assert.ok(readFileSync(join(dist, "index.html"), "utf8").includes(shipped[0]));
  const styles = readdirSync(assets).filter(name => name.endsWith(".css"));
  assert.ok(styles.some(name => readFileSync(join(assets, name), "utf8").includes(shipped[0])));
});

test("the device font keeps the full weight range without an optical size axis", async () => {
  const face = await loadFace(join(assets, shipped[0]));
  const { wght, opsz } = face.getAxisInfos();
  assert.equal(opsz, undefined);
  assert.deepEqual([wght.min, wght.default, wght.max], [100, 400, 900]);
});

test("every character of the messages and the UI text that Inter has is in the shipped font", async () => {
  const subset = await codePoints(join(assets, shipped[0]));
  const found = firstUse([
    ...files("localization/messages", /\.json$/),
    ...files("src", /\.(tsx?|css)$/),
    "index.html",
  ]);
  const missing = [...found.keys()]
    .filter(code => full.has(code) && !subset.has(code))
    .sort((a, b) => a - b);
  assert.equal(missing.length, 0, `missing from ${shipped[0]}:\n${describe(missing, found)}`);
});

test("the shipped font keeps Latin-1, Latin Extended-A and basic Cyrillic, and drops the rest", async () => {
  const subset = await codePoints(join(assets, shipped[0]));
  const ranges = [
    [0x20, 0x17f],
    [0x400, 0x45f],
  ];
  const missing = ranges
    .flatMap(([first, last]) => Array.from({ length: last - first + 1 }, (_, i) => first + i))
    .filter(code => full.has(code) && !subset.has(code));
  assert.equal(missing.length, 0, `missing from ${shipped[0]}:\n${describe(missing, new Map())}`);
  assert.ok(subset.size < full.size / 2, `${subset.size} of ${full.size} code points`);
});
