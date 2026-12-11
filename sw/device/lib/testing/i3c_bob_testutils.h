// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0

#ifndef OPENTITAN_SW_DEVICE_LIB_TESTING_I3C_BOB_TESTUTILS_H_
#define OPENTITAN_SW_DEVICE_LIB_TESTING_I3C_BOB_TESTUTILS_H_

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sw/device/lib/base/status.h"
#include "sw/device/lib/dif/dif_gpio.h"
#include "sw/device/lib/dif/dif_i2c.h"
#include "sw/device/lib/dif/dif_pinmux.h"

/**
 * Control interface for the I2C Tester Firmware running on the BoB.
 *
 * The tester listens on I2C address 0x25 and exposes a 32-byte configuration
 * table. To run an operation the host configures the relevant fields, asserts
 * the run trigger (a GPIO wired to the tester's M1.14 / UART1_TXD pin), and
 * then writes the command to `run_command` at offset 0x00. Driving the trigger
 * low cancels the command and returns the tester to listening for commands.
 */

enum {
  /**
   * The tester's I2C address.
   */
  kI3cBobI2cAddr = 0x25u,
  /**
   * Size of the `test_payload` field, and so the largest transfer the tester
   * can be asked to perform.
   */
  kI3cBobPayloadBytes = 8u,
  /**
   * Default timeout applied to reads from the tester.
   */
  kI3cBobDefaultTimeoutUsec = 5000u,
  /**
   * The largest chip select the tester can apply.
   */
  kI3cBobMaxSpiCs = 7u,
};

/**
 * The tester's configuration table.
 *
 * The field order and sizes define the register offsets, so `offsetof()`
 * serves in place of a separate table of offsets. Every field is a byte, which
 * makes the packed struct a byte-for-byte image of the wire format with no
 * endianness or padding concerns.
 */
typedef struct __attribute__((packed)) i3c_bob_config {
  /**
   * Command to run. Written only by `i3c_bob_run_command()`, because writing
   * it starts execution.
   */
  uint8_t run_command;  // 0x00
  /**
   * Result of the last executed command; read-only.
   *
   * The firmware does not write this register yet, so its contents are not
   * meaningful.
   */
  uint8_t status;  // 0x01
  /**
   * SPI chip select to apply, 0..`kI3cBobMaxSpiCs`.
   */
  uint8_t spi_cs;  // 0x02
  struct {
    /**
     * Test mode to enter; see `i3c_bob_test_mode_t`.
     */
    uint8_t test_mode;  // 0x03
    /**
     * Test type. Parsed by the firmware but not acted upon.
     */
    uint8_t test_type;  // 0x04
    /**
     * I3C dynamic address assignment procedure. Parsed by the firmware but not
     * acted upon, so the tester does not currently issue SETDASA or ENTDAA.
     */
    uint8_t addr_assignment;  // 0x05
    /**
     * Transfer payload. In host mode this is the data written to the device
     * under test, and anything read back is placed here. In device mode it
     * supplies read data and receives written data.
     */
    uint8_t test_payload[kI3cBobPayloadBytes];  // 0x06
    /**
     * Target address, as `(address << 1) | rnw`. In host mode this addresses
     * the device under test; in device mode it is the tester's own static
     * address.
     */
    uint8_t test_addr;  // 0x0e
    /**
     * Transfer size for host reads. Parsed by the firmware but not acted upon.
     */
    uint8_t transfer_size;  // 0x0f
    /**
     * Push-pull clock for host mode. The firmware multiplies this by 10^5.
     */
    uint8_t push_pull_baud;  // 0x10
    /**
     * Open-drain clock for host mode. Parsed by the firmware but not acted
     * upon.
     */
    uint8_t open_drain_baud;  // 0x11
    /**
     * Number of times to repeat the test. Parsed but not acted upon.
     */
    uint8_t repeat;  // 0x12
  } test_cfg;
  /**
   * Reserved; left untouched by this library.
   */
  uint8_t reserved[13];  // 0x13
} i3c_bob_config_t;

static_assert(sizeof(i3c_bob_config_t) == 0x20,
              "Configuration table must match the tester's register map");

enum {
  /**
   * First offset covered by `i3c_bob_config_write()`.
   *
   * The bulk write spans `spi_cs` (0x02) through `repeat` (0x12). It starts
   * after `run_command`, because writing that offset starts execution, and
   * after `status`, which is read-only. The reserved region beyond `repeat` is
   * left alone.
   */
  kI3cBobWriteFirst = offsetof(i3c_bob_config_t, spi_cs),
  /**
   * Number of bytes covered by `i3c_bob_config_write()`.
   */
  kI3cBobWriteBytes = offsetof(i3c_bob_config_t, reserved) - kI3cBobWriteFirst,
};

/**
 * Commands the tester can be asked to run.
 */
typedef enum i3c_bob_command {
  kI3cBobCommandNone = 0x00,
  /**
   * Enter the test mode held in `test_mode`.
   */
  kI3cBobCommandEnterTest = 0x01,
  /**
   * Apply the chip select held in `spi_cs`.
   */
  kI3cBobCommandApplySpiCs = 0x02,
} i3c_bob_command_t;

/**
 * Test modes the tester can enter.
 */
