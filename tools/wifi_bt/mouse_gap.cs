// Mouse report gap meter for the attended Wi-Fi/Bluetooth session (WIFI-DONE-PLAN P2,
// WIFI-RESET-CONTRACT "mouse follow-up"): while Pavel moves the Bluetooth mouse, the bench
// disables and enables the Wi-Fi device; this counts raw mouse reports per second and lists
// every gap above a threshold with its UTC time, for Bluetooth pointing devices and for the
// others (the built-in trackpad) separately.  Counts and times only: no device name, no
// coordinates, no button state is printed.
// Build on the guest (C# 5, .NET Framework csc, no download):
//   %WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe /nologo /optimize /out:mouse_gap.exe mouse_gap.cs
// Run in the interactive user session: mouse_gap.exe <seconds 10..600> [gap_ms 20..1000, default 40]
// Classifier check (anywhere, no input needed): mouse_gap.exe --selftest -> SELFTEST_OK <n>
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

static class MouseGap
{
    [StructLayout(LayoutKind.Sequential)]
    struct RAWINPUTDEVICE { public ushort UsagePage; public ushort Usage; public uint Flags; public IntPtr Target; }
    [StructLayout(LayoutKind.Sequential)]
    struct RAWINPUTHEADER { public uint Type; public uint Size; public IntPtr Device; public IntPtr WParam; }

    [DllImport("user32.dll", SetLastError = true)]
    static extern bool RegisterRawInputDevices(RAWINPUTDEVICE[] devices, uint count, uint size);
    [DllImport("user32.dll")]
    static extern uint GetRawInputData(IntPtr raw, uint command, IntPtr data, ref uint size, uint headerSize);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern uint GetRawInputDeviceInfo(IntPtr device, uint command, StringBuilder data, ref uint size);

    const int WM_INPUT = 0x00FF;
    const uint RID_HEADER = 0x10000005, RIDI_DEVICENAME = 0x20000007, RIDEV_INPUTSINK = 0x100, RIM_TYPEMOUSE = 0;

    // A raw-input mouse is Bluetooth when its device path names a Bluetooth enumerator or a
    // Bluetooth HID service.  The HID collection path of a Bluetooth mouse does not carry the
    // enumerator name: HID over GATT (LE) is HID#{00001812-...} (the HID service UUID), classic
    // HID is HID#{00001124-...} (the HID profile UUID); BTHENUM / BTHLE / BTHLEDEVICE cover
    // paths that do (EXP2738: the LE mouse was counted as "other").  No hex digit is 'H' or
    // 'T', so "BTH" never matches inside a VID/PID or GUID.
    static readonly string[] BluetoothMarks = {
        "BTH",
        "{00001812-0000-1000-8000-00805F9B34FB}",
        "{00001124-0000-1000-8000-00805F9B34FB}",
    };

    static bool IsBluetoothPath(string path)
    {
        if (path == null)
            return false;
        string u = path.ToUpperInvariant();
        foreach (string m in BluetoothMarks)
            if (u.Contains(m))
                return true;
        return false;
    }

