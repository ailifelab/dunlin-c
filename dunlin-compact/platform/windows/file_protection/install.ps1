[CmdletBinding()]
param([Parameter(Mandatory)][string]$DriverPath,
      [Parameter(Mandatory)][ValidatePattern('^[0-9]+(\.[0-9]+)?$')][string]$Altitude)
$ErrorActionPreference = 'Stop'
$name = 'DunlinFileProtection'
$binary = (Resolve-Path -LiteralPath $DriverPath).ProviderPath
if ($binary -notmatch '^[A-Za-z]:\\' -or $binary.Contains('"')) { throw 'Expected a local driver path' }
function Invoke-Checked([string]$program, [string[]]$arguments) {
    & $program @arguments
    if ($LASTEXITCODE) { throw "$program failed ($LASTEXITCODE)" }
}
$service = Get-Service $name -ErrorAction SilentlyContinue
if ($service -and $service.Status -ne 'Stopped') { throw 'Stop the existing driver before changing its instance configuration' }
$action = if ($service) { 'config' } else { 'create' }
Invoke-Checked sc.exe @($action,$name,'type=','filesys','start=','system','binPath=',("\??\"+$binary),'group=','FSFilter Activity Monitor','depend=','FltMgr')
$root = "HKLM:\SYSTEM\CurrentControlSet\Services\$name"
foreach ($key in "$root\Instances","$root\Parameters\Instances") {
    New-Item "$key\Dunlin" -Force | Out-Null
    New-ItemProperty $key DefaultInstance -Value Dunlin -Force | Out-Null
    New-ItemProperty "$key\Dunlin" Altitude -Value $Altitude -Force | Out-Null
    New-ItemProperty "$key\Dunlin" Flags -PropertyType DWord -Value 0 -Force | Out-Null
}
Invoke-Checked fltmc.exe @('load',$name)
