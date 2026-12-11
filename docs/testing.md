# Testing

| Suite | Needs a Mini | What it checks |
|---|---|---|
| Host tests | no | Component logic, patches and tools, on the build machine |
| End-to-end | yes | The web UI against a real Mini (Playwright) |
| Integration | yes | One situation at a time through JSON-RPC, without the page |
| Combined load | yes | Many features at once, judged every second against criteria |

## Host tests

```sh
idf.py reconfigure
tools/run_all_tests.sh
```

Needs a C compiler, Python, Node.js and the ESP RISC-V toolchain. CI runs this on every pull request, together with lint and build checks of the UI.

## Device setup

The device suites share one bench file describing the Mini under test:

1. Copy `tools/benches/example.env` to `tools/benches/<name>.env` and fill it in.
2. Insert a TF card in the Mini and put it in no-password mode.

The bench files are not in git; each machine that runs the tools keeps its own. Before a run, check that the bench's Mini answers at `JETKVM_URL` and that its debugger is on the host the file names: rigs get moved.

Each runner builds the current source (with Docker, on `JETKVM_BUILD_HOST` if set), installs it on the Mini if it runs another build, and restores the Mini's settings afterwards. Tests that check the controlled computer build the remote agent (`frontend/e2e/remote-agent`, needs Go) and start it there over SSH.

## End-to-end

```sh
tools/e2e/run.sh <name>
tools/e2e/run.sh <name> --no-update-tests        # skip firmware update tests
tools/e2e/run.sh <name> --phase 2 -g <pattern>   # one phase, some specs
```

The Playwright suite in `frontend/jetkvm-ui/e2e` is mostly vendored from upstream; Mini-only specs live in `e2e/mini/`. Phase 1 runs everything except OS Services; phase 2 runs the OS Services specs with the sender started.

When writing specs: skip only for a missing precondition (`skipWithout…()` helpers), restore the settings you change, and never erase the Mini.

## Integration

```sh
tools/integration/run.sh <name> [test name pattern]
```

Node tests in `tools/integration/tests/` that call the Mini's JSON-RPC and check its own status: settings across a reboot, update rules, factory reset, cloud, USB. Anything that needs no page belongs here rather than in the e2e suite. See [tools/integration/README.md](../tools/integration/README.md).

## Combined load

```sh
tools/combined_load/run.sh <name>                # short (default)
tools/combined_load/run.sh <name> --list=full    # full pairwise list
```

Takes the Mini through the state lists in `tools/combined_load/lists.jsonc` (video, audio, virtual media, uploads, OS Services, cloud, an update, ...) and checks every second against each board's `criteria.jsonc`. See [tools/combined_load/README.md](../tools/combined_load/README.md).

## Picture under load

```sh
node tools/sprites/sprites.mjs <mini url> <ssh login of its host> 1280x720@60 <sprites> [qpMax] [rateKbps]
```

Measures the stream for 15 seconds while the host shows `tools/sprites/sprites.html` full screen: moving sprites beside static text, the same pictures on each run. Prints one JSON line (rate target, sent rate, frame rates, mean QP, share of frames at QP 50 or more) and writes a crop of the static text as PNG. Use it to compare encoder settings and firmware builds.

The host must run Linux with GNOME and Chromium or Chrome, and accept an SSH key login; the tool sets its display mode and puts it back afterwards. The host must have one display in use, at a scale of 100 %; the tool refuses to change the mode of a host with more. The machine that runs the tool needs Chrome and `frontend/jetkvm-ui/node_modules`. `qpMax` (maximum QP) and `rateKbps` (rate target) override the encoder, 0 keeps the firmware's value. They need a bench build (`CONFIG_JETKVM_VIDEO_TUNING`, which `build.mjs` turns on); with a value other than 0, other firmware makes the tool stop with an error.

## Test builds

To give a person the firmware of one pull request, add the label `test build` to it. The `Test build` workflow builds both models from the head commit, as a release is built. After a reviewer of the `test-builds` environment approves the run, it publishes the build and comments the link on the pull request:

```
https://jetkvm.com/test-build/pr-<number>
```

That page installs the build over USB from a browser with Web Serial, and keeps the Mini's settings. The Mini needs **Menu > Advanced > USB Debugging: On** and a cable on its EXT port. The recovery page of the website puts the release back.

The workflow runs only for pull requests that the maintainer opened from a branch of this repository. To build a later commit, remove the label and add it again. A published build expires after 90 days.

## Recovering a Mini

A Mini that won't boot or update can be written over its USB debugger:

```sh
node tools/combined_load/runner/build.mjs <name> .e2e-out/flash
tools/e2e/serial_flash.sh <name> .e2e-out/flash
```
