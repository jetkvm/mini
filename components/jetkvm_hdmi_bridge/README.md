# TC358743 bridge hardware contract

This component drives the HDMI-to-CSI-2 bridge (reset, I²C, PLL, CSI, EDID, HPD) for `jetkvm_video`: a TC358743, or on boards that carry one, an LT7911EXS (see below). Wiring below is from the Ethernet board netlist.

| TC358743 pin | ESP32-P4 pin | Pull-up |
| --- | --- | --- |
| G4 `I2C_SDA` | GPIO2 | 10 kΩ to `ESP_3V3` |
| H4 `I2C_SCL` | GPIO5 | 10 kΩ to `ESP_3V3` |
| G5 `RESETN` | GPIO32 | 10 kΩ to `ESP_3V3` |
| B3 `INT` | GPIO33 | none |

The I²C address is `0x0f` at 100 kHz. If it does not acknowledge, the driver scans the bus and logs what it finds.

The 27 MHz oscillator X4 drives `REFCLK` and is powered from the same net as P4 `VDD_O3` and `VDD_MIPI_DPHY`. Firmware enables P4 LDO channel 3 at 2.5 V, lets the oscillator settle, and then holds `RESETN` low for 20 ms. 2.5 V suits both the oscillator (1.8–3.3 V) and the D-PHY. The bridge's own rails are separate.

Each HDMI pair runs from the connector through its own common-mode filter (L8 to L11) to the bridge, with no mux.

`tc_get_detected_timings()` reads all timing registers in one I²C transaction and rejects sizes outside 640x480 to 1920x1080 or with totals below the active size. This keeps an unstable input from sizing capture buffers.

# Which bridge a board carries

A board carries a TC358743 or an LT7911EXS on the same ESP32-P4 pins. The driver tells them apart at start by the I²C address that answers: `0x0f` is the TC358743, `0x41` the LT7911EXS. `tc_hw_reset()` looks for the LT7911EXS first and does not reset one that answers. When nothing answers at `0x41`, it resets the bridge as the TC358743 needs it, looks at `0x0f`, and then at `0x41` again after 300 ms, which is the time an LT7911EXS takes to load its firmware after power-on. Until one address has answered, the bridge is driven as a TC358743 and the next reset looks again.

The `tc_*` entry points serve both bridges: each one hands over to the LT7911EXS driver when that bridge was found. `jetkvm_video` has one capture candidate for the LT7911EXS (`lt7911exs_yuv_2lane`) and uses the others only with the TC358743.

# LT7911EXS bridge

The LT7911EXS runs its own firmware (`firmware/README.md`). `lt7911exs.c` implements the bridge API on top of that firmware's host interface:

| Bridge API | LT7911EXS |
| --- | --- |
| `tc_program_edid()` | loads the EDID into the firmware. When it differs from the one in use, the input is withdrawn from the source for `TC_HPD_LOW_MIN_MS` and offered again; an EDID the firmware has already (the Mini restarted, the bridge did not) leaves the source alone, unless the input is still withdrawn after an offer that failed: it is then offered. The bridge firmware starts with its input withdrawn, so after a start of the bridge the driver loads the EDID and then offers the input for the first time: the source sees the display once, with the Mini's EDID, as with the TC358743's HPD |
| `tc_set_hpd_output()` | withdraws the input from the source and offers it again, through the firmware's input offer command. An offer that the firmware does not take is an error, and the caller offers again. Before an offer the driver reads the firmware's events, so that a firmware that restarted gets the EDID first |
| `tc_initial_setup()` | loads the EDID and offers the input. When the EDID does not load, the input is offered with the firmware's built-in EDID and the call returns the error, so the caller sets the bridge up again |
| `tc_set_csi()` | lane count and clock mode of the capture candidate; the firmware configures its transmitter again when they change |
| `tc_enable_stream()` | starts and stops the CSI output |
| `tc_setup_lost()` | never reports a lost setup: the firmware reports its own restart as an interrupt cause, and the driver then loads the EDID and offers the input again. When that fails, each later `tc_take_events()` tries again. The call itself handles a restart that it finds, because the capture task does not read the events in each of its states. An input that the caller withdrew stays withdrawn |
| `tc_take_events()`, `tc_wait_event()` | read and clear the firmware's interrupt causes, and wait for one. While causes cannot be cleared, or the interrupt line is low without a cause, only a new cause ends the wait, and the driver looks for one every 200 ms |
| `tc_set_pll()`, `tc_set_fifo_level()`, `tc_set_*_output()`, `tc_reset_phy()`, `tc_write_reg()` | nothing: the firmware derives rate, timing and format from the input |

The bridge uses the TC358743's pins: SDA GPIO2, SCL GPIO5 (100 kHz), `RESETN` GPIO32 (active low), `INT` GPIO33, and P4 LDO channel 3 at 2.5 V for its crystal. The driver keeps `RESETN` high across a restart of the Mini and resets the bridge only when it does not answer, because a reset drops the source's link.

| File | Content |
| --- | --- |
| `lt7911exs.c` | bridge API, status and timing readback, the firmware's host commands, automatic restart of the input for a source that stopped sending |
| `lt7911exs_hdmi.c` | input handling of the HDMI variant, which is the default |
| `lt7911exs_typec.c` | input handling of the USB-C (DisplayPort alt mode) variant (`sdkconfig.lt7911exs-typec.defaults`) |
| `lt7911exs_flash.c` | keeps the bridge's firmware at the built-in image (`firmware/`) |
| `lt7911exs_regs.h` | registers the driver uses |

To build for a board with the USB-C input, add its defaults file after `sdkconfig.defaults`. The build needs its own `sdkconfig`, because the defaults do not change a configuration that exists:

```sh
idf.py -B build-lt7911exs-typec -DSDKCONFIG=build-lt7911exs-typec/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.lt7911exs-typec.defaults" build
```

While the bridge runs, the driver reads and writes bank E0 only. Opening the other register banks to the host (E0:EE) stops the bridge firmware for that time, and a source that gets no answer from it can give up on the port until it is restarted; the driver does that for a firmware update alone, and tells which image runs from the slot CRC the firmware publishes.

The firmware keeps the causes of status changes pending in a register (receiver state, transmitter state, status flags, video, audio, HDR, firmware start) and holds its interrupt pin low while there are any. `CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INT` (on by default) makes the driver act on the line; the video task then looks at the signal at once when there was a change. The driver also reads the cause register at least every 200 ms, so a board that does not route the pin to GPIO33 works with the option off and only reacts up to 200 ms later.

The bridge reports its receiver state (E0:AE; video ready is 9 with the HDMI input and 13 with USB-C), CSI transmitter state (E0:AF, 7 = running), the detected timings (E0:84..) and its CSI byte clock (E0:A0.., lane rate = 8 x byte clock). `jetkvm_video` sets the P4 CSI receiver to that lane rate. The CSI clock must be non-continuous: the P4 D-PHY has to see the clock lane in the stop state when it starts. For the same reason the bridge keeps its CSI output off, configured and waiting (E0:AF = 6), until `tc_enable_stream()` enables it after the P4 receiver has started.
