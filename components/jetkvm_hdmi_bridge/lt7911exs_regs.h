/* LT7911EXS register map as used by lt7911exs.c.
 *
 * Registers are 8-bit; register 0xFF selects the bank. The names describe
 * what the bridge firmware does with each register and were checked on the
 * bench against a running bridge. */

#ifndef LT7911EXS_REGS_H
#define LT7911EXS_REGS_H

#define LT7911EXS_I2C_ADDR      0x41
/* Time from RESETN high until the firmware answers on I2C. */
#define LT_BOOT_MS              300

#define LT_REG_BANK             0xff

/* Bank E0: status block the firmware fills for the host. Readable at any
 * time. */
#define LT_BANK_STATUS          0xe0
/* Event flag, then pixel clock in kHz (3 bytes), then big-endian 16-bit
 * Htotal, Vtotal, Hactive, Vactive, Hfp, Hsync, Hbp, Vfp, Vsync, Vbp. */
#define LT_E0_INFO              0x84
#define LT_E0_INFO_LEN          24
/* CSI byte clock in kHz, 3 bytes big-endian; lane rate = 8 x byte clock. */
#define LT_E0_BYTE_CLOCK        0xa0
#define LT_E0_LANES             0xaa
#define LT_E0_RX_STATE          0xae
#define LT_E0_TX_STATE          0xaf
/* Host interface of the bridge firmware (firmware/README.md). The firmware
 * writes the identification, the status and the answers in registers of its
 * status block; the host writes the command, the argument and, last, a
 * sequence number that differs from the one before. */
/* LT_IF_ID in bits 7..4, interface version in bits 3..0. */
#define LT_E0_IF_ID             0xa7
#define LT_IF_ID_MASK           0xf0
#define LT_IF_ID                0xa0
/* The version this driver is written for. */
#define LT_IF_VERSION           2
/* Interrupt causes pending. The interrupt line is low while one is. */
#define LT_E0_INT               0xa8
#define LT_INT_RX_STATE         0x01
#define LT_INT_TX_STATE         0x02
#define LT_INT_STATUS           0x04
#define LT_INT_VIDEO            0x08
#define LT_INT_AUDIO            0x10
#define LT_INT_HDR              0x20
#define LT_INT_RESTART          0x80
#define LT_E0_CMD               0xb5
#define LT_E0_CMD_SEQ           0xb6
#define LT_E0_CMD_ARG           0xb7
/* Result of the last command in bits 3..0, status flags in bits 7..4. */
#define LT_E0_STATUS             0x9f
#define LT_STATUS_RESULT_MASK    0x0f
#define LT_RESULT_OK             0
#define LT_RESULT_UNCHANGED      3
#define LT_STATUS_SOURCE_PRESENT 0x10
#define LT_STATUS_INPUT_WITHDRAWN 0x20
#define LT_STATUS_INPUT_HDMI      0x80
#define LT_E0_ACK_SEQ           0xa9
/* Argument: 0 withdraws the input from the source, 1 offers it again. */
#define LT_CMD_INPUT_OFFER      0x01
#define LT_CMD_INPUT_RESTART    0x06
/* Argument: the interrupt causes to clear. */
#define LT_CMD_INT_CLEAR         0x02
/* Argument: chunk number; takes LT_EDID_CHUNK bytes from the data window. */
#define LT_CMD_EDID_WRITE        0x03
/* Argument: number of 128-byte EDID blocks to use, 0 for the built-in EDID.
 * Fails when a block checksum is wrong. */
#define LT_CMD_EDID_USE          0x04
/* Configures the transmitter again from LT_E0_TX_CONFIG, output off. */
#define LT_CMD_TX_CONFIGURE      0x05
/* Data window for LT_CMD_EDID_WRITE, written by the host. */
#define LT_E0_EDID_WINDOW        0xc0
#define LT_EDID_CHUNK            16
/* Transmitter configuration, written by the host: data lanes in bits 2..0
 * (0 = the default, 2), continuous clock in bit 7. Zero after a reset. */
#define LT_E0_TX_CONFIG          0xb8
#define LT_TX_CONFIG_CONTINUOUS_CLOCK 0x80
/* CRC stored in the firmware slot, 4 bytes little endian, as the firmware
 * read it from its flash at start. */
#define LT_E0_SLOT_CRC           0x80
/* 1 lets the host read and write the other banks, and stops the firmware
 * meanwhile. Used for the flash update only. */
#define LT_E0_HOST_ACCESS       0xee

/* Receiver state in E0:AE, USB-C variant (DP receiver). */
#define LT_DP_STATE_WAIT_PLUG   2
#define LT_DP_STATE_HPD         4
#define LT_DP_STATE_CDR         5
#define LT_DP_STATE_EQ          6
#define LT_DP_STATE_LINK_OK     8
#define LT_DP_STATE_READY       13
/* Receiver state in E0:AE, HDMI variant. */
#define LT_HDMI_STATE_WAIT_PLUG     2   /* waiting for the source's +5 V */
#define LT_HDMI_STATE_WAIT_CLOCK    3
#define LT_HDMI_STATE_CLOCK_STABLE  5
#define LT_HDMI_STATE_EQ            6
#define LT_HDMI_STATE_LINK_STABLE   8
#define LT_HDMI_STATE_READY         9
/* CSI transmitter state in E0:AF. */
#define LT_TX_STATE_PLL         4
/* Configured, output off: waiting for the host's output enable. */
#define LT_TX_STATE_WAIT_OUTPUT 6
#define LT_TX_STATE_RUN         7
/* Output enable, written by the host: 0 keeps the CSI output off, not 0
 * starts it. Zero after a reset of the bridge. */
#define LT_E0_OUTPUT_ENABLE     0xb0

#endif /* LT7911EXS_REGS_H */
