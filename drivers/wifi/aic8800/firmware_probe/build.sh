#!/usr/bin/env bash
set -euo pipefail
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "$src/../../../.." && pwd)
edk2=${1:?Provide an EDK II checkout (only MdePkg headers are used)}
include="$edk2/MdePkg/Include"
if [[ ! -f "$include/Uefi.h" || ! -f "$include/AArch64/ProcessorBind.h" ]]; then
    echo "EDK II AArch64 UEFI headers missing: $include" >&2
    exit 1
fi
out="$root/build/a733-sdio-probe"
mkdir -p -- "$out"
cc=${CC:-clang}
"$cc" -std=c11 -Wall -Wextra -Werror -O2 "$src/a733_sdio_probe.c" "$src/test_probe.c" -o "$out/test_probe"
"$out/test_probe"
"$cc" -std=c11 -Wall -Wextra -Werror -O2 "$src/a733_wifi_power.c" "$src/test_wifi_power.c" -o "$out/test_wifi_power"
"$out/test_wifi_power"
coff=('--target=aarch64-pc-windows-msvc' '-Os' '-ffreestanding' '-fshort-wchar' '-fno-stack-protector' '-Wall' '-Wextra' '-Werror')
"$cc" "${coff[@]}" -c "$src/a733_wifi_power.c" -o "$out/a733_wifi_power.obj"
"$cc" "${coff[@]}" -c "$src/a733_sdio_probe.c" -o "$out/a733_sdio_probe.obj"
"$cc" "${coff[@]}" -isystem "$include" -isystem "$include/AArch64" -c "$src/uefi_entry.c" -o "$out/uefi_entry.obj"
lld-link /machine:arm64 /nodefaultlib /subsystem:efi_application /entry:EfiMain /dynamicbase /fixed:no "/out:$out/A733SdioProbe.efi" "$out/uefi_entry.obj" "$out/a733_sdio_probe.obj" "$out/a733_wifi_power.obj"
headers=$(llvm-readobj --file-headers "$out/A733SdioProbe.efi")
grep -F 'Machine: IMAGE_FILE_MACHINE_ARM64' <<< "$headers"
grep -F 'Subsystem: IMAGE_SUBSYSTEM_EFI_APPLICATION' <<< "$headers"