    // --selftest: synthetic paths (zero addresses, made-up VID/PID), expected class
    static readonly string[,] SelfTestCases = {
        { @"\\?\HID#{00001812-0000-1000-8000-00805f9b34fb}_Dev_VID&02aaaa_PID&bbbb_REV&0001_000000000000&Col01#9&1&0000#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "1" },
        { @"\\?\HID#{00001124-0000-1000-8000-00805f9b34fb}_VID&0002aaaa_PID&bbbb&Col01#9&1&0000#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "1" },
        { @"\\?\BTHENUM#{00001124-0000-1000-8000-00805f9b34fb}_VID&0002aaaa_PID&bbbb#9&1&0#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "1" },
        { @"\\?\BTHLEDEVICE#{00001812-0000-1000-8000-00805f9b34fb}_Dev_VID&02aaaa#9&1&0#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "1" },
        { @"\\?\HID#VID_AAAA&PID_BBBB&MI_00#9&1&0000#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "0" },
        { @"\\?\HID#ACPI0000&Col02#9&1&0001#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "0" },
        { @"\\?\HID#{00001813-0000-1000-8000-00805f9b34fb}_Dev_VID&02aaaa#9&1&0000#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "0" },
        { @"\\?\HID#{00001812-0000-1000-8000-00805f9b34fc}_Dev_VID&02aaaa#9&1&0000#{378de44c-56ef-11d1-bc8c-00a0c91405dd}", "0" },
    };

    static int SelfTest()
    {
        int bad = 0;
        for (int i = 0; i < SelfTestCases.GetLength(0); i++)
            if (IsBluetoothPath(SelfTestCases[i, 0]) != (SelfTestCases[i, 1] == "1")) {
                Console.WriteLine("SELFTEST_FAIL case " + i);
                bad++;
            }
        Console.WriteLine(bad == 0 ? "SELFTEST_OK " + SelfTestCases.GetLength(0) : "SELFTEST_FAILED " + bad);
        return bad == 0 ? 0 : 1;
    }

    class Stream
    {
        public long Events, LastTick = -1;
        public List<int> PerSec = new List<int>();
        public List<string> Gaps = new List<string>();
        public double MaxGap;
    }

    class Sink : NativeWindow
    {
        readonly Dictionary<IntPtr, bool> isBt = new Dictionary<IntPtr, bool>();
        public readonly Stream Bt = new Stream(), Other = new Stream();
        readonly Stopwatch sw = Stopwatch.StartNew();
        readonly DateTime t0 = DateTime.UtcNow;
        readonly double gapMs;

        public Sink(double gap)
        {
            gapMs = gap;
            CreateParams cp = new CreateParams();
            cp.Parent = new IntPtr(-3);               // HWND_MESSAGE: message-only window
            CreateHandle(cp);
            RAWINPUTDEVICE[] d = new RAWINPUTDEVICE[1];
            d[0].UsagePage = 0x01;
            d[0].Usage = 0x02;                        // generic desktop mouse
            d[0].Flags = RIDEV_INPUTSINK;             // also when not in the foreground
            d[0].Target = Handle;
            if (!RegisterRawInputDevices(d, 1, (uint)Marshal.SizeOf(typeof(RAWINPUTDEVICE))))
                throw new InvalidOperationException("RegisterRawInputDevices " + Marshal.GetLastWin32Error());
        }

        bool IsBluetooth(IntPtr dev)
        {
            bool bt;
            if (isBt.TryGetValue(dev, out bt))
                return bt;
            uint n = 0;
            GetRawInputDeviceInfo(dev, RIDI_DEVICENAME, null, ref n);
            StringBuilder sb = new StringBuilder((int)n + 1);
            bt = GetRawInputDeviceInfo(dev, RIDI_DEVICENAME, sb, ref n) != 0xffffffffu &&
                 IsBluetoothPath(sb.ToString());
            isBt[dev] = bt;                                                  // the name itself is not kept
            return bt;
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg == WM_INPUT) {
                uint size = (uint)Marshal.SizeOf(typeof(RAWINPUTHEADER));
                IntPtr buf = Marshal.AllocHGlobal((int)size);
                try {
                    if (GetRawInputData(m.LParam, RID_HEADER, buf, ref size, (uint)Marshal.SizeOf(typeof(RAWINPUTHEADER))) != 0xffffffffu) {
                        RAWINPUTHEADER h = (RAWINPUTHEADER)Marshal.PtrToStructure(buf, typeof(RAWINPUTHEADER));
                        if (h.Type == RIM_TYPEMOUSE)
                            Count(IsBluetooth(h.Device) ? Bt : Other);
                    }
                } finally {
                    Marshal.FreeHGlobal(buf);
                }
            }
            base.WndProc(ref m);
        }

        void Count(Stream s)
        {
            long now = sw.ElapsedTicks;
            int sec = (int)(sw.ElapsedMilliseconds / 1000);
            while (s.PerSec.Count <= sec) s.PerSec.Add(0);
            s.PerSec[sec]++;
            if (s.LastTick >= 0) {
                double gap = (now - s.LastTick) * 1000.0 / Stopwatch.Frequency;
                if (gap > s.MaxGap) s.MaxGap = gap;
                if (gap >= gapMs && s.Gaps.Count < 500)
                    s.Gaps.Add("[\"" + t0.AddTicks((long)(sw.Elapsed.Ticks)).ToString("yyyy-MM-ddTHH:mm:ss.fffZ", CultureInfo.InvariantCulture) +
                               "\"," + gap.ToString("0.0", CultureInfo.InvariantCulture) + "]");
            }
            s.LastTick = now;
            s.Events++;
        }
    }

    static string Line(string cls, Stream s, int secs)
    {
        StringBuilder ps = new StringBuilder();
        for (int i = 0; i < secs; i++) {
            if (i > 0) ps.Append(',');
            ps.Append(i < s.PerSec.Count ? s.PerSec[i] : 0);
        }
        return "{\"class\":\"" + cls + "\",\"events\":" + s.Events + ",\"max_gap_ms\":" +
               s.MaxGap.ToString("0.0", CultureInfo.InvariantCulture) + ",\"gaps\":[" + string.Join(",", s.Gaps.ToArray()) +
               "],\"per_sec\":[" + ps + "]}";
    }

    [STAThread]
    static int Main(string[] args)
    {
        int secs;
        double gap = 40;
        if (args.Length == 1 && args[0] == "--selftest")
            return SelfTest();
        if (args.Length < 1 || !int.TryParse(args[0], out secs) || secs < 10 || secs > 600 ||
            (args.Length > 1 && (!double.TryParse(args[1], NumberStyles.Float, CultureInfo.InvariantCulture, out gap) || gap < 20 || gap > 1000))) {
            Console.Error.WriteLine("usage: mouse_gap <seconds 10..600> [gap_ms 20..1000]");
            return 2;
        }
        Sink sink;
        try {
            sink = new Sink(gap);
        } catch (Exception e) {
            Console.WriteLine("{\"error\":\"" + e.Message.Replace("\"", "'") + "\"}");
            return 1;
        }
        Console.WriteLine("{\"event\":\"start\",\"utc\":\"" + DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ss.fffZ", CultureInfo.InvariantCulture) +
                          "\",\"seconds\":" + secs + ",\"gap_ms\":" + gap.ToString(CultureInfo.InvariantCulture) + "}");
        Timer t = new Timer();
        t.Interval = secs * 1000;
        t.Tick += delegate { t.Stop(); Application.ExitThread(); };
        t.Start();
        Application.Run();
        Console.WriteLine(Line("bluetooth", sink.Bt, secs));
        Console.WriteLine(Line("other", sink.Other, secs));
        sink.DestroyHandle();
        return 0;
    }
}
