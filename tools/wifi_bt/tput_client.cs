// Wi-Fi throughput / latency client for the guest (WIFI-DONE-PLAN D3/D4, sheet T1).
// Counterpart: tools/wifi_bt/tput_server.py (protocol in its docstring).
// Build on the guest (C# 5, .NET Framework csc, no download):
//   %WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe /nologo /optimize /out:tput_client.exe tput_client.cs
// Run:  tput_client.exe <server-ip> <port> <up|down|echo> <seconds> [--echo] [--wifi]
//   --wifi: source address = the Wi-Fi interface's own IPv4 (resolved at run time, not printed)
//   up/down: one bulk stream; --echo adds a 10 Hz echo stream on a second connection (RTT
//   under load); echo alone = idle RTT.  Prints counts and rates only (JSON lines), never an
//   address; exits by itself <seconds> + 6 s after the start.  A link drop or stall during a
//   run is reported (zero seconds, loss %, reconnects, error), never fatal.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Text;
using System.Threading;

static class TputClient
{
    const int Block = 256 * 1024;
    static readonly object OutLock = new object();

    static void Emit(string json)
    {
        lock (OutLock) { Console.Out.WriteLine(json); Console.Out.Flush(); }
    }

    static string F(double v) { return v.ToString("0.###", CultureInfo.InvariantCulture); }

    // EXP2728: the guest reaches the Mac over its wired link by default; --wifi binds the source
    // address to the Wi-Fi interface's own IPv4 address (resolved at run time, never printed),
    // so the strong-host send model takes the Wi-Fi interface without any route change
    static IPAddress Local;

    static IPAddress WifiAddress()
    {
        IPAddress found = null;
        int n = 0;
        foreach (NetworkInterface ni in NetworkInterface.GetAllNetworkInterfaces()) {
            if (ni.NetworkInterfaceType != NetworkInterfaceType.Wireless80211 || ni.OperationalStatus != OperationalStatus.Up)
                continue;
            foreach (UnicastIPAddressInformation ua in ni.GetIPProperties().UnicastAddresses) {
                if (ua.Address.AddressFamily == AddressFamily.InterNetwork && !IPAddress.IsLoopback(ua.Address)) {
                    if (found == null) found = ua.Address;
                    n++;
                }
            }
        }
        return n == 1 ? found : null;              // none or ambiguous: refuse, never guess
    }

    static TcpClient Open(IPAddress ip, int port, string mode, int secs)
    {
        TcpClient c = Local != null ? new TcpClient(new IPEndPoint(Local, 0)) : new TcpClient(ip.AddressFamily);
        try {
            c.NoDelay = true;
            c.SendBufferSize = 1 << 20;
            c.ReceiveBufferSize = 1 << 20;
            // review R2: a bounded connect (1 s), so a path that drops SYNs cannot hold the
            // stream past its deadline
            IAsyncResult ar = c.BeginConnect(ip, port, null, null);
            if (!ar.AsyncWaitHandle.WaitOne(1000)) {
                c.Close();
                throw new SocketException((int)SocketError.TimedOut);
            }
            c.EndConnect(ar);
            c.GetStream().WriteTimeout = 1000;
            byte[] h = Encoding.ASCII.GetBytes("TPUT1 " + mode + " " + secs.ToString(CultureInfo.InvariantCulture) + "\n");
            c.GetStream().Write(h, 0, h.Length);
            return c;
        } catch {
            c.Close();
            throw;
        }
    }

    static string ErrName(Exception e)
    {
        SocketException se = e as SocketException;
        if (se == null && e.InnerException != null) se = e.InnerException as SocketException;
        return se != null ? "socket " + se.SocketErrorCode : e.GetType().Name;
    }

