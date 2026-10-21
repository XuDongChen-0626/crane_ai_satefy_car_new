# Version: 1.2.0
$toolScript = Join-Path $PSScriptRoot "tool\zephyr-dev-workflow\script\workflow.ps1"

if (-not (Test-Path $toolScript)) {
    Write-Error "Workflow entry not found: $toolScript. Run git submodule update --init --recursive first."
    exit 1
}

$forwardArgs = @($args)
$hasConfig = $false
foreach ($arg in $forwardArgs) {
    if ($arg -eq "-config" -or $arg -like "-config:*") {
        $hasConfig = $true
        break
    }
}

if (-not $hasConfig -and $forwardArgs.Count -gt 0 -and -not ([string]$forwardArgs[0]).StartsWith("-")) {
    Write-Error "No -config given. This project builds two variants with separate OTA signing keys; pass -config project_config_flat_top.json or -config project_config_luffing.json."
    exit 1
}

& $toolScript @forwardArgs
exit $LASTEXITCODE

