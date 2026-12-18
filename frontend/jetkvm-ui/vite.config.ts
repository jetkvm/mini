import { fileURLToPath } from "node:url";

import { paraglideVitePlugin } from "@inlang/paraglide-js";
import tailwindcss from "@tailwindcss/vite";
import basicSsl from "@vitejs/plugin-basic-ssl";
import react from "@vitejs/plugin-react-swc";
import { defineConfig } from "vite";

import { deviceAssets } from "./tools/device-assets.mjs";

declare const process: {
  env: {
    JETKVM_PROXY_URL: string;
    USE_SSL: string;
  };
};

export default defineConfig(({ mode, command }) => {
  const isCloud = mode.indexOf("cloud") !== -1;
  const onDevice = mode === "device";
  const { JETKVM_PROXY_URL, USE_SSL } = process.env;
  const useSSL = USE_SSL === "true";

  const plugins = [tailwindcss(), react()];

  if (useSSL) {
    plugins.push(basicSsl());
  }

  if (onDevice && command === "build") {
    plugins.push(...deviceAssets());
  }

  plugins.push(
    paraglideVitePlugin({
      project: "./localization/jetKVM.UI.inlang",
      outdir: "./localization/paraglide",
      // The dev server sends each module as its own request. One module per
      // message is 1,500 requests for each page load; the build needs it to
      // drop unused messages.
      outputStructure: command === "serve" ? "locale-modules" : "message-modules",
      cookieName: "JETKVM_LOCALE",
      strategy: ["cookie", "baseLocale"],
    }),
  );

  return {
    plugins,
    resolve: {
      tsconfigPaths: true,
      // Both Mini firmware variants need only the Mini image. The cloud UI serves both models.
      alias: onDevice
        ? [
            {
              find: /^@assets\/jetkvm-(?:device-still|render)\.webp$/,
              replacement: fileURLToPath(
                new URL("./src/assets/jetkvm-mini-render.webp", import.meta.url),
              ),
            },
          ]
        : [],
    },
    oxc: {
      pure: command === "build" ? ["console.debug"] : [],
    },
    assetsInclude: ["**/*.woff2"],
    build: {
      outDir: isCloud ? "dist" : "../static",
      rolldownOptions: {
        // A name imported from a module that does not export it is undefined
        // at run time. The bundler only warns, and the page then fails where
        // the name is first used: every text of the UI when the translation
        // compiler has produced no messages. Fail the build instead.
        onwarn(warning, defaultHandler) {
          if (warning.code === "IMPORT_IS_UNDEFINED") {
            throw new Error(warning.message);
          }
          defaultHandler(warning);
        },
        output: {
          manualChunks: id => {
            if (id.includes("node_modules")) {
              // Let Rolldown handle tesseract.js naturally via dynamic import
              // to avoid CommonJS/ESM interop issues across chunks
              if (id.includes("tesseract")) return;
              // Minified inside "vendor", the xterm addons can reference a
              // renamed identifier from another module (Rolldown 1.0.0-rc.12);
              // their own chunk keeps their names local.
              if (id.includes("@xterm")) return "xterm";
              return "vendor";
            }
            return null;
          },
          assetFileNames: "assets/immutable/[name]-[hash][extname]",
          chunkFileNames: "assets/immutable/[name]-[hash].js",
          entryFileNames: "assets/immutable/[name]-[hash].js",
        },
      },
    },
    server: {
      host: "0.0.0.0",
      https: useSSL,
      proxy: JETKVM_PROXY_URL
        ? {
            "/me": JETKVM_PROXY_URL,
            "/device": JETKVM_PROXY_URL,
            "/webrtc": JETKVM_PROXY_URL,
            "/auth": JETKVM_PROXY_URL,
            "/storage": JETKVM_PROXY_URL,
            "/cloud": JETKVM_PROXY_URL,
            "/developer": JETKVM_PROXY_URL,
          }
        : undefined,
    },
    base: onDevice && command === "build" ? "/static" : "/",
  };
});
