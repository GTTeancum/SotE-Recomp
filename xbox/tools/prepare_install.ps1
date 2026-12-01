# Prepare a transfer folder from a prebuilt Xbox payload and the player's ROM.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$GameDirectory,
    [Parameter(Mandatory)][string]$RomPath,
    [Parameter(Mandatory)][string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
$game = (Get-Item -LiteralPath $GameDirectory).FullName
$rom = (Get-Item -LiteralPath $RomPath).FullName
$out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $out) { throw "Choose a new output folder. Already exists: $out" }
$parent = Split-Path -Parent $out
if (!(Test-Path -LiteralPath $parent -PathType Container)) { throw "Missing output parent: $parent" }
$files = @('default.xbe')
$pack = Join-Path $game 'hdtextures'
if (Test-Path -LiteralPath $pack) {
    $files += 'hdtextures/index.bin', 'hdtextures/hash_index.bin', 'hdtextures/textures.xhb'
}
foreach ($file in $files) {
    if (!(Test-Path -LiteralPath (Join-Path $game $file) -PathType Leaf)) {
        throw "Missing Xbox package file: $file"
    }
}
$accepted = @(
    'E7085E013123537F34E0EDEC8801318016DA4DBAC424172D6DC5F3B67D98642C'
    '2802BF4135842F7C8D254349ED7AC2641F6D7FF45E9D2D01304E1455706DD103'
)
if ((Get-FileHash -LiteralPath $rom -Algorithm SHA256).Hash -notin $accepted) {
    throw 'Unsupported ROM. Use a big-endian USA revision 1.2 (.z64) dump.'
}
$stage = Join-Path $parent ('.sote-prep-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($stage)
try {
    foreach ($file in $files) {
        $dest = Join-Path $stage $file
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
        [IO.File]::Copy((Join-Path $game $file), $dest)
    }
    $installedRom = Join-Path $stage 'sote.us.v1.2.z64'
    [IO.File]::Copy($rom, $installedRom)
    if ((Get-FileHash -LiteralPath $installedRom -Algorithm SHA256).Hash -notin $accepted) {
        throw 'The copied ROM failed verification.'
    }
    [IO.Directory]::Move($stage, $out)
} finally {
    if ((Test-Path -LiteralPath $stage) -and ([IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($stage)) -eq $parent)) {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}
Write-Output "Copy this folder to your Xbox games directory and launch default.xbe: $out"
