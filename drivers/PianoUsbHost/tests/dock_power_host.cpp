// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cstdio>
#include "PortRole.h"
#include "XhciPeripheralPower.h"

int main()
{
  using namespace pianousbhost;
  PortView v{};
  v.known = true;
  v.connected = true;
  v.role.role = Role::host;

  // 2-arg hostGate allows both OTG source (vbus=1) and self-powered PD dock (vbus=0).
  v.vbus = 1;
  if (!hostGate(true, v) || !hostGate(true, v, false)) return 1;
  v.vbus = 0;
  if (!hostGate(true, v) || !hostGate(true, v, true) || hostGate(true, v, false)) return 2;
  v.vbus = -1;
  if (hostGate(true, v)) return 3;
  v.vbus = 0;
  if (hostGate(false, v)) return 4;
  v.role.role = Role::device;
  v.vbus = 0;
  if (hostGate(true, v)) return 5;

  // Power profiles: SC8541 1250 mA OTG vs self-powered PD dock (1500/3000 mA).
  UsbPowerInputs otg{};
  otg.vbusDirection = 1;
  otg.sc8541LimitMa = 1250;
  const NubPowerProfile pOtg = selectNubPowerProfile(otg);
  if (pOtg.source != UsbPowerSource::otgReverseBoost || pOtg.currentAvailableMa != 900 ||
      pOtg.currentExtraMa != 350 || pOtg.maxCurrentPerPortMa != 1250 || pOtg.sleepCurrentAvailableMa != 0 ||
      pOtg.builtIn || !pOtg.disableU1Init || !pOtg.disableU2Init)
    return 6;

  UsbPowerInputs dock{};
  dock.vbusDirection = 0;
  dock.sinkHost = true;
  dock.pdPartnerSourceMa = 1500;
  dock.externalPowerPresent = true;
  const NubPowerProfile pDock = selectNubPowerProfile(dock);
  if (pDock.source != UsbPowerSource::selfPoweredDock || pDock.currentAvailableMa != 1500 ||
      pDock.maxCurrentPerPortMa != 2100)
    return 7;

  dock.pdPartnerSourceMa = 3000;
  const NubPowerProfile pDock3A = selectNubPowerProfile(dock);
  if (pDock3A.maxCurrentPerPortMa != 3000 || !pDock3A.admitsDrawMa(2500)) return 8;

  std::printf("PASS: dock_power_host\n");
  return 0;
}
