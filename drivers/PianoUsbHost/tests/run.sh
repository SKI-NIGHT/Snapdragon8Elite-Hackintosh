#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host tests for drivers/PianoUsbHost (ASan + UBSan) and store-free survey header guard.
set -euo pipefail
D=$(cd "$(dirname "$0")/../../.." && pwd)
P="$D/drivers/PianoUsbHost"
INC=(-I "$P" -I "$D/drivers/PianoDwc3" -I "$D/drivers/PianoPower" -I "$D/drivers/include")
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
for t in usbhost_host xhcihost_host smmu_identity_host ucsi_host role_vbus_host dram_stage1_host \
         dock_power_host nub_interrupt_host session_lifecycle_host test_usbhost_pind_qmp_host \
         test_xhci_peripherals_power_host; do
  "${CXX:-c++}" -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    "${INC[@]}" "$P/tests/$t.cpp" -o "$T/$t"
  "$T/$t" "$@"
done
if grep -nE '"str|volatile[^;]*\*[^;]*[^=!<>]=[^=]' "$P/UsbHostSurvey.h" "$P/UsbHostHw.h"; then
  echo "Error: the survey headers have a store" >&2
  exit 1
fi
