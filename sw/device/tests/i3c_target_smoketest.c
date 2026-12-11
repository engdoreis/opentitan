// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// I3C Target-mode smoke test.
//
// This test brings the I3C IP up as a single Virtual Target and waits for an
// external Active Controller to assign it a dynamic address with SETDASA.
// It then receives a 64-byte Private Write, adds 1 to every byte (with 8-bit
// wraparound), and presents the result for the Controller's Private Read.
//
// Only the Target end is implemented here; whatever drives SETDASA and the
// two transfers is external to this test.

#include <string.h>

#include "sw/device/lib/runtime/log.h"
#include "sw/device/lib/testing/i3c_testutils.h"
#include "sw/device/lib/testing/pinmux_testutils.h"
#include "sw/device/lib/testing/test_framework/check.h"
#include "sw/device/lib/testing/test_framework/ottf_main.h"

#define MODULE_ID MAKE_MODULE_ID('i', '3', 't')

static const dt_i3c_t kTargDt = 0;
static const unsigned kVirtTarget = 0u;
static const uint8_t kStaticAddr = 0x1bu;  // matches i3c_loopback_test

enum {
  kXferBytes = 64u,
  kXferWords = kXferBytes / 4u,
  kDynAddrTimeoutUsec = 10 * 1000 * 1000,
  kDrainTimeoutUsec = 10 * 1000 * 1000,
};

static dif_pinmux_t pinmux;
static i3c_testutils_ctx_t ctx;
static union {
  uint32_t w[kXferWords];
  uint8_t b[kXferBytes];
} data;

OTTF_DEFINE_TEST_CONFIG();

