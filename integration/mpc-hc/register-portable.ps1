$filterDll = Join-Path $PSScriptRoot 'ModASSMpcFilter.dll'
$probeExe = Join-Path $PSScriptRoot 'modass-mpc-probe.exe'

if (-not (Test-Path -LiteralPath $filterDll)) {
    throw "Filter DLL not found: $filterDll"
}

$registration = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" `
    -ArgumentList @('/s', $filterDll) -WindowStyle Hidden -Wait -PassThru
if ($registration.ExitCode -ne 0) {
    throw "regsvr32 failed with exit code $($registration.ExitCode)"
}

& $probeExe
if ($LASTEXITCODE -ne 0) {
    throw "COM probe failed with exit code $LASTEXITCODE"
}

Write-Host 'ModASS-NG was registered for the current user.'
