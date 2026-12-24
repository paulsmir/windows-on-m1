# display-cycle.ps1 (PWR12 step U2): turn the display off and log every console display state until it is on again.
# Shows whether the GPU driver survives display off / on before a lid is involved. No setting is changed.
# SOMEBODY MUST PRESS A KEY after -OffSeconds. Display off is Modern Standby on this machine (EXP3273, event 506 in
# the same second, ES_SYSTEM_REQUIRED held or not), and Windows then suspends this script: its mouse move cannot run.
# After the display is on again it waits -SettleSeconds: in EXP3273 the GPU reset came 2 s and the new dwm.exe 9 s after
# the wake, when the first version of this script had already ended with a good log.
# Run in the interactive session at Normal priority. Exit 0 = off and on seen, 2 = never went off, 3 = did not
# come back in 60 s of running time (the caller then follows the recovery ladder of PWR12).
param([int]$OffSeconds = 60, [int]$SettleSeconds = 20, [string]$Out = "$env:PUBLIC\display-cycle.txt")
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
# What a GPU reset leaves behind. The receipt survives a restart, so only a change counts.
function ResetMark {
    $mark = 'absent'
    Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002' -ErrorAction SilentlyContinue | ForEach-Object {
        $k = Get-ItemProperty -LiteralPath (Join-Path $_.PSPath 'Device Parameters') -ErrorAction SilentlyContinue
        if ($null -ne $k.Wom1GpuReset) {
            $mark = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([byte[]]$k.Wom1GpuReset)).Replace('-', '').Substring(0, 16)
        }
    }
    $mark
}
function HiddenHex {
    $hex = 'absent'
    Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002' -ErrorAction SilentlyContinue | ForEach-Object {
        $k = Get-ItemProperty -LiteralPath (Join-Path $_.PSPath 'Device Parameters') -ErrorAction SilentlyContinue
        if ($null -ne $k.Wom1HiddenSourceReceipt) { $hex = [BitConverter]::ToString($k.Wom1HiddenSourceReceipt).Replace('-', '') }
    }
    $hex
}
function DwmId { (Get-Process dwm -ErrorAction SilentlyContinue | Where-Object { $_.SessionId -eq $own } | Select-Object -First 1).Id }
$own = (Get-Process -Id $PID).SessionId
$rc = 0; $start = Get-Date
$reset0 = ResetMark; $dwm0 = DwmId; $hidden0 = HiddenHex
Note "START off_s=$OffSeconds watch=$([DispCycle]::Watch())"
Note "hidden0=$hidden0" # the driver counts since its start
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
if ($rc -ne 3) { Start-Sleep -Seconds $SettleSeconds }
[void][DispCycle]::SetThreadExecutionState([uint32]2147483648)
[DispCycle]::Log | ForEach-Object { Add-Content -Path $Out -Value $_ -Encoding ascii }
Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; StartTime = $start } -ErrorAction SilentlyContinue |
    Sort-Object TimeCreated | ForEach-Object { Note ("event {0} {1}" -f $_.Id, $_.TimeCreated.ToUniversalTime().ToString('HH:mm:ss')) }
Note "gpu_reset before=$reset0 after=$(ResetMark)"
Note "dwm before=$dwm0 after=$(DwmId)"
# For the reader only: at a wake Windows also announces reports of earlier days again (EXP3273).
$lke = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Windows Error Reporting'; Id = 1001; StartTime = $start } -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'LiveKernelEvent' -and $_.Message -match 'P1: 117\b' })
Note "live_kernel_117=$($lke.Count)"
# Wom1DisplayPowerReceipt exists only while Wom1DisplayPower is set (PWR12 section 4a). Read only.
Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0002' -ErrorAction SilentlyContinue | ForEach-Object {
    $k = Get-ItemProperty -LiteralPath (Join-Path $_.PSPath 'Device Parameters') -ErrorAction SilentlyContinue
    Note ("switch={0}" -f $(if ($null -ne $k.Wom1DisplayPower) { $k.Wom1DisplayPower } else { 'absent' }))
    if ($null -ne $k.Wom1DisplayPowerReceipt) { Note ('receipt=' + [BitConverter]::ToString($k.Wom1DisplayPowerReceipt).Replace('-', '')) }
}
Note "hidden=$(HiddenHex)"
Note "END rc=$rc went_off=$wentOff back_ms=$back"
exit $rc
