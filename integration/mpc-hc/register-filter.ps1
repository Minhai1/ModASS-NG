param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release'
)

$projectRoot = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$binaryDir = Join-Path $projectRoot "build-vcpkg\$Configuration"
$filterDll = Join-Path $binaryDir 'ModASSMpcFilter.dll'
$probeExe = Join-Path $binaryDir 'modass-mpc-probe.exe'
$sampleAss = Join-Path $projectRoot 'samples\vsfiltermod-gradient.ass'

if (-not (Test-Path -LiteralPath $filterDll)) {
    throw "Filter DLL not found: $filterDll"
}

$registration = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" `
    -ArgumentList @('/s', $filterDll) -WindowStyle Hidden -Wait -PassThru
if ($registration.ExitCode -ne 0) {
    throw "regsvr32 failed with exit code $($registration.ExitCode)"
}

& $probeExe $sampleAss
if ($LASTEXITCODE -ne 0) {
    throw "COM probe failed with exit code $LASTEXITCODE"
}

Write-Host 'ModASS-NG was registered for the current user.'
