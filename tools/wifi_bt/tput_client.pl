#!/usr/bin/perl
# Wi-Fi throughput / latency client for stock macOS (the P1/P1b reference on the J313):
# the same protocol, run shape and JSON lines as tput_client.cs, in core Perl only
# (/usr/bin/perl, IO::Socket::INET, IO::Select, Time::HiRes), so nothing is installed.
#
# Run:  perl tput_client.pl <server-ip> <port> <up|down|echo> <2..120 s> [--echo]
#   up/down: one bulk stream; --echo adds a 10 Hz echo stream on a second connection
#   (RTT under load, started 300 ms before the bulk stream); echo alone = idle RTT.
# Prints counts and rates only (JSON lines); never an address, a name or payload.
# Echo: every probe is "e<seq>\n"; a reply later than 1 s counts as lost and late.
# Differences from tput_client.cs: no reconnect (a dead echo connection ends the echo
# stream and the remaining probes count as unsent); no --wifi (macOS routes by itself).
use strict;
use warnings;
use IO::Socket::INET;
use IO::Select;
use Socket qw(IPPROTO_TCP TCP_NODELAY);
use Time::HiRes qw(clock_gettime CLOCK_MONOTONIC);
use POSIX ();

$SIG{PIPE} = 'IGNORE';
$| = 1;

sub now { clock_gettime(CLOCK_MONOTONIC) }
sub f3 { sprintf("%.3f", $_[0]) }
sub emit { print $_[0], "\n" }

sub open_stream {
    my ($ip, $port, $mode, $secs) = @_;
    my $s = IO::Socket::INET->new(PeerAddr => $ip, PeerPort => $port, Proto => 'tcp', Timeout => 5)
        or return undef;
    setsockopt($s, IPPROTO_TCP, TCP_NODELAY, 1);
    binmode $s;
    syswrite($s, "TPUT1 $mode $secs\n") or return undef;
    return $s;
}

