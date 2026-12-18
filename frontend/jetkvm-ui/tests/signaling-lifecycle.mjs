// Offline browser regression: serves a built UI and intercepts signaling locally.
// No request or peer connection is made to a physical device.
// Run from frontend/jetkvm-ui after npm run build:device -- --outDir dist-p4:
// node tests/signaling-lifecycle.mjs [build dir]
import assert from "node:assert/strict";
import { createServer } from "node:http";
import { access, readFile } from "node:fs/promises";
import { resolve, extname } from "node:path";
import { chromium } from "@playwright/test";

const dist = resolve(process.argv[2] || "dist-p4");
await access(resolve(dist, "index.html")).catch(() => {
  throw new Error(`no built UI in ${dist}: run npm run build:device -- --outDir dist-p4 first`);
});
const mime = {
  ".js": "text/javascript",
  ".css": "text/css",
  ".html": "text/html",
  ".svg": "image/svg+xml",
  ".woff2": "font/woff2",
};
// The requests that the server refuses as a device whose Host check does not
// take the name of the page: "page" for a page load only, "all" for each.
let refuseHost = null;
const hostRefusalTitle = "This KVM does not answer to this name";
const server = createServer(async (req, res) => {
  const path = new URL(req.url, "http://localhost").pathname;
  const page = !path.startsWith("/static/") && path !== "/device/status" && path !== "/device";
  if (refuseHost === "all" || (refuseHost === "page" && page)) {
    res.writeHead(421, { "Content-Type": "text/html; charset=utf-8" });
    res.end(`<!doctype html><title>${hostRefusalTitle}</title><h1>${hostRefusalTitle}</h1>`);
    return;
  }
  if (path === "/device/status" || path === "/device") {
    res.setHeader("Content-Type", "application/json");
    res.end(
      JSON.stringify(
        path.endsWith("/status")
          ? { isSetup: true }
          : { authMode: "noPassword", deviceId: "offline-test" },
      ),
    );
    return;
  }
  try {
    const file = path.startsWith("/static/")
      ? resolve(dist, path.slice(8))
      : resolve(dist, "index.html");
    if (!file.startsWith(dist + "/")) throw new Error("invalid path");
    res.setHeader("Content-Type", mime[extname(file)] || "application/octet-stream");
    res.end(await readFile(file));
  } catch {
    res.writeHead(404);
    res.end();
  }
});
await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
const origin = `http://127.0.0.1:${server.address().port}`;
const browser = await chromium.launch({ executablePath: process.env.CHROME_BIN, headless: true });
const failures = [];

async function waitFor(predicate, message, timeout = 10000) {
  const end = Date.now() + timeout;
  while (Date.now() < end) {
    if (await predicate()) return;
    await new Promise(resolve => setTimeout(resolve, 20));
  }
  throw new Error(message);
}

// An answer that parses but that the browser's peer rejects.
const badAnswer = JSON.stringify({
  type: "answer",
  data: Buffer.from(JSON.stringify({ type: "answer", sdp: "v=0\r\n" })).toString("base64"),
});

async function fixture({
  deferFirstOffer = false,
  takeoverHub,
  answer,
  deviceVersions = ["1.0.0"],
} = {}) {
  const context = await browser.newContext();
  context.setDefaultTimeout(10000);
  const sockets = [];
  const messages = [];
  await context.addInitScript(
    ({ deferFirstOffer }) => {
      const NativePeer = window.RTCPeerConnection;
      window.probe = { NativePeer, peers: [], releaseOffer: null, localPending: false };
      window.RTCPeerConnection = class extends NativePeer {
        constructor(config) {
          super(config);
          window.probe.peers.push(this);
        }
        added = [];
        async addIceCandidate(candidate) {
          const attempt = { candidate: candidate.candidate, result: "pending" };
          this.added.push(attempt);
          try {
            await super.addIceCandidate(candidate);
            attempt.result = "accepted";
          } catch (error) {
            attempt.result = error.name;
            throw error;
          }
        }
        async setLocalDescription(description) {
          await super.setLocalDescription(description);
          if (deferFirstOffer && this === window.probe.peers[0]) {
            window.probe.localPending = true;
            await new Promise(resolve => {
              window.probe.releaseOffer = resolve;
            });
          }
        }
      };
    },
    { deferFirstOffer },
  );
  const page = await context.newPage();
  const errors = [];
  page.on("pageerror", error => errors.push(error.message));
  await page.routeWebSocket("**/webrtc/signaling/client", socket => {
    if (takeoverHub) {
      if (takeoverHub.current) {
        takeoverHub.current.send(JSON.stringify({ type: "other-session-connected" }));
        takeoverHub.current.close({ code: 4001, reason: "another session" });
      }
      takeoverHub.current = socket;
    }
    sockets.push(socket);
    socket.onMessage(raw => {
      if (raw === "ping") {
        socket.send("pong");
        return;
      }
      const message = { socket: sockets.indexOf(socket), ...JSON.parse(raw) };
      messages.push(message);
      if (answer && message.type === "offer") socket.send(answer);
    });
    const deviceVersion = deviceVersions[Math.min(sockets.length, deviceVersions.length) - 1];
    socket.send(JSON.stringify({ type: "device-metadata", data: { deviceVersion } }));
  });
  await page.goto(origin, { waitUntil: "domcontentloaded" });
  await page.waitForFunction(() => window.probe.peers.length === 1);
  return { context, page, sockets, messages, errors };
}

