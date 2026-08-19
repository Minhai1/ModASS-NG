param(
    [Parameter(Mandatory)]
    [string]$MeGUIPath,

    [ValidateSet('Auto', 'x86', 'x64')]
    [string]$Architecture = 'Auto',

    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$resolvedMeGUI = (Resolve-Path -LiteralPath $MeGUIPath).Path
$meguiExe = Join-Path $resolvedMeGUI 'MeGUI.exe'
if (-not (Test-Path -LiteralPath $meguiExe -PathType Leaf)) {
    throw "MeGUI.exe was not found in: $resolvedMeGUI"
}

function Get-PeArchitecture([string]$Path) {
    $stream = [System.IO.File]::OpenRead($Path)
    try {
        $reader = [System.IO.BinaryReader]::new($stream)
        if ($reader.ReadUInt16() -ne 0x5A4D) { throw 'Not a PE executable.' }
        $stream.Position = 0x3C
        $peOffset = $reader.ReadUInt32()
        $stream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x00004550) { throw 'Invalid PE signature.' }
        switch ($reader.ReadUInt16()) {
            0x014C { return 'x86' }
            0x8664 { return 'x64' }
            default { throw 'Unsupported MeGUI executable architecture.' }
        }
    } finally {
        $stream.Dispose()
    }
}

if ($Architecture -eq 'Auto') {
    $Architecture = Get-PeArchitecture $meguiExe
}

$sourceDll = Join-Path $PSScriptRoot "$Architecture\ModASSAvisynth.dll"
if (-not (Test-Path -LiteralPath $sourceDll -PathType Leaf)) {
    throw "The $Architecture plug-in was not found: $sourceDll"
}

$pluginDir = Join-Path $resolvedMeGUI 'tools\avisynth_plugin'
$targetDll = Join-Path $pluginDir 'ModASSAvisynth.dll'
$loadScript = Join-Path $resolvedMeGUI 'ModASS-NG-load.avsi'
if (((Test-Path -LiteralPath $targetDll) -or
     (Test-Path -LiteralPath $loadScript)) -and -not $Force) {
    throw "A ModASS-NG installation already exists. Use -Force to replace it."
}

New-Item -ItemType Directory -Path $pluginDir -Force | Out-Null
Copy-Item -LiteralPath $sourceDll -Destination $targetDll -Force
$scriptDll = $targetDll.Replace('\', '/')
"LoadPlugin(`"$scriptDll`")" | Set-Content -LiteralPath $loadScript -Encoding utf8
Write-Host "Installed ModASS-NG $Architecture plug-in: $targetDll"
Write-Host "Created AviSynth+ import helper: $loadScript"
Write-Host "Add Import(`"$($loadScript.Replace('\', '/'))`") to the start of the MeGUI AVS script."
