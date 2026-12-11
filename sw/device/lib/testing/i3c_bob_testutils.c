// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0

#include "sw/device/lib/testing/i3c_bob_testutils.h"

#include "sw/device/lib/base/memory.h"
#include "sw/device/lib/testing/i2c_testutils.h"
#include "sw/device/lib/testing/pinmux_testutils.h"
#include "sw/device/lib/testing/test_framework/check.h"

/**
 * Board wiring.
 *
 * The tester hangs off the BoB's I2C bus, which the board brings out on
 * IOB11 (SCL) and IOB12 (SDA) -- the same pads the I3C block uses, hence
 * `i3c_bob_attach()` / `i3c_bob_detach()`.
 *
 * NOTE: `kI3cBobTriggerPad` is presently the same pad as the control channel's
 * SCL. The tester expects the trigger to be high while `run_command` is
 * written over I2C, which a single pad cannot do. The pad and pin are isolated
 * here so that correcting the wiring is a one-line change; on Earlgrey the
 * pinmux is sparse, so the pin and pad must be a matching pair from
 * `kPinmuxTestutilsGpioPads`.
 */
enum {
  kI3cBobI2cDt = 1,        // I2C1, on IOB11/IOB12.
  kI3cBobI2cIdx = 1u,      // Instance index, as taken by `i2c_testutils_*`.
  kI3cBobTriggerGpio = 1,  // gpio1 ...
  kI3cBobTriggerPin = 0,   // ... pin 0, which reaches IOB11.
  kI3cBobTriggerPad = kDtPadIob11,
  // Bus timing. These are the values the other BoB tests use.
  kI3cBobSdaRiseNanos = 400u,
  kI3cBobSdaFallNanos = 110u,
};

/**
 * Write to the tester's configuration table.
 *
 * Emits the frame documented by the firmware:
 *   [start, addr, offset, data-0, .., data-n, stop]
 */
static status_t reg_write(i3c_bob_ctx_t *ctx, size_t offset,
                          const uint8_t *data, size_t len) {
  TRY_CHECK(len > 0u && offset + len <= sizeof(i3c_bob_config_t));
  // One byte of offset plus the largest span this library ever writes.
  uint8_t buf[1u + sizeof(i3c_bob_config_t)];
  buf[0] = (uint8_t)offset;
  memcpy(&buf[1], data, len);
  return i2c_testutils_write(&ctx->i2c, ctx->i2c_addr, len + 1u, buf,
                             /*skip_stop=*/false);
}

/**
 * Read from the tester's configuration table.
 *
 * The firmware documents only the write frame, so this assumes the
 * conventional register read: write the offset, repeated start, then read.
 */
static status_t reg_read(i3c_bob_ctx_t *ctx, size_t offset, uint8_t *data,
                         size_t len) {
  TRY_CHECK(len > 0u && offset + len <= sizeof(i3c_bob_config_t));
  uint8_t off = (uint8_t)offset;
  TRY(i2c_testutils_write(&ctx->i2c, ctx->i2c_addr, 1u, &off,
                          /*skip_stop=*/true));
  return i2c_testutils_read(&ctx->i2c, ctx->i2c_addr, len, data,
                            ctx->timeout_usec);
}

status_t i3c_bob_init(i3c_bob_ctx_t *ctx) {
  TRY_CHECK(ctx != NULL);
  memset(ctx, 0, sizeof(*ctx));
  ctx->i2c_addr = kI3cBobI2cAddr;
  ctx->timeout_usec = kI3cBobDefaultTimeoutUsec;

  TRY(dif_pinmux_init_from_dt(kDtPinmuxFirst, &ctx->pinmux));

  // Control channel.
  TRY(dif_i2c_init_from_dt((dt_i2c_t)kI3cBobI2cDt, &ctx->i2c));
  TRY(i2c_testutils_set_speed(&ctx->i2c, kDifI2cSpeedStandard,
                              kI3cBobSdaRiseNanos, kI3cBobSdaFallNanos));
  TRY(dif_i2c_host_set_enabled(&ctx->i2c, kDifToggleEnabled));

  // Run trigger. Drive the value before enabling the output so the pad never
  // glitches high.
  TRY(dif_gpio_init_from_dt((dt_gpio_t)kI3cBobTriggerGpio, &ctx->gpio));
  TRY(pinmux_testutils_connect(
      &ctx->pinmux,
      dt_gpio_periph_io(
          (dt_gpio_t)kI3cBobTriggerGpio,
          (dt_gpio_periph_io_t)(kDtGpioPeriphIoGpio0 + kI3cBobTriggerPin)),
      kDtPeriphIoDirOut, (dt_pad_t)kI3cBobTriggerPad));
  TRY(dif_gpio_write(&ctx->gpio, kI3cBobTriggerPin, false));
  TRY(dif_gpio_output_set_enabled(&ctx->gpio, kI3cBobTriggerPin,
                                  kDifToggleEnabled));

  // The shadow is already zeroed, which matches the table's documented
  // power-on defaults, so it starts coherent without a read back.
  return i3c_bob_attach(ctx);
}

