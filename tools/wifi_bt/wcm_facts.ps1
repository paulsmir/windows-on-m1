# Read-only: the Windows Connection Manager inputs that gate Wi-Fi AUTO-connect (L1-c / D19).
# Policy CSP ADMX_WCM, WCM_MinimizeConnections value 1: "any new automatic internet connection is
# blocked" while an active internet connection of a preferred type exists (Ethernet > WLAN >
# cellular); manual connections stay allowed.  Prints policy values and, per connected adapter,
# its medium, NCSI connectivity, default route and metric.  No name, alias, address, SSID or
# profile is printed.  Changes nothing.
$ErrorActionPreference = 'SilentlyContinue'
function PolicyValue($key, $name) {
  $v = (Get-ItemProperty -Path $key -Name $name).$name
  if ($null -eq $v) { 'absent' } else { [string][int]$v }
}
$gp = 'HKLM:\Software\Policies\Microsoft\Windows\WcmSvc\GroupPolicy'
$lo = 'HKLM:\Software\Policies\Microsoft\Windows\WcmSvc\Local'
'WCM_POLICY fMinimizeConnections=' + (PolicyValue $gp 'fMinimizeConnections') +
  ' fSoftDisconnectConnections=' + (PolicyValue $gp 'fSoftDisconnectConnections') +
  ' fBlockNonDomain=' + (PolicyValue $gp 'fBlockNonDomain') +
  ' Local.fMinimizeConnections=' + (PolicyValue $lo 'fMinimizeConnections')
$profiles = @{}
foreach ($p in Get-NetConnectionProfile) { $profiles[[int]$p.InterfaceIndex] = $p }
$k = 0
foreach ($a in Get-NetAdapter | Where-Object { $_.Status -eq 'Up' } | Sort-Object ifIndex) {
  $k++
  $medium = switch ([int]$a.NdisPhysicalMedium) { 9 { 'wifi' } 14 { 'ethernet' } 0 { 'unspecified' } default { 'medium' + [int]$a.NdisPhysicalMedium } }
  $p = $profiles[[int]$a.ifIndex]
  $c4 = if ($p) { [string]$p.IPv4Connectivity } else { 'noprofile' }
  $c6 = if ($p) { [string]$p.IPv6Connectivity } else { 'noprofile' }
  $cat = if ($p) { [string]$p.NetworkCategory } else { 'none' }
  $r = Get-NetRoute -InterfaceIndex $a.ifIndex -DestinationPrefix '0.0.0.0/0' | Select-Object -First 1
  $ifm = (Get-NetIPInterface -InterfaceIndex $a.ifIndex -AddressFamily IPv4).InterfaceMetric
  $dr = if ($r) { 'yes' } else { 'no' }
  $rm = if ($r) { [string]$r.RouteMetric } else { '-' }
  'WCM_IF n=' + $k + ' medium=' + $medium + ' ipv4=' + $c4 + ' ipv6=' + $c6 + ' category=' + $cat +
    ' default_route=' + $dr + ' route_metric=' + $rm + ' if_metric=' + $ifm
}
'WCM_DONE up_adapters=' + $k + ' at_utc=' + (Get-Date).ToUniversalTime().ToString('HH:mm:ss')