    // review T2/T3 (2026-11-18): the socket I/O runs on its own thread and only adds to a
    // counter; this thread samples the counter every second whatever the I/O does, so a stall
    // (a blocked Write or Read) shows as zero seconds instead of losing the record, and the
    // socket is closed at the deadline to release a blocked call.  Any exception ends the I/O
    // and is reported in the stream's line; the line is always printed.
    static void Bulk(IPAddress ip, int port, string mode, int secs)
    {
        long total = 0;
        string err = null;
        TcpClient c = null;
        List<long> perSec = new List<long>();
        Stopwatch sw = Stopwatch.StartNew();
        int ioDone = 0;
        object errLock = new object();
        try {
            c = Open(ip, port, mode, secs);
        } catch (Exception e) { err = ErrName(e); }
        if (c == null)
            for (int r = 0; r < secs; r++) perSec.Add(0);    // never connected: every second is zero
        if (c != null) {
            TcpClient cc = c;
            Thread io = new Thread(delegate() {
                try {
                    NetworkStream s = cc.GetStream();
                    byte[] buf = new byte[Block];
                    while (true) {
                        int n;
                        if (mode == "up") { s.Write(buf, 0, buf.Length); n = buf.Length; }
                        else { n = s.Read(buf, 0, buf.Length); if (n == 0) break; }
                        Interlocked.Add(ref total, n);
                    }
                } catch (Exception e) {
                    // the forced close at the deadline also lands here; a server close in "up"
                    // after its <secs> is the normal end
                    lock (errLock) { if (err == null && sw.ElapsedMilliseconds < secs * 1000L - 200) err = ErrName(e); }
                }
                Interlocked.Exchange(ref ioDone, 1);
            });
            io.IsBackground = true;
            io.Start();
            long prev = 0;
            for (int k = 1; k <= secs; k++) {
                long wait = k * 1000L - sw.ElapsedMilliseconds;
                if (wait > 0) Thread.Sleep((int)wait);
                long now = Interlocked.Read(ref total);
                perSec.Add(now - prev);
                prev = now;
                if (Thread.VolatileRead(ref ioDone) == 1) {
                    bool failed;
                    lock (errLock) { failed = err != null; }
                    if (failed)
                        for (int r = k + 1; r <= secs; r++) perSec.Add(0);   // dead stream: zeros to the end
                    break;
                }
            }
            try { cc.Close(); } catch (Exception) { }
            io.Join(2000);
        }
        double el = c == null ? secs : Math.Max(0.001, Math.Min(sw.Elapsed.TotalSeconds, secs));
        long tot = Interlocked.Read(ref total);
        int stall = 0;
        StringBuilder ps = new StringBuilder();
        for (int i = 0; i < perSec.Count && i < secs; i++) {
            if (i > 0) ps.Append(',');
            ps.Append(F(perSec[i] * 8 / 1e6));
            if (perSec[i] == 0) stall++;
        }
        string e2;
        lock (errLock) { e2 = err; }
        Emit("{\"side\":\"client\",\"mode\":\"" + mode + "\",\"seconds\":" + F(el) + ",\"bytes\":" + tot +
             ",\"mbit_s\":" + F(tot * 8 / el / 1e6) + ",\"zero_seconds\":" + stall + ",\"per_sec_mbit\":[" + ps + "]" +
             (e2 == null ? "" : ",\"error\":\"" + e2 + "\"") + "}");
    }

    // review (2026-11-18): every echo carries a sequence number; a reader thread matches the
    // replies, so a lost or late reply is counted and the run goes on (loss % computable).  A
    // reply later than 1 s counts as lost (and as late).  A dead connection is retried once
    // per second until the end, so a link drop shows as a loss burst, not as the end of data.
    static void Echo(IPAddress ip, int port, int secs)
    {
        Dictionary<int, long> sentAt = new Dictionary<int, long>();
        Dictionary<int, long> gotAt = new Dictionary<int, long>();
        object lk = new object();
        Stopwatch run = Stopwatch.StartNew();
        int seq = 0, reconnects = 0, unsent = 0;   // unsent: 10 Hz probes that could not go out while reconnecting
        string err = null;
        long endMs = (secs - 1) * 1000L;
        while (run.ElapsedMilliseconds < endMs) {
            TcpClient c = null;
            try {
                c = Open(ip, port, "echo", Math.Max(1, (int)((endMs - run.ElapsedMilliseconds) / 1000) + 1));
            } catch (Exception e) {
                if (err == null) err = ErrName(e);
                Thread.Sleep(1000);
                reconnects++;
                unsent += 10;
                continue;
            }
            TcpClient cc = c;
            int dead = 0;
            Thread rd = new Thread(delegate() {
                try {
                    NetworkStream s = cc.GetStream();
                    StringBuilder line = new StringBuilder();
                    byte[] b = new byte[256];
                    while (true) {
                        int n = s.Read(b, 0, b.Length);
                        if (n == 0) break;
                        for (int q = 0; q < n; q++) {
                            if (b[q] == (byte)'\n') {
                                string t = line.ToString();
                                line.Length = 0;
                                int v;
                                if (t.Length > 1 && t[0] == 'e' && int.TryParse(t.Substring(1), NumberStyles.None, CultureInfo.InvariantCulture, out v))
                                    lock (lk) { if (!gotAt.ContainsKey(v)) gotAt[v] = run.ElapsedTicks; }
                            } else if (line.Length < 32) line.Append((char)b[q]);
                        }
                    }
                } catch (Exception) { }
                Interlocked.Exchange(ref dead, 1);
            });
            rd.IsBackground = true;
            rd.Start();
            try {
                NetworkStream s = cc.GetStream();
                s.WriteTimeout = 1000;
                while (Thread.VolatileRead(ref dead) == 0 && run.ElapsedMilliseconds < endMs) {
                    long t0 = run.ElapsedMilliseconds;
                    byte[] msg = Encoding.ASCII.GetBytes("e" + seq.ToString(CultureInfo.InvariantCulture) + "\n");
                    lock (lk) { sentAt[seq] = run.ElapsedTicks; }
                    seq++;
                    s.Write(msg, 0, msg.Length);
                    int rest = 100 - (int)(run.ElapsedMilliseconds - t0);
                    if (rest > 0) Thread.Sleep(rest);
                }
            } catch (Exception e) { if (err == null) err = ErrName(e); }
            if (run.ElapsedMilliseconds < endMs) { reconnects++; Thread.Sleep(1000); unsent += 10; }
            else Thread.Sleep(1100);                          // let the last replies arrive
            try { cc.Close(); } catch (Exception) { }
            rd.Join(1500);
        }
        List<double> rtt = new List<double>();
        int lost = 0, late = 0;
        double tickMs = 1000.0 / Stopwatch.Frequency;
        lock (lk) {
            foreach (KeyValuePair<int, long> kv in sentAt) {
                long g;
                if (gotAt.TryGetValue(kv.Key, out g)) {
                    double ms = (g - kv.Value) * tickMs;
                    if (ms <= 1000) rtt.Add(ms); else { lost++; late++; }
                } else lost++;
            }
        }
        rtt.Sort();
        Func<double, double> pct = delegate(double p) {
            if (rtt.Count == 0) return -1;
            return rtt[Math.Min(rtt.Count - 1, Math.Max(0, (int)Math.Ceiling(p * rtt.Count) - 1))];
        };
        int sentN = sentAt.Count;
        int probes = sentN + unsent;                  // loss counts the probes a dead link prevented
        Emit("{\"side\":\"client\",\"mode\":\"echo\",\"sent\":" + sentN + ",\"unsent\":" + unsent + ",\"answered\":" + rtt.Count +
             ",\"lost\":" + (lost + unsent) + ",\"late\":" + late + ",\"loss_pct\":" + F(probes > 0 ? 100.0 * (lost + unsent) / probes : 0) +
             ",\"reconnects\":" + reconnects +
             ",\"rtt_ms_p50\":" + F(pct(0.50)) + ",\"rtt_ms_p95\":" + F(pct(0.95)) +
             ",\"rtt_ms_max\":" + F(rtt.Count > 0 ? rtt[rtt.Count - 1] : -1) +
             (err == null ? "" : ",\"error\":\"" + err + "\"") + "}");
    }

