#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host test for shared GICv3 SPI 133 IRQ mux (drivers/include/PianoUsbSpiMux.h).
set -euo pipefail
D=$(cd "$(dirname "$0")/../../.." && pwd)
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
"${CXX:-c++}" -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  "$D/drivers/ARMPlatformStandIn/tests/test_usb_spi_mux_host.cpp" -o "$T/test_usb_spi_mux_host"
"$T/test_usb_spi_mux_host" "$@"
