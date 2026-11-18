// Wi-Fi throughput / latency client for the guest (WIFI-DONE-PLAN D3/D4, sheet T1).
// Counterpart: tools/wifi_bt/tput_server.py (protocol in its docstring).
// Build on the guest (C# 5, .NET Framework csc, no download):
//   %WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe /nologo /optimize /out:tput_client.exe tput_client.cs
// Run:  tput_client.exe <server-ip> <port> <up|down|echo> <seconds> [--echo]
//   up/down: one bulk stream; --echo adds a 10 Hz echo stream on a second connection (RTT
//   under load); echo alone = idle RTT.  Prints counts and rates only (JSON lines), never an
//   address; exits by itself <seconds> + 3 s after the start.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Net;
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

    static TcpClient Open(IPAddress ip, int port, string mode, int secs)
    {
        TcpClient c = new TcpClient(ip.AddressFamily);
        c.NoDelay = true;
        c.SendBufferSize = 1 << 20;
        c.ReceiveBufferSize = 1 << 20;
        c.Connect(ip, port);
        byte[] h = Encoding.ASCII.GetBytes("TPUT1 " + mode + " " + secs.ToString(CultureInfo.InvariantCulture) + "\n");
        c.GetStream().Write(h, 0, h.Length);
        return c;
    }

    static void Bulk(IPAddress ip, int port, string mode, int secs)
    {
        long total = 0, cur = 0;
        List<long> perSec = new List<long>();
        Stopwatch sw = Stopwatch.StartNew();
        string err = null;
        try {
            using (TcpClient c = Open(ip, port, mode, secs)) {
                NetworkStream s = c.GetStream();
                s.ReadTimeout = 500;
                byte[] buf = new byte[Block];
                long nextMark = 1000;
                while (sw.ElapsedMilliseconds < (secs + 2) * 1000L) {
                    int n;
                    try {
                        if (mode == "up") { s.Write(buf, 0, buf.Length); n = buf.Length; }
                        else { n = s.Read(buf, 0, buf.Length); if (n == 0) break; }
                    } catch (System.IO.IOException) {
                        if (mode == "down" && sw.ElapsedMilliseconds < secs * 1000L) continue;   // read timeout
                        break;                                     // the server closed the stream
                    }
                    cur += n; total += n;
                    while (sw.ElapsedMilliseconds >= nextMark) { perSec.Add(cur); cur = 0; nextMark += 1000; }
                }
            }
        } catch (SocketException e) { err = "socket " + e.SocketErrorCode; }
        if (cur > 0) perSec.Add(cur);
        double el = Math.Max(0.001, Math.Min(sw.Elapsed.TotalSeconds, secs));
        StringBuilder ps = new StringBuilder();
        for (int i = 0; i < perSec.Count && i < secs; i++) { if (i > 0) ps.Append(','); ps.Append(F(perSec[i] * 8 / 1e6)); }
        Emit("{\"side\":\"client\",\"mode\":\"" + mode + "\",\"seconds\":" + F(el) + ",\"bytes\":" + total +
             ",\"mbit_s\":" + F(total * 8 / el / 1e6) + ",\"per_sec_mbit\":[" + ps + "]" +
             (err == null ? "" : ",\"error\":\"" + err + "\"") + "}");
    }

    static void Echo(IPAddress ip, int port, int secs)
    {
        List<double> rtt = new List<double>();
        int sent = 0, lost = 0;
        string err = null;
        try {
            using (TcpClient c = Open(ip, port, "echo", secs)) {
                NetworkStream s = c.GetStream();
                s.ReadTimeout = 1000;
                byte[] rb = new byte[64];
                Stopwatch run = Stopwatch.StartNew();
                while (run.ElapsedMilliseconds < (secs - 1) * 1000L) {
                    byte[] msg = Encoding.ASCII.GetBytes("e" + sent.ToString(CultureInfo.InvariantCulture) + "\n");
                    Stopwatch one = Stopwatch.StartNew();
                    s.Write(msg, 0, msg.Length);
                    sent++;
                    int got = 0;
                    try {
                        while (got < msg.Length) { int n = s.Read(rb, got, msg.Length - got); if (n == 0) break; got += n; }
                    } catch (System.IO.IOException) { }
                    if (got == msg.Length) rtt.Add(one.Elapsed.TotalMilliseconds);
                    else { lost++; break; }                         // a late reply would desync the stream
                    int rest = 100 - (int)one.ElapsedMilliseconds;
                    if (rest > 0) Thread.Sleep(rest);
                }
            }
        } catch (SocketException e) { err = "socket " + e.SocketErrorCode; }
        rtt.Sort();
        Func<double, double> pct = delegate(double p) {
            if (rtt.Count == 0) return -1;
            return rtt[Math.Min(rtt.Count - 1, (int)Math.Ceiling(p * rtt.Count) - 1)];
        };
        Emit("{\"side\":\"client\",\"mode\":\"echo\",\"sent\":" + sent + ",\"answered\":" + rtt.Count + ",\"lost\":" + lost +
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
            Console.Error.WriteLine("usage: tput_client <server-ip> <port> <up|down|echo> <2..120 s> [--echo]");
            return 2;
        }
        string mode = args[2];
        bool withEcho = args.Length > 4 && args[4] == "--echo" && mode != "echo";
        List<Thread> th = new List<Thread>();
        if (mode == "echo" || withEcho) {
            Thread e = new Thread(delegate() { Echo(ip, port, secs); });
            e.IsBackground = true; e.Start(); th.Add(e);
            if (withEcho) Thread.Sleep(300);                 // echo first, so it sees the whole bulk run
        }
        if (mode != "echo") {
            Thread b = new Thread(delegate() { Bulk(ip, port, mode, secs); });
            b.IsBackground = true; b.Start(); th.Add(b);
        }
        Stopwatch hard = Stopwatch.StartNew();
        foreach (Thread t in th) {
            int left = (int)((secs + 3) * 1000L - hard.ElapsedMilliseconds);
            if (left > 0) t.Join(left);
        }
        Emit("{\"side\":\"client\",\"event\":\"done\"}");
        return 0;
    }
}
