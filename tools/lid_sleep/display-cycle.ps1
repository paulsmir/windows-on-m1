# display-cycle.ps1 (PWR12 step U2): turn the display off and log every console display state until it is on again.
# Shows whether the GPU driver survives display off / on before a lid is involved. No setting is changed.
# SOMEBODY MUST PRESS A KEY after -OffSeconds. Display off is Modern Standby on this machine (EXP3273, event 506 in
# the same second, ES_SYSTEM_REQUIRED held or not), and Windows then suspends this script: its mouse move cannot run.
# Run in the interactive session at Normal priority. Exit 0 = off and on seen, 2 = never went off, 3 = did not
# come back in 60 s of running time (the caller then follows the recovery ladder of PWR12).
param([int]$OffSeconds = 60, [string]$Out = "$env:PUBLIC\display-cycle.txt")
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class DispCycle {
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] static extern void mouse_event(uint f, int x, int y, uint d, UIntPtr e);
  [DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f);
  delegate uint Cb(IntPtr ctx, uint type, IntPtr setting);
  [StructLayout(LayoutKind.Sequential)] struct Sub { public Cb Callback; public IntPtr Context; }
  [DllImport("powrprof.dll")] static extern uint PowerSettingRegisterNotification(ref Guid g, uint flags, ref Sub s, out IntPtr h);
  static Cb keep; static Sub sub; static IntPtr handle;
  public static volatile int State = -1;
  public static volatile bool SawOff; /* polling can miss it: the script is suspended while the display is off */
  public static List<string> Log = new List<string>();
  static uint OnSetting(IntPtr ctx, uint type, IntPtr p) {
    State = Marshal.ReadInt32(p, 20); /* POWERBROADCAST_SETTING: GUID, DataLength, Data */
    if (State == 0) SawOff = true;
    lock (Log) Log.Add(DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ss.fffZ") + " display=" + State);
    return 0;
  }
  public static uint Watch() {
    Guid g = new Guid("6fe69556-704a-47a0-8f24-c28d936fda47"); /* GUID_CONSOLE_DISPLAY_STATE */
    keep = OnSetting; sub.Callback = keep; sub.Context = IntPtr.Zero;
    return PowerSettingRegisterNotification(ref g, 2, ref sub, out handle); /* DEVICE_NOTIFY_CALLBACK */
  }
  public static void Off() { PostMessage((IntPtr)0xffff, 0x112, (IntPtr)0xF170, (IntPtr)2); }
  public static void Nudge() { mouse_event(1, 1, 0, 0, UIntPtr.Zero); mouse_event(1, -1, 0, 0, UIntPtr.Zero); }
}
'@
function Note([string]$t) { Add-Content -Path $Out -Value ("{0} {1}" -f [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ'), $t) -Encoding ascii }
$rc = 0; $start = Get-Date
Note "START off_s=$OffSeconds watch=$([DispCycle]::Watch())"
[void][DispCycle]::SetThreadExecutionState([uint32]2147483649) # ES_CONTINUOUS | ES_SYSTEM_REQUIRED
Start-Sleep -Seconds 2
[DispCycle]::Off()
$until = (Get-Date).AddSeconds($OffSeconds)
while ((Get-Date) -lt $until) { Start-Sleep -Milliseconds 500 }
$t0 = Get-Date
while ([DispCycle]::State -ne 1 -and ((Get-Date) - $t0).TotalSeconds -lt 60) { [DispCycle]::Nudge(); Start-Sleep -Seconds 1 }
$wentOff = [DispCycle]::SawOff
if (-not $wentOff) { $rc = 2 }
if ([DispCycle]::State -ne 1) { $rc = 3 }
$back = [int]((Get-Date) - $t0).TotalMilliseconds
[void][DispCycle]::SetThreadExecutionState([uint32]2147483648)
[DispCycle]::Log | ForEach-Object { Add-Content -Path $Out -Value $_ -Encoding ascii }
Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; StartTime = $start } -ErrorAction SilentlyContinue |
    Sort-Object TimeCreated | ForEach-Object { Note ("event {0} {1}" -f $_.Id, $_.TimeCreated.ToUniversalTime().ToString('HH:mm:ss')) }
# Wom1DisplayPowerReceipt exists only while Wom1DisplayPower is set (PWR12 section 4a). Read only.
Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002' -ErrorAction SilentlyContinue | ForEach-Object {
    $k = Get-ItemProperty -LiteralPath (Join-Path $_.PSPath 'Device Parameters') -ErrorAction SilentlyContinue
    Note ("switch={0}" -f $(if ($null -ne $k.Wom1DisplayPower) { $k.Wom1DisplayPower } else { 'absent' }))
    if ($null -ne $k.Wom1DisplayPowerReceipt) { Note ('receipt=' + [BitConverter]::ToString($k.Wom1DisplayPowerReceipt).Replace('-', '')) }
}
Note "END rc=$rc went_off=$wentOff back_ms=$back"
exit $rc