bool test_main(void) {
  LOG_INFO("Running i3c_target_smoketest");

  switch (kDeviceType) {
    case kDeviceSimDV:
      OT_FALLTHROUGH_INTENDED;
    case kDeviceFpgaCw340:
      break;
    default:
      LOG_FATAL("Supported platforms: DV and CW340");
      return false;
  }

  // Connect this I3C instance's pins via the pinmux.
  CHECK_DIF_OK(dif_pinmux_init(
      mmio_region_from_addr(TOP_EARLGREY_PINMUX_BASE_ADDR), &pinmux));
  pinmux_testutils_init(&pinmux);

  dt_instance_id_t inst_id = dt_i3c_instance_id(kTargDt);
  dt_i3c_t i3c_dt = dt_i3c_from_instance_id(inst_id);

  dt_periph_io_t sda_pu_periph_io =
      dt_i3c_periph_io(i3c_dt, kDtI3cPeriphIoCtrlSdaPu);
  dt_periph_io_t sda_periph_io = dt_i3c_periph_io(i3c_dt, kDtI3cPeriphIoSda);
  dt_periph_io_t scl_periph_io = dt_i3c_periph_io(i3c_dt, kDtI3cPeriphIoScl);

  // Instance 0 is on IOB11 (SCL) and IOB12 (SDA).
  dt_pad_t sda_pu_pad = kDtPadIob8;
  dt_pad_t scl_pad = kDtPadIob11;
  dt_pad_t sda_pad = kDtPadIob12;

  CHECK_STATUS_OK(pinmux_testutils_connect(&pinmux, scl_periph_io,
                                           kDtPeriphIoDirInout, scl_pad));
  CHECK_STATUS_OK(pinmux_testutils_connect(&pinmux, sda_periph_io,
                                           kDtPeriphIoDirInout, sda_pad));
  CHECK_STATUS_OK(pinmux_testutils_connect(&pinmux, sda_pu_periph_io,
                                           kDtPeriphIoDirOut, sda_pu_pad));

  dif_pinmux_pad_attr_t sda_pad_attrs;
  CHECK_DIF_OK(dif_pinmux_pad_get_attrs_dt(&pinmux, sda_pad, &sda_pad_attrs));
  sda_pad_attrs.drive_strength = 1u;  // `strong` drive strength.
  CHECK_DIF_OK(dif_pinmux_pad_write_attrs_dt(&pinmux, sda_pad, sda_pad_attrs,
                                             &sda_pad_attrs));

  // Ensure that Open Drain support is disabled for all pins; remove
  // kDifPinmuxPadAttrOpenDrain.
  pinmux_pad_attributes_t pad_attrs[2];
  pad_attrs[0].pad = scl_pad;
  pad_attrs[0].flags = 0u;
  pad_attrs[1].pad = sda_pad;
  pad_attrs[1].flags = 0u;
  pinmux_testutils_configure_pads(&pinmux, pad_attrs, 2u);

  // Bring up as Target: static address valid, dynamic address invalid so
  // SETDASA is accepted.
  ctx.targ_cfg[kVirtTarget].static_addr_valid = true;
  ctx.targ_cfg[kVirtTarget].static_addr = kStaticAddr;
  ctx.targ_cfg[kVirtTarget].dynamic_addr_valid = false;  // await SETDASA
  CHECK_STATUS_OK(i3c_testutils_init(&ctx, kTargDt, kI3CCtrlMode_Disabled,
                                     1u << kVirtTarget, /*use_intr=*/false));

  // Wait for the host to assign a dynamic address via SETDASA.
  uint8_t dyn_addr;
  CHECK_STATUS_OK(i3c_testutils_target_dyn_addr_wait(
      &ctx, kVirtTarget, &dyn_addr, kDynAddrTimeoutUsec));
  LOG_INFO("Dynamic address assigned: 0x%02x", dyn_addr);

  // Receive the 64-byte Private Write.
  dif_i3c_tti_rx_desc_t rx_desc;
  i3c_testutils_privw_flags_t rx_flags;
  do {
    CHECK_STATUS_OK(i3c_testutils_private_write_collect(&ctx, &rx_desc, data.w,
                                                        kXferWords, &rx_flags));
  } while (!(rx_flags & kI3CTestUtilsPrivWFlags_Collected));

  CHECK(rx_desc.data_length == kXferBytes, "Unexpected Rx length: %u",
        rx_desc.data_length);
  CHECK(rx_desc.address == dyn_addr, "Unexpected Rx address: 0x%02x",
        rx_desc.address);
  CHECK(rx_desc.status == 0u, "Unexpected Rx status: %u", rx_desc.status);
  CHECK((rx_desc.targets & (1u << kVirtTarget)) != 0u,
        "Unexpected Rx targets: 0x%x", rx_desc.targets);

  // Transform: add 1 to every byte, with 8-bit wraparound. The increment is
  // applied byte-wise, so it is independent of which wire byte lands in
  // which lane of a DWORD.
  for (size_t i = 0u; i < kXferBytes; ++i) {
    data.b[i] = (uint8_t)(data.b[i] + 1u);
  }

  // Arm the Private Read. Zeroing the descriptor sets `notify = 0`, which is
  // what makes it a Private Read rather than a Pending Read Notification.
  dif_i3c_tti_tx_desc_t tx_desc;
  memset(&tx_desc, 0u, sizeof(tx_desc));
  tx_desc.tx.wroc = 1u;
  tx_desc.tx.tid = 0x1u;
  tx_desc.tx.data_length = kXferBytes;

  dif_i3c_tti_tx_levels_t tx_levels_before;
  CHECK_DIF_OK(
      dif_i3c_targ_tx_levels_read(&ctx.i3c, kVirtTarget, &tx_levels_before));

  CHECK_STATUS_OK(
      i3c_testutils_private_read_setup(&ctx, kVirtTarget, &tx_desc, data.w));

  // Wait for the host to drain the Private Read.
  ibex_timeout_t drain_timeout = ibex_timeout_init(kDrainTimeoutUsec);
  dif_i3c_tti_tx_levels_t tx_levels;
  do {
    CHECK_DIF_OK(
        dif_i3c_targ_tx_levels_read(&ctx.i3c, kVirtTarget, &tx_levels));
    if (tx_levels.tx_desc_free == tx_levels_before.tx_desc_free) {
      break;
    }
    CHECK(!ibex_timeout_check(&drain_timeout),
          "Timed out waiting for the host to drain the Private Read");
  } while (true);

  uint32_t suspended;
  CHECK_DIF_OK(dif_i3c_targ_suspended_get(&ctx.i3c, &suspended));
  CHECK((suspended & (1u << kVirtTarget)) == 0u,
        "Target %u reported a transmit error (SUSPENDED)", kVirtTarget);

  CHECK_STATUS_OK(i3c_testutils_fin(&ctx));

  return true;
}
