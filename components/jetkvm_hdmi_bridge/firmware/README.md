# LT7911EXS firmware

The LT7911EXS runs firmware of its own from a flash on the board. There is one image per input variant, selected by `CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_*`. Both send YUV422, by default on 2 CSI lanes with a non-continuous (burst) clock, and present a built-in EDID until the Mini loads its own. The images come as binaries; their source is not in this repository.

| Image | Input | State |
| --- | --- | --- |
| `lt7911exs_hdmi.bin` | HDMI (default) | verified with the driver at 1920x1080@30 |
| `lt7911exs_typec.bin` | USB-C, DisplayPort alt mode | verified with the driver at 1920x1080@30 |

With `CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_EMBED_FIRMWARE` (on by default), the selected image is built into the Mini's firmware. At start, on a board with an LT7911EXS, `lt7911exs_flash.c` reads the CRC stored in the last four bytes of the bridge's 64 KiB firmware slot and compares it with the CRC of this image. When they differ it erases the slot, programs the image and its CRC over I2C, reads the whole slot back, and resets the bridge. A slot that does not read back as written is erased and programmed again; the driver programs it at most three times. The Mini keeps a mark in its own storage from the start of a programming until the slot read back as written, and a start that finds the mark programs the slot whatever its CRC. After the third failure the slot is erased, in at most three tries, so that it does not keep the CRC of the image and the next start of the Mini programs it again, and the bridge is reported as failed. A slot that the programming did not get to, because the first erase did not start, keeps the image it has. A build therefore puts its own variant's image into any LT7911EXS it finds: use a build of the variant that the board has.

The same image with a continuous CSI clock does not work with the ESP32-P4: its D-PHY receiver needs to see the clock lane in the stop state when it starts.

## Host interface

The Mini reaches the bridge firmware through a few registers in bank E0 (`../lt7911exs_regs.h`). Registers at E0:B2 and up carry values from the host to the firmware only. The firmware answers in registers of its status block, which the host cannot write.

| Register | Writer | Content |
|---|---|---|
| E0:80..83 | firmware | CRC stored in the firmware slot, little endian, read from the flash at start; identifies the running image |
| E0:A7 | firmware | `0xA` in bits 7..4, interface version (2) in bits 3..0 |
| E0:9F | firmware | bits 3..0: result of the last command (0 ok, 1 unknown command, 2 bad argument, 3 nothing changed); bit 4: a source is connected to the input (USB-C: VBUS; HDMI: +5 V); bit 5: the input is withdrawn; bit 7: HDMI variant |
| E0:A8 | firmware | interrupt causes pending: bit 0 receiver state (E0:AE), bit 1 transmitter state (E0:AF), bit 2 status flags, bit 3 video on or off with the timing block, bit 4 audio, bit 5 HDR, bit 7 the firmware started |
| E0:B0 | host | output enable: 0 keeps the MIPI output off, with the transmitter configured and waiting (E0:AF = 6); not 0 starts it (E0:AF = 7). Zero after a reset of the chip |
| E0:B8 | host | transmitter configuration: data lanes in bits 2..0 (1, 2 or 4; 0 = 2), continuous clock in bit 7. Read when the transmitter is configured: at new video, or by command 5. Zero after a reset of the chip |
| E0:C0..CF | host | data window of the EDID write command |
| E0:B5 | host | command |
| E0:B7 | host | argument |
| E0:B6 | host | sequence number, written last; a value different from the one before starts the command |
| E0:A9 | firmware | sequence number of the command done, written after the result |

The firmware takes commands in its main loop, so an answer can take as long as one pass of it.

The firmware starts with its input withdrawn (E0:9F bit 5 set) and offers it only when the host sends the input offer command. The host loads its EDID first, so the source reads the right EDID the first time, as it does with a bridge whose HPD the host controls. Without a host the bridge shows nothing to the source.

| Command | Argument | Effect |
|---|---|---|
| 1, input offer | 0 or 1 | 0 withdraws the input from the source, which then sees no display; 1 offers it again. USB-C: the port stays attached and in DP alt mode, and the source is told hot-plug low or high in a USB-PD Attention message. HDMI: HPD low while withdrawn. The state holds until the next command |
| 2, interrupt clear | causes | clears those bits of E0:A8 |
| 3, EDID write | chunk 0..15 | copies the 16 bytes the host wrote to E0:C0..CF into the staged EDID at 16 x chunk |
| 4, EDID use | blocks 0..2 | puts the first 1 or 2 128-byte blocks of the staged EDID in place of the EDID in use, 0 the built-in one. Result 3 when that is the EDID in use already, 2 when a block checksum is wrong. The source reads the EDID when the input is offered again |
| 5, transmitter configure | - | stops the output and configures the transmitter again from E0:B8 |
| 6, input restart | - | USB-C only: presents Rp on CC for three seconds, which the source sees as an unplugged cable, then starts the port as at power-on. For a source that is attached but does not get to DP alt mode. Result 1 on the HDMI variant |

The firmware holds its host interrupt pin low while a cause is pending. The host reads the causes, clears them, and then reads the status they refer to; a change after the clear sets the cause again. The host can equally read E0:A8 at intervals: the causes do not depend on the pin.

Setting E0:EE to reach the other register banks stops the firmware for as long as it is set, so the host uses bank E0 only while the bridge runs and sets E0:EE for a flash update alone.