sub echo_stream {
    my ($ip, $port, $secs) = @_;
    my $t0 = now();
    my $end = $t0 + $secs - 1;
    my $s = open_stream($ip, $port, "echo", $secs + 1);
    unless ($s) { emit('{"side":"client","mode":"echo","error":"connect"}'); return; }
    my $sel = IO::Select->new($s);
    my (%sent, %got);
    my ($seq, $unsent, $err, $buf) = (0, 0, undef, "");
    my $next = $t0;
    my $dead = 0;
    while (1) {
        my $t = now();
        last if $t >= $end + 1.1;
        if (!$dead && $t < $end && $t >= $next) {
            $sent{$seq} = now();
            if (!defined syswrite($s, "e$seq\n")) { $err //= "write"; $dead = 1; }
            $seq++;
            $next += 0.1;
            $next = $t + 0.1 if $next < $t - 1;
            next;
        }
        my $wait = ($t < $end && !$dead) ? $next - $t : $end + 1.1 - $t;
        $wait = 0 if $wait < 0;
        if ($sel->can_read($wait)) {
            my $n = sysread($s, my $chunk, 4096);
            my $at = now();
            if (!$n) {
                $err //= defined $n ? "closed" : "read";
                $dead = 1;
                $sel->remove($s);
                last if $t >= $end;
                next;
            }
            $buf .= $chunk;
            while ($buf =~ s/^([^\n]*)\n//) {
                my $l = $1;
                $got{$1} //= $at if $l =~ /^e(\d+)$/;
            }
            $buf = "" if length($buf) > 32;
        } elsif ($dead && $t < $end) {
            select(undef, undef, undef, $wait > 0.1 ? 0.1 : $wait);
        }
    }
    if ($dead) {
        my $left = $end - ($t0 + $seq * 0.1);
        $unsent = int($left * 10) if $left > 0;
    }
    close $s;
    my (@rtt, $lost, $late);
    ($lost, $late) = (0, 0);
    for my $k (keys %sent) {
        if (exists $got{$k}) {
            my $ms = ($got{$k} - $sent{$k}) * 1000;
            if ($ms <= 1000) { push @rtt, $ms } else { $lost++; $late++ }
        } else { $lost++ }
    }
    @rtt = sort { $a <=> $b } @rtt;
    my $pct = sub {
        my $p = shift;
        return -1 unless @rtt;
        my $i = POSIX::ceil($p * @rtt) - 1;
        $i = 0 if $i < 0;
        $i = $#rtt if $i > $#rtt;
        return $rtt[$i];
    };
    my $n = scalar keys %sent;
    my $probes = $n + $unsent;
    my $j = '{"side":"client","mode":"echo","sent":' . $n . ',"unsent":' . $unsent . ',"answered":' . scalar(@rtt)
        . ',"lost":' . ($lost + $unsent) . ',"late":' . $late
        . ',"loss_pct":' . f3($probes ? 100 * ($lost + $unsent) / $probes : 0) . ',"reconnects":0'
        . ',"rtt_ms_p50":' . f3($pct->(0.50)) . ',"rtt_ms_p95":' . f3($pct->(0.95))
        . ',"rtt_ms_max":' . f3(@rtt ? $rtt[-1] : -1);
    $j .= ',"error":"' . $err . '"' if defined $err;
    emit($j . '}');
}

sub bulk_stream {
    my ($ip, $port, $mode, $secs) = @_;
    my $s = open_stream($ip, $port, $mode, $secs);
    unless ($s) { emit('{"side":"client","mode":"' . $mode . '","error":"connect"}'); return; }
    my $t0 = now();
    my $hard = $t0 + $secs + 5;
    my @per = (0) x $secs;
    my ($total, $err) = (0, undef);
    my $zero = "\0" x (256 * 1024);
    my $sel = IO::Select->new($s);
    while (1) {
        my $t = now();
        last if $t >= $hard || ($mode eq "up" && $t >= $t0 + $secs);
        my $n;
        if ($mode eq "up") {
            last unless $sel->can_write($t0 + $secs - $t);
            $n = syswrite($s, $zero);
            if (!defined $n) { $err = "write" if now() < $t0 + $secs - 0.5; last; }
        } else {
            last unless $sel->can_read($hard - $t);
            $n = sysread($s, my $chunk, 256 * 1024);
            if (!defined $n) { $err = "read"; last; }
            last if $n == 0;
        }
        my $i = int(now() - $t0);
        $per[$i] += $n if $i < $secs;
        $total += $n;
    }
    my $el = now() - $t0;
    $el = $secs if $mode eq "up" && $el > $secs;
    close $s;
    my $zs = grep { $_ == 0 } @per;
    my $j = '{"side":"client","mode":"' . $mode . '","seconds":' . f3($el) . ',"bytes":' . $total
        . ',"mbit_s":' . f3($total * 8 / ($el > 0 ? $el : 1) / 1e6) . ',"zero_seconds":' . $zs
        . ',"per_sec_mbit":[' . join(",", map { f3($_ * 8 / 1e6) } @per) . ']';
    $j .= ',"error":"' . $err . '"' if defined $err;
    emit($j . '}');
}

my ($ip, $port, $mode, $secs, @opt) = @ARGV;
my $with_echo = grep { $_ eq "--echo" } @opt;
if (!defined $secs || $secs !~ /^\d+$/ || $secs < 2 || $secs > 120 || $port !~ /^\d+$/
    || $mode !~ /^(up|down|echo)$/ || grep { $_ ne "--echo" } @opt) {
    print STDERR "usage: perl tput_client.pl <server-ip> <port> <up|down|echo> <2..120 s> [--echo]\n";
    exit 2;
}
if ($mode eq "echo") {
    echo_stream($ip, $port, $secs);
} else {
    my $pid;
    if ($with_echo) {
        $pid = fork();
        if (defined $pid && $pid == 0) { echo_stream($ip, $port, $secs); POSIX::_exit(0); }
        select(undef, undef, undef, 0.3);         # echo first, so it sees the whole bulk run
    }
    bulk_stream($ip, $port, $mode, $secs);
    waitpid($pid, 0) if $pid;
}
emit('{"side":"client","event":"done"}');
