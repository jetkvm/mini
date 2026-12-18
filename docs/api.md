# JetKVM Mini API

The JetKVM Mini has an HTTP API for your own code and for AI agents. A script can read the state of the Mini, take a screenshot, send keyboard and mouse input, mount disk images, and change settings.

| Endpoint | Use |
|---|---|
| `POST /api/rpc` | Call the methods of the web UI from your own code. |
| `GET /api/screenshot` | Get the screen of the connected computer as a JPEG image. |
| `POST /api/mcp` | Connect an AI agent through the Model Context Protocol (MCP). |

All endpoints use the same tokens, roles, and rules. The API is the API of the [JetKVM](https://github.com/jetkvm/kvm/blob/dev/API.md); [Differences from the JetKVM](#differences-from-the-jetkvm) lists what the Mini does in a different way.

## Before you begin

1. In the web UI, go to **Settings > Agents and API**.
1. Turn on **Allow agents and API access**.
1. Select **Create API token**, select a role, and give the token a name.
1. Copy the token. The Mini shows it one time only.

The examples use `jetkvm.local`. Use the address that the display of your Mini shows.

## Make a call

Send a JSON-RPC 2.0 request with `POST` to `/api/rpc`. Put the token in the `Authorization` header.

```sh
export JETKVM_TOKEN=jk_...
curl http://jetkvm.local/api/rpc \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -d '{"jsonrpc":"2.0","id":1,"method":"getDeviceID"}'
```

The response is a JSON-RPC 2.0 response:

```json
{ "jsonrpc": "2.0", "id": 1, "result": "0123456789ab" }
```

Methods with parameters take them by name in `params`:

```sh
curl http://jetkvm.local/api/rpc \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -d '{"jsonrpc":"2.0","id":2,"method":"mountWithHTTP","params":{"url":"https://example.com/disk.iso","mode":"CDROM"}}'
```

Send one request object for each call. Batch requests are not supported. A request body has a maximum of 64 KiB.

### Run a sequence of actions (`runActions`)

Use `runActions` over `POST /api/rpc` (Control role) to execute 1 to 32 input, wait, and screenshot steps in one call:

```sh
curl http://jetkvm.local/api/rpc \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -d '{"jsonrpc":"2.0","id":3,"method":"runActions","params":{"coordinate_space":"full","actions":[{"type":"click","x":100,"y":1050},{"type":"key_down","key":"alt"},{"type":"press_key","keys":"tab"},{"type":"key_up","key":"alt"},{"type":"wait_for_screen","mode":"stable","timeout_ms":3000}]}}'
```

Supported step types: `type_text`, `press_key`, `key_down`, `key_up` (omit `key` or pass `"all"` to release all held keys), `click`, `move_mouse`, `scroll`, `wait_ms` (0 to 30000 ms), `wait_for_screen`, and `screenshot`.

- `coordinate_space`: `"default"` (default screenshot pixels) or `"full"` (full source screen pixels, reaching all 1080 lines on 1080p). You can also pass both `image_width` and `image_height` (1 to 7680) to map coordinates from a custom-sized image across the full screen.
- `wait_for_screen` accepts an optional `on_timeout`: `"stop"` (default) or `"continue"`. With `"stop"`, a timeout records the step (`timed_out: true`), stops the batch, releases held keys and mouse buttons, and returns HTTP 504 with JSON-RPC error `-32006` and `stopped_at`, `completed`, `total`, and `results` in `error.data`. With `"continue"`, the step completes with `timed_out: true` and the batch keeps running.
- All steps, keys, UTF-8/layout characters, coordinates, and regions are validated upfront before step 1 runs.
- On exit—whether the batch completes, fails on a step, or aborts because a person takes control—the Mini releases all held keys and mouse buttons.
- If a person uses the keyboard/mouse or takes control during the batch, `runActions` stops immediately with HTTP 409 and error `-32005`, returning `stopped_at`, `completed`, `total`, and per-step `results` in `error.data`.
- `stopped_at` is the 1-based number of the step that did not complete (the first step is 1). Each `results[].step` uses that same number, and so do the error messages: a timeout on the 2nd of 3 steps says `step 2 of 3` and sets `stopped_at` to 2. `completed` is how many steps finished before the batch stopped.
- Over JSON-RPC, `runActions` returns screenshot metadata only (`width`, `height`, `screen_width`, `screen_height`, `bytes`, and wait fields) because a JSON-RPC reply is limited to 128 KiB. To get the JPEG image, use MCP `run_actions`. That image is the frame from the last `screenshot` step, at that step's size and quality, including when later steps run. A later `wait_for_screen` does not replace it. If the batch has no `screenshot` step, the image is the last `wait_for_screen` JPEG. Only one JPEG is kept.

### Keyboard reports (`keyboardReport`)

`keyboardReport` takes a `modifier` byte (`0` to `255`) and a `keys` array of `0` to `6` USB HID keycodes (`0` to `255`). Shorter arrays are zero-padded to 6 key slots; `{"modifier":0,"keys":[]}` releases all held keys and modifiers. Firmware 0.5.25 and earlier required `keys` to contain exactly 6 items (`[0,0,0,0,0,0]`).

## Take a screenshot

`GET /api/screenshot` returns the screen of the connected computer as a JPEG image. A browser does not have to be connected. The call needs the View role.

```sh
curl http://jetkvm.local/api/screenshot \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -o screen.jpg
```

The image is at most 1280 by 720 pixels and keeps the aspect ratio of the screen. A 1920 by 1080 screen gives an image of 1200 by 670 pixels. Pass `size=full` for full resolution up to 1920 by 1920 pixels; on a 1920 by 1080 screen this returns 1920 by 1080 pixels and preserves all 1080 lines. Pass `quality` from 1 to 100 to set the JPEG quality instead of the default (80, with a retry at 50 if the output exceeds the buffer). To read small text, get a part of the screen. A smaller part has more detail:

```sh
curl "http://jetkvm.local/api/screenshot?region=600,0,300,168" \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -o part.jpg
```

`region` is `x,y,width,height` in pixels of the default screenshot, also when combined with `size=full` (which raises the crop output limit to 1920 by 1920 pixels).

To wait before returning the screenshot, pass `wait=change` (return once the screen or `region` changes) or `wait=stable` (return once it stops changing for `stable_ms`):

```sh
curl "http://jetkvm.local/api/screenshot?wait=change&timeout_ms=10000&threshold=1" \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -o screen.jpg
```

- `wait`: `change` or `stable`. Leave out to take a screenshot immediately.
- `timeout_ms`: maximum wait time in milliseconds, from 0 to 30000 (default 5000).
- `stable_ms`: quiet time required for `wait=stable` in milliseconds, from 0 to 30000 (default 300).
- `threshold`: minimum percentage of 32×18 luma cells that must differ, from 0 to 100 (default 1; `0` checks the exact frame fingerprint).

On timeout, `GET /api/screenshot?wait=...` returns HTTP 200 with `Content-Type: application/json` and `{"changed":false,"timed_out":true}`.

The Mini runs one API call at a time, so a wait holds every other API call (including input) until it returns. Keep `timeout_ms` short. The baseline is taken when the call starts, so `wait=change` only sees a change that happens after that. To wait for the result of an action, use the `wait` option of the input tool or a `wait_for_screen` step in `run_actions` / `runActions`, not a separate call.

A 200 JPEG response includes `X-Screen-Width`, `X-Screen-Height`, `X-Image-Width`, and `X-Image-Height` headers with the source screen dimensions and the returned JPEG dimensions.

If video capture is off, the Mini starts it for the call. That first call can take some seconds. Capture stops 30 seconds after the last call.

While a person has the web UI open on a 1920 by 1080 screen, each screenshot of the whole screen removes approximately one frame from the video of that person. A screenshot of a small region removes none. Each MCP tool that returns a screenshot removes two frames or more.

The call returns status 503 when the computer sends no picture, for example when it is off or asleep, while the Mini installs an update, and at the moment a person connects to the web UI.

While OS Services sends the video, the screenshot comes from OS Services, and the call can take some seconds. OS Services screenshots remain capped at 1280 by 720 pixels. OS Services 0.4.7 and later can send screenshots. An earlier release of OS Services also gives status 503. To get screenshots in that case, turn off **Video** in the OS Services settings.

## Connect an AI agent

`/api/mcp` is an MCP server with the Streamable HTTP transport. An agent can see the screen and operate the connected computer with it.

1. In the web UI, go to **Settings > Agents and API**.
1. Select **Connect an agent**, select the client and a role, and give the token a name.
1. Run the command that the page shows. For Claude Code, the command is:

   ```sh
   claude mcp add --transport http jetkvm http://jetkvm.local/api/mcp \
     --header "Authorization: Bearer jk_..."
   ```

The role of the token sets the tools that the agent gets.

| Tool | Role | The agent can |
|---|---|---|
| `screenshot` | View | See the screen. |
| `wait_for_screen` | View | Wait for the screen (or a region) to change or stabilize, then see the screen. |
| `zoom` | View | See a part of the screen in more detail, to read small text. |
| `click` | Control | Click, double-click, or right-click at a point. |
| `move_mouse` | Control | Move the pointer to a point. |
| `drag` | Control | Drag from one point to a second point. |
| `scroll` | Control | Turn the mouse wheel at a point. A computer with natural scrolling, which is the default on macOS, moves the content the opposite way. |
| `type_text` | Control | Type text. |
| `paste_text` | Control | Paste text through the clipboard. Needs OS Services. |
| `copy_text` | Control | Get the clipboard text as exact characters. Needs OS Services. |
| `press_key` | Control | Press a key or a key combination, for example `ctrl+c`. |
| `run_actions` | Control | Run a batch of up to 32 input, key hold/release, wait, and screenshot steps in one call. |
| `power` | Control | Wake the computer from sleep through USB. |
| `mount_image` | Control | Connect a disk image from a URL as a virtual USB drive. |
| `unmount_image` | Control | Remove the virtual USB drive. |
| `terminal` | Control | Run commands in a shell on the computer, as text. Needs OS Services. |
| `list_methods` | Admin | List the methods of `/api/rpc`. |
| `call_method` | Admin | Call a method of `/api/rpc`. |

- All coordinates are pixels in the default screenshot from `screenshot`. `screenshot` accepts optional `size` (`"full"` for up to 1920 by 1920 pixels) and `quality` (integer 1 to 100); when `size: "full"` returns a larger image, that image is for reading only—`click`, `move_mouse`, `drag`, `scroll`, and `zoom` still take pixels of the default screenshot, so multiply `x` by `default width / image width` and `y` by `default height / image height` (printed by the tool) before using a point from it.
- `wait_for_screen` accepts optional `mode` (`"change"` or `"stable"`, default `"change"`), `timeout_ms` (0 to 30000, default 5000), `stable_ms` (0 to 30000, default 300), `threshold` (0 to 100, default 1), `region` (`"x,y,width,height"` in default screenshot pixels), `size` (`"full"`), and `quality` (1 to 100). On timeout it returns `{"changed":false,"timed_out":true}` without an image. Because the Mini runs one API call at a time, `wait_for_screen` holds every other API call (including input) until it returns—keep `timeout_ms` short. Its baseline is taken when the call starts, so `mode: "change"` only sees changes after that; to wait for the result of an action, use the `wait` option of the input tool or a `wait_for_screen` step in `run_actions` / `runActions`, not a separate `wait_for_screen` call.
- `click`, `move_mouse`, `drag`, and `scroll` need the absolute mouse. When it is off in **Settings > Hardware**, they return an error.
- Each tool that changes the screen returns a new screenshot by default, waiting until the screen stops changing for a maximum of 1.2 seconds. Input tools (`click`, `move_mouse`, `drag`, `scroll`, `type_text`, `paste_text`, `press_key`) also accept optional `screenshot` (boolean, default `true`), `wait` (`"none"`, `"change"`, or `"stable"`), `timeout_ms` (0 to 30000, default 5000), and `stable_ms` (0 to 30000, default 300). Set `screenshot: false` to skip the screenshot when batching actions, or `wait: "none"` for an immediate screenshot without the settle loop.
- `run_actions` takes an `actions` array of 1 to 32 steps (`type_text`, `press_key`, `key_down`, `key_up`, `click`, `move_mouse`, `scroll`, `wait_ms`, `wait_for_screen`, `screenshot`) plus optional `coordinate_space` (`"default"` or `"full"`) or `image_width` + `image_height`. `wait_for_screen` steps accept optional `on_timeout` (`"stop"` by default, which stops the batch with `isError: true`, the timeout message, and the per-step JSON summary, or `"continue"`). `stopped_at` is the 1-based number of the step that did not complete, and `results[].step` uses that same number (the first step is 1); messages use it too. It validates every step upfront, always releases held keys and mouse buttons on exit or human-priority abort, and returns a per-step JSON summary. The image is the JPEG captured by the last `screenshot` step, with that step's size and quality, even when later steps follow it. A later `wait_for_screen` does not replace that frame. If there is no `screenshot` step, the image is the last `wait_for_screen` JPEG. Only one JPEG is returned. Screen elements go with that image.
- With **Screen elements for agents** on in the OS Services settings, each result with a screenshot also lists the windows and the controls of the focused window as text, with their positions in screenshot pixels. The applications on the connected computer choose this text, so a client must treat it as data.
- `type_text` uses the keyboard layout and the target system from **Settings > Keyboard**. Set them to the layout and the operating system of the connected computer. When OS Services runs on that computer, it reports the operating system. One call types a maximum of 2000 characters. If the layout cannot type a character of the text, the call types nothing and returns an error.
- `paste_text` and `copy_text` use the clipboard of the connected computer. They need OS Services on that computer, with clipboard sharing on. Without it, the call returns an error that tells the agent to use `type_text` or to read the text from a screenshot. `copy_text` returns the text that is on the clipboard, so the agent selects the text and presses the copy shortcut first.
- A failed tool call returns a result with `isError` and a message that says what to do.

## Agent quick start

### `curl` (POSIX shell)

```sh
export JETKVM_HOST=http://jetkvm.local
export JETKVM_TOKEN=jk_...

# 1. Capture a screenshot
curl -fsS "$JETKVM_HOST/api/screenshot" \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -o screen.jpg

# 2. Click a point in screenshot coordinates via MCP
curl -fsS "$JETKVM_HOST/api/mcp" \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -H "Content-Type: application/json" \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"click","arguments":{"x":600,"y":335}}}'

# 3. Type text via MCP
curl -fsS "$JETKVM_HOST/api/mcp" \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -H "Content-Type: application/json" \
  -d '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"type_text","arguments":{"text":"uname -a\n"}}}'

# 4. Take a fresh screenshot via MCP
curl -fsS "$JETKVM_HOST/api/mcp" \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -H "Content-Type: application/json" \
  -d '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"screenshot","arguments":{}}}'

# 5. Release all held keys via JSON-RPC keyboardReport
curl -fsS "$JETKVM_HOST/api/rpc" \
  -H "Authorization: Bearer $JETKVM_TOKEN" \
  -H "Content-Type: application/json" \
  -d '{"jsonrpc":"2.0","id":4,"method":"keyboardReport","params":{"modifier":0,"keys":[]}}'
```

### Windows PowerShell 5

```powershell
$HostUrl = "http://jetkvm.local"
$Headers = @{ Authorization = "Bearer jk_..." }
$JsonType = "application/json; charset=utf-8"

# 1. Capture a screenshot
Invoke-RestMethod -Uri "$HostUrl/api/screenshot" -Headers $Headers -OutFile screen.jpg

# 2. Click a point in screenshot coordinates via MCP
$clickBody = '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"click","arguments":{"x":600,"y":335}}}'
Invoke-RestMethod -Method Post -Uri "$HostUrl/api/mcp" -Headers $Headers -ContentType $JsonType -Body $clickBody

# 3. Type text via MCP
$typeBody = '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"type_text","arguments":{"text":"whoami\n"}}}'
Invoke-RestMethod -Method Post -Uri "$HostUrl/api/mcp" -Headers $Headers -ContentType $JsonType -Body $typeBody

# 4. Take a fresh screenshot via MCP
$shotBody = '{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"screenshot","arguments":{}}}'
Invoke-RestMethod -Method Post -Uri "$HostUrl/api/mcp" -Headers $Headers -ContentType $JsonType -Body $shotBody
```

## Roles

Each token has one role. A role includes the methods of the roles before it.

| Role | The token can |
|---|---|
| View | Read the state of the Mini and of the connected computer. |
| Control | Operate the connected computer: keyboard, mouse, wake, disk images, and the clipboard. |
| Admin | Change the settings of the Mini, update it, and reset it. |

A method that is not in the View or Control list needs the Admin role.

Some methods work only in the web UI. No token can call them through `/api/rpc` or `call_method`. Thus no token can create or revoke tokens, turn API access on, take or release control, or turn on USB debugging.

## Errors

A failed call has an `error` object with a `code` and a `message`. The message says what to do.

| HTTP status | Code | Cause |
|---|---|---|
| 400 | -32700 | The body is not one JSON-RPC request object, or it is larger than 64 KiB. |
| 400 | -32602 | A parameter of `/api/screenshot` is not valid. |
| 401 | -32001 | The token is missing, not valid, revoked, or expired. |
| 403 | -32002 | The role of the token does not include the method. |
| 403 | -32004 | API access is off. |
| 409 | -32005 | A person is using the keyboard or mouse, or has control of them. |
| 200 | -32601 | The method does not exist. |
| 200 | -32602 | A parameter of the method is not valid. |
| 200 | -32603 | The method failed. The cause is in `data`. |
| 503 | -32603 | No screenshot is available, or the Mini is busy with other API calls. The message gives the cause. |
| 504 | -32006 | A wait_for_screen step of runActions timed out and the batch stopped (on_timeout "stop"). `error.data` has the step results. |

## Rules

- **A person has priority.** After a person presses a key, clicks, or scrolls in the web UI, input methods return error -32005 for 5 seconds. Wait and send the call again. Other methods are not affected. Text that a token types and a keyboard macro that a token runs stop at that moment, and the call returns the error. A token gets the same error while a paste or a keyboard macro runs. A mouse move alone does not start the 5 seconds. It extends them while they run.
- **A person can take control.** A person selects **Take control** in the web UI. Then input methods and input tools return error -32005 until that person selects **Resume**. Input that is in progress stops. Screenshots and all other methods continue to work, so a token can see what the person does. Wait and send the call again. Control also ends when that person closes or reloads the web UI, or when a different browser connects.
- **Tokens can expire.** A token with an expiry date stops on that date. Create a new token in the web UI. The Mini gets the time from the network. Until it has the time, it refuses a token with an expiry date.
- **The name of the token is visible.** While a token sends input or takes a screenshot, the web UI shows a border around the screen, the name of the token, and its last action.
- **One call at a time.** The Mini runs the calls of all tokens one after the other. Two more calls can wait. A call that finds no place returns status 503.

## Security

- The Mini stores a hash of each token. It cannot show a token again.
- With `http://`, the token is sent as clear text. Use the API on a network that you trust, use `https://`, or use the Tailscale or WireGuard address of the Mini.
- Give each script its own token with the lowest role that works. Revoke a token when you stop using it.
- An Admin token can change the network settings, install an update, and reset the Mini to the factory state. Treat an Admin token as control of the Mini.
- `terminal` uses a shell on the connected computer. It needs OS Services on that computer, with the terminal on in **Settings > OS Services**. Without it, the call returns an error that tells the agent to use `screenshot`, `type_text`, and `press_key`.
  - A call sends its `input`, then returns the output that arrives until the output stops for 0.3 seconds, for a maximum of 5 seconds. A call without `input` returns new output only.
  - The Mini keeps the newest 16 KB of unread output, between calls and during a call. A call says when older output was dropped.
  - The Mini reads the output of the shell at about 160 KB per second. A command that prints faster waits.
  - All tokens use one shell session. The session closes after 10 minutes without a call, when its last token is revoked, and when API access is turned off. The Mini checks these conditions each second, for the token of the last call.
  - While a person has control, a call with `input` returns an error. A call without `input` still returns output.
  - The session is one of the four terminals that OS Services has at a time. While it is open, the web UI has three.
- With **Local network access** off, the API answers only through Tailscale or WireGuard.

## Stability

The methods are the methods of the web UI. They follow the firmware version, and a new version can change or remove a method. Read `getLocalVersion` if your code depends on a version.

## Differences from the JetKVM

- The Mini has no power control extension, no serial console extension, and no shell of its own. The MCP server has no `serial` and `shell` tools, and `power` has the `wake` action only. The JetKVM ATX/DC power and serial extension RPC methods are not present on the Mini and return `-32601` (`Method not found`): `getATXState`, `setATXPowerAction`, `getDCPowerState`, `setDCPowerState`, `setDCRestoreState`, `getActiveExtension`, `setActiveExtension`, `getSerialSettings`, and `setSerialSettings`.
- The Mini runs one API call at a time. While a `terminal` call waits for output, the other calls wait.
- The Mini limits the rate of the output that `terminal` reads. The JetKVM does not.
- `list_methods` gives the method names without their parameters.
- The Mini keeps a maximum of 16 tokens.
- A screenshot from the HDMI capture is the screen scaled by a whole number of eighths, so its size can be smaller than 1280 by 720 for a screen of that shape.
- A default screenshot from the HDMI capture can lack a maximum of 14 screen pixels at the right edge and at the bottom edge. For a 1920 by 1080 screen, the last 8 lines are absent at the default size; `size=full` preserves all 1080 lines.
- For a 1680 by 1050 screen, a screenshot from the HDMI capture returns status 503 while a person has the web UI open. Other screen sizes do not have this limit.
- A screenshot from OS Services can have a maximum of 1 MiB. A larger one returns status 503.
- `setUsbDebuggingState` works only in the web UI.
- The Mini refuses 1920 by 1080 at 60 Hz until `setForce1080p60Capture` is called with `{"enabled": true}`. It then sends 30 frames a second.

## Methods

The lists come from the method table of the firmware. To update them, run:

```sh
components/jetkvm_api/tests/test_api_reference.py --update
```

<!-- methods:start -->
### View

`getDeviceCapabilities`, `getDeviceID`, `getJigglerState`, `getKeyboardLayout`, `getKeyboardLedState`, `getKeyboardTargetSystem`, `getKeyDownState`, `getLocalVersion`, `getStorageDownloadState`, `getStorageSpace`, `getUsbEmulationState`, `getUSBState`, `getVideoState`, `getVirtualMediaState`, `listStorageFiles`, `ping`

### Control

`absMouseReport`, `cancelStorageDownload`, `checkMountUrl`, `getKeyboardMacros`, `getWakeOnLanDevices`, `guestClipboardGet`, `guestClipboardSet`, `keyboardReport`, `keypressReport`, `mountBuiltinInstaller`, `mountWithHTTP`, `mountWithStorage`, `relMouseReport`, `runActions`, `runKeyboardMacro`, `sendWOLMagicPacket`, `setJigglerState`, `startStorageDownload`, `unmountImage`, `wakeHost`, `wheelReport`

### Admin

`checkUpdateComponents`, `connectWifiNetwork`, `deleteStorageFile`, `deregisterDevice`, `downloadToStorage`, `factoryReset`, `formatStorage`, `getAudioConfig`, `getAutoUpdateState`, `getBacklightSettings`, `getCameraState`, `getCloudState`, `getDevChannelState`, `getDisplayRotation`, `getDisplaySchedule`, `getDisplayScheduleTimezones`, `getEDID`, `getEDIDPresets`, `getExtraHostnames`, `getForce1080p60Capture`, `getHostDisplayIdleMode`, `getJigglerConfig`, `getKeyboardLayoutData`, `getKeyboardLayouts`, `getLocalAuthSessionTimeout`, `getMacAddressSettings`, `getMicrophoneState`, `getMqttSettings`, `getMqttStatus`, `getNetworkSettings`, `getNetworkState`, `getOsServicesSettings`, `getPublicIPAddresses`, `getStorageState`, `getStreamQualityFactor`, `getSupportedVideoCodecs`, `getTailscaleConfig`, `getTailscaleControlURL`, `getTailscaleStatus`, `getTimezones`, `getTLSState`, `getUpdateApiUrl`, `getUpdateStatus`, `getUsbConfig`, `getUsbDebuggingState`, `getUsbDevices`, `getVideoCodecPreference`, `getVideoLogStatus`, `getVideoSleepMode`, `getWifiAccessPoint`, `getWifiSettings`, `getWireguardSettings`, `getWireguardStatus`, `guestFileDrop`, `guestUpdateStart`, `isUpdatePending`, `logoutTailscale`, `parseWireguardConfig`, `reboot`, `removeWifiNetwork`, `renewDHCPLease`, `saveWifiNetwork`, `scanWifiNetworks`, `setAudioConfig`, `setAutoUpdateState`, `setBacklightSettings`, `setCloudUrl`, `setDevChannelState`, `setDisplayRotation`, `setDisplaySchedule`, `setEDID`, `setExtraHostnames`, `setForce1080p60Capture`, `setHostDisplayIdleMode`, `setJigglerConfig`, `setKeyboardLayout`, `setKeyboardMacros`, `setKeyboardTargetSystem`, `setLocalAuthSessionTimeout`, `setMacAddressSettings`, `setMqttSettings`, `setNetworkSettings`, `setOsServicesSettings`, `setStreamQualityFactor`, `setTailscaleConfig`, `setTailscaleControlURL`, `setTLSState`, `setUpdateApiUrl`, `setUsbConfig`, `setUsbDevices`, `setUsbDeviceState`, `setUsbEmulationState`, `setVideoCodecPreference`, `setVideoSleepMode`, `setWakeOnLanDevices`, `setWifiAccessPoint`, `setWifiBand`, `setWireguardSettings`, `startStorageFileUpload`, `testMqttConnection`, `testTfCardOut`, `tryUpdate`, `tryUpdateComponents`

### Web UI only

`createApiToken`, `getApiAccess`, `getLocalAccess`, `revokeApiToken`, `setApiAccessEnabled`, `setLocalAccess`, `setPersonControl`, `setUsbDebuggingState`, `setVideoStreamPaused`, `startCloudAdoption`
<!-- methods:end -->
