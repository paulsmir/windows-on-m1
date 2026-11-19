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
# SpkVolRcpt (track B, speaker build): the speaker circuit's volume/mute element: 8 x 32 bit = Version Calls
# RequestedCdb AppliedCdb CeilingCdb Clamps MuteState StageId (centi-dB signed; StageId 0 floor, 1 S).
$v = $p.SpkVolRcpt
if ($v -and $v.Length -ge 32) {
    $w = 0..7 | ForEach-Object { [BitConverter]::ToInt32($v, 4 * $_) }
    'SpkVolRcpt v' + $w[0] + ' calls=' + $w[1] + ' requestedCdB=' + $w[2] + ' appliedCdB=' + $w[3] + ' ceilingCdB=' + $w[4] +
        ' clamps=' + $w[5] + ' muted=' + $w[6] + ' stage=' + $w[7]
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
    if ($g.Length -ne $o) { 'SdzGuardRcpt size ' + $g.Length + ' != ' + $o }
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
    'SpkB3Rcpt v' + $w[0] + ' stage=' + $(if ($w[1] -eq 1) { 'S' } elseif ($w[1] -eq 0) { 'floor' } else { $w[1] }) +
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
    $RbRes = @('OK', 'SKIPPED(no grant)', 'IO', 'REVOKED(ask again)', 'FAULT(latched)', 'REFUSED(gate)')
    $AmpSt = @('OFF', 'SHUT', 'ACTIVE')
    $DvcSt = @('UNKNOWN', 'FLOOR', 'OPEN', 'CEIL')
    function RbHex($v) { if ($v -eq 0xffffffffL) { return 'not read' } return '0x' + $v.ToString('x2') }
    'SpkAmpRcpt v' + $w[0] + ' stage=' + $(if ($w[1] -eq 1) { 'S' } elseif ($w[1] -eq 0) { 'floor' } else { $w[1] }) +
        ' reads=' + $w[2] + ' readFail=' + $w[3] + ' faults=' + $w[4] + ' unnamedNew=' + $w[5] +
        ' last=' + $RbWhy[[int][Math]::Min($w[6], 4)] + '/' + $RbRes[[int][Math]::Min($w[7], 5)] +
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
