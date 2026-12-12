# AIC8800D80 U02 firmware assets

The four firmware blobs are not included in this repository. Obtain them
unchanged from the `20261019` tag of the upstream
`kernel-firmware/linux-firmware` project, under `LICENSE.aic` (the canonical
upstream filename is `LICENSES/LICENSE.aic`; the license is copied here as
`LICENSE.aic`). They are intended only for the AIC8800D80 hardware in this
project. Keep `LICENSE.aic` with every redistribution of these files. Do not
patch, strip, concatenate, or otherwise modify the blobs; reversible packaging
is allowed by the license.

| File | Bytes | SHA-256 |
|---|---:|---|
| `fw_adid_8800d80_u02.bin` | 1708 | `A526CBD02FCDC495F049F3AD6B5933CB08CD984B16790C716A060D582FEE1A56` |
| `fw_patch_8800d80_u02.bin` | 28468 | `BE3D13E5CF1ADB18A57DC829DA34F6BF9450ACE5C92B8D9BAA39F55BA310318F` |
| `fw_patch_table_8800d80_u02.bin` | 23272 | `6FB9284B3D1D6BA88E1495ADCE7C2DA02C0CC8CD0DF83A6CA23C2F8A5F0D8A45` |
| `fmacfw_8800d80_u02.bin` | 332536 | `EA91583A4B0004D8E8E7FB304B49A85DF9468DDCA42FB52841E37C7BB825DE42` |

Put the four unmodified files in this directory and run `verify.ps1` to verify bytes and hashes before any
packaging. The project-side Linux evidence identifies the on-board device as
AIC8800D80; the saved Linux evidence records `rev=0x7`, `subrev=0x82`,
`is_chip_id_h=0` and the vendor BSP requesting ordinary U02 firmware. Windows
has not yet read these silicon fields. Do not load these blobs on other
hardware, and do not treat adding them here as evidence that boot works.

The Linux board firmware snapshot contains different FMAC, patch, and patch-
table hashes. This directory intentionally stages the upstream licensed set
as a coherent candidate; runtime must select and validate the correct set
from the silicon-reported revision/H flags before use.

Source: `https://gitlab.com/kernel-firmware/linux-firmware/-/tree/20261019`
