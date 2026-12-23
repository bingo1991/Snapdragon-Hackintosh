/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EUsb4Board.h: board-specific USB4 topology constants.
 *
 * ASUS Vivobook S 15 (S5507QAD): the two USB-C ports are SoC ports 0/1
 * (connector@0 -> PS8830 @ 0xB8C000, connector@1 -> PS8830 @ 0xB9C000).
 * The third X1E80100 USB4 port (0xA000000 / 0xB84000 / router 0x15500000)
 * is disabled in the ASUS DT and must never be touched.
 */
#pragma once

#include <stdint.h>
#include "../X1EMachineDefs.h"

namespace x1e_usb4 {

#if X1E_MACHINE_ASUS_VIVOBOOK_S15
static constexpr uint32_t kBoardPortMask = 0x3u;
#define X1E_USB4_BOARD_NAME "ASUS Vivobook S 15"
static constexpr uint32_t kBoardDeviceNameFirstWord = 0x41535553u; // "ASUS"
#else
static constexpr uint32_t kBoardPortMask = 0x7u;
#define X1E_USB4_BOARD_NAME "Yoga Slim 7x"
static constexpr uint32_t kBoardDeviceNameFirstWord = 0x596f6761u; // "Yoga"
#endif
static constexpr const char *kBoardDeviceName = X1E_USB4_BOARD_NAME;

} // namespace x1e_usb4
