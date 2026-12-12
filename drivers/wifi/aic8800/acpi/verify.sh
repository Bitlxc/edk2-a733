#!/usr/bin/env bash
set -euo pipefail
localdir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$localdir/../../../.." && pwd)
out="$root/build/a733-sdio-acpi"
mkdir -p -- "$out"
dsdt="$root/Platform/OrangePi/OrangePi4ProPkg/AcpiTables/Asl/Dsdt.asl"

# ACPICA 6141 = Device object needs _HID or _ADR. Deliberately suppress only
# this diagnostic for the offline host sandbox; there is no legal ID yet.
# Do not use this command/options in production ACPI firmware builds.
iasl -we -vw 6141 -p "$out/Sdc1Lab" "$localdir/Sdc1Lab.asl"
items=( _STA _CRS SDF1._STA SDF1._ADR SDF1._RMV SDF2._STA SDF2._ADR SDF2._RMV )
cmd=""
for item in "${items[@]}"; do cmd+="evaluate \_SB.SDC1.$item;"; done
acpiexec -b "${cmd%;}" "$out/Sdc1Lab.aml" > "$out/acpiexec.log" 2>&1
python3 "$localdir/verify.py" "$out/acpiexec.log"

# Compile the published platform source separately: no lab warning exemption.
iasl -we -p "$out/Platform" "$dsdt"
board_cmd="paths;$cmd"
for device in URT7 EHC0 EHC1 XHC0; do board_cmd+="evaluate \_SB.$device._CRS;"; done
acpiexec -b "${board_cmd%;}" "$out/Platform.aml" "$out/Sdc1Lab.aml" > "$out/platform.log" 2>&1
python3 "$localdir/verify.py" "$out/platform.log" --platform
python3 -B "$localdir/test_platform.py" "$out/platform.log"
sha256sum "$out/Platform.aml" "$out/Sdc1Lab.aml"