status_t i3c_bob_fin(i3c_bob_ctx_t *ctx) {
  TRY_CHECK(ctx != NULL);
  TRY(i3c_bob_trigger_set(ctx, false));
  TRY(dif_i2c_host_set_enabled(&ctx->i2c, kDifToggleDisabled));
  return i3c_bob_detach(ctx);
}

status_t i3c_bob_attach(i3c_bob_ctx_t *ctx) {
  TRY_CHECK(ctx != NULL);
  TRY(i2c_testutils_select_pinmux(&ctx->pinmux, kI3cBobI2cIdx,
                                  I2cPinmuxPlatformIdCw340));
  ctx->attached = true;
  return OK_STATUS();
}

status_t i3c_bob_detach(i3c_bob_ctx_t *ctx) {
  TRY_CHECK(ctx != NULL);
  TRY(i2c_testutils_detach_pinmux(&ctx->pinmux, kI3cBobI2cIdx));
  ctx->attached = false;
  return OK_STATUS();
}

status_t i3c_bob_config_write(i3c_bob_ctx_t *ctx, i3c_bob_config_t *cfg) {
  TRY_CHECK(ctx != NULL);
  if (cfg != NULL) {
    memcpy(&ctx->cfg.test_cfg, &cfg->test_cfg, sizeof(cfg->test_cfg));
  }
  return reg_write(ctx, kI3cBobWriteFirst, &ctx->cfg.spi_cs, kI3cBobWriteBytes);
}

status_t i3c_bob_config_read(i3c_bob_ctx_t *ctx, i3c_bob_config_t *out) {
  TRY_CHECK(ctx != NULL && out != NULL);
  return reg_read(ctx, 0u, (uint8_t *)out, sizeof(*out));
}

status_t i3c_bob_status_get(i3c_bob_ctx_t *ctx, uint8_t *status) {
  TRY_CHECK(ctx != NULL && status != NULL);
  return reg_read(ctx, offsetof(i3c_bob_config_t, status), status,
                  sizeof(*status));
}

status_t i3c_bob_trigger_set(i3c_bob_ctx_t *ctx, bool asserted) {
  TRY_CHECK(ctx != NULL);
  TRY(dif_gpio_write(&ctx->gpio, kI3cBobTriggerPin, asserted));
  return OK_STATUS();
}

status_t i3c_bob_cancel(i3c_bob_ctx_t *ctx) {
  return i3c_bob_trigger_set(ctx, false);
}

status_t i3c_bob_run_command(i3c_bob_ctx_t *ctx, i3c_bob_command_t cmd) {
  TRY_CHECK(ctx != NULL);
  // The trigger must be high before the command is written, and stays high:
  // driving it low is what cancels the command.
  TRY(i3c_bob_trigger_set(ctx, true));
  uint8_t value = (uint8_t)cmd;
  return reg_write(ctx, offsetof(i3c_bob_config_t, run_command), &value,
                   sizeof(value));
}

status_t i3c_bob_spi_cs_select(i3c_bob_ctx_t *ctx, uint8_t cs) {
  TRY_CHECK(ctx != NULL);
  TRY_CHECK(cs <= kI3cBobMaxSpiCs, "Invalid chip select: %u", cs);
  ctx->cfg.spi_cs = cs;
  TRY(i3c_bob_config_write(ctx, NULL));
  return i3c_bob_run_command(ctx, kI3cBobCommandApplySpiCs);
}

void i3c_bob_set_push_pull_baud(i3c_bob_ctx_t *ctx, uint32_t baud) {
  ctx->cfg.test_cfg.push_pull_baud = (uint8_t)(baud / 10000);
}
