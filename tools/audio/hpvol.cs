// hpvol.exe <0|10|20|30|40|50>: exactly one ACTIVE render endpoint: master volume and mute (0 = muted), read back.
// Headphone listening check: 50 % is the hard maximum, any other argument is refused before anything is changed.
using System; using System.Runtime.InteropServices;
[ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumeratorCo {}
[Guid("0BD7A1BE-7A1A-44DB-8397-CC5392387B5E"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDeviceCollection { [PreserveSig] int GetCount(out int n); [PreserveSig] int Item(int i, out IMMDevice d); }
[Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDeviceEnumerator { [PreserveSig] int EnumAudioEndpoints(int flow, int mask, out IMMDeviceCollection c); }
[Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDevice { [PreserveSig] int Activate(ref Guid iid, int ctx, IntPtr p, [MarshalAs(UnmanagedType.IUnknown)] out object o); }
[Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IAudioEndpointVolume { int f1(); int f2(); int f3(); int f4(); [PreserveSig] int SetMasterVolumeLevelScalar(float l, ref Guid c); int f6(); [PreserveSig] int GetMasterVolumeLevelScalar(out float l);
 int f8(); int f9(); int f10(); int f11(); [PreserveSig] int SetMute([MarshalAs(UnmanagedType.Bool)] bool m, ref Guid c); [PreserveSig] int GetMute([MarshalAs(UnmanagedType.Bool)] out bool m); }
static class P { static int Main(string[] a0) { int pct; if (a0.Length != 1 || !int.TryParse(a0[0], out pct) || pct < 0 || pct > 50 || pct % 10 != 0) { Console.WriteLine("HPVOL REFUSED: 0, 10, 20, 30, 40 or 50"); return 1; }
  float want = pct / 100f; bool mute = pct == 0; int n = 0, bad = 0; Guid z = Guid.Empty; IMMDeviceCollection c; int hr = ((IMMDeviceEnumerator)new MMDeviceEnumeratorCo()).EnumAudioEndpoints(0, 1, out c);
  if (hr != 0) { Console.WriteLine("HPVOL enum hr=0x" + hr.ToString("x")); return 2; } c.GetCount(out n); if (n != 1) { Console.WriteLine("HPVOL active=" + n + " NOT_OK"); return 3; }
  for (int i = 0; i < n; i++) { IMMDevice d; c.Item(i, out d); var iid = new Guid("5CDF2C82-841E-4546-9722-0CF74078229A"); object o; hr = d.Activate(ref iid, 23, IntPtr.Zero, out o); if (hr != 0) { bad++; continue; }
    var v = (IAudioEndpointVolume)o; if (mute) v.SetMute(true, ref z); v.SetMasterVolumeLevelScalar(want, ref z); v.SetMute(mute, ref z); float l; bool m; int a = v.GetMasterVolumeLevelScalar(out l), b = v.GetMute(out m);
    Console.WriteLine("HPVOL endpoint " + i + " volume=" + l.ToString("0.000") + " mute=" + m); if (a != 0 || b != 0 || l > want + 0.01f || l < want - 0.01f || m != mute) bad++; }
  Console.WriteLine("HPVOL active=" + n + " bad=" + bad + (n > 0 && bad == 0 ? " OK" : " NOT_OK")); return n > 0 && bad == 0 ? 0 : 4; } }
