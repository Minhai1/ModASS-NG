param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release'
)

$projectRoot = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$filterDll = Join-Path $projectRoot "build-vcpkg\$Configuration\ModASSMpcFilter.dll"

if (-not (Test-Path -LiteralPath $filterDll)) {
    throw "Filter DLL not found: $filterDll"
}

$registration = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" `
    -ArgumentList @('/s', '/u', $filterDll) -WindowStyle Hidden -Wait -PassThru
if ($registration.ExitCode -ne 0) {
    throw "regsvr32 /u failed with exit code $($registration.ExitCode)"
}

Write-Host 'ModASS-NG was unregistered for the current user.'
