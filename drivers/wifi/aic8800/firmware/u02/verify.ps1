param([string]$OutputC)
$ErrorActionPreference = 'Stop'
$expected = [ordered]@{
    'fw_adid_8800d80_u02.bin' = 'A526CBD02FCDC495F049F3AD6B5933CB08CD984B16790C716A060D582FEE1A56'
    'fw_patch_8800d80_u02.bin' = 'BE3D13E5CF1ADB18A57DC829DA34F6BF9450ACE5C92B8D9BAA39F55BA310318F'
    'fw_patch_table_8800d80_u02.bin' = '6FB9284B3D1D6BA88E1495ADCE7C2DA02C0CC8CD0DF83A6CA23C2F8A5F0D8A45'
    'fmacfw_8800d80_u02.bin' = 'EA91583A4B0004D8E8E7FB304B49A85DF9468DDCA42FB52841E37C7BB825DE42'
}
if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'LICENSE.aic') -PathType Leaf)) { throw 'Missing LICENSE.aic' }

$images = [ordered]@{}
$sha = [Security.Cryptography.SHA256]::Create()
try {
    foreach ($name in $expected.Keys) {
        $bytes = [IO.File]::ReadAllBytes((Join-Path $PSScriptRoot $name))
        $actual = [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '')
        if ($actual -ne $expected[$name]) { throw "Hash mismatch: $name ($actual)" }
        $images.Add([IO.Path]::GetFileNameWithoutExtension($name), $bytes)
        "OK $name $actual"
    }
} finally { $sha.Dispose() }

if ($OutputC) {
    $source = [Text.StringBuilder]::new()
    [void]$source.AppendLine('/* Generated from verified U02 files. Redistribute with LICENSE.aic. */')
    [void]$source.AppendLine('#include "aic_u02_assets.h"')
    foreach ($symbol in $images.Keys) {
        [void]$source.AppendLine("static const uint8_t ${symbol}[] = {")
        $bytes = $images[$symbol]
        for ($i = 0; $i -lt $bytes.Length; $i += 32) {
            $row = [BitConverter]::ToString($bytes, $i, [Math]::Min(32, $bytes.Length - $i))
            [void]$source.AppendLine(('    0x' + $row.Replace('-', ', 0x') + ','))
        }
        [void]$source.AppendLine('};')
    }
    [void]$source.AppendLine('const AIC_D80_U02_ASSETS AicD80EmbeddedU02 = {')
    # Keep this order in sync with the AIC_D80_U02_ASSETS fields.
    foreach ($symbol in $images.Keys) { [void]$source.AppendLine("    { $symbol, sizeof($symbol) },") }
    [void]$source.AppendLine('};')
    [IO.File]::WriteAllText($OutputC, $source.ToString(), [Text.Encoding]::ASCII)
}
