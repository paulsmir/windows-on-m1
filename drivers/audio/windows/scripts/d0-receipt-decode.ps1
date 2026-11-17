# Decode the AppleAudio 0.1.12.3+ D0 receipts (0.1.12.5: smsta_clear = SMSTA read by the clear step, waits from QPC) (Services\AppleAudio\Parameters) after a failed or good start.
# Read-only.  Prints the steps, the controller read-back, each I2C transfer, and the candidate it points to.
$ErrorActionPreference = 'Stop'
$k = 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleAudio\Parameters'
$p = Get-ItemProperty $k
function U32($v) { if ($null -eq $v) { return 0 } return ([int64]$v -band 0xffffffffL) }
function Hex($v) { return '0x' + ([int64](U32 $v)).ToString('x8') }
'ADDSTEP ' + (U32 $p.AddStep) + ' ADDSTATUS ' + (Hex $p.AddStatus)
'D0STEP ' + (U32 $p.D0Step) + ' D0STATUS ' + (Hex $p.D0Status) + ' DEVID ' + (Hex $p.DevId)
foreach ($n in 'I2cRegsInit', 'I2cRegs') {
    $b = $p.$n
    if ($b) {
        $w = 0..4 | ForEach-Object { [BitConverter]::ToUInt32($b, 4 * $_) }
        $n + ' CTL=' + (Hex $w[0]) + ' SMSTA=' + (Hex $w[1]) + ' IMASK=' + (Hex $w[2]) + ' REV=' + (Hex $w[3]) + ' XFSTA=' + (Hex $w[4])
    }
}
$cnt = U32 $p.I2cTraceCount
$t = $p.I2cTrace
'I2C_TRANSFERS ' + $cnt
for ($i = 0; $t -and $i -lt [Math]::Min($cnt, 12); $i++) {
    $o = 24 * $i
    $op = [BitConverter]::ToUInt32($t, $o); $sb = [BitConverter]::ToUInt32($t, $o + 4); $sa = [BitConverter]::ToUInt32($t, $o + 8)
    $us = [BitConverter]::ToUInt32($t, $o + 12); $st = [BitConverter]::ToUInt32($t, $o + 16); $rx = [BitConverter]::ToUInt32($t, $o + 20)
    $kind = if ($op -band 1) { 'READ ' } else { 'WRITE' }
    'XFER ' + $i + ' ' + $kind + ' addr=0x' + (($op -shr 1) -band 0x7f).ToString('x2') + ' b0=0x' + (($op -shr 8) -band 0xff).ToString('x2') +
        ' len=' + (($op -shr 16) -band 0xff) + ' smsta_clear=0x' + $sb.ToString('x8') + ' smsta_after=0x' + $sa.ToString('x8') +
        ' wait_us=' + $us + ' status=0x' + $st.ToString('x8') + ' rx=0x' + $rx.ToString('x8')
}
# Candidate (see BEFORE_TEXTS AUDIO-H1d): bits per Linux i2c-pasemi-core.c SMSTA_*.
if ($p.I2cRegsInit) {
    $ctl = [BitConverter]::ToUInt32($p.I2cRegsInit, 0); $rev = [BitConverter]::ToUInt32($p.I2cRegsInit, 12)
    if ($ctl -eq 0 -or $ctl -eq 0xffffffffL) { 'CANDIDATE controller not holding CTL (unpowered/unclocked block)' }
    elseif ($rev -ge 6 -and -not ($ctl -band 0x800)) { 'CANDIDATE controller disabled: REV>=6 needs CTL_EN (bit 11), ours is clear' }
}
if ($t -and $cnt -ge 1) {
    $sa = [BitConverter]::ToUInt32($t, 8); $us = [BitConverter]::ToUInt32($t, 12)
    if (-not ($sa -band 0x08000000)) { 'FIRST_XFER no XEN after ' + $us + ' us: controller never ran the transfer' }
    elseif ($sa -band 0x00200000) { 'FIRST_XFER NACK (MTN): no device acknowledged 0x48 (codec reset/supply, pins, address)' }
    elseif ($sa -band 0x01800000) { 'FIRST_XFER bus stuck/timeout (JAM/MTO): SDA/SCL not driven or held (pin function, pull-ups)' }
    elseif ($sa -band 0x00400000) { 'FIRST_XFER arbitration loss (MTA): bus not idle (pin function)' }
    elseif ($sa -band 0x00000040) { 'FIRST_XFER controller timeout (TOM)' }
    else { 'FIRST_XFER completed cleanly' }
}