    static int Main(string[] args)
    {
        IPAddress ip;
        int port, secs;
        if (args.Length < 4 || !IPAddress.TryParse(args[0], out ip) || !int.TryParse(args[1], out port) ||
            !int.TryParse(args[3], out secs) || (args[2] != "up" && args[2] != "down" && args[2] != "echo") ||
            secs < 2 || secs > 120) {
            Console.Error.WriteLine("usage: tput_client <server-ip> <port> <up|down|echo> <2..120 s> [--echo] [--wifi]");
            return 2;
        }
        string mode = args[2];
        bool withEcho = false, wifi = false;
        for (int a = 4; a < args.Length; a++) {
            if (args[a] == "--echo" && mode != "echo") withEcho = true;
            else if (args[a] == "--wifi") wifi = true;
            else if (args[a] != "--echo") { Console.Error.WriteLine("unknown option"); return 2; }
        }
        if (wifi) {
            Local = WifiAddress();
            if (Local == null) {
                Emit("{\"side\":\"client\",\"error\":\"no single operational Wi-Fi IPv4 address\"}");
                return 1;
            }
        }
        Emit("{\"side\":\"client\",\"event\":\"start\",\"source\":\"" + (wifi ? "wifi" : "default") + "\"}");
        List<Thread> th = new List<Thread>();
        if (mode == "echo" || withEcho) {
            Thread e = new Thread(delegate() { try { Echo(ip, port, secs); } catch (Exception x) { Emit("{\"side\":\"client\",\"mode\":\"echo\",\"error\":\"" + ErrName(x) + "\"}"); } });
            e.IsBackground = true; e.Start(); th.Add(e);
            if (withEcho) Thread.Sleep(300);                 // echo first, so it sees the whole bulk run
        }
        if (mode != "echo") {
            Thread b = new Thread(delegate() { try { Bulk(ip, port, mode, secs); } catch (Exception x) { Emit("{\"side\":\"client\",\"mode\":\"" + mode + "\",\"error\":\"" + ErrName(x) + "\"}"); } });
            b.IsBackground = true; b.Start(); th.Add(b);
        }
        Stopwatch hard = Stopwatch.StartNew();
        foreach (Thread t in th) {
            int left = (int)((secs + 6) * 1000L - hard.ElapsedMilliseconds);
            if (left > 0) t.Join(left);
        }
        Emit("{\"side\":\"client\",\"event\":\"done\"}");
        return 0;
    }
}
