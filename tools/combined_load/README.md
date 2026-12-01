# Combined load

Runs several Mini features at once (video, audio, virtual media, uploads, OS Services, cloud, MQTT, Tailscale, an update, ...) and checks every second that each still meets its criteria.

## Running

```sh
tools/combined_load/run.sh <bench>
```

`<bench>` is a bench file in `tools/benches/` (see `example.env`). The script builds this checkout for the bench's board, installs it if the Mini runs another build, and runs every list in `lists.jsonc`.

With an existing image:

```sh
node tools/combined_load/runner/run.mjs <bench> --image=<file> [--install] [--list=<name>] [--without=<variable>,...] [--out=<dir>] [--plain-cloud]
```

`--without=ota` skips the update; `--without=upload,tfMountCdrom,tfMountDisk` suits a Mini without a TF card. `--without=https` leaves the list over HTTPS out. Set `JETKVM_SENDER_URL` and `JETKVM_SENDER_SHA256` to test your own OS Services sender build.

Requirements: the Mini in no-password mode with a TF card (1.1 GiB free); a host reachable over SSH (`JETKVM_REMOTE_HOST` or `JETKVM_COMBINED_LOAD_HOST`) with a signed-in desktop, `curl`, `python3` and Chrome; on the machine running the tool, Chrome, `frontend/jetkvm-ui/node_modules`, `docker buildx`, OpenSSL 3 and, for `walkHttps`, Node.js 22.19 or a later 22.x release, or 24.5 or later (`tls.setDefaultCACertificates`). `runner/hosts.mjs` has the per-OS host details.

## Lists

`lists.jsonc` has the lists, each as its states.

- `walk`: one walk through every two things a user can have at once, with the page over HTTP.
- `walkHttps`: the heaviest states of the walk and its series of update checks with `https` on, for a user who has turned the Mini's HTTPS mode on. The run sets the mode to Self-signed, and the page, its signaling socket, the second tab, the page over the tailnet and the upload go to port 443. The rules are the same; the tool's own stats requests stay on HTTP. A Mini whose firmware has no HTTPS port leaves the list out, which is no failure. A Mini with a custom certificate is refused: set its HTTPS mode to Disabled or Self-signed first. After a run the mode is Disabled. The walk refuses a bench address with `https://`: give it the Mini's HTTP address, and the list `walkHttps` runs the page over HTTPS.

## Criteria and known failures

- `<board>/criteria.jsonc`: per-second limits (`everySecond`) and how long each change may take to settle (`changeTakesAtMost`).
- `<board>/known-failures.jsonc`: breaches tolerated while an open issue describes them. An entry with `"fails": true` still fails the run, and the report names its issue.

```jsonc
{ "issue": "https://github.com/jetkvm/kvm-mini/issues/<n>",
  "while": { "osTerminal": true, "osFiles": true },
  "measure": "framesPerSecond", "tolerateSeconds": 16, "recoverySeconds": 2 }
```

## Report

Each list writes `recording.jsonl` and `report.txt` under `.e2e-out/combined-load/`. Exit status: 0 all passed, 1 a list failed or is undecided, 2 a list did not run, 3 only known failures.

After each list the tool turns every variable off, and a variable whose switch fails gets a second attempt from a new load of the page. A last line `LEFT ON` names what is still on after that; put the Mini right by hand before the next run of another tool.

Re-judge a recording: `node tools/combined_load/runner/judge.mjs <recording.jsonl>`.

## Tests

```sh
node --test tools/combined_load/runner/combined_load.test.mjs
```
