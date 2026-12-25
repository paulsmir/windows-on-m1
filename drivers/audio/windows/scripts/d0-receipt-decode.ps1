# Decode the AppleAudio 0.1.12.3+ D0 receipts (0.1.12.5: smsta_clear = SMSTA read by the clear step, waits from QPC) (Services\AppleAudio\Parameters) after a failed or good start.
# Read-only.  Prints the steps, the controller read-back, each I2C transfer, and the candidate it points to.
param([string]$Key = 'HKLM:\SYSTEM\CurrentControlSet\Services\AppleAudio\Parameters')
# -Key: another registry key holding the same values (a synthetic receipt, a copy from a bench guest).
$ErrorActionPreference = 'Stop'
$p = Get-ItemProperty $Key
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
foreach ($n in 'StreamRcptTx', 'StreamRcptRx', 'StreamRcptSpk') {   # Spk: track B speaker render stream (speaker build)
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
foreach ($n in 'PosRcptTx', 'PosRcptRx', 'PosRcptSpk') {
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
function StageName($id) { switch ([int]$id) { 0 { 'floor' } 1 { 'S' } 2 { 'silent' } default { [string]$id } } }
# SpkVolRcpt (track B, speaker build): the speaker circuit's volume/mute element: 8 x 32 bit = Version Calls
# RequestedCdb AppliedCdb CeilingCdb Clamps MuteState StageId (centi-dB signed; StageId 0 floor, 1 S, 2 silent).
$v = $p.SpkVolRcpt
if ($v -and $v.Length -ge 32) {
    $w = 0..7 | ForEach-Object { [BitConverter]::ToInt32($v, 4 * $_) }
    'SpkVolRcpt v' + $w[0] + ' calls=' + $w[1] + ' requestedCdB=' + $w[2] + ' appliedCdB=' + $w[3] + ' ceilingCdB=' + $w[4] +
        ' clamps=' + $w[5] + ' muted=' + $w[6] + ' stage=' + $w[7] + ' (' + (StageName $w[7]) + ')'
} else { 'SpkVolRcpt none' }
$j = $p.JackRcpt
if ($j) {
    $w = 0..5 | ForEach-Object { [BitConverter]::ToUInt32($j, 4 * $_) }
    'JackRcpt lastRaw=0x' + $w[0].ToString('x2') + ' atPlug=0x' + $w[1].ToString('x2') + ' atUnplug=0x' + $w[2].ToString('x2') +
        ' changes=' + $w[3] + ' transitionReads=' + $w[4] + ' pollErrors=' + $w[5] + ' lastChange100ns=' + [BitConverter]::ToUInt64($j, 24)
    if ($j.Length -ge 36) { '  forcedPlugged=' + [BitConverter]::ToUInt32($j, 32) }
} else { 'JackRcpt none' }
# SdzGuardRcpt v7 (v6 also read; speaker build, SPEAKER_STAGE3 4.7b guest side; guard page layout 5 / protocol v4): the SDZ page
# protocol's counts, the L7 probe, the guard page's layout-4 counters (read without side effects), the amp-write gate and
# the clock sample; all uint32 in struct sdzp_rcpt order (speaker_sdz_page.h; host test keeps them equal).
$SdzSizes = @{SDZP_R_SLOTS = 45; SDZP_QUIESCE_REASONS = 15; SDZP_CPUS = 16; SDZP_DENY_SLOTS = 32; SDZP_LONG_GAP_WORDS = 40; SDZP_COVER_REASONS = 15; SDZP_GATE_KINDS = 6}
$SdzFields = @('version', 'flags', 'publishes', 'hard_reason', 'last', 'seq', 'last_result',
    'releases', 'grants', 'renews', 'renewed', 'drops', 'drops_failed',
    'retries', 'revokes', 'faults', 'hards', 'local_refusals', 'lost_reads', 'lease_clamped',
    'foreign', 'clear_max_cmds', 'short_grants', 'ctrl_resends', 'drops_bad_opcode', 'late_fixed',
    'by_reason[SDZP_R_SLOTS]',
    'probe_flags',
    'probe_id', 'probe_version', 'probe_facts',
    'probe_refusals_before', 'probe_refusals_after', 'probe_denials_before', 'probe_denials_after',
    'probe_release_status', 'probe_release_result', 'probe_drop_status',
    'probe_result',
    'id', 'layout', 'status', 'result', 'lease_ms', 'generation', 'revokes_page', 'refusals', 'last_quiesce',
    'tick_gap_max_us', 'tick_gaps_long', 'tick_gap_max_covered_us', 'tick_gaps_long_covered',
    'tick_gap_max_read_us', 'tick_skips',
    'quiesce_revokes[SDZP_QUIESCE_REASONS]',
    'quiesce_idle[SDZP_QUIESCE_REASONS]',
    'access_timeouts', 'gpio_violations', 'link_faults', 'facts', 'inhibits_cleared',
    'denials', 'reasons', 'long_gaps_seen', 'reentry_lows',
    'poll_gap_max_us[SDZP_CPUS]',
    'poll_gap_max_read_us[SDZP_CPUS]',
    'poll_gap_max_covered_us[SDZP_CPUS]',
    'deny[SDZP_DENY_SLOTS]',
    'long_gap[SDZP_LONG_GAP_WORDS]',
    'covered_gap_max_us[SDZP_COVER_REASONS]',
    'gate_plans', 'gate_ops', 'gate_clamped', 'gate_refused_plans', 'gate_io_failed',
    'gate_refused[SDZP_GATE_KINDS]',
    'gate_last_refused',
    'clk_flags',
    'clk_it_delta_lo', 'clk_it_delta_hi',
    'clk_cnt_delta_lo', 'clk_cnt_delta_hi',
    'clk_cntfrq')
$SdzGateKind = @('notListed', 'value', 'unit', 'op', 'activeBeforeGainAndVolume', 'beforePowerUpDelay')
$SdzReason = @{0 = 'NONE'; 1 = 'NOT_BUILT'; 2 = 'PLATFORM'; 3 = 'NOT_ARMED'; 4 = 'LATCHED'; 5 = 'LEASE'; 6 = 'CADENCE';
    7 = 'INHIBITED'; 8 = 'EXPIRED'; 9 = 'LATE_RENEW'; 10 = 'LINK_OFF'; 11 = 'PROTOCOL'; 12 = 'QUIESCE'; 13 = 'TICK_STALE';
    14 = 'CPUS'; 16 = 'FILTER'; 17 = 'AMP_BUS'; 18 = 'LOW_TIME'; 32 = 'L_DEFERRED'; 33 = 'L_LATCHED'; 34 = 'L_NO_PAGE';
    35 = 'L_LOST'; 36 = 'L_IDENTITY'; 37 = 'L_LEASE'; 38 = 'L_STALE'; 39 = 'L_GENERATION'; 40 = 'L_BELIEF';
    41 = 'L_FOREIGN'; 42 = 'L_UNEXPECTED'; 43 = 'L_CYCLE'; 44 = 'L_LATE'}
$SdzClass = @('OK', 'RETRY', 'REVOKE', 'FAULT', 'HARD')
$SdzState = @('LOW', 'GRANTED', 'DENIED', 'REVOKED')
$SdzResult = @('OK', 'DENIED', 'REVOKED', 'REFUSED_STATE', 'BAD_OPCODE', 'BAD_LEASE')
$SdzCmd = @('DROP', 'RELEASE', 'RENEW', 'CLEAR_MAX')
$SdzQuiesce = @('OTHER', 'PROXY', 'EL2_FATAL', 'PANIC', 'REBOOT', 'EXIT_GUEST', 'CHAINLOAD', 'PSCI', 'QUARANTINE',
    'WDT_BARK', 'EXPIRY', 'LOCK_STUCK', 'CONSOLE_FLUSH', 'CPU_OFF', 'STAGE2')
$SdzFactBits = @('releaseLevel', 'platform', 'armed', 'cadence', 'ampBusOk', 'filterDeny', 'latched', 'inhibited',
    'alive', 'lowOk', 'cpusOk')
function SdzName($code) { if ($SdzReason.ContainsKey([int]$code)) { return $SdzReason[[int]$code] } return 'code' + $code }
function SdzStatus($s) {
    if ($s -eq 0xffffffffL) { return 'DROPPED' }
    $st = [int]($s -band 0xf)
    $name = if ($st -lt 4) { $SdzState[$st] } else { 'state' + $st }
    return $name + '(' + (SdzName (($s -shr 4) -band 0xf)) + ') lastRevoke=' + (SdzName (($s -shr 8) -band 0xf)) +
        ' result=' + (($s -shr 12) -band 0xf) + ' revokes=' + (($s -shr 16) -band 0xff) + ' gen8=' + (($s -shr 24) -band 0xff)
}
function SdzResultWord($w) {
    if ($w -eq 0xffffffffL) { return 'DROPPED' }
    $c = [int](($w -shr 16) -band 0xff)
    $cn = if ($c -lt $SdzResult.Count) { $SdzResult[$c] } else { 'code' + $c }
    return 'RESULT seq=' + ($w -band 0xffff) + ' ' + $cn + ' reason=' + (SdzName (($w -shr 24) -band 0xff))
}
function SdzFacts($f) {
    if ($f -eq 0xffffffffL) { return 'FACTS DROPPED' }
    $on = for ($i = 0; $i -lt $SdzFactBits.Count; $i++) { if ($f -band (1 -shl $i)) { $SdzFactBits[$i] } }
    $lvl = if ($f -band 1) { 'RELEASE' } else { 'GUARD' }
    return 'FACTS level=' + $lvl + ' [' + ($on -join ',') + '] cpusOnline=' + (($f -shr 16) -band 0xff) + ' cpuCount=' + (($f -shr 24) -band 0xf)
}
$g = $p.SdzGuardRcpt
if ($g) {
    $r = [ordered]@{}
    $o = 0
    # v6 (the L7 / B3 packages, 4add16997) has no late_fixed; v7 adds it after drops_bad_opcode
    $fields = if ([BitConverter]::ToUInt32($g, 0) -eq 6) { $SdzFields | Where-Object { $_ -ne 'late_fixed' } } else { $SdzFields }
    foreach ($f in $fields) {
        # fields past the end of an older (shorter) receipt read as 0
        if ($f -match '^(\w+)\[(\w+)\]$') {
            $n = $SdzSizes[$Matches[2]]
            $base = $o
            $r[$Matches[1]] = 0..($n - 1) | ForEach-Object { if ($base + 4 * $_ + 4 -le $g.Length) { [int64][BitConverter]::ToUInt32($g, $base + 4 * $_) } else { [int64]0 } }
            $o += 4 * $n
        } else {
            $r[$f] = if ($o + 4 -le $g.Length) { [int64][BitConverter]::ToUInt32($g, $o) } else { [int64]0 }
            $o += 4
        }
    }
    if ($r.version -ne 6 -and $r.version -ne 7) { 'SdzGuardRcpt version ' + $r.version + ' (this decoder reads v6 and v7; field offsets differ, values below are not reliable)' }
    if ($g.Length -ne $o -and $g.Length -ne $o + 24) { 'SdzGuardRcpt size ' + $g.Length + ' != ' + $o + ' (+24 with the instance trailer)' }
    $fl = $r.flags
    'SdzGuardRcpt v' + $r.version + ' publishes=' + $r.publishes + ' page=' + [bool]($fl -band 1) + ' attached=' + [bool]($fl -band 2) +
        ' hard=' + [bool]($fl -band 4) + '(' + (SdzName $r.hard_reason) + ') granted=' + [bool]($fl -band 8) + ' retryPending=' + [bool]($fl -band 16)
    $lc = [int](($r.last -shr 16) -band 0xff)
    '  last cmd=' + $(if ($lc -lt 4) { $SdzCmd[$lc] } else { $lc }) + ' class=' + $SdzClass[[int]($r.last -band 0xff)] +
        ' reason=' + (SdzName (($r.last -shr 8) -band 0xff)) + '; seq=' + $r.seq + '; answer to the last RELEASE/RENEW: ' + (SdzResultWord $r.last_result)
    '  releases=' + $r.releases + ' grants=' + $r.grants + ' renews=' + $r.renews + ' renewed=' + $r.renewed + ' drops=' + $r.drops +
        ' dropsFailed=' + $r.drops_failed + ' retries=' + $r.retries + ' revokes=' + $r.revokes + ' faults=' + $r.faults + ' hards=' + $r.hards +
        ' localRefusals=' + $r.local_refusals + ' lostReads=' + $r.lost_reads + ' leaseClamped=' + $r.lease_clamped +
        ' foreign(lost command/foreign writer)=' + $r.foreign + ' clearMaxCmds=' + $r.clear_max_cmds + ' shortGrants=' + $r.short_grants + ' ctrlResends(dropped CTRL writes sent again)=' + $r.ctrl_resends + ' dropsBadOpcode(DROP honoured as BAD_OPCODE, page LOW)=' + $r.drops_bad_opcode + ' lateFixed(late landing corrected by a RENEW)=' + $r.late_fixed
    $by = for ($i = 0; $i -lt $r.by_reason.Count; $i++) { if ($r.by_reason[$i]) { (SdzName $i) + '=' + $r.by_reason[$i] } }
    '  driver byReason ' + ($by -join ' ')
    $pf = $r.probe_flags
    if ($pf -band 1) {
        $why = if ($pf -band 8) { ' not asked: RELEASE level' } elseif ($pf -band 16) { ' not asked: FACTS unreadable' } else { '' }
        '  L7 probe asked=' + [bool]($pf -band 2) + ' granted=' + [bool]($pf -band 4) + $why + ' id=' + (Hex $r.probe_id) +
            ' version=' + $r.probe_version + ' refusals ' + $r.probe_refusals_before + '->' + $r.probe_refusals_after +
            ' denials ' + $r.probe_denials_before + '->' + $r.probe_denials_after
        '    ' + (SdzFacts $r.probe_facts)
        if ($pf -band 2) {
            '    class=' + $SdzClass[[int]($r.probe_result -band 0xff)] + ' reason=' + (SdzName (($r.probe_result -shr 8) -band 0xff)) +
                '; release ' + (SdzStatus $r.probe_release_status) + '; ' + (SdzResultWord $r.probe_release_result) +
                '; after drop ' + (SdzStatus $r.probe_drop_status)
        }
    }
    if ($fl -band 2) {
        '  page id=' + (Hex $r.id) + ' layout=' + $r.layout + ' ' + (SdzStatus $r.status) + ' generation=' + $r.generation +
            ' revokes=' + $r.revokes_page + ' refusals=' + $r.refusals + ' leaseMs=' + $r.lease_ms
        '  ' + (SdzResultWord $r.result) + '; REASONS reason=' + (SdzName ($r.reasons -band 0xff)) + ' lastRevoke=' +
            (SdzName (($r.reasons -shr 8) -band 0xff)) + ' lastResult=' + (($r.reasons -shr 16) -band 0xff)
        '  ' + (SdzFacts $r.facts)
        $dn = for ($i = 0; $i -lt $r.deny.Count; $i++) { if ($r.deny[$i]) { (SdzName $i) + '=' + $r.deny[$i] } }
        '  page DENIALS=' + $r.denials + ' DENY ' + ($dn -join ' ')
        '  lastQuiesce reason=' + $SdzQuiesce[[int]([Math]::Min(($r.last_quiesce -band 0xff), 14))] + ' detail=0x' + (($r.last_quiesce -shr 8) -band 0xff).ToString('x2') +
            ' applied=' + (($r.last_quiesce -shr 16) -band 0xffff) + ' reentryLows(lows driven for a quiesce re-entry)=' + $r.reentry_lows
        '  tick gaps: uncovered max=' + $r.tick_gap_max_us + 'us long=' + $r.tick_gaps_long + ' covered max=' + $r.tick_gap_max_covered_us +
            'us long=' + $r.tick_gaps_long_covered + ' since clear max=' + $r.tick_gap_max_read_us + 'us lockSkips=' + $r.tick_skips
        $seen = [int]$r.long_gaps_seen
        $lg = for ($k = 1; $k -le [Math]::Min($seen, 8); $k++) {
            $i = ($seen - $k) % 8
            $d = $r.long_gap[5 * $i]; $w = $r.long_gap[5 * $i + 1]; $fo = $r.long_gap[5 * $i + 2]
            $un = $r.long_gap[5 * $i + 3]; $cr = [int]$r.long_gap[5 * $i + 4]
            $qs = for ($b = 0; $b -lt 15; $b++) { if ($w -band (1 -shl $b)) { $SdzQuiesce[$b] } }
            $d.ToString() + 'us(uncovered ' + $un + 'us, cover=' + $(if ($cr -lt 15) { $SdzQuiesce[$cr] } else { 'none' }) +
                ', q=' + (($w -shr 16) -band 0x7fff) + $(if ($qs) { ' ' + ($qs -join '+') } else { '' }) +
                $(if ($fo -ne 0x7fffffffL) { ' first@' + $fo + 'us' } else { '' }) + ')'
        }
        '  long gaps seen=' + $seen + ' newest first: ' + ($lg -join ' ')
        $cg = for ($i = 0; $i -lt 15; $i++) { if ($r.covered_gap_max_us[$i]) { $SdzQuiesce[$i] + '=' + $r.covered_gap_max_us[$i] + 'us' } }
        '  covered gap max by reason ' + ($cg -join ' ')
        $q = for ($i = 0; $i -lt 14; $i++) { if ($r.quiesce_revokes[$i] -or $r.quiesce_idle[$i]) { $SdzQuiesce[$i] + '=' + $r.quiesce_revokes[$i] + '/' + $r.quiesce_idle[$i] } }
        '  quiesce revokes/idle ' + ($q -join ' ')
        '  accessTimeouts=' + $r.access_timeouts + ' gpioViolations=' + $r.gpio_violations + ' linkFaults=' + $r.link_faults +
            ' inhibitsCleared=' + $r.inhibits_cleared
        $pg = for ($i = 0; $i -lt 16; $i++) {
            if ($r.poll_gap_max_us[$i] -or $r.poll_gap_max_read_us[$i] -or $r.poll_gap_max_covered_us[$i]) {
                'cpu' + $i + '=' + $r.poll_gap_max_us[$i] + '/' + $r.poll_gap_max_read_us[$i] + '/' + $r.poll_gap_max_covered_us[$i] + 'us'
            }
        }
        $mx = ($r.poll_gap_max_us | Measure-Object -Maximum).Maximum
        '  poll gap max (L5 pass line <= 40000us on any CPU) max=' + $mx + 'us; uncovered/since clear/covered ' + ($pg -join ' ')
    }
    $gk = for ($i = 0; $i -lt $r.gate_refused.Count; $i++) { $SdzGateKind[$i] + '=' + $r.gate_refused[$i] }
    $lr = $r.gate_last_refused
    '  amp-write gate plans=' + $r.gate_plans + ' ops=' + $r.gate_ops + ' clamped=' + $r.gate_clamped + ' refusedPlans=' + $r.gate_refused_plans +
        ' ioFailed=' + $r.gate_io_failed + '; gate refused ' + ($gk -join ' ') +
        $(if ($lr) { '; last refused reg=0x' + ($lr -band 0xff).ToString('x2') + ' amp=' + (($lr -shr 8) -band 0xff) + ' kind=' + (($lr -shr 16) -band 0xff) +
            ' why=' + $SdzGateKind[[int](($lr -shr 24) -band 0xff)] } else { '' })
    if ($r.clk_flags -band 1) {
        $it = [double]$r.clk_it_delta_lo + 4294967296.0 * $r.clk_it_delta_hi
        $cn = [double]$r.clk_cnt_delta_lo + 4294967296.0 * $r.clk_cnt_delta_hi
        $itS = $it * 1e-7
        $cnS = if ($r.clk_cntfrq) { $cn / $r.clk_cntfrq } else { 0 }
        $ratio = if ($itS -gt 0) { $cnS / $itS } else { 0 }
        '  clock ratio CNTVCT/interrupt time = ' + $ratio.ToString('F6') + ' (interrupt ' + $it + ' x100ns = ' + $itS.ToString('F6') + ' s; CNTVCT ' + $cn +
            ' at CNTFRQ ' + $r.clk_cntfrq + ' Hz = ' + $cnS.ToString('F6') + ' s)'
    } else { '  clock ratio not sampled' }
} else { 'SdzGuardRcpt none' }
# SpkB3Rcpt (speaker build): the B3 "prepare without run" step (struct ss_b3_rcpt, speaker_supervisor.h).
$b3 = $p.SpkB3Rcpt
if ($b3) {
    $w = 0..(($b3.Length / 4) - 1) | ForEach-Object { [int64][BitConverter]::ToUInt32($b3, 4 * $_) }
    $B3Step = @('NONE', 'RELEASE', 'INIT', 'FLOOR', 'READBACK', 'PULSE', 'REGRANT', 'SHUTDOWN', 'DROP', 'DONE')
    $B3Result = @('OK', 'NOT_ALLOWED', 'REFUSED', 'IO', 'GATE')
    function B3Hex($v) { if ($v -eq 0xffffffffL) { return 'not read' } return '0x' + $v.ToString('x2') }
    'SpkB3Rcpt v' + $w[0] + ' stage=' + (StageName $w[1]) +
        ' step=' + $B3Step[[int][Math]::Min($w[2], 9)] + ' result=' + $B3Result[[int][Math]::Min($w[3], 4)] +
        ' release=' + $SdzClass[[int][Math]::Min($w[4], 4)] + '(' + (SdzName $w[5]) + ') regrant=' + $SdzClass[[int][Math]::Min($w[6], 4)] +
        '(' + (SdzName $w[7]) + ') grants=' + $w[8] + ' drops=' + $w[9] + ' dropsFailed=' + $w[10]
    # Expected read-back (review track A item 7; the J313 TAS2770 backend): PAGE 0, PLAY_CFG2 the lock floor (B3
    # writes the floor in every build), PWR_CTRL shutdown with V/I sense powered; the pulse writes the mute
    # value and reads it back kept, or 0x00 when the SDZ pulse reset the part (both are answers, not failures).
    $B3Expect = @{PAGE = 0x00; PLAY_CFG2 = 0xc8; PWR_CTRL = 0x02; PULSE = 0xc9}
    $fails = 0
    function B3Judge($name, $v, $want) {
        if ($v -eq $want) { return $name + '=' + (B3Hex $v) + ' PASS' }
        $script:fails++
        return $name + '=' + (B3Hex $v) + ' FAIL (want ' + (B3Hex $want) + ')'
    }
    for ($a = 0; $a -lt 2; $a++) {
        $pr = $w[18 + $a]
        $pulse = if ($pr -eq $B3Expect.PULSE) { 'PASS (registers kept)' } elseif ($pr -eq 0) { 'PASS (registers reset by the pulse)' } else { $fails++; 'FAIL (want 0xc9 or 0x00)' }
        '  amp' + $a + ' after init+floor: ' + (B3Judge 'PAGE' $w[11 + 3 * $a] $B3Expect.PAGE) + ', ' +
            (B3Judge 'PLAY_CFG2' $w[12 + 3 * $a] $B3Expect.PLAY_CFG2) + ', ' + (B3Judge 'PWR_CTRL' $w[13 + 3 * $a] $B3Expect.PWR_CTRL) +
            '; SDZ pulse: wrote ' + (B3Hex $w[17]) + ', read back ' + (B3Hex $pr) + ' ' + $pulse
    }
    if ($w[17] -ne $B3Expect.PULSE) { $fails++; '  pulse value FAIL (wrote ' + (B3Hex $w[17]) + ', want 0xc9)' }
    if ($w[3] -ne 0 -or $w[2] -ne 9) { $fails++; '  sequence FAIL (step ' + $B3Step[[int][Math]::Min($w[2], 9)] + ', result ' + $B3Result[[int][Math]::Min($w[3], 4)] + ')' }
    if ($w[8] -ne $w[9] -or $w[10] -ne 0) { $fails++; '  SDZ FAIL (grants ' + $w[8] + ', drops ' + $w[9] + ', drops failed ' + $w[10] + ')' }
    if ($w[20] -ne 0 -or $w[21] -ne 0) { $fails++ }
    '  gate refusedPlans=' + $w[20] + ' ioFailed=' + $w[21]
    'B3 verdict: ' + $(if ($fails -eq 0) { 'PASS' } else { 'FAIL (' + $fails + ')' })
} else { 'SpkB3Rcpt none' }

# SpkAmpRcpt (speaker build): the stream-path amp read-back (struct ss_amp_rb, speaker_supervisor.h; first-sound
# review C3).  Expected while playing at S on J313 (TAS2770 backend): PLAY_CFG2 0x3c (S) or more attenuation,
# PLAY_CFG0 0x0a (gain step 10 = 16 dBV), PWR_CTRL 0x00 (ACTIVE); LAT_INT0/1 equal to the baseline read before
# ACTIVE (0x00 expected).  last_result FAULT names a latched fault that took the speakers down.
$ar = $p.SpkAmpRcpt
if ($ar) {
    $w = 0..(($ar.Length / 4) - 1) | ForEach-Object { [int64][BitConverter]::ToUInt32($ar, 4 * $_) }
    $RbWhy = @('NONE', 'PRE_ACTIVE', 'ACTIVE', 'PERIODIC', 'STOP')
    $RbRes = @('OK', 'SKIPPED(no grant)', 'IO', 'REVOKED(ask again)', 'FAULT(latched)', 'REFUSED(gate)',
        'LEVEL(volume louder than held or wrong gain, amps down)')
    $AmpSt = @('OFF', 'SHUT', 'ACTIVE')
    $DvcSt = @('UNKNOWN', 'FLOOR', 'OPEN', 'CEIL')
    function RbHex($v) { if ($v -eq 0xffffffffL) { return 'not read' } return '0x' + $v.ToString('x2') }
    'SpkAmpRcpt v' + $w[0] + ' stage=' + (StageName $w[1]) +
        ' reads=' + $w[2] + ' readFail=' + $w[3] + ' faults=' + $w[4] + ' unnamedNew=' + $w[5] +
        ' last=' + $RbWhy[[int][Math]::Min($w[6], 4)] + '/' + $RbRes[[int][Math]::Min($w[7], 6)] +
        ' t=' + ((($w[9] -shl 32) -bor $w[8]) / 10000) + 'ms'
    for ($a = 0; $a -lt 2; $a++) {
        $o = 10 + 5 * $a
        '  amp' + $a + ': PLAY_CFG2=' + (RbHex $w[$o]) + ' PLAY_CFG0=' + (RbHex $w[$o + 1]) + ' PWR_CTRL=' + (RbHex $w[$o + 2]) +
            ' LAT_INT0=' + (RbHex $w[$o + 3]) + ' LAT_INT1=' + (RbHex $w[$o + 4]) +
            ' (baseline before ACTIVE ' + (RbHex $w[20 + 2 * $a]) + '/' + (RbHex $w[21 + 2 * $a]) + ')'
    }
    $m = $w[24]
    '  model sdz=' + ($m -band 1) + ' fault=' + (($m -shr 1) -band 1) + ' sense=' + (($m -shr 2) -band 1) +
        ' sdzDenied=' + (($m -shr 3) -band 1) + ' dropFailed=' + (($m -shr 4) -band 1) + ' i2cFailed=' + (($m -shr 5) -band 1) +
        ' amp=' + $AmpSt[[int][Math]::Min((($m -shr 8) -band 0xf), 2)] + ' dvc=' + $DvcSt[[int][Math]::Min((($m -shr 12) -band 0xf), 3)] +
        ' prot=' + (($m -shr 16) -band 0xf) + ' linkHw=' + (($m -shr 20) -band 0xf) + ' lease=' + (($m -shr 24) -band 0xf) +
        ' linkWanted=' + (($m -shr 28) -band 0xf) + ' heldDvc=' + (RbHex $w[25]) + ' protState=' + $w[26]
} else { 'SpkAmpRcpt none' }

# SpkCircuitRcpt (speaker build): the speaker circuit's DeviceAdd outcome {last step, NTSTATUS}; 522/0x0 = created
# with its volume and mute elements (added to the device in PrepareHardware only with SpeakerProtection 1: AddStep 302).
$sc = $p.SpkCircuitRcpt
if ($sc) {
    'SpkCircuitRcpt step=' + [BitConverter]::ToUInt32($sc, 0) + ' status=0x' + [BitConverter]::ToUInt32($sc, 4).ToString('x8') +
        $(if ([BitConverter]::ToUInt32($sc, 0) -eq 522 -and [BitConverter]::ToUInt32($sc, 4) -eq 0) { ' (created)' } else { ' (no speaker circuit)' })
} else { 'SpkCircuitRcpt none' }

# ---------------------------------------------------------------------------------------------------------------------
# Receipts package after EXP2770 (docs/drivers/audio/FIRST_SOUND_EXP2770_ANALYSIS.md section 5, sheet S-RCPT): every
# value checked against the expected-values table below - EXP2770's plan, and Linux's where it applies.  PASS/FAIL
# per entry and one verdict.  The tables are pinned to the C plans by tests/test_apple_audio_windows_package.py.
#   SpkLinkRcpt (struct aa_spk_link_rcpt) v2: 10 x u32 header {version, point, seq, flags, count, skipped, echoes,
#     echo_failed, read_ok[2] (bit per entry: read at the capture)}, then 61 entries {addr, written, mask, read}.
#   Every receipt ends with the 24-byte instance trailer {magic 'AAIN', version, instance u64, boot time u64}; the
#   current one is AaInstance.  A receipt whose trailer differs (an earlier boot or driver instance) is STALE: its
#   checks are not counted and the verdict fails (EXP2772: a stale amp receipt was read as current).
#   SpkAmpRcpt v2 (struct ss_amp_rb): the v1 words above, then at byte 108: regs_count, regs[32], written[2][32],
#     written_mask[2], diag_reads, diag_fail, slot[3] {seq, time_lo, time_hi, ok[2], val[2][32]} (PRE_ACTIVE,
#     PERIODIC, STOP).
#   SpkPcmRcpt v2 (struct aa_spk_pcm_rcpt, 288 B): version, chunks, last_completion, first_at, max[2], min[2], or[2],
#     and[2], max_step[2], jumps[2], first[16] (all over the window across the boundary only); at 128: window,
#     windows, lead_seen, lead_none, lead_min, lead_max, lead_last (frames), events, ev[8] {completion, offset
#     (frames from the boundary, signed), step, channel}.  v1 (128 B, whole-chunk analysis) misreads a timer-driven
#     engine lead above one chunk as jumps (EXP2774): a v1 receipt is printed but not judged.
# Link rules: EQ read == value; MASK (read & mask) == value; GE read >= value; REC recorded only; PTE (read & 3) == 3
# and read == written; PTEHI (read & 0xfff00) == 0xfff00 and read == written; DESC written IOVA inside the speaker
# slots; DLEN written length a whole number of frames, > 0, <= 0x40000.  When: ANY, LINK (flag 1), RUN (flag 4).
# W1C = a write-1-to-clear register: its written value is not compared.
# BEGIN S-RCPT LINK TABLE
$SlrTable = @(
    @(0, 'FE.STATUS', 0x38404000L, 'MASK', 'LINK', 0x1L, 0x1L, ''),
    @(1, 'FE.MCLK_CONF', 0x38404004L, 'EQ', 'LINK', 0xffffffffL, 0x100L, ''),
    @(2, 'FE.SYNCGEN_STATUS', 0x38404100L, 'MASK', 'LINK', 0x1L, 0x1L, ''),
    @(3, 'FE.SYNCGEN_MCLK_SEL', 0x38404104L, 'EQ', 'LINK', 0xffffffffL, 0x2L, ''),
    @(4, 'FE.SYNCGEN_HI', 0x38404108L, 'EQ', 'LINK', 0xffffffffL, 0x7fL, ''),
    @(5, 'FE.SYNCGEN_LO', 0x3840410cL, 'EQ', 'LINK', 0xffffffffL, 0x7fL, ''),
    @(6, 'FE.TX_STATUS', 0x38404300L, 'MASK', 'RUN', 0x3L, 0x1L, ''),
    @(7, 'FE.TX_CONF', 0x38404304L, 'MASK', 'LINK', 0x771ffL, 0x27107L, 'same; bits outside 0x771ff: residue'),
    @(8, 'FE.TX_BITSTART', 0x38404308L, 'EQ', 'LINK', 0xffffffffL, 0x1L, 'same (I2S)'),
    @(9, 'FE.TX_SLOTMASK0', 0x3840430cL, 'EQ', 'LINK', 0xffffffffL, 0xffffffffL, ''),
    @(10, 'FE.TX_SLOTMASK1', 0x38404310L, 'EQ', 'LINK', 0xffffffffL, 0xfffffffcL, ''),
    @(11, 'FE.TX_SLOTMASK2', 0x38404314L, 'EQ', 'LINK', 0xffffffffL, 0xffffffffL, ''),
    @(12, 'FE.TX_SLOTMASK3', 0x38404318L, 'EQ', 'LINK', 0xffffffffL, 0xffffff00L, ''),
    @(13, 'FE.RX_CONF', 0x38404408L, 'MASK', 'LINK', 0x400L, 0x0L, 'same (IB_IF: no BCLK_POL)'),
    @(14, 'FE.RX_BITSTART', 0x3840440cL, 'EQ', 'LINK', 0xffffffffL, 0x1L, ''),
    @(15, 'FE.INTSTATE', 0x38404700L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(16, 'FE.INTMASK', 0x38404704L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(17, 'P0.ENABLES', 0x38400600L, 'MASK', 'LINK', 0xeL, 0xeL, ''),
    @(18, 'P0.CLOCK_SEL', 0x38400604L, 'EQ', 'LINK', 0xffffffffL, 0x200L, ''),
    @(19, 'P0.DATA_SEL', 0x38400608L, 'EQ', 'LINK', 0xffffffffL, 0x4L, ''),
    @(20, 'P1.ENABLES', 0x38404600L, 'MASK', 'LINK', 0xeL, 0xeL, ''),
    @(21, 'P1.CLOCK_SEL', 0x38404604L, 'EQ', 'LINK', 0xffffffffL, 0x200L, ''),
    @(22, 'P1.DATA_SEL', 0x38404608L, 'EQ', 'LINK', 0xffffffffL, 0x4L, ''),
    @(23, 'HP.ENABLES', 0x38408600L, 'REC', 'ANY', 0x0L, 0x0L, 'headphone port (contrast)'),
    @(24, 'HP.CLOCK_SEL', 0x38408604L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(25, 'HP.DATA_SEL', 0x38408608L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(26, 'SW.ADAPTER_A_FE', 0x38308000L, 'MASK', 'LINK', 0xbfffffffL, 0x204040L, 'S32_LE: same; S24_LE: pad 8. Bit 30 reads 1 in every adapter (reset 0x40400000), written 0 by Linux and us: read-only, recorded'),
    @(27, 'SW.ADAPTER_B_FE', 0x3830c000L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(28, 'SW.ADAPTER_A_HP', 0x38300000L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(29, 'NCO.CTRL', 0x3b048000L, 'MASK', 'LINK', 0x80000000L, 0x80000000L, 'same: clk-apple-nco RMW of bit 31 only; other bits (EXP2772 bits 20-21) kept, compare NCO0.CTRL'),
    @(30, 'NCO.DIV', 0x3b048004L, 'EQ', 'LINK', 0xffffffffL, 0x45eL, '12.288 MHz'),
    @(31, 'NCO.INC1', 0x3b048008L, 'EQ', 'LINK', 0xffffffffL, 0x5ad200L, ''),
    @(32, 'NCO.INC2', 0x3b04800cL, 'EQ', 'LINK', 0xffffffffL, 0xff9f5200L, ''),
    @(33, 'NCO.ACCINIT', 0x3b048010L, 'EQ', 'LINK', 0xffffffffL, 0x80000000L, ''),
    @(34, 'AD.TX_SRAM_SIZE', 0x38200094L, 'GE', 'ANY', 0x0L, 0x1000L, 'H1: TX block 1 needs >= 0x1000'),
    @(35, 'AD.RX_SRAM_SIZE', 0x38200098L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(36, 'AD.CHAN_CTL', 0x38208800L, 'MASK', 'LINK', 0x1L, 0x0L, 'apple-admac writes RST_RINGS then 0 and never reads it; bits 16/18 while running: status, recorded'),
    @(37, 'AD.CHAN_INTSTATUS', 0x38208814L, 'MASK', 'ANY', 0x40L, 0x0L, 'W1C: ERR clear'),
    @(38, 'AD.CHAN_INTMASK', 0x38208824L, 'MASK', 'RUN', 0x41L, 0x41L, ''),
    @(39, 'AD.BUS_WIDTH', 0x38208840L, 'MASK', 'RUN', 0xffL, 0x12L, ''),
    @(40, 'AD.CARVEOUT', 0x38208850L, 'EQ', 'RUN', 0xffffffffL, 0x08000800L, 'TX SRAM block 1'),
    @(41, 'AD.FIFOCTL', 0x38208854L, 'EQ', 'RUN', 0xffffffffL, 0xc00060L, ''),
    @(42, 'AD.RESIDUE', 0x38208864L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(43, 'AD.DESC_RING', 0x38208870L, 'MASK', 'ANY', 0x400L, 0x0L, 'ring ERR clear'),
    @(44, 'AD.REPORT_RING', 0x38208874L, 'MASK', 'ANY', 0x400L, 0x0L, 'ring ERR clear'),
    @(45, 'AD.GLOBAL_INTSTATE', 0x38200054L, 'REC', 'ANY', 0x0L, 0x0L, ''),
    @(46, 'DART.ENABLED_STREAMS', 0x350040fcL, 'MASK', 'ANY', 0x4L, 0x4L, 'stream 2'),
    @(47, 'DART.TCR2', 0x35004108L, 'EQ', 'ANY', 0xffffffffL, 0x80L, 'translate, no bypass'),
    @(48, 'DART.TTBR2_0', 0x35004220L, 'MASK', 'ANY', 0x80000000L, 0x80000000L, ''),
    @(49, 'DART.CONFIG', 0x35004060L, 'MASK', 'ANY', 0x8000L, 0x0L, 'not locked'),
    @(50, 'PTE.SLOT4.LO', 0x200000L, 'PTE', 'RUN', 0x0L, 0x0L, ''),
    @(51, 'PTE.SLOT4.HI', 0x200000L, 'PTEHI', 'RUN', 0x0L, 0x0L, ''),
    @(52, 'PTE.SLOT5.LO', 0x240000L, 'PTE', 'RUN', 0x0L, 0x0L, 'second ACX packet only (event-driven); unwritten = 0'),
    @(53, 'PTE.SLOT5.HI', 0x240000L, 'PTEHI', 'RUN', 0x0L, 0x0L, 'second ACX packet only (event-driven); unwritten = 0'),
    @(54, 'DESC0.IOVA', 0x0L, 'DESC', 'RUN', 0x0L, 0x0L, ''),
    @(55, 'DESC0.LEN', 0x0L, 'DLEN', 'RUN', 0x0L, 0x0L, ''),
    @(56, 'DESC1.IOVA', 0x0L, 'DESC', 'RUN', 0x0L, 0x0L, ''),
    @(57, 'DESC1.LEN', 0x0L, 'DLEN', 'RUN', 0x0L, 0x0L, ''),
    @(58, 'PTE.SLOT4B.LO', 0x204000L, 'PTE', 'RUN', 0x0L, 0x0L, 'second 16 KiB page of slot 4 (a one-packet ring > 16 KiB)'),
    @(59, 'PTE.SLOT4B.HI', 0x204000L, 'PTEHI', 'RUN', 0x0L, 0x0L, 'second 16 KiB page of slot 4'),
    @(60, 'NCO0.CTRL', 0x3b044000L, 'REC', 'ANY', 0x0L, 0x0L, 'headphone NCO (contrast for bits 20-21)')
)
# END S-RCPT LINK TABLE
# Amp rules: EQ / MASK against the left (amp 0) or right (amp 1) value, in every slot read; PWR = PWR_CTRL 0x02
# (shutdown) before ACTIVE and 0x00 (ACTIVE) after; DVC = PLAY_CFG2 0xc8 (the floor) before ACTIVE, and after it
# the stage: floor build 0xc8, silent build at least 0xbf, S build at least 0x3c; LAT = 0 (and not above the pre-ACTIVE baseline); REC only.
# The written byte (the executed plans) is compared too where a plan writes the register.
# BEGIN S-RCPT AMP TABLE
$SarTable = @(
    @(0x00, 'PAGE', 'EQ', 0xffL, 0x00L, 0x00L, ''),
    @(0x02, 'PWR_CTRL', 'PWR', 0xffL, 0x00L, 0x00L, 'sense power by DAPM switches'),
    @(0x03, 'PLAY_CFG0', 'EQ', 0xffL, 0x0aL, 0x0aL, 'gain step 10 = 16 dBV, as macaudio j313'),
    @(0x04, 'PLAY_CFG1', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x05, 'PLAY_CFG2', 'DVC', 0xffL, 0x00L, 0x00L, ''),
    @(0x07, 'MSC_CFG0', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x0a, 'TDM_CFG0', 'MASK', 0x2fL, 0x06L, 0x06L, 'same: 48k, ramp 44.1/48, FPOL bit0 = 0'),
    @(0x0b, 'TDM_CFG1', 'EQ', 0xffL, 0x03L, 0x03L, 'same: RX offset 1, falling edge'),
    @(0x0c, 'TDM_CFG2', 'EQ', 0xffL, 0x1eL, 0x1eL, 'Linux 0x0a (S24_LE) / 0x0e (S32_LE): RX_SCFG 00, RXW 24/32'),
    @(0x0d, 'TDM_CFG3', 'EQ', 0xffL, 0x00L, 0x11L, 'same: slot 0 / slot 1'),
    @(0x0e, 'TDM_CFG4', 'MASK', 0x30L, 0x20L, 0x20L, 'same: idle zero (keeper 1, fill 0)'),
    @(0x0f, 'TDM_CFG5', 'MASK', 0x7fL, 0x42L, 0x46L, 'same: V sense slot 2 / 6'),
    @(0x10, 'TDM_CFG6', 'MASK', 0x7fL, 0x40L, 0x44L, 'same: I sense slot 0 / 4'),
    @(0x11, 'TDM_CFG7', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x1b, 'BO_PRV0', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x20, 'INT_MASK0', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x21, 'INT_MASK1', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x22, 'LIVE_INT0', 'REC', 0x0L, 0x0L, 0x0L, 'live flags, bits named by tas2770.h'),
    @(0x23, 'LIVE_INT1', 'REC', 0x0L, 0x0L, 0x0L, 'live flags, bits named by tas2770.h'),
    @(0x24, 'LAT_INT0', 'LAT', 0xffL, 0x00L, 0x00L, ''),
    @(0x25, 'LAT_INT1', 'LAT', 0xffL, 0x00L, 0x00L, ''),
    @(0x27, 'VBAT_MSB', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x28, 'VBAT_LSB', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x29, 'TEMP_MSB', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x2a, 'TEMP_LSB', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x30, 'INT_CFG', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x31, 'DIN_PD', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x32, 'MISC_IRQ', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x3c, 'CLK_CFG', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x77, 'TDM_CLK_DETC', 'REC', 0x0L, 0x0L, 0x0L, 'TDM_DET: expect SBCLK/FS 256 and 44.1/48 kHz = 0x43 (datasheet FS_RATIO[6:3]=8, FS_RATE_V[2:0]=3)'),
    @(0x7d, 'REV', 'REC', 0x0L, 0x0L, 0x0L, ''),
    @(0x7f, 'BOOK', 'EQ', 0xffL, 0x00L, 0x00L, '')
)
# END S-RCPT AMP TABLE
$RcptFail = 0
$RcptPass = 0
$CurInst = $p.AaInstance
function InstOf($b) {
    if (-not $b -or $b.Length -lt 24) { return $null }
    $o = $b.Length - 24
    if ([BitConverter]::ToUInt32($b, $o) -ne 0x4e494141) { return $null }
    return @([BitConverter]::ToUInt64($b, $o + 8), [BitConverter]::ToUInt64($b, $o + 16))
}
function InstState($b) {
    $i = InstOf $b
    if ($null -eq $i) { return 'NO-ID' }
    $c = InstOf $CurInst
    if ($null -eq $c) { return 'NO-CURRENT' }
    if ($i[0] -eq $c[0] -and $i[1] -eq $c[1]) { return 'CURRENT' }
    return 'STALE'
}
function InstText($b) {
    $i = InstOf $b
    if ($null -eq $i) { return 'instance=none' }
    return 'instance=0x' + $i[0].ToString('x16') + ' boot=' + [DateTime]::FromFileTimeUtc([int64]$i[1]).ToString('yyyy-MM-ddTHH:mm:ssZ') +
        ' ' + (InstState $b)
}
$ci = InstOf $CurInst
'AaInstance ' + $(if ($ci) { '0x' + $ci[0].ToString('x16') + ' boot=' + [DateTime]::FromFileTimeUtc([int64]$ci[1]).ToString('yyyy-MM-ddTHH:mm:ssZ') } else { 'none (a package before 0.1.12.18)' })
'Receipt instances:'
foreach ($n in 'StreamRcptTx', 'StreamRcptRx', 'StreamRcptSpk', 'PosRcptTx', 'PosRcptRx', 'PosRcptSpk', 'JackRcpt', 'SdzGuardRcpt',
               'SpkB3Rcpt', 'SpkAmpRcpt', 'SpkCircuitRcpt', 'SpkVolRcpt', 'SpkLinkRcpt', 'SpkPcmRcpt', 'SpkSenseRcpt', 'SpkRingRcpt', 'SpkDmaRcpt', 'SpkDartRcpt', 'SpkShadowRcpt', 'SpkFeedRcpt', 'SpkGuardTestRcpt', 'SpkDartTestRcpt') {
    if ($p.$n) { '  ' + $n.PadRight(15) + ' ' + (InstText $p.$n) }
}
# SpkDartTestRcpt v1 (S-RING test package only, struct aa_spk_dart_test_rcpt, 352 B + trailer): the two switches at the last
# mapping of the speaker ring, and TCR/TTBR of all 16 streams just before it.  8 u32, tcr[16] at 32, ttbr[16][4] at 96.
$dt = $p.SpkDartTestRcpt
if ($dt -and (InstState $dt) -ne 'CURRENT') { 'SpkDartTestRcpt ' + (InstText $dt) + ' - not judged' }
elseif ($dt -and $dt.Length -ge 352 -and [BitConverter]::ToUInt32($dt, 0) -eq 1) {
    $g = 0..87 | ForEach-Object { [int64][BitConverter]::ToUInt32($dt, 4 * $_) }
    $dtP = if ($g[3] -le 2) { @('normal 0x200000', 'free 0x300000', 'headphones 0x100000')[[int]$g[3]] } else { 'NOT USABLE (0x' + $g[3].ToString('x8') + ')' }
    $dtF = if ($g[4] -eq 0) { 'no' } elseif ($g[6] -eq 0) { 'yes, done' } elseif ($g[6] -eq 0xffffffffL) { 'yes, NOT RUN' } else { 'yes, FAILED 0x' + $g[6].ToString('x8') }
    'DART TEST: mapping ' + $g[2] + ', device address: ' + $dtP + ', all streams invalidated: ' + $dtF + ', status 0x' + $g[5].ToString('x8') + $(if ($g[5] -eq 0x80000011L) { ' (address in use)' })
    '  before it: ENABLED_STREAMS=0x' + $g[7].ToString('x8')
    for ($s = 0; $s -lt 16; $s++) {
        $t4 = 0..3 | ForEach-Object { $g[24 + 4 * $s + $_] }
        if ($g[8 + $s] -or ($t4 | Where-Object { $_ })) { '  stream ' + $s + ': TCR=0x' + $g[8 + $s].ToString('x8') + ' TTBR=' + (($t4 | ForEach-Object { '0x' + $_.ToString('x8') }) -join ' ') }
    }
    # Sheet S-RING part A4, gate before the run with SpeakerDartFlushAll=1 (review C1): judged on the baseline run only.  A
    # stream other than the driver's that translates or bypasses AND has a valid table may still use tables in memory that
    # has been given away; dropping its cached translations would make the hardware read them again.
    $why = @()
    if ($g[3] -ne 0 -or $g[4] -ne 0 -or $g[5] -ne 0) { $why += 'not the receipt of a good baseline run (place 0, FlushAll 0, status 0)' }
    if ($g[7] -eq 0xffffffffL) { $why += 'registers not read' }
    for ($s = 0; $s -lt 16; $s++) {
        $v = @(0..3 | Where-Object { $g[24 + 4 * $s + $_] -band 0x80000000L }).Count
        if ($s -ne 2 -and ($g[8 + $s] -band 0x1180) -and $v) { $why += 'stream ' + $s + ' is on and has a table' }
        if ($s -eq 2 -and (($g[8 + $s] -band 0x1180) -ne 0x80 -or -not $v)) { $why += 'stream 2 is not the working speaker stream' }
    }
    'FULL INVALIDATE: ' + $(if ($why.Count) { 'STOP: ' + ($why -join '; ') } else { 'GO' })
} elseif ($dt) { 'SpkDartTestRcpt: unknown version or size ' + $dt.Length }
# SpkGuardTestRcpt (guard test package only): guard checkpoints 2 and 3 (struct ss_gt_rcpt, speaker_supervisor.h).
$gt = $p.SpkGuardTestRcpt
$gtVer = $(if ($gt -and $gt.Length -ge 152) { [BitConverter]::ToUInt32($gt, 0) } else { 0 })
if ($gtVer -eq 1 -or ($gtVer -eq 2 -and $gt.Length -ge 156)) {
    $g = 0..37 | ForEach-Object { [int64][BitConverter]::ToUInt32($gt, 4 * $_) }
    $GtRes = @('OK', 'NOT_ALLOWED', 'REFUSED', 'IO', 'GATE', 'ARMED', 'NOT_EXPIRED', 'OTHER_REASON', 'AMP_FAULT', 'LOOK_LOST')
    function GtHex($v) { if ($v -eq 0xffffffffL) { return 'not read' } return '0x' + $v.ToString('x2') }
    'SpkGuardTestRcpt v' + $gtVer + ' checkpoint=' + $g[2] + ' stage=' + (StageName $g[1]) + ' result=' + $GtRes[[int][Math]::Min($g[3], 9)] +
        ' volume amp0=' + (GtHex $g[6]) + ' amp1=' + (GtHex $g[7]) + ' ' + (InstText $gt)
    $gtOk = ((InstState $gt) -eq 'CURRENT' -and $g[1] -eq 2 -and $g[3] -eq 0)
    foreach ($v in $g[6], $g[7]) { if ($v -eq 0xffffffffL -or $v -lt 0xc8) { $gtOk = $false } }
    if ($g[2] -eq 2) {
        '  release=' + $SdzClass[[int][Math]::Min($g[4], 4)] + '(' + (SdzName $g[5]) + ') setup=' + $g[8] + ' us; no page access for ' + $g[9] +
            ' us; then m1n1 holds SDZ low=' + $g[10] + ' reason=' + (SdzName $g[11])
        if ($gtVer -ge 2) { '  looks at the page without an answer=' + [BitConverter]::ToUInt32($gt, 152) }
        if ($g[9] -lt 400000 -or $g[10] -ne 1 -or $g[11] -ne 8) { $gtOk = $false }
        '  the time to mute is NOT in this receipt: read it from the transition lines of the m1n1 report'
    } else {
        '  clock off for ' + $g[12] + ' us, back on=' + $g[13]
        $GtS = @('before', 'stopped', 'restarted', 'settled')
        for ($n = 0; $n -lt 4; $n++) {
            '  ' + $GtS[$n].PadRight(9) + ' ' + (@(0, 1 | ForEach-Object { $b = 14 + 6 * $n + 3 * $_
                'amp' + $_ + ' INT_LTCH0=' + (GtHex $g[$b]) + ' INT_LTCH1=' + (GtHex $g[$b + 1]) + ' PWR_CTRL=' + (GtHex $g[$b + 2]) }) -join '; ')
        }
        if ($g[13] -ne 1) { $gtOk = $false }
        for ($k = 0; $k -lt 8; $k++) {
            # over-temperature, over-current; brownout, supply low, supply high.  A register not read proves nothing.
            $l0 = $g[14 + 3 * $k]; $l1 = $g[15 + 3 * $k]
            if ($l0 -eq 0xffffffffL -or $l1 -eq 0xffffffffL) { $gtOk = $false; continue }
            if (($l0 -band 0x03) -or ($l1 -band 0x0e)) {
                $gtOk = $false
                '  AMPLIFIER FAULT ' + $GtS[[Math]::Floor($k / 2)] + ' amp' + ($k % 2) + ' INT_LTCH0=' + (GtHex $l0) + ' INT_LTCH1=' + (GtHex $l1) + ': STOP'
            }
        }
        for ($a = 0; $a -lt 2; $a++) {
            $s0 = $g[14 + 6 + 3 * $a]; $s1 = $g[14 + 18 + 3 * $a]; $m1 = $g[14 + 18 + 3 * $a + 2]
            '  amp' + $a + ': clock error latched while stopped=' + $(if ($s0 -eq 0xffffffffL) { 'not read' } else { [bool]($s0 -band 4) }) +
                ', still latching after the restart=' + $(if ($s1 -eq 0xffffffffL) { 'not read' } else { [bool]($s1 -band 4) }) +
                ', mode after the restart=' + (GtHex $m1)
        }
    }
    'GUARD TEST VERDICT: ' + $(if ($gtOk) { 'PASS (sequence ran as planned)' } else { 'FAIL' })
}
# A receipt from another driver instance (or without an identity) is not judged: one FAIL, then SKIP.
function GateLine($name, $st) { return '  ' + $name + ': ' + $st + ' - not this driver instance; its checks are not counted ' + (RcptMark $false) }
function RcptMark($ok) { if ($ok) { $script:RcptPass++; return 'PASS' } $script:RcptFail++; return 'FAIL' }
function H8($v) { return '0x' + ([int64]$v).ToString('x8') }
$SlrPoints = @('NONE', 'PREPARE', 'START', 'PERIODIC', 'STOP')
$lr = $p.SpkLinkRcpt
if ($lr -and $lr.Length -ge 40 + 61 * 16 -and [BitConverter]::ToUInt32($lr, 0) -ge 2) {
    $h = 0..9 | ForEach-Object { [int64][BitConverter]::ToUInt32($lr, 4 * $_) }
    $lrSt = InstState $lr
    $lrCur = ($lrSt -eq 'CURRENT')
    if (-not $lrCur) { GateLine 'SpkLinkRcpt' $lrSt }
    $lrNone = ($h[2] -eq 0)
    'SpkLinkRcpt v' + $h[0] + ' point=' + $SlrPoints[[int][Math]::Min($h[1], 4)] + ' seq=' + $h[2] + ' flags=' + $h[3] +
        ' (link=' + ($h[3] -band 1) + ' grant=' + (($h[3] -shr 1) -band 1) + ' running=' + (($h[3] -shr 2) -band 1) + ')' +
        ' entries=' + $h[4] + ' skipped=' + $h[5] + ' echoes=' + $h[6] + ' echoFailed=' + $h[7]
    if ($lrNone) { '  no capture in this instance yet (the speaker link never came up): every entry SKIP' }
    foreach ($t in $SlrTable) {
        $o = 40 + 16 * $t[0]
        $addr = [int64][BitConverter]::ToUInt32($lr, $o); $wr = [int64][BitConverter]::ToUInt32($lr, $o + 4)
        $wm = [int64][BitConverter]::ToUInt32($lr, $o + 8); $rd = [int64][BitConverter]::ToUInt32($lr, $o + 12)
        $rule = $t[3]; $when = $t[4]; $m = $t[5]; $v = $t[6]
        $applies = ($when -eq 'ANY') -or ($when -eq 'LINK' -and ($h[3] -band 1)) -or ($when -eq 'RUN' -and ($h[3] -band 4))
        $notRead = -not (($h[8 + [int][Math]::Floor($t[0] / 32)] -shr ($t[0] % 32)) -band 1) -and ($rule -ne 'DESC') -and ($rule -ne 'DLEN')
        if (-not $lrCur -or $lrNone) { $res = 'SKIP' }
        elseif ($addr -ne $t[2]) { $res = (RcptMark $false) + '(address ' + (H8 $addr) + ' != table ' + (H8 $t[2]) + ')' }
        elseif ($rule -eq 'REC' -or -not $applies) { $res = 'REC' }
        elseif ($notRead -and ($rule -eq 'PTE' -or $rule -eq 'PTEHI')) { $res = 'SKIP(no grant)' }
        elseif ($notRead) { $res = (RcptMark $false) + '(not read)' }
        else {
            switch ($rule) {
                'EQ' { $ok = ($rd -eq $v) }
                'MASK' { $ok = (($rd -band $m) -eq $v) }
                'GE' { $ok = ($rd -ge $v) }
                'PTE' { $ok = $(if ($wm -eq 0) { $rd -eq 0 } else { (($rd -band 3) -eq 3) -and ($rd -eq $wr) }) }
                'PTEHI' { $ok = $(if ($wm -eq 0) { $rd -eq 0 } else { (($rd -band 0xfff00) -eq 0xfff00) -and ($rd -eq $wr) }) }
                'DESC' { $ok = ($wm -ne 0) -and ($wr -ge 0x200000) -and ($wr -lt 0x280000) }
                'DLEN' { $ok = ($wm -ne 0) -and ($wr -gt 0) -and (($wr % 8) -eq 0) -and ($wr -le 0x40000) }
                default { $ok = $false }
            }
            # the plan's written value too, where the plan wrote these bits (not for a write-1-to-clear register)
            if ($ok -and ($rule -eq 'EQ' -or $rule -eq 'MASK') -and $wm -ne 0 -and $t[7] -notlike 'W1C*') {
                $cm = $(if ($rule -eq 'EQ') { 0xffffffffL } else { $m }) -band $wm
                if (($wr -band $cm) -ne ($v -band $cm)) { $ok = $false }
            }
            $res = RcptMark $ok
        }
        $extra = ''
        if ($t[0] -eq 7 -and -not $notRead -and ($rd -band (-bnot 0x771ffL) -band 0xffffffffL)) {
            $extra = ' residue=' + (H8 ($rd -band (-bnot 0x771ffL) -band 0xffffffffL))
        }
        '  ' + $t[1].PadRight(22) + ' ' + (H8 $addr) + ' written=' + (H8 $wr) + '/' + (H8 $wm) + ' read=' +
            $(if ($notRead) { 'not read  ' } elseif ($rule -eq 'DESC' -or $rule -eq 'DLEN') { '--        ' } else { H8 $rd }) +
            ' expect=' + $rule + ':' + (H8 $v) + $(if ($rule -eq 'MASK') { '&' + (H8 $m) } else { '' }) + ' ' + $res + $extra +
            $(if ($t[7]) { '  [Linux: ' + $t[7] + ']' } else { '' })
    }
} else { 'SpkLinkRcpt none (or v1: this decoder reads v2)' }

# Amp status bits and fields: TI TAS2770 datasheet SLASEM6E (register map 8.5.2; the Linux tas2770.h names the
# same addresses: INT_LTCH0 0x24, INT_LTCH1 0x25, live 0x22/0x23, MISC_IRQ 0x32, CLK_CGF 0x3c, TDM_CLK_DETC 0x77,
# which the datasheet calls TDM_DET).  Any other set bit is printed as unnamed.
$AmpBits = @{
    0x22 = @{0 = 'OTE(live)'; 1 = 'OCE(live)'; 2 = 'TDM clock error(live)'; 3 = 'limiter active(live)'; 4 = 'VBAT<inflection(live)'; 5 = 'limiter max atten(live)'; 6 = 'limiter inf hold(live)'; 7 = 'limiter mute(live)'}
    0x24 = @{0 = 'OTE over-temperature'; 1 = 'OCE over-current'; 2 = 'TDM clock error'; 3 = 'limiter active'; 4 = 'VBAT below limiter inflection'; 5 = 'limiter max attenuation'; 6 = 'limiter infinite hold'; 7 = 'limiter mute'}
    0x23 = @{0 = 'PDM clock error(live)'; 1 = 'BOUT(live)'; 2 = 'VBAT_UV(live)'; 3 = 'VBAT_OV(live)'; 7 = 'PDM data invalid(live)'}
    0x25 = @{0 = 'PDM clock error'; 1 = 'BOUT brownout'; 2 = 'VBAT_UV under-voltage'; 3 = 'VBAT_OV over-voltage'; 7 = 'PDM audio data invalid'}
    0x77 = @{}
    0x3c = @{}
    0x32 = @{}
}
$AmpRatio = @{0 = 16; 1 = 24; 2 = 32; 3 = 48; 4 = 64; 5 = 96; 6 = 128; 7 = 192; 8 = 256; 9 = 384; 10 = 512; 15 = 'invalid'}
$AmpRate = @{3 = '44.1/48 kHz'; 4 = '88.2/96 kHz'; 5 = '176.4/192 kHz'; 7 = 'error'}
function AmpBitText($reg, $val) {
    if ($reg -eq 0x77) {
        $ra = ($val -shr 3) -band 0xf; $rt = $val -band 7
        $rat = if ($AmpRatio.ContainsKey($ra)) { $AmpRatio[$ra] } else { 'reserved' }
        $rte = if ($AmpRate.ContainsKey($rt)) { $AmpRate[$rt] } else { 'reserved' }
        return '{TDM_DET: detected SBCLK/FS ' + $rat + ', rate ' + $rte + '}'
    }
    if ($reg -eq 0x3c) {
        $ra = ($val -shr 2) -band 0xf
        $rat = if ($AmpRatio.ContainsKey($ra)) { $AmpRatio[$ra] } else { 'reserved' }
        return '{CLOCK_CFG: AUTO_CLK=' + ($val -band 3) + ' (datasheet: 0 auto, 1 manual), manual SBCLK/FS ' + $rat + '; reset 0x0d, never written by Linux or us}'
    }
    if ($reg -eq 0x32) {
        return '{MISC_IRQ: IRQZ ' + $(if ($val -band 0x80) { 'active low' } else { 'active high' }) + ', IRQZ pin ' + $(if ($val -band 1) { 'high (no interrupt pending)' } else { 'low (interrupt pending)' }) + '}'
    }
    $names = @()
    for ($i = 0; $i -lt 8; $i++) {
        if (($val -shr $i) -band 1) {
            if ($AmpBits[$reg].ContainsKey($i)) { $names += $AmpBits[$reg][$i] } else { $names += ('unnamed bit ' + $i) }
        }
    }
    if ($names.Count -eq 0) { return '{no flag}' }
    return '{' + ($names -join ', ') + '}'
}
$ar2 = $p.SpkAmpRcpt
if ($ar2 -and $ar2.Length -ge 108 + 116 + 3 * 84 -and [BitConverter]::ToUInt32($ar2, 0) -ge 2) {
    $stage = [BitConverter]::ToUInt32($ar2, 4)
    $cnt = [int][BitConverter]::ToUInt32($ar2, 108)
    $regs = 0..($cnt - 1) | ForEach-Object { $ar2[112 + $_] }
    $wmask = @([int64][BitConverter]::ToUInt32($ar2, 208), [int64][BitConverter]::ToUInt32($ar2, 212))
    'SpkAmpRcpt v2 registers=' + $cnt + ' extraReads=' + [BitConverter]::ToUInt32($ar2, 216) + ' extraReadFail=' +
        [BitConverter]::ToUInt32($ar2, 220) + ' stage=' + (StageName $stage)
    $SlotNames = @('PRE_ACTIVE', 'PERIODIC', 'STOP')
    $arSt = InstState $ar2
    $arCur = ($arSt -eq 'CURRENT')
    if (-not $arCur) { GateLine 'SpkAmpRcpt' $arSt }
    for ($s = 0; $s -lt 3 -and $arCur; $s++) {
        $so = 224 + 84 * $s
        $seq = [BitConverter]::ToUInt32($ar2, $so)
        if ($seq -eq 0) { '  slot ' + $SlotNames[$s] + ': not read'; continue }
        '  slot ' + $SlotNames[$s] + ' reads=' + $seq
        for ($a = 0; $a -lt 2; $a++) {
            $okm = [int64][BitConverter]::ToUInt32($ar2, $so + 12 + 4 * $a)
            foreach ($t in $SarTable) {
                $k = [Array]::IndexOf([byte[]]$regs, [byte]$t[0])
                if ($k -lt 0) { '    amp' + $a + ' ' + $t[1] + ' ' + (RcptMark $false) + '(not on the read list)'; continue }
                $val = [int64]$ar2[$so + 20 + 32 * $a + $k]
                $read = ($okm -shr $k) -band 1
                $wrote = ($wmask[$a] -shr $k) -band 1
                $wv = [int64]$ar2[144 + 32 * $a + $k]
                $want = $(if ($a -eq 0) { $t[4] } else { $t[5] })
                $rule = $t[2]
                if (-not $read) { $res = $(if ($rule -eq 'REC') { 'REC(not read)' } else { (RcptMark $false) + '(not read)' }) }
                else {
                    switch ($rule) {
                        'EQ' { $ok = ($val -eq $want); if ($wrote) { $ok = $ok -and ($wv -eq $want) }; $res = RcptMark $ok }
                        'MASK' { $ok = (($val -band $t[3]) -eq $want); if ($wrote) { $ok = $ok -and (($wv -band $t[3]) -eq $want) }; $res = RcptMark $ok }
                        'PWR' { $res = RcptMark ($val -eq $(if ($s -eq 0) { 0x02 } else { 0x00 })) }
                        'DVC' { $res = RcptMark $(if ($s -eq 0) { $val -eq 0xc8 } else { $lo = @{ 0 = 0xc8; 1 = 0x3c; 2 = 0xbf }[[int]$stage]; $null -ne $lo -and $val -ge $lo -and $val -le $(if ($stage -eq 0) { 0xc8 } else { 0xc9 }) }) }
                        'LAT' { $res = RcptMark ($val -eq 0) }
                        default { $res = 'REC' }
                    }
                }
                if ($read -and $AmpBits.ContainsKey([int]$t[0])) { $res += ' ' + (AmpBitText ([int]$t[0]) $val) }
                '    amp' + $a + ' ' + ('0x' + ([int]$t[0]).ToString('x2')) + ' ' + $t[1].PadRight(13) + ' read=' +
                    $(if ($read) { '0x' + $val.ToString('x2') } else { '--  ' }) + ' written=' +
                    $(if ($wrote) { '0x' + $wv.ToString('x2') } else { '--  ' }) + ' ' + $res +
                    $(if ($t[6] -and $rule -ne 'REC') { '  [Linux: ' + $t[6] + ']' } elseif ($t[6]) { '  [' + $t[6] + ']' } else { '' })
            }
        }
    }
} else { 'SpkAmpRcpt v2 none' }

$pr = $p.SpkPcmRcpt
$prSt = InstState $pr
if ($pr -and $prSt -ne 'CURRENT') { 'SpkPcmRcpt ' + (InstText $pr); GateLine 'SpkPcmRcpt' $prSt }
if ($pr -and $pr.Length -ge 128 -and $prSt -eq 'CURRENT') {
    $u = 0..31 | ForEach-Object { [int64][BitConverter]::ToUInt32($pr, 4 * $_) }
    $i32 = 0..31 | ForEach-Object { [int64][BitConverter]::ToInt32($pr, 4 * $_) }
    'SpkPcmRcpt v' + $u[0] + ' chunks=' + $u[1] + ' lastCompletion=' + $u[2] + ' firstAt=' + $u[3]
    if ($u[1] -eq 0) { '  no chunk analysed ' + (RcptMark $false) }
    for ($c = 0; $c -lt 2; $c++) {
        $mx = $i32[4 + $c]; $mn = $i32[6 + $c]; $or = $u[8 + $c]; $and = $u[10 + $c]; $st = $u[12 + $c]; $jp = $u[14 + $c]
        '  ch' + $c + ' max=' + (H8 ($mx -band 0xffffffffL)) + ' min=' + (H8 ($mn -band 0xffffffffL)) + ' or=' + (H8 $or) + ' and=' + (H8 $and) +
            ' maxStep=' + (H8 $st) + ' jumps=' + $jp
        '    low byte unused (24 valid bits MSB-aligned): ' + (RcptMark (($or -band 0xff) -eq 0))
        '    within 24-bit full scale (max <= 0x7fffff00, min >= 0x80000100): ' + (RcptMark (($mx -le 0x7fffff00) -and ($mn -ge -0x7fffff00)))
        '    no jump (step > 2^30 between samples): ' + (RcptMark ($jp -eq 0))
    }
    '  first frames (boundary ' + $u[3] + '): ' + (($u[16..31] | ForEach-Object { H8 $_ }) -join ' ')
    if ($u[0] -ge 2 -and $pr.Length -ge 288) {
        $v = 0..39 | ForEach-Object { [int64][BitConverter]::ToUInt32($pr, 128 + 4 * $_) }
        $chunkFrames = 1280
        '  window=' + $v[0] + ' frames each side, boundaries=' + $v[1] + ' events=' + $v[7]
        '  engine lead: chunks with a rewrite boundary=' + $v[2] + ' without=' + $v[3] + ' min/max/last=' + $v[4] + '/' + $v[5] + '/' + $v[6] +
            ' frames (' + ([math]::Round($v[5] / 48.0, 1)) + ' ms max; chunk ' + $chunkFrames + ' = 26.7 ms)'
        '    window valid (lead < 2 x chunk - window): ' + (RcptMark ($v[5] -lt (2 * $chunkFrames - $v[0])))
        for ($e = 0; $e -lt [math]::Min(8, $v[7]); $e++) {
            $o = 160 + 16 * $e
            '    event ' + $e + ': completion=' + [BitConverter]::ToUInt32($pr, $o) + ' offset=' + [BitConverter]::ToInt32($pr, $o + 4) +
                ' frames step=' + (H8 ([BitConverter]::ToUInt32($pr, $o + 8))) + ' ch' + [BitConverter]::ToUInt32($pr, $o + 12)
        }
    } else {
        '  v1 receipt: whole-chunk analysis, not valid when the engine lead exceeds one chunk (EXP2774); not judged'
    }
} elseif (-not $pr) { 'SpkPcmRcpt none' }
'S-RCPT VERDICT: ' + $(if ($RcptFail -eq 0 -and $RcptPass -gt 0) { 'PASS' } elseif ($RcptFail -eq 0) { 'NO DATA' } else { 'FAIL' }) + ' (' + $RcptPass + ' pass, ' + $RcptFail + ' fail)'
# SpkSenseRcpt v3 (struct aa_snr, 2000 B + trailer; v2, 1288 B, is the same without the last block; diagnostic): its own verdict line,
# so the S-RCPT verdict above stays comparable with EXP2774.  Layout: 12 u32 header (version, bytes, chunk_frames,
# chunks, short_chunks, starts, start_status, stops, admac_errors, facts, elapsed_us, max_gap_us), read_ok[3] u32,
# reg[3][24] u32 (points BEFORE / STARTED / STOP), ch[4] x 40 B at 348 (mean_q8 i32, ac_rms_q8, fund_rms_q8,
# resid_rms_q8, thdn_ppm, thdn_ppm_max, ac_rms_q8_min, ac_rms_q8_max, min i16, max i16, rail_hits: all chunks), raw
# 64 x 4 i16 at 508; v2: active_chunks at 1020, other_chunks at 1024, act[4] x 16 B at 1028 (ac_rms_q8_min/max,
# rail_hits, thdn_ppm_max: ACTIVE chunks), thd_ppm[2] at 1092 (harmonics 2..10 of the V channels), v_ch[2] u8 at 1108,
# fund_e[4] u64 at 1112, harm_e[2][9] u64 at 1144 (sums over the ACTIVE chunks).  Channels: L I, L V, R I, R V.
# v3: coh_chunks[2] u32 at 1288, coh_f[2 banks][4 ch][cos, sin] i64 at 1296, coh_h[2 banks][2 V][h2..h10][cos, sin] i64
# at 1424: phase-coherent sums (LSB x 256) over the ACTIVE chunks of the last capture.
# A chunk is ACTIVE when the amps were ACTIVE over all of it (the driver's tag); the floor, rails and distortion lines
# are judged from ACTIVE chunks, the all-chunk values printed beside them.  Broadband THD+N is noise-limited at the
# allowed levels (EXP2780: floor 7..10 LSB rms) and is recorded, not judged; THD(harmonics) is judged.
# Pass lines (architect order after EXP2780, stated before the run):
#   1a  : FACTS PLATFORM set, start OK, rate 48000 +-0.5 %, ADMAC errors 0, no short chunk, read-backs as written,
#         >= 20 ACTIVE chunks, no rail hit in an ACTIVE chunk, |mean| <= 20 LSB; prints the 1b level.
#   1a1 : (1a' at -60 dB) the 1a lines; THD(harmonics) > 30 % on a V channel = distorted: STOP, do not go to 1b.
#   1b  : the 1a lines; V fundamental within +-3 dB (outside +-6 dB: stop); THD(harmonics) < 1 % clean, > 5 % distorted,
#         between: repeat once; I/V = 4.9 ohm +-50 %; L/R within 1 dB.
#   1s  : (v3, the lowest volume step, nothing audible) the 1a lines; per V channel from the coherent sums:
#         WORDS CORRECT (fundamental within +-3 dB of the level, harmonics < 30 %), WORD ERROR (harmonics > 100 %),
#         HALF LEVEL (-6 +-1.5 dB, harmonics < 30 %: the word one bit early), else INCONCLUSIVE.
# The step comes from the environment (the param line is pinned by the package test): AA_SENSE_STEP = 1a | 1a1 | 1b | 1s
# (1a1 = 1a' at -60 dB), AA_SENSE_LEVEL_DB = the 1b volume in dB below full scale at the 16 dBV cap (default -40; 1s: -95.5).
$SenseStep = if ($env:AA_SENSE_STEP -in @('1a', '1a1', '1b', '1s')) { $env:AA_SENSE_STEP } else { '1a' }
$SenseLevelDb = if ($env:AA_SENSE_LEVEL_DB) { [double]$env:AA_SENSE_LEVEL_DB } elseif ($SenseStep -eq '1s') { -95.5 } else { -40.0 }
$script:SnPass = 0; $script:SnFail = 0
function SnMark($ok) { if ($ok) { $script:SnPass++; return 'PASS' } $script:SnFail++; return 'FAIL' }
$SnRegs = @('STATUS', 'MCLK_CONF', 'SYNCGEN_STATUS', 'SYNCGEN_MCLK_SEL', 'SYNCGEN_HI', 'SYNCGEN_LO', 'TX_CONF', 'TX_BITSTART',
            'RXB_STATUS', 'RXB_PORT', 'RXB_CONF', 'RXB_BITSTART', 'RXB_MASK0', 'RXB_MASK1', 'HP_PORT_ENABLES', 'HP_PORT_CLOCK_SEL',
            'HP_PORT_DATA_SEL', 'SW_ADAPTER_B', 'AD_CHAN_CTL', 'AD_CARVEOUT', 'AD_BUS_WIDTH', 'AD_FIFOCTL', 'AD_INTMASK', 'AD_RX_SRAM')
$SnCh = @('L I', 'L V', 'R I', 'R V')
$sn = $p.SpkSenseRcpt
$snSt = InstState $sn
$snVerdict = 'NO DATA'
if ($sn -and $snSt -ne 'CURRENT') { 'SpkSenseRcpt ' + (InstText $sn) + ' - not judged' }
$snVer = if ($sn -and $sn.Length -ge 4) { [int64][BitConverter]::ToUInt32($sn, 0) } else { 0 }
if ($sn -and $snSt -eq 'CURRENT' -and (($snVer -eq 2 -and $sn.Length -ge 1288) -or ($snVer -eq 3 -and $sn.Length -ge 2000))) {
    $h = 0..11 | ForEach-Object { [int64][BitConverter]::ToUInt32($sn, 4 * $_) }
    $facts = $h[9]
    $rate = if ($h[10] -gt 0 -and $h[3] -ge 2) { ($h[3] - 1) * $h[2] * 1e6 / $h[10] } else { 0 }
    'SpkSenseRcpt v' + $snVer + ' bytes=' + $h[1] + ' step=' + $SenseStep + ' chunks=' + $h[3] + ' short=' + $h[4] + ' starts=' + $h[5] +
        ' startStatus=' + (H8 $h[6]) + ' stops=' + $h[7] + ' admacErrors=' + $h[8] + ' elapsedUs=' + $h[10] + ' maxGapUs=' + $h[11]
    '  facts=' + (H8 $facts) + ' (bit 1 PLATFORM = m1n1 A1 polled every mca-switch gate, MCA2 included, to ACTIVE): ' +
        (SnMark ($facts -ne 0xffffffffL -and ($facts -band 2) -ne 0))
    '  start status 0: ' + (SnMark ($h[6] -eq 0))
    '  rate ' + [math]::Round($rate, 1) + ' frames/s (48000 +-0.5 %): ' + (SnMark ([math]::Abs($rate - 48000) -le 240))
    '  ADMAC errors 0 and no short chunk: ' + (SnMark ($h[8] -eq 0 -and $h[4] -eq 0))
    $snW = @()
    for ($pt = 0; $pt -lt 3; $pt++) {
        $ok = [int64][BitConverter]::ToUInt32($sn, 48 + 4 * $pt)
        $w = 0..23 | ForEach-Object { if (($ok -shr $_) -band 1) { [int64][BitConverter]::ToUInt32($sn, 60 + 96 * $pt + 4 * $_) } else { $null } }
        $snW += ,$w
        '  regs ' + @('BEFORE', 'STARTED', 'STOP')[$pt] + ' readOk=' + (H8 $ok) + ': ' + ((0..23 | ForEach-Object { $SnRegs[$_] + '=' + $(if ($null -eq $w[$_]) { '--' } else { H8 $w[$_] }) }) -join ' ')
    }
    # Expected at STARTED: @(id, mask, value), each a subset of what the sense plans wrote (pinned by
    # test_sense_decoder_table_pinned_to_the_c_plans).  ADAPTER bit 30 is read-only (EXP2772); CHAN_CTL bits 16/18
    # are status while running; RXB_STATUS: EN set, RST clear.
    $SnExp = @(
        @(1, 0xffffffffL, 0x100), @(2, 0x1, 0x1), @(3, 0xffffffffL, 0x7), @(4, 0xffffffffL, 0x7f), @(5, 0xffffffffL, 0x7f),
        @(6, 0x400, 0x0), @(7, 0xffffffffL, 0x1), @(8, 0x3, 0x1), @(9, 0xffffffffL, 0x3), @(10, 0x7f5ff, 0x3b04f),
        @(11, 0xffffffffL, 0x1), @(12, 0xffffffffL, 0xffffffffL), @(13, 0xffffffffL, 0xfffffff0L), @(17, 0xbfffffffL, 0x405050),
        @(18, 0x1, 0x0), @(19, 0xffffffffL, 0x8000800), @(20, 0xff, 0x21), @(21, 0xffffffffL, 0x600030), @(22, 0x41, 0x41)
    ) # end SnExp
    $st = $snW[1]
    foreach ($e in $SnExp) {
        $v = $st[$e[0]]
        '  STARTED ' + $SnRegs[$e[0]].PadRight(17) + ' read=' + $(if ($null -eq $v) { '--' } else { H8 $v }) + ' & ' + (H8 $e[1]) +
            ' = ' + (H8 $e[2]) + ': ' + (SnMark ($null -ne $v -and (($v -band $e[1]) -eq $e[2])))
    }
    '  STARTED RX SRAM >= 0x1000 (block 1): ' + (SnMark ($null -ne $st[23] -and $st[23] -ge 0x1000))
    $hpSame = $true
    foreach ($i in 14, 15, 16) {
        if ($null -eq $snW[0][$i] -or $null -eq $snW[1][$i] -or $snW[0][$i] -ne $snW[1][$i] -or ($null -ne $snW[2][$i] -and $snW[2][$i] -ne $snW[1][$i])) { $hpSame = $false }
    }
    '  HP port registers unchanged (BEFORE = STARTED = STOP): ' + (SnMark $hpSame)
    $ch = @()
    for ($c = 0; $c -lt 4; $c++) {
        $o = 348 + 40 * $c
        $ch += [pscustomobject]@{
            Mean = [BitConverter]::ToInt32($sn, $o) / 256.0; Ac = [BitConverter]::ToUInt32($sn, $o + 4) / 256.0
            Fund = [BitConverter]::ToUInt32($sn, $o + 8) / 256.0; Resid = [BitConverter]::ToUInt32($sn, $o + 12) / 256.0
            Thdn = [int64][BitConverter]::ToUInt32($sn, $o + 16); ThdnMax = [int64][BitConverter]::ToUInt32($sn, $o + 20)
            AcMin = [BitConverter]::ToUInt32($sn, $o + 24) / 256.0; AcMax = [BitConverter]::ToUInt32($sn, $o + 28) / 256.0
            Min = [BitConverter]::ToInt16($sn, $o + 32); Max = [BitConverter]::ToInt16($sn, $o + 34); Rails = [BitConverter]::ToUInt32($sn, $o + 36) }
    }
    $actN = [int64][BitConverter]::ToUInt32($sn, 1020); $othN = [int64][BitConverter]::ToUInt32($sn, 1024)
    $vch = @([int]$sn[1108], [int]$sn[1109])
    $ich = @(0..3 | Where-Object { $vch -notcontains $_ })
    $act = @(); $fundE = @()
    for ($c = 0; $c -lt 4; $c++) {
        $o = 1028 + 16 * $c
        $act += [pscustomobject]@{ AcMin = [BitConverter]::ToUInt32($sn, $o) / 256.0; AcMax = [BitConverter]::ToUInt32($sn, $o + 4) / 256.0
                                   Rails = [BitConverter]::ToUInt32($sn, $o + 8); ThdnMax = [int64][BitConverter]::ToUInt32($sn, $o + 12) }
        $fundE += [double][BitConverter]::ToUInt64($sn, 1112 + 8 * $c)
    }
    $fundRms = @(0..3 | ForEach-Object { if ($actN -gt 0) { [math]::Sqrt($fundE[$_] / ($actN * $h[2])) } else { 0.0 } })
    '  ACTIVE chunks=' + $actN + ' other=' + $othN + ' (amps ACTIVE over the whole chunk); V channels ' + ($vch -join ',') +
        ' I channels ' + ($ich -join ',')
    '  >= 20 ACTIVE chunks (1 s): ' + (SnMark ($actN -ge 20))
    for ($c = 0; $c -lt 4; $c++) {
        $x = $ch[$c]; $a = $act[$c]
        $thdnText = if ($x.Thdn -eq 0xffffffffL) { 'not judged (fundamental < 1 LSB rms)' } else { ([math]::Round($x.Thdn / 1e4, 3)).ToString() + ' %' }
        '  ' + $SnCh[$c] + ' ACTIVE chunks: noise ' + $(if ($actN) { [math]::Round($a.AcMin, 2).ToString() + '..' + [math]::Round($a.AcMax, 2) } else { '--' }) +
            ' LSB rms, rails=' + $a.Rails + ', fundamental avg ' + [math]::Round($fundRms[$c], 2) + ' LSB rms, broadband THD+N (recorded, not judged) max=' +
            [math]::Round($a.ThdnMax / 1e4, 3) + ' %'
        '    all chunks (not judged): noise ' + [math]::Round($x.AcMin, 2) + '..' + [math]::Round($x.AcMax, 2) + ' rails=' + $x.Rails +
            ' min/max=' + $x.Min + '/' + $x.Max + '; last chunk: mean=' + [math]::Round($x.Mean, 2) + ' acRms=' + [math]::Round($x.Ac, 2) +
            ' fund=' + [math]::Round($x.Fund, 2) + ' resid=' + [math]::Round($x.Resid, 2) + ' THD+N=' + $thdnText
        '    no rail hit in an ACTIVE chunk: ' + (SnMark ($a.Rails -eq 0))
        '    |mean| <= 20 LSB: ' + (SnMark ([math]::Abs($x.Mean) -le 20))
    }
    $thd = @(); $harm = @()
    for ($v = 0; $v -lt 2; $v++) {
        $thd += [int64][BitConverter]::ToUInt32($sn, 1092 + 4 * $v)
        $hs = @(0..8 | ForEach-Object { [double][BitConverter]::ToUInt64($sn, 1144 + 72 * $v + 8 * $_) })
        $harm += ,$hs
        $f = $fundE[$vch[$v]]
        '  ' + $SnCh[$vch[$v]] + ' THD(harmonics) ' + $(if ($thd[$v] -eq 0xffffffffL) { 'not judged (fundamental < 1 LSB rms)' } else { ([math]::Round($thd[$v] / 1e4, 3)).ToString() + ' %' }) +
            ' over ' + $actN + ' ACTIVE chunks; h2..h10 % of fundamental: ' +
            (($hs | ForEach-Object { if ($f -gt 0) { [math]::Round(100 * [math]::Sqrt($_ / $f), 3) } else { '--' } }) -join ' ')
    }
    $vScale = 14.0 / 32768; $iScale = 3.75 / 32768
    if ($SenseStep -eq '1a') {
        $nf = [math]::Max($act[$vch[0]].AcMax, $act[$vch[1]].AcMax) # the worse V channel's floor over the ACTIVE chunks
        if ($actN -eq 0) {
            '  1b level: no ACTIVE chunk - cannot be stated: ' + (SnMark $false)
        } elseif ($nf -gt 10) {
            '  V noise floor ' + [math]::Round($nf, 2) + ' LSB rms (ACTIVE chunks) - floor above 10 LSB rms: stop and report (no 1a'' / 1b): ' + (SnMark $false)
        } else {
            $lvl = 20 * [math]::Log10([math]::Max($nf, 0.01) * 100 * $vScale / 6.31)
            $lvl = [math]::Min(-40.0, [math]::Ceiling($lvl * 2) / 2)
            '  1b level (V noise floor + 40 dB, next 0.5 dB step, capped at -40 dB): ' + $lvl + ' dB (V noise floor ' +
                [math]::Round($nf, 2) + ' LSB rms over the ACTIVE chunks = ' + [math]::Round($nf * $vScale * 1000, 3) + ' mV)'
        }
    }
    if ($SenseStep -eq '1a1') {
        # counts, not the filtered list: the left V channel is index 0, which PowerShell reads as false
        $none = @(@(0, 1) | Where-Object { $thd[$_] -eq 0xffffffffL }).Count
        $bad = @(@(0, 1) | Where-Object { $thd[$_] -ne 0xffffffffL -and $thd[$_] -gt 300000 }).Count
        '  1a1 (-60 dB): THD(harmonics) > 30 % on a V channel = distorted, stop, do not go to 1b: ' +
            $(if ($bad -gt 0) { 'DISTORTED - STOP' } elseif ($none -gt 0) { 'NO FUNDAMENTAL - stop and report' } else { 'not distorted - continue to 1b' })
        if ($bad -gt 0 -or $none -gt 0) { $script:SnFail++ } else { $script:SnPass++ }
    }
    if ($SenseStep -eq '1b') {
        $wantV = 6.31 * [math]::Pow(10, $SenseLevelDb / 20)
        for ($v = 0; $v -lt 2; $v++) {
            $vc = $vch[$v]; $vr = $fundRms[$vc] * $vScale; $db = if ($vr -gt 0) { 20 * [math]::Log10($vr / $wantV) } else { -999 }
            '  ' + $SnCh[$vc] + ' fundamental (ACTIVE average) ' + [math]::Round($vr * 1000, 2) + ' mV rms vs ' + [math]::Round($wantV * 1000, 2) + ' mV (' +
                [math]::Round($db, 2) + ' dB) within +-3 dB: ' + (SnMark ([math]::Abs($db) -le 3)) +
                $(if ([math]::Abs($db) -gt 6) { '  OUTSIDE +-6 dB: the level assumption is wrong - stop' } else { '' })
            $t = $thd[$v]
            $cls = if ($t -eq 0xffffffffL) { 'not judged' } elseif ($t -lt 10000) { 'CLEAN (< 1 % clean)' } elseif ($t -gt 50000) { 'DISTORTED (> 5 % distorted)' } else { 'BETWEEN 1 and 5 % - repeat once' }
            '    THD(harmonics) ' + [math]::Round($t / 1e4, 3) + ' %: ' + $cls + ': ' + (SnMark ($t -ne 0xffffffffL -and $t -lt 10000))
            $ir = $fundRms[$ich[$v]] * $iScale
            $z = if ($ir -gt 0) { $vr / $ir } else { 0 }
            '    I/V impedance ' + [math]::Round($z, 2) + ' ohm (4.9 +-50 %): ' + (SnMark ($z -ge 2.45 -and $z -le 7.35))
        }
        $lr = if ($fundRms[$vch[0]] -gt 0 -and $fundRms[$vch[1]] -gt 0) { 20 * [math]::Log10($fundRms[$vch[0]] / $fundRms[$vch[1]]) } else { 99 }
        '  L/R V within 1 dB (' + [math]::Round($lr, 2) + ' dB): ' + (SnMark ([math]::Abs($lr) -le 1))
    }
    if ($snVer -eq 3) {
        # amplitude in LSB peak = 2 / N / 256 x |mean of the two bank means|; noise = half of |their difference|
        $cn = @([double][BitConverter]::ToUInt32($sn, 1288), [double][BitConverter]::ToUInt32($sn, 1292))
        $cohK = 2.0 / $h[2] / 256.0
        function SnCoh([int]$o0, [int]$o1) {
            if ($cn[0] -lt 1 -or $cn[1] -lt 1) { return [pscustomobject]@{ A = 0.0; N = 0.0 } }
            $i0 = $cohK * [BitConverter]::ToInt64($sn, $o0) / $cn[0]; $q0 = $cohK * [BitConverter]::ToInt64($sn, $o0 + 8) / $cn[0]
            $i1 = $cohK * [BitConverter]::ToInt64($sn, $o1) / $cn[1]; $q1 = $cohK * [BitConverter]::ToInt64($sn, $o1 + 8) / $cn[1]
            return [pscustomobject]@{ A = [math]::Sqrt(($i0 + $i1) * ($i0 + $i1) + ($q0 + $q1) * ($q0 + $q1)) / 2
                                      N = [math]::Sqrt(($i0 - $i1) * ($i0 - $i1) + ($q0 - $q1) * ($q0 - $q1)) / 2 }
        }
        $want = 6.31 * [math]::Sqrt(2) * [math]::Pow(10, $SenseLevelDb / 20) / $vScale
        '  coherent sums: chunks ' + $cn[0] + ' + ' + $cn[1] + ' (' + [math]::Round(($cn[0] + $cn[1]) * $h[2] / 48000.0, 1) +
            ' s); V fundamental of a full-scale tone at ' + $SenseLevelDb + ' dB = ' + [math]::Round($want, 3) + ' LSB peak'
        if ($SenseStep -eq '1s') { '  coherent time >= 50 s: ' + (SnMark ((($cn[0] + $cn[1]) * $h[2] / 48000.0) -ge 50)) }
        foreach ($c in $ich) {
            $x = SnCoh (1296 + 16 * $c) (1360 + 16 * $c)
            '  coherent ' + $SnCh[$c] + ' fundamental ' + [math]::Round($x.A, 4) + ' LSB peak, noise ' + [math]::Round($x.N, 4) + ' (recorded)'
        }
        for ($v = 0; $v -lt 2; $v++) {
            $f1 = SnCoh (1296 + 16 * $vch[$v]) (1360 + 16 * $vch[$v])
            $hc = @(0..8 | ForEach-Object { SnCoh (1424 + 144 * $v + 16 * $_) (1712 + 144 * $v + 16 * $_) })
            $ns = 0.0; $hs2 = 0.0
            foreach ($x in $hc) { $ns += $x.N * $x.N; $hs2 += $x.A * $x.A }
            $noise = [math]::Sqrt(($ns + $f1.N * $f1.N) / 10) # rms over the ten bins
            # each |A|^2 carries the noise power of its bin once: taken off the harmonic sum
            $hsum = [math]::Sqrt([math]::Max(0.0, $hs2 - 9 * $noise * $noise))
            $db = if ($f1.A -gt 0) { 20 * [math]::Log10($f1.A / $want) } else { -999 }
            $ratio = if ($f1.A -gt 0) { $hsum / $f1.A } else { 0 }
            '  coherent ' + $SnCh[$vch[$v]] + ' fundamental ' + [math]::Round($f1.A, 4) + ' LSB peak (' + [math]::Round($db, 2) +
                ' dB to the level), harmonics 2..10 ' + [math]::Round($hsum, 4) + ' LSB = ' + [math]::Round(100 * $ratio, 1) +
                ' %, noise per bin ' + [math]::Round($noise, 4) + '; h2..h10: ' + (($hc | ForEach-Object { [math]::Round($_.A, 4) }) -join ' ')
            if ($SenseStep -eq '1s') {
                $res = if ($noise -le 0 -or $noise -gt $want / 8) { 'INCONCLUSIVE (noise too high for this level)' }
                       elseif ($hsum -gt 5 * $noise -and $ratio -gt 1.0) { 'WORD ERROR (the harmonics exceed the fundamental)' }
                       elseif ($ratio -lt 0.3 -and [math]::Abs($db) -le 3) { 'WORDS CORRECT' }
                       elseif ($ratio -lt 0.3 -and [math]::Abs($db + 6.02) -le 1.5) { 'HALF LEVEL (the word one bit early)' }
                       else { 'INCONCLUSIVE' }
                '    1s ' + $SnCh[$vch[$v]] + ': ' + $res + ': ' + (SnMark ($res -eq 'WORDS CORRECT'))
            }
        }
    } elseif ($SenseStep -eq '1s') { '  1s needs SpkSenseRcpt v3: ' + (SnMark $false) }
    '  raw frames (L I, L V, R I, R V) 0..7: ' + ((0..7 | ForEach-Object { $f = $_; '[' + ((0..3 | ForEach-Object { [BitConverter]::ToInt16($sn, 508 + 8 * $f + 2 * $_) }) -join ',') + ']' }) -join ' ')
    $snVerdict = if ($script:SnFail -eq 0) { 'PASS' } else { 'FAIL' }
} elseif ($sn -and $snSt -eq 'CURRENT') { 'SpkSenseRcpt: unknown version or size ' + $sn.Length }
elseif (-not $sn) { 'SpkSenseRcpt none' }
'S-SENSE ' + $SenseStep + ' VERDICT: ' + $snVerdict + ' (' + $script:SnPass + ' pass, ' + $script:SnFail + ' fail)'

# SpkRingRcpt v1 (struct aa_ring, 51240 B + trailer; diagnostic, recorded, not judged): the V words of the ACTIVE chunks
# of one capture summed at their place in the speaker ring.  Layout: 8 u32 (version, bytes, capture, frames, chunk_frames,
# chunks, added, short_chunks), v_ch[2] u8 at 32, n[2 banks][2560] u16 at 40, sum[2 banks][2 V][2560] i32 at 10280.
# What the amplifiers repeat once per ring, or per a whole part of it, adds up; a correct 1 kHz tone and the noise do not.
# Power = mean of the product of the two banks' averages (their noise is independent and drops out).  Folding the ring to
# a shorter length keeps the power only when the data repeats with that length.
$rg = $p.SpkRingRcpt
if ($rg -and (InstState $rg) -ne 'CURRENT') { 'SpkRingRcpt ' + (InstText $rg) + ' - not judged' }
elseif ($rg -and $rg.Length -ge 51240 -and [BitConverter]::ToUInt32($rg, 0) -eq 1) {
    $h = 0..7 | ForEach-Object { [int64][BitConverter]::ToUInt32($rg, 4 * $_) }
    $rf = [int]$h[3]
    'SpkRingRcpt v1 capture=' + $h[2] + ' (SpkSenseRcpt starts=' + $(if ($sn -and $sn.Length -ge 24) { [BitConverter]::ToUInt32($sn, 20) } else { '--' }) +
        ') ring=' + $rf + ' frames, chunks=' + $h[5] + ' summed=' + $h[6] + ' short=' + $h[7] + ' = ' + [math]::Round($h[6] * $h[4] / 48000.0, 1) + ' s'
    $rn = New-Object 'uint16[]' 5120; [Buffer]::BlockCopy($rg, 40, $rn, 0, 10240)
    $rs = New-Object 'int32[]' 10240; [Buffer]::BlockCopy($rg, 10280, $rs, 0, 40960)
    $least = 65535
    for ($i = 0; $i -lt $rf; $i++) { if ($rn[$i] -lt $least) { $least = $rn[$i] }; if ($rn[2560 + $i] -lt $least) { $least = $rn[2560 + $i] } }
    if ($rf -eq 0 -or $least -eq 0 -or $least -eq 65535) { '  ring sum: not enough data (needs two banks: over 1.6 s of ACTIVE chunks)' }
    else {
        for ($v = 0; $v -lt 2; $v++) {
            $line = @(); $whole = 0.0; $limit = 0.0; $short = 0
            foreach ($len in 2560, 1280, 640, 512, 256) {
                if ($len -gt $rf -or $rf % $len) { continue }
                $a = New-Object 'double[]' $len; $b = New-Object 'double[]' $len
                for ($i = 0; $i -lt $rf; $i++) { $k = $i % $len; $a[$k] += $rs[2560 * $v + $i] / $rn[$i]; $b[$k] += $rs[5120 + 2560 * $v + $i] / $rn[2560 + $i] }
                $ma = 0.0; $mb = 0.0; $w = $len / $rf
                for ($k = 0; $k -lt $len; $k++) { $a[$k] *= $w; $b[$k] *= $w; $ma += $a[$k] / $len; $mb += $b[$k] / $len }
                $pw = 0.0; $dd = 0.0
                for ($k = 0; $k -lt $len; $k++) { $x = $a[$k] - $ma; $y = $b[$k] - $mb; $pw += $x * $y / $len; $dd += ($x - $y) * ($x - $y) / 2 / $len }
                if ($len -eq $rf) { $whole = $pw; $limit = 5 * $dd / [math]::Sqrt($len) }
                elseif ($whole -gt $limit) { $line += $len.ToString() + '=' + [math]::Round(100 * $pw / $whole) + '%'; if ($pw -ge 0.8 * $whole) { $short = $len } }
            }
            '  ring ' + $SnCh[[int]$rg[32 + $v]] + ': repeated words ' + [math]::Round([math]::Sqrt([math]::Max(0.0, $whole)), 3) + ' LSB rms, detection limit ' +
                [math]::Round([math]::Sqrt($limit), 3) + ': ' + $(if ($whole -le $limit) { 'NOTHING REPEATS WITH THE RING' } else { 'REPEATS every ' + $(if ($short) { $short } else { $rf }) +
                ' frames; share left when folded to ' + ($line -join ' ') }) + ' (recorded)'
        }
    }
} elseif ($rg) { 'SpkRingRcpt: unknown version or size ' + $rg.Length }
else { 'SpkRingRcpt none' }

# SpkDmaRcpt v1 (struct aa_spk_dma_rcpt, 512 B + trailer): at a stream start, the physical address the speaker DMA reaches
# (pushed descriptor -> the DART stream's TTBR -> its tables) beside the CPU's address of the same byte, per 4 KiB page of
# the ring.  Needs no sound.  Layout: 4 u32 (version, bytes, seq, granted), dart_pa u64 at 16, 6 u32 at 24 (stream, CONFIG,
# ENABLED_STREAMS, TCR, TTBR0, ERROR), l1_pa_dart, l1_pa_cpu, l2_pa_cpu u64 at 48, 6 u32 at 72 (admac_ch, acx_packets,
# packet_bytes, chunk_bytes, ring_bytes, pages), desc[2][4] u32 at 96, page[8] x 48 B at 128 (ring_off, iova u32, l1e, l2e,
# dma_pa, cpu_pa, mdl_pa u64).
# ADDRESSES DIFFER: the DMA reads other memory than the CPU writes.  ADDRESSES EQUAL clears the tables, not a stale
# translation held inside the DART and not the hypervisor's own mapping: neither can be read from here.
$dm = $p.SpkDmaRcpt
$dmV = 'NO DATA'
if ($dm -and (InstState $dm) -ne 'CURRENT') { 'SpkDmaRcpt ' + (InstText $dm) + ' - not judged' }
elseif ($dm -and $dm.Length -ge 512 -and [BitConverter]::ToUInt32($dm, 0) -eq 1) {
    function DmQ([int]$o) { return [BitConverter]::ToUInt64($dm, $o) }
    function DmX($v) { return '0x' + ([uint64]$v).ToString('x') }
    $g = 0..31 | ForEach-Object { [int64][BitConverter]::ToUInt32($dm, 4 * $_) }
    'SpkDmaRcpt v1 start=' + $g[2] + ' granted=' + $g[3] + ' DART ' + (DmX (DmQ 16)) + ' stream ' + $g[6] + ' CONFIG=' + (H8 $g[7]) + ' ENABLED=' + (H8 $g[8]) +
        ' TCR=' + (H8 $g[9]) + ' TTBR0=' + (H8 $g[10]) + ' ERROR=' + (H8 $g[11])
    '  L1 table: DART ' + (DmX (DmQ 48)) + ' driver ' + (DmX (DmQ 56)) + '; L2 table: driver ' + (DmX (DmQ 64))
    '  ADMAC channel ' + $g[18] + ', packets=' + $g[19] + ' x ' + $g[20] + ' B, period=' + $g[21] + ' B, ring=' + $g[22] + ' B'
    $dmDesc = ($g[22] -gt 0)
    for ($d = 0; $d -lt 2; $d++) {
        '  descriptor ' + $d + ': address ' + (H8 $g[25 + 4 * $d]) + '_' + ([int64]$g[24 + 4 * $d]).ToString('x8') + ' length ' + $g[26 + 4 * $d] + ' flags ' + (H8 $g[27 + 4 * $d])
        if ($g[26 + 4 * $d] -ne $g[21] -or $g[25 + 4 * $d] -ne 0) { $dmDesc = $false }
    }
    $same = 0; $diff = 0; $open = 0
    for ($i = 0; $i -lt $g[23] -and $i -lt 8; $i++) {
        $o = 128 + 48 * $i
        $d = DmQ ($o + 24); $c = DmQ ($o + 32); $m = DmQ ($o + 40)
        $r = if ($d -eq 0 -or $c -eq 0 -or $m -eq 0) { $open++; 'NOT READ' } elseif ($d -eq $c -and $d -eq $m) { $same++; 'same' } else { $diff++; 'DIFFERENT' }
        '  ring +' + (DmX ([BitConverter]::ToUInt32($dm, $o))) + ': device ' + (DmX ([BitConverter]::ToUInt32($dm, $o + 4))) + ' L1=' + (DmX (DmQ ($o + 8))) + ' L2=' +
            (DmX (DmQ ($o + 16))) + ' -> DMA ' + (DmX $d) + ', CPU ' + (DmX $c) + ', ACX ' + (DmX $m) + ': ' + $r
    }
    '  descriptors as long as the period, below 4 GiB: ' + $(if ($dmDesc) { 'yes' } else { 'NO' }) + '; translating, no bypass: ' +
        $(if (($g[9] -band 0x1180) -eq 0x80) { 'yes' } else { 'NO' }) + '; DART fault recorded: ' + $(if ($g[11] -band 0x80000000L) { 'YES (any stream, since the last clear)' } else { 'no' })
    $dmV = if ($diff) { 'ADDRESSES DIFFER' } elseif ($open -or $same -eq 0 -or -not $dmDesc -or ($g[9] -band 0x1180) -ne 0x80) { 'INCOMPLETE' } else { 'ADDRESSES EQUAL' }
} elseif ($dm) { 'SpkDmaRcpt: unknown version or size ' + $dm.Length }
else { 'SpkDmaRcpt none' }
'S-DMA VERDICT: ' + $dmV

# SpkDartRcpt v1 (struct aa_spk_dart_rcpt, 64 B + trailer): the DART's fault register and fault address after the start,
# before the stop and after the stop of one speaker stream.  Layout: 4 u32 (version, bytes, seq, dart_stream), 3 x 3 u32 at
# 16 (ERROR, ADDR_LO, ADDR_HI), points, running u32 at 52.  Written after the stop; seq = start of its SpkDmaRcpt.
# The driver never clears a recorded fault: one that was there at the start can hide a new one.
$de = $p.SpkDartRcpt
$deV = 'NO DATA'
if ($de -and (InstState $de) -ne 'CURRENT') { 'SpkDartRcpt ' + (InstText $de) + ' - not judged' }
elseif ($de -and $de.Length -ge 64 -and [BitConverter]::ToUInt32($de, 0) -eq 1) {
    $g = 0..15 | ForEach-Object { [int64][BitConverter]::ToUInt32($de, 4 * $_) }
    'SpkDartRcpt v1 start=' + $g[2] + ' speaker stream ' + $g[3] + ', running at the stop: ' + $(if ($g[14]) { 'yes' } else { 'NO' })
    $deK = @(); $deOk = ($g[13] -eq 7)
    for ($i = 0; $i -lt 3; $i++) {
        $e = $g[4 + 3 * $i]; $why = @()
        foreach ($x in @(16, 'read'), @(8, 'write'), @(4, 'no page entry'), @(2, 'no L1 entry'), @(1, 'no table')) { if ($e -band $x[0]) { $why += $x[1] } }
        if ($e -eq 0xffffffffL) { $deOk = $false }
        $deK += (H8 $e) + ' ' + (H8 $g[6 + 3 * $i]) + '_' + (H8 $g[5 + 3 * $i])
        '  ' + @('after the start', 'before the stop', 'after the stop')[$i].PadRight(16) + 'ERROR=' + (H8 $e) + ' address ' + (H8 $g[6 + 3 * $i]) + '_' + (H8 $g[5 + 3 * $i]) +
            $(if ($e -eq 0xffffffffL) { ': not read' } elseif ($e -band 0x80000000L) { ': FAULT, stream ' + (($e -shr 24) -band 15) + $(if ((($e -shr 24) -band 15) -eq $g[3]) { ' (the speakers)' } else { ' (NOT the speakers)' }) + ', ' + ($why -join ', ') } else { ': no fault recorded' })
    }
    $f = 0..2 | ForEach-Object { ($g[4 + 3 * $_] -band 0x80000000L) -ne 0 }
    $deV = if (-not $deOk -or ($f[0] -and -not $f[1]) -or ($f[1] -and -not $f[2])) { 'INCOMPLETE' }  # not read, or cleared by someone else
           elseif ($f[1] -and $deK[1] -ne $deK[0]) { 'NEW FAULT DURING THE STREAM' }
           elseif ($f[2] -and $deK[2] -ne $deK[1]) { 'NEW FAULT AT THE STOP' }
           elseif ($f[0]) { 'OLD FAULT, NOTHING NEW SEEN' }
           else { 'NO FAULT' }
} elseif ($de) { 'SpkDartRcpt: unknown version or size ' + $de.Length }
else { 'SpkDartRcpt none' }
'S-DART VERDICT: ' + $deV

# SpkShadowRcpt v1 (struct aa_shd_rcpt, 112 B + trailer): the protection model on the captured V/I chunks as a shadow.
# It never drives the volume.  Layout: 10 u32 (version, bytes, starts, chunks, active_chunks, short_chunks, faults,
# last_fault, fault_chunk, state), then per speaker 9 i32 (coil, coil_max, magnet, magnet_max in mdegC; power last/max/
# min in uW, ACTIVE chunks; gain, gain_min in cdB).  Own verdict line; PASS = the model could run on this hardware:
# chunks fed, no fault, ACTIVE power not negative beyond the noise, temperatures between ambient and the limit.
$sh = $p.SpkShadowRcpt
$shSt = InstState $sh
$shV = 'NO DATA'
$SpFault = @('NONE', 'BAD_PARAMS', 'COIL_OVERTEMP', 'MAGNET_OVERTEMP', 'NEGATIVE_POWER', 'BAD_RATE', 'AMP_LATCHED', 'BAD_BLOCK')
if ($sh -and $shSt -ne 'CURRENT') { 'SpkShadowRcpt ' + (InstText $sh) + ' - not judged' }
if ($sh -and $sh.Length -ge 112 -and $shSt -eq 'CURRENT' -and [BitConverter]::ToUInt32($sh, 0) -eq 1) {
    $h = 0..9 | ForEach-Object { [int64][BitConverter]::ToUInt32($sh, 4 * $_) }
    'SpkShadowRcpt v1 (protection model as a shadow, never drives the volume) starts=' + $h[2] + ' chunks=' + $h[3] + ' active=' + $h[4] +
        ' short=' + $h[5] + ' faults=' + $h[6] + ' lastFault=' + $SpFault[[math]::Min(7, $h[7])] + ' at chunk ' + $h[8] +
        ' state=' + @('LOCKED', 'PROTECTED', 'FAULT', '?')[[math]::Min(3, $h[9])]
    $shOk = ($h[3] -gt 0 -and $h[6] -eq 0 -and $h[5] -eq 0)
    for ($c = 0; $c -lt 2; $c++) {
        $v = 0..8 | ForEach-Object { [BitConverter]::ToInt32($sh, 40 + 36 * $c + 4 * $_) }
        '  ' + @('L', 'R')[$c] + ': coil=' + [math]::Round($v[0] / 1000, 2) + ' C (max ' + [math]::Round($v[1] / 1000, 2) + ') magnet=' +
            [math]::Round($v[2] / 1000, 2) + ' C (max ' + [math]::Round($v[3] / 1000, 2) + ') power=' + $v[4] + ' uW (max ' + $v[5] + ' min ' + $v[6] +
            ') limit it would set=' + ($v[7] / 100) + ' dB (strongest ' + ($v[8] / 100) + ' dB)'
        if ($h[4] -gt 0 -and $v[6] -lt -10000) { $shOk = $false }
        if ($v[0] -lt 49000 -or $v[1] -gt 135000 -or $v[2] -lt 49000 -or $v[3] -gt 135000) { $shOk = $false }
    }
    $shV = if ($shOk) { 'PASS' } else { 'FAIL' }
} elseif (-not $sh) { 'SpkShadowRcpt none' }
'S-SHADOW VERDICT: ' + $shV

# SpkFeedRcpt v1 (struct ss_feed_rcpt, 96 B + trailer): only in a package built with AaSpkSense=evidence, where the sense
# blocks drive the protection model and every doubt mutes.  24 u32: version, bytes, stage, fed, doubts, implausible,
# strikes, last_why, why[10], dropped, gaps, hold, state, fault, held volume code.
$fd = $p.SpkFeedRcpt
if ($fd -and (InstState $fd) -ne 'CURRENT') { 'SpkFeedRcpt ' + (InstText $fd) + ' - not judged' }
elseif ($fd -and $fd.Length -ge 96 -and [BitConverter]::ToUInt32($fd, 0) -eq 1) {
    $h = 0..23 | ForEach-Object { [int64][BitConverter]::ToUInt32($fd, 4 * $_) }
    $why = @('OK', 'GAP', 'TIME', 'BAD', 'STUCK', 'RAIL', 'RATIO', 'LOW', 'HIGH', '?')
    'SpkFeedRcpt v1 (sense drives the protection) fed=' + $h[3] + ' doubts=' + $h[4] + ' implausible=' + $h[5] + ' strikes=' + $h[6] +
        ' last=' + $why[[int][math]::Min(9, $h[7])] + ' dropped=' + $h[18] + ' gaps=' + $h[19] + ' hold=' + $h[20] +
        ' state=' + @('LOCKED', 'PROTECTED', 'FAULT', '?')[[int][math]::Min(3, $h[21])] + ' fault=' + $h[22] + ' volume=' + (H8 $h[23])
    '  doubts: ' + ((1..8 | ForEach-Object { $why[$_] + '=' + $h[8 + $_] }) -join ' ')
}
