param(
    [ValidateSet('Status', 'Stock', 'OneUIOnce', 'OneUIDefault')]
    [string]$ROM = 'Status',
    [string]$Adb = 'C:\platform-tools\adb.exe',
    [string]$Serial = '0b88d61bdfa42141',
    [ValidatePattern('^[A-Za-z0-9_-]+$')]
    [string]$Slot = 'tb373fu_oneui9',
    [switch]$Reboot
)
$ErrorActionPreference = 'Stop'
function Invoke-Root([string]$Command) {
    $result = & $Adb -s $Serial shell "su -c '$Command'" 2>&1
    if ($LASTEXITCODE -ne 0) { throw ($result -join "`n") }
    return $result
}
$identity = Invoke-Root 'id'
if (($identity -join '') -notmatch 'uid=0') { throw 'Root access is required.' }
if ($ROM -ne 'Status') {
    $complete = Invoke-Root "cat /metadata/gsi/dsu/$Slot/complete"
    if (($complete -join '').Trim() -ne 'OK') { throw 'The OneUI DSU installation is incomplete.' }
}
switch ($ROM) {
    'Stock' { Invoke-Root 'gsi_tool disable' }
    'OneUIOnce' { Invoke-Root "gsi_tool enable -s -d $Slot" }
    'OneUIDefault' { Invoke-Root "gsi_tool enable -d $Slot" }
}
Invoke-Root 'gsi_tool status'
if ($Reboot) {
    if ($ROM -eq 'Status') { throw 'Choose a ROM before requesting a reboot.' }
    & $Adb -s $Serial reboot
    if ($LASTEXITCODE -ne 0) { throw 'ADB reboot failed.' }
} elseif ($ROM -ne 'Status') {
    Write-Host 'Selection saved. Reboot when ready. Both ROMs and their data are retained.'
}
