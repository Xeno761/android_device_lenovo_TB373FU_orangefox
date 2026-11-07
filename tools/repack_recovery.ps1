$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path

function Convert-ToWslPath([string]$Path) {
    $Resolved = (Resolve-Path -LiteralPath $Path).Path
    $Converted = & wsl.exe wslpath -a $Resolved
    if ($LASTEXITCODE -ne 0) { throw "wslpath failed for $Resolved" }
    return $Converted.Trim()
}

$Script = Convert-ToWslPath (Join-Path $Root "repack_recovery.py")
$Base = Convert-ToWslPath (Join-Path $Root "vendor_boot.img")
$Recovery = Convert-ToWslPath (Join-Path $Root "recovery.cpio.lz4")
$OutputWindows = Join-Path $Root "vendor_boot-repacked.img"
if (Test-Path -LiteralPath $OutputWindows) { throw "$OutputWindows already exists" }
$Output = & wsl.exe wslpath -a $OutputWindows
if ($LASTEXITCODE -ne 0) { throw "wslpath failed for $OutputWindows" }

& wsl.exe python3 $Script --base $Base --recovery $Recovery --output $Output.Trim()
if ($LASTEXITCODE -ne 0) { throw "Recovery repack failed" }
Write-Host "Created $OutputWindows"
