// Run from frontend/jetkvm-ui with Node 22.21.1: node --test tests/cloud-login.mjs
import assert from "node:assert/strict";
import { createServer } from "node:http";
import { test } from "node:test";
import { cloudLoginIsGoogle } from "../src/cloudLogin.ts";

const clouds = {
  google: [200, JSON.stringify({ issuer: "https://accounts.google.com" })],
  authentik: [200, JSON.stringify({ issuer: "https://auth.example.com/application/o/jetkvm/" })],
  old: [404, "<!DOCTYPE html><html><body><pre>Cannot GET /old/oidc/config</pre></body></html>"],
  failing: [500, JSON.stringify({ error: "Internal Server Error" })],
  "not-json": [200, "<html></html>"],
  "no-issuer": [200, JSON.stringify({})],
  "fails-first": [200, JSON.stringify({ issuer: "https://auth.example.com/" })],
  "errors-first": [200, JSON.stringify({ issuer: "https://auth.example.com/" })],
  "asked-twice": [200, JSON.stringify({ issuer: "https://auth.example.com/" })],
};
const laterAnswers = {
  "fails-first": [[503, "<html>Service Unavailable</html>"]],
  "errors-first": [[500, JSON.stringify({ error: "Internal Server Error" })]],
};

const requests = {};
const server = createServer((req, res) => {
  const [, cloud, ...path] = req.url.split("/");
  requests[cloud] = (requests[cloud] ?? 0) + 1;
  if (path.join("/") !== "oidc/config" || !(cloud in clouds)) {
    res.writeHead(500).end();
    return;
  }
  const [status, body] = laterAnswers[cloud]?.shift() ?? clouds[cloud];
  res.writeHead(status, { "Content-Type": "application/json" }).end(body);
});
await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
const base = `http://127.0.0.1:${server.address().port}`;
test.after(() => server.close());

test("a Google cloud gets the Google button", async () => {
  assert.equal(await cloudLoginIsGoogle(`${base}/google`), true);
});

test("a cloud with another provider gets the neutral button", async () => {
  assert.equal(await cloudLoginIsGoogle(`${base}/authentik`), false);
});

test("a cloud without the issuer address gets the Google button", async () => {
  for (const cloud of ["old", "failing", "not-json", "no-issuer"]) {
    assert.equal(await cloudLoginIsGoogle(`${base}/${cloud}`), true, cloud);
  }
});

test("an unreachable cloud gets the Google button", async () => {
  const closed = createServer();
  await new Promise(resolve => closed.listen(0, "127.0.0.1", resolve));
  const url = `http://127.0.0.1:${closed.address().port}`;
  await new Promise(resolve => closed.close(resolve));
  assert.equal(await cloudLoginIsGoogle(url), true);
});

test("a second login page asks the cloud only once", async () => {
  assert.equal(await cloudLoginIsGoogle(`${base}/asked-twice`), false);
  assert.equal(await cloudLoginIsGoogle(`${base}/asked-twice`), false);
  assert.equal(requests["asked-twice"], 1);
});

test("a failed answer is asked again on the next login page", async () => {
  assert.equal(await cloudLoginIsGoogle(`${base}/fails-first`), true);
  assert.equal(await cloudLoginIsGoogle(`${base}/fails-first`), false);
  assert.equal(requests["fails-first"], 2);
  assert.equal(await cloudLoginIsGoogle(`${base}/errors-first`), true);
  assert.equal(await cloudLoginIsGoogle(`${base}/errors-first`), false);
});
