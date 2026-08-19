param(
    [Parameter(Mandatory)]
    [string]$MeGUIPath
)

$ErrorActionPreference = 'Stop'
$resolvedMeGUI = (Resolve-Path -LiteralPath $MeGUIPath).Path
$targetDll = Join-Path $resolvedMeGUI 'tools\avisynth_plugin\ModASSAvisynth.dll'
$loadScript = Join-Path $resolvedMeGUI 'ModASS-NG-load.avsi'

if (Test-Path -LiteralPath $targetDll -PathType Leaf) {
    Remove-Item -LiteralPath $targetDll -Force
    Write-Host "Removed ModASS-NG plug-in: $targetDll"
} else {
    Write-Host "ModASS-NG plug-in was not installed: $targetDll"
}

if (Test-Path -LiteralPath $loadScript -PathType Leaf) {
    Remove-Item -LiteralPath $loadScript -Force
    Write-Host "Removed AviSynth+ import helper: $loadScript"
}