typedef enum i3c_bob_test_mode {
  /**
   * Act as an I3C SDR host.
   */
  kI3cBobTestModeI3cHostSdr = 0x00,
  /**
   * Act as an I3C SDR device.
   */
  kI3cBobTestModeI3cDeviceSdr = 0x01,
  /**
   * Act as an I3C DDR host.
   */
  kI3cBobTestModeI3cHostDdr = 0x02,
  /**
   * Act as an I3C DDR device.
   */
  kI3cBobTestModeI3cDeviceDdr = 0x03,
  /**
   * Act as an I2C host. Accepted, but performs no action.
   */
  kI3cBobTestModeI2cHost = 0x04,
  /**
   * Act as an I2C device. Accepted, but performs no action.
   */
  kI3cBobTestModeI2cDevice = 0x05,
} i3c_bob_test_mode_t;

/**
 * Command results reported in the `status` field.
 */
typedef enum i3c_bob_status {
  kI3cBobStatusSuccess = 0x00,
  kI3cBobStatusFailed = 0x01,
  kI3cBobStatusCancelled = 0x02,
} i3c_bob_status_t;

/**
 * Context for the connection to one tester.
 */
typedef struct i3c_bob_ctx {
  /**
   * I2C host used as the control channel.
   */
  dif_i2c_t i2c;
  /**
   * GPIO block driving the run trigger.
   */
  dif_gpio_t gpio;
  /**
   * Pinmux, used to hand the shared pads back and forth.
   */
  dif_pinmux_t pinmux;
  /**
   * Address of the tester; `kI3cBobI2cAddr` unless overridden after init.
   */
  uint8_t i2c_addr;
  /**
   * Timeout applied to reads from the tester.
   */
  uint32_t timeout_usec;
  /**
   * Whether the control channel currently owns the shared pads.
   */
  bool attached;
  /**
   * Software shadow of the tester's configuration table.
   *
   * Callers mutate this directly and then push it with
   * `i3c_bob_config_write()`. Holding a shadow means changing one field does
   * not zero the others, since the write moves the whole settable range.
   */
  i3c_bob_config_t cfg;
} i3c_bob_ctx_t;

/**
 * Bring up the control channel to the tester.
 *
 * Initializes the pinmux, the I2C host (including bus speed) and the GPIO
 * driving the run trigger, leaves the trigger deasserted, zeroes the
 * configuration shadow to match the tester's power-on defaults, and attaches
 * the control channel to the shared pads.
 *
 * @param ctx Context to initialize.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_init(i3c_bob_ctx_t *ctx);

/**
 * Release the control channel.
 *
 * Deasserts the run trigger, disables the I2C host and detaches from the
 * shared pads.
 *
 * @param ctx Context for this tester.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_fin(i3c_bob_ctx_t *ctx);

/**
 * Give the shared pads to the I2C control channel.
 *
 * The pads carrying this control channel are shared with the I3C bus under
 * test, so the two cannot be driven at once.
 *
 * @param ctx Context for this tester.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_attach(i3c_bob_ctx_t *ctx);

/**
 * Release the shared pads so the I3C block can drive them.
 *
 * @param ctx Context for this tester.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_detach(i3c_bob_ctx_t *ctx);

/**
 * Push the configuration shadow to the tester in a single transaction.
 *
 * Writes offsets `spi_cs` (0x02) through `repeat` (0x12). `run_command` is
 * excluded because writing it starts execution; use `i3c_bob_run_command()`.
 *
 * @param ctx Context for this tester.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_config_write(i3c_bob_ctx_t *ctx, i3c_bob_config_t *cfg);

/**
 * Read back the tester's whole configuration table in a single transaction.
 *
 * @param ctx Context for this tester.
 * @param[out] out Receives the table. May be `&ctx->cfg` to refresh the
 *                 shadow, which also overwrites any uncommitted changes.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_config_read(i3c_bob_ctx_t *ctx, i3c_bob_config_t *out);

/**
 * Read the result of the last executed command.
 *
 * Returns the raw byte: the firmware does not write this register yet, so the
 * value is not yet meaningful. See `i3c_bob_status_t`.
 *
 * @param ctx Context for this tester.
 * @param[out] status Receives the status byte.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_status_get(i3c_bob_ctx_t *ctx, uint8_t *status);

/**
 * Drive the run trigger.
 *
 * @param ctx Context for this tester.
 * @param asserted Whether to drive the trigger high.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_trigger_set(i3c_bob_ctx_t *ctx, bool asserted);

/**
 * Cancel the command in progress, returning the tester to listening.
 *
 * @param ctx Context for this tester.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_cancel(i3c_bob_ctx_t *ctx);

/**
 * Start a command: assert the run trigger, then write `run_command`.
 *
 * The trigger is left asserted, because driving it low cancels the command.
 * Call `i3c_bob_cancel()` when the command should be abandoned.
 *
 * @param ctx Context for this tester.
 * @param cmd Command to run.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_run_command(i3c_bob_ctx_t *ctx, i3c_bob_command_t cmd);

/**
 * Apply a SPI chip select.
 *
 * @param ctx Context for this tester.
 * @param cs Chip select, 0..`kI3cBobMaxSpiCs`.
 * @return The result of the operation.
 */
OT_WARN_UNUSED_RESULT
status_t i3c_bob_spi_cs_select(i3c_bob_ctx_t *ctx, uint8_t cs);

/**
 * Set the push-pull clock used in host mode.
 *
 * Updates the shadow only; it reaches the tester on the next
 * `i3c_bob_config_write()`, so this can be combined with other changes into a
 * single transaction.
 *
 * @param ctx Context for this tester.
 * @param baud Clock rate in units of Hz.
 */
void i3c_bob_set_push_pull_baud(i3c_bob_ctx_t *ctx, uint32_t baud);

#endif  // OPENTITAN_SW_DEVICE_LIB_TESTING_I3C_BOB_TESTUTILS_H_
