import { mkdir, readdir, readFile, writeFile } from "node:fs/promises";
import { join, relative, resolve } from "node:path";

import { gzipAsync } from "@gfx/zopfli";
import subsetFont from "subset-font";

const FONT_SOURCE = "src/assets/fonts/InterVariable.woff2";
const FONT_SUBSET_DIR = "node_modules/.cache/device-font";
const TEXT_SOURCES = ["index.html", "src", "public", "localization/messages"];
const SOURCE_TEXT = /\.(html|css|js|mjs|ts|tsx|json|svg|webmanifest|txt|md)$/i;
const OUTPUT_TEXT = /\.(html|htm|css|js|mjs|json|map|svg|webmanifest|txt|md|xml)$/i;
const FONT_RANGES = [
  [0x20, 0x17f],
  [0x400, 0x45f],
  [0x2000, 0x206f],
  [0x20ac, 0x20ac],
];

async function textFiles(path, pattern) {
  const entries = await readdir(path, { withFileTypes: true }).catch(error => {
    if (error.code === "ENOTDIR") return null;
    throw error;
  });
  if (entries === null) return pattern.test(path) ? [path] : [];
  const nested = await Promise.all(
    entries
      .sort((a, b) => (a.name < b.name ? -1 : 1))
      .map(entry => textFiles(join(path, entry.name), pattern)),
  );
  return nested.flat();
}

async function sourceCharacters(root) {
  const characters = new Set();
  for (const [first, last] of FONT_RANGES) {
    for (let code = first; code <= last; code++) characters.add(code);
  }
  const files = (
    await Promise.all(TEXT_SOURCES.map(path => textFiles(resolve(root, path), SOURCE_TEXT)))
  ).flat();
  for (const file of files) {
    for (const character of await readFile(file, "utf8")) {
      characters.add(character.codePointAt(0));
    }
  }
  return String.fromCodePoint(...[...characters].sort((a, b) => a - b));
}

function fontSubset() {
  let root;
  let subsetPath;
  return {
    name: "jetkvm-device-font-subset",
    async config(config) {
      root = resolve(config.root ?? process.cwd());
      subsetPath = resolve(root, FONT_SUBSET_DIR, "InterVariable.woff2");
      const font = await readFile(resolve(root, FONT_SOURCE));
      const subset = await subsetFont(font, await sourceCharacters(root), {
        targetFormat: "woff2",
        variationAxes: { opsz: 14 },
        preserveNameIds: Array.from({ length: 256 }, (_, id) => id),
      });
      await mkdir(resolve(root, FONT_SUBSET_DIR), { recursive: true });
      await writeFile(subsetPath, subset);
      return {
        resolve: {
          alias: [{ find: /^(?:.*\/)?InterVariable\.woff2$/, replacement: subsetPath }],
        },
      };
    },
    transformIndexHtml: {
      order: "pre",
      handler(html) {
        return html.replaceAll(`/${FONT_SOURCE}`, `/${relative(root, subsetPath)}`);
      },
    },
  };
}

function precompressText() {
  let outDir;
  return {
    name: "jetkvm-device-precompress",
    apply: "build",
    configResolved(config) {
      outDir = resolve(config.root, config.build.outDir);
    },
    async closeBundle() {
      const files = await textFiles(outDir, OUTPUT_TEXT);
      await Promise.all(
        files.map(async file => {
          const compressed = await gzipAsync(await readFile(file), { numiterations: 15 });
          await writeFile(`${file}.gz`, compressed);
        }),
      );
    },
  };
}

export function deviceAssets() {
  return [fontSubset(), precompressText()];
}
