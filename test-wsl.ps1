[CmdletBinding()]
param(
    [string]$Distribution = 'Ubuntu-24.04',
    [ValidateSet('full', 'user', 'normal', 'sanitized', 'rbl', 'privileged')]
    [string]$Suite = 'full'
)

$ErrorActionPreference = 'Stop'
$stages = switch ($Suite) {
    'full' { 'normal', 'sanitized', 'rbl', 'privileged' }
    'user' { 'normal', 'sanitized', 'rbl' }
    default { $Suite }
}

foreach ($stage in $stages) {
    Write-Host "Running dummymail $stage tests in $Distribution"
    $options = @('-d', $Distribution, '--cd', $PSScriptRoot)
    if ($stage -eq 'privileged') {
        $options += @('-u', 'root')
    }
    & wsl.exe @options -- python3 -I tests/wsl.py $stage
    if ($LASTEXITCODE -ne 0) {
        throw "WSL $stage tests failed (exit $LASTEXITCODE). See TESTING.md."
    }
}
Write-Host "Passed dummymail tests ($Suite)"
