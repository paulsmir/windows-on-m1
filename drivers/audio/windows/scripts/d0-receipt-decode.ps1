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
# 0.1.12.6 stream and jack receipts (EXP2739).  AA_STREAM_RECEIPT: Calls[14], Last[14], AcxPackets, PacketSize,
# ChunkBytes, Rate, Channels, BitsPerSample, ValidBits, BlockAlign, SubFormat GUID, CompletedAtPause (u64),
# AdmacErrors, CodecRegs[12]: Tx = PWR_CTL1 HP_CTL MIXA MIXB ASP_CLK ASP_FRM RX_EN RX_CH1 MCLK_SRC PLL_LOCK OSC FS_RATE;
# Rx (0.1.12.9) = PWR_CTL1 TX_SZ_EN TX_CH_EN TX_CH_AP_RES ADC_CTL ADC_VOLUME ADC_WNF_HPF MISC_DET HS_BIAS HSBIAS_SC PLL_LOCK ASP_CLK.
$steps = 'CREATE','RTCREATE','ALLOC','FREE','PREPARE','RUN','PAUSE','RELEASE','CLEANUP','HWLAT','MCA_ARM','ADMAC_START','MCA_RUN','RAMP'
foreach ($n in 'StreamRcptTx', 'StreamRcptRx') {
    $b = $p.$n
    if (-not $b) { $n + ' none'; continue }
    $line = $n
    for ($i = 0; $i -lt 14; $i++) {
        $c = [BitConverter]::ToUInt32($b, 4 * $i); $l = [BitConverter]::ToUInt32($b, 56 + 4 * $i)
        if ($c) { $line += ' ' + $steps[$i] + '=' + $c + '/0x' + $l.ToString('x8') }
    }
    $line
    $u = 112..120 | Where-Object { ($_ - 112) % 4 -eq 0 } | ForEach-Object { [BitConverter]::ToUInt32($b, $_) }
    $f = 124..140 | Where-Object { ($_ - 124) % 4 -eq 0 } | ForEach-Object { [BitConverter]::ToUInt32($b, $_) }
    $g = New-Object Guid (,[byte[]]$b[144..159])
    '  packets count=' + $u[0] + ' size=' + $u[1] + ' chunk=' + $u[2] + '  format rate=' + $f[0] + ' ch=' + $f[1] +
        ' bits=' + $f[2] + ' valid=' + $f[3] + ' align=' + $f[4] + ' sub=' + $g
    '  completedAtPause=' + [BitConverter]::ToUInt64($b, 160) + ' admacErrors=' + [BitConverter]::ToUInt32($b, 168) +
        ' codec=' + (($b[172..183] | ForEach-Object { $_.ToString('x2') }) -join ' ')
    if ($b.Length -ge 208) {
        '  alloc mdlBytes=' + [BitConverter]::ToUInt32($b, 184) + '/' + [BitConverter]::ToUInt32($b, 188) +
            ' rtOffset=' + [BitConverter]::ToUInt32($b, 192) + '/' + [BitConverter]::ToUInt32($b, 196) +
            ' allocStatus=0x' + [BitConverter]::ToUInt32($b, 200).ToString('x8') + ' flags=0x' + [BitConverter]::ToUInt32($b, 204).ToString('x')
    }
}
# 0.1.12.10 position / DMA timing receipt (AA_POS_RECEIPT, 1252 bytes; v2 0.1.12.11 1280 bytes adds StaleFullChunks,
# StaleFullLastCompletion, FirstZeroAdvanceUs, LastZeroAdvanceUs, ChunkWhileRunning, ChunkLastUs, LivePublishes at 1252): 25 ULONGs (Version Queries ZeroAdvance
# MaxStepFrames MaxGapUs PathCount[5] Rejects Back Disabled Completions MinIntervalUs MaxIntervalUs MaxIsrToDpcUs
# MultiPerDpc CurSec StaleChunks StaleProbes ZeroEqualProbes StaleLastBitmap StaleLastCompletion RingNext),
# PerSec USHORT[64] at 100, Ring[64] x 16 bytes at 228 (TUs Frames Residue Completed:u16 Ring:u8 Path:u8).
$paths = 'res','chunk','rejRange','rejBack','hold'
foreach ($n in 'PosRcptTx', 'PosRcptRx') {
    $b = $p.$n
    if (-not $b -or $b.Length -lt 1252) { $n + ' none'; continue }
    $h = 0..24 | ForEach-Object { [BitConverter]::ToUInt32($b, 4 * $_) }
    $n + ' v' + $h[0] + ' queries=' + $h[1] + ' zeroAdvance=' + $h[2] + ' maxStepFrames=' + $h[3] + ' maxGapUs=' + $h[4] +
        ' paths res/chunk/rejRange/rejBack/hold=' + ($h[5..9] -join '/') + ' rejects=' + $h[10] + ' back=' + $h[11] +
        ' disabled=' + $h[12]
    '  completions=' + $h[13] + ' intervalUs min/max=' + $h[14] + '/' + $h[15] + ' maxIsrToDpcUs=' + $h[16] +
        ' multiPerDpc=' + $h[17] + ' stale chunks=' + $h[19] + ' probes=' + $h[20] + ' zeroEqual=' + $h[21] +
        ' lastBitmap=0x' + $h[22].ToString('x4') + ' lastAt=' + $h[23]
    $cur = $h[18]; $first = [Math]::Max(0, [int64]$cur - 63)
    $ps = for ($s = $first; $s -le $cur; $s++) { [BitConverter]::ToUInt16($b, 100 + 2 * ($s % 64)) }
    '  perSec from s' + $first + ': ' + ($ps -join ' ')
    $cnt = [Math]::Min(64, $h[24]); $start = $h[24] - $cnt; $prevT = $null; $prevF = $null; $rows = @()
    for ($k = $start; $k -lt $h[24]; $k++) {
        $o = 228 + 16 * ($k % 64)
        $t = [BitConverter]::ToUInt32($b, $o); $f = [BitConverter]::ToUInt32($b, $o + 4)
        $r = [BitConverter]::ToUInt32($b, $o + 8); $c = [BitConverter]::ToUInt16($b, $o + 12)
        $rg = $b[$o + 14]; $pa = $b[$o + 15]
        $dt = if ($null -ne $prevT) { $t - $prevT } else { 0 }; $df = if ($null -ne $prevF) { $f - $prevF } else { 0 }
        $rows += ('    t=' + $t + 'us dt=' + $dt + ' frames=' + $f + ' d=' + $df + ' res=' + $r + ' done=' + $c +
                  ' ring=0x' + $rg.ToString('x2') + ' ' + $(if ($pa -lt 5) { $paths[$pa] } else { $pa }))
        $prevT = $t; $prevF = $f
    }
    if ($b.Length -ge 1280) {
        $v = 0..6 | ForEach-Object { [BitConverter]::ToUInt32($b, 1252 + 4 * $_) }
        '  v2 staleFull=' + $v[0] + ' (lastAt=' + $v[1] + ') zeroAdvance first/last us=' + $v[2] + '/' + $v[3] +
            ' chunkWhileRunning=' + $v[4] + ' chunkLastUs=' + $v[5] + ' livePublishes=' + $v[6]
    }
    '  last ' + $cnt + ' queries:'
    $rows
}
$j = $p.JackRcpt
if ($j) {
    $w = 0..5 | ForEach-Object { [BitConverter]::ToUInt32($j, 4 * $_) }
    'JackRcpt lastRaw=0x' + $w[0].ToString('x2') + ' atPlug=0x' + $w[1].ToString('x2') + ' atUnplug=0x' + $w[2].ToString('x2') +
        ' changes=' + $w[3] + ' transitionReads=' + $w[4] + ' pollErrors=' + $w[5] + ' lastChange100ns=' + [BitConverter]::ToUInt64($j, 24)
    if ($j.Length -ge 36) { '  forcedPlugged=' + [BitConverter]::ToUInt32($j, 32) }
} else { 'JackRcpt none' }