async function deviceAnswer(page, messages, socket) {
  const offer = () => messages.find(m => m.socket === socket && m.type === "offer");
  await waitFor(offer, `no offer on socket ${socket}`);
  const answer = await page.evaluate(async sd => {
    const device = new window.probe.NativePeer();
    try {
      await device.setRemoteDescription(JSON.parse(atob(sd)));
      return btoa(JSON.stringify(await device.createAnswer()));
    } finally {
      device.close();
    }
  }, offer().data.sd);
  return JSON.stringify({ type: "answer", data: answer });
}

function deviceCandidate(address) {
  return JSON.stringify({
    type: "new-ice-candidate",
    data: { candidate: `candidate:1 1 udp 2122260223 ${address} 50000 typ host`, sdpMLineIndex: 0 },
  });
}

async function candidateResults(page, peer, count) {
  await page.waitForFunction(
    ([index, total]) => {
      const { added } = window.probe.peers[index];
      return added.length >= total && added.every(attempt => attempt.result !== "pending");
    },
    [peer, count],
  );
  return page.evaluate(
    index => window.probe.peers[index].added.map(a => [a.candidate.split(" ")[4], a.result]),
    peer,
  );
}

async function test(name, run) {
  let f;
  try {
    f = await fixture(run.options);
    await run(f);
    assert.deepEqual(f.errors, [], "browser runtime errors");
    console.log(`PASS ${name}`);
  } catch (error) {
    failures.push(name);
    console.error(`FAIL ${name}: ${error.message}`);
  } finally {
    await f?.context.close();
  }
}
try {
  await test("signaling close retires the peer before reconnect", async ({ page, sockets }) => {
    sockets[0].close({ code: 1001, reason: "offline test disconnect" });
    await page.waitForTimeout(100);
    assert.equal(await page.evaluate(() => window.probe.peers[0].connectionState), "closed");
  });
  await test("a signaling close that reconnects does not publish a failed connection", async ({
    page,
    sockets,
  }) => {
    await page.evaluate(() => {
      window.probe.states = [];
      window.probe.watch = setInterval(
        () => window.probe.states.push(window.__kvmTestHooks._getPeerConnectionState?.()),
        5,
      );
    });
    sockets[0].close({ code: 1001, reason: "offline test disconnect" });
    await waitFor(() => sockets.length === 2, "replacement signaling socket missing");
    await page.waitForFunction(() => window.probe.peers.length === 2);
    const states = await page.evaluate(() => {
      clearInterval(window.probe.watch);
      return window.probe.states;
    });
    assert.ok(
      states.includes("connecting"),
      `no reconnect progress: ${[...new Set(states)].join(", ")}`,
    );
    assert.ok(
      !states.includes("closed"),
      `published a failure: ${[...new Set(states)].join(", ")}`,
    );
  });
  const delayedOffer = async ({ page, sockets, messages }) => {
    await page.waitForFunction(() => window.probe.localPending);
    sockets[0].close({ code: 1001, reason: "offline test disconnect" });
    await waitFor(() => sockets.length === 2, "replacement signaling socket missing");
    await page.waitForFunction(() => window.probe.peers.length === 2);
    await waitFor(
      () => messages.some(m => m.socket === 1 && m.type === "offer"),
      "replacement offer missing",
    );
    const offersBefore = messages.filter(m => m.socket === 1 && m.type === "offer").length;
    await page.evaluate(() => window.probe.releaseOffer());
    await page.waitForTimeout(150);
    assert.equal(
      messages.filter(m => m.socket === 1 && m.type === "offer").length,
      offersBefore,
      "retired peer sent its delayed offer into the replacement signaling socket",
    );
  };
  delayedOffer.options = { deferFirstOffer: true };
  await test("late offer cannot enter a replacement session", delayedOffer);
  await test("queued old ICE callback cannot enter a replacement session", async ({
    page,
    sockets,
    messages,
  }) => {
    await page.evaluate(() => {
      window.probe.oldIce = window.probe.peers[0].onicecandidate;
    });
    sockets[0].close({ code: 1001, reason: "offline test disconnect" });
    await waitFor(() => sockets.length === 2, "replacement signaling socket missing");
    await page.waitForFunction(() => window.probe.peers.length === 2);
    await page.evaluate(() =>
      window.probe.oldIce({
        candidate: {
          candidate: "candidate:stale 1 udp 123 127.0.0.1 44239 typ host",
          sdpMid: "0",
          sdpMLineIndex: 0,
        },
      }),
    );
    await page.waitForTimeout(100);
    assert.equal(
      messages.some(m => m.socket === 1 && m.data?.candidate?.includes("candidate:stale")),
      false,
    );
  });
  await test("the browser accepts ICE candidates before and after the answer in order", async ({
    page,
    sockets,
    messages,
  }) => {
    const answer = await deviceAnswer(page, messages, 0);
    sockets[0].send(deviceCandidate("192.0.2.10"));
    sockets[0].send(deviceCandidate("192.0.2.11"));
    sockets[0].send(answer);
    await page.waitForFunction(() => window.probe.peers[0].remoteDescription !== null);
    sockets[0].send(deviceCandidate("192.0.2.12"));
    assert.deepEqual(await candidateResults(page, 0, 3), [
      ["192.0.2.10", "accepted"],
      ["192.0.2.11", "accepted"],
      ["192.0.2.12", "accepted"],
    ]);
  });
  await test("a reconnect discards the old peer's early ICE candidates", async ({
    page,
    sockets,
    messages,
  }) => {
    await waitFor(() => messages.some(m => m.socket === 0 && m.type === "offer"), "offer missing");
    sockets[0].send(deviceCandidate("192.0.2.20"));
    sockets[0].close({ code: 1001, reason: "offline test disconnect" });
    const answer = await deviceAnswer(page, messages, 1);
    sockets[1].send(deviceCandidate("192.0.2.21"));
    sockets[1].send(answer);
    assert.deepEqual(await candidateResults(page, 1, 1), [["192.0.2.21", "accepted"]]);
  });
  const failedCard = '[data-testid="connection-card"][data-status="failed"]';
  const failure = page => page.locator(failedCard).isVisible();
  await test("an offer without an answer is made again on a new signaling socket", async ({
    page,
    sockets,
    messages,
  }) => {
    await waitFor(() => messages.some(m => m.socket === 0 && m.type === "offer"), "offer missing");
    await waitFor(() => sockets.length === 2, "no retry after an unanswered offer", 15000);
    await page.waitForFunction(() => window.probe.peers.length === 2);
    await waitFor(
      () => messages.some(m => m.socket === 1 && m.type === "offer"),
      "retry offer missing",
    );
    assert.equal(await page.evaluate(() => window.probe.peers[0].connectionState), "closed");
    assert.equal(await failure(page), false, "the page shows a failure while it retries");
  });
  await test("a failed peer is made again on a new signaling socket without the failure card", async ({
    page,
    sockets,
    messages,
  }) => {
    await waitFor(() => messages.some(m => m.socket === 0 && m.type === "offer"), "offer missing");
    await page.evaluate(failedCard => {
      // Records the card even if it is in the page for one render only.
      window.probe.failureShown = false;
      new MutationObserver(records => {
        for (const record of records) {
          for (const node of [record.target, ...record.addedNodes]) {
            if (node.matches?.(failedCard) || node.querySelector?.(failedCard)) {
              window.probe.failureShown = true;
            }
          }
        }
      }).observe(document.body, {
        childList: true,
        subtree: true,
        attributeFilter: ["data-status"],
      });
      const peer = window.probe.peers[0];
      Object.defineProperty(peer, "connectionState", { get: () => "failed" });
      peer.onconnectionstatechange();
    }, failedCard);
    await waitFor(() => sockets.length === 2, "no retry after a failed peer");
    await page.waitForFunction(() => window.probe.peers.length === 2);
    await waitFor(
      () => messages.some(m => m.socket === 1 && m.type === "offer"),
      "retry offer missing",
    );
    assert.equal(
      await page.evaluate(() => window.probe.failureShown),
      false,
      "the page showed the failure card while it retried",
    );
  });
  const rejectedAnswers = async ({ page, sockets, messages }) => {
    await waitFor(() => sockets.length === 4, `${sockets.length} signaling sockets, not 4`);
    await waitFor(() => failure(page), "no failure after the last retry");
    await page.waitForTimeout(1500);
    assert.equal(sockets.length, 4, "retried more than three times");
    assert.equal(messages.filter(m => m.type === "offer").length, 4);
  };
  rejectedAnswers.options = { answer: badAnswer };
  await test("an answer that cannot be set is retried three times, then fails", rejectedAnswers);
  await test("superseded session stays closed without reconnecting", async ({ page, sockets }) => {
    sockets[0].send(JSON.stringify({ type: "other-session-connected" }));
    sockets[0].close({ code: 4001, reason: "another session" });
    await page.waitForURL("**/other-session");
    await page.waitForTimeout(800);
    assert.equal(sockets.length, 1);
    assert.equal(await page.evaluate(() => window.probe.peers[0].connectionState), "closed");
  });
  await test("a refresh on the other-session page opens no signaling socket", async ({
    page,
    sockets,
  }) => {
    sockets[0].send(JSON.stringify({ type: "other-session-connected" }));
    sockets[0].close({ code: 4001, reason: "another session" });
    await page.waitForURL("**/other-session");
    await page.reload({ waitUntil: "domcontentloaded" });
    await page.waitForTimeout(800);
    assert.equal(sockets.length, 1);
  });
  const refusalShown = page =>
    page.waitForFunction(title => document.title === title, hostRefusalTitle);
  await test("close code 4421 loads the 421 page without a reconnect", async ({
    page,
    sockets,
  }) => {
    refuseHost = "page";
    try {
      sockets[0].close({ code: 4421, reason: "unknown host" });
      await refusalShown(page);
      assert.equal(sockets.length, 1, "the page reconnected after close code 4421");
    } finally {
      refuseHost = null;
    }
  });
  await test("a 421 answer to the session probe loads the 421 page", async ({ page, sockets }) => {
    refuseHost = "all";
    try {
      sockets[0].close({ code: 1001, reason: "offline test disconnect" });
      await refusalShown(page);
    } finally {
      refuseHost = null;
    }
  });
  const newFirmware = async ({ page, sockets }) => {
    let loads = 0;
    page.on("load", () => loads++);
    sockets[0].close({ code: 1001, reason: "offline test restart" });
    await waitFor(() => sockets.length === 3, "the open tab kept the old UI");
    await page.waitForFunction(() => window.probe.peers.length === 1);
    await page.waitForTimeout(800);
    assert.equal(loads, 1, "the tab must reload once");
    assert.equal(sockets.length, 3, "the reloaded tab must stay connected");
  };
  newFirmware.options = { deviceVersions: ["1.0.0", "1.0.1"] };
  await test("an open tab reloads when the device returns with another version", newFirmware);
  const takeoverHub = {};
  const twoClients = async first => {
    const second = await fixture({ takeoverHub });
    try {
      await first.page.waitForURL("**/other-session");
      await first.page.waitForTimeout(800);
      assert.equal(
        first.sockets.length,
        1,
        "displaced browser must not automatically reclaim control",
      );
      assert.equal(
        await first.page.evaluate(() => window.probe.peers[0].connectionState),
        "closed",
      );
      await first.page.getByRole("button", { name: "Use Here", exact: true }).click();
      await waitFor(() => first.sockets.length === 2, "explicit takeover did not reopen signaling");
      await first.page.waitForFunction(() => window.probe.peers.length === 2);
      await second.page.waitForURL("**/other-session");
      await second.page.waitForTimeout(800);
      assert.equal(second.sockets.length, 1, "second browser must not fight the explicit takeover");
      assert.equal(
        await second.page.evaluate(() => window.probe.peers[0].connectionState),
        "closed",
      );
      assert.deepEqual(second.errors, [], "second browser runtime errors");
    } finally {
      await second.context.close();
    }
  };
  twoClients.options = { takeoverHub };
  await test("two browsers transfer ownership only on explicit takeover", twoClients);
} finally {
  await browser.close();
  await new Promise(resolve => server.close(resolve));
}
assert.deepEqual(failures, [], "signaling lifecycle regressions");
