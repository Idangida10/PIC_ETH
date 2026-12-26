// PicEth.cs - C# wrapper for pic_eth.dll 1.0.1 (PIC_ETH board, UDP/JSON protocol v1).
//
// Works with .NET Framework 4.x and .NET 6+. Put pic_eth.dll next to your exe: the x64 DLL for a 64-bit process,
// DLL\x86\pic_eth.dll for a 32-bit one (an "Any CPU" exe runs 64-bit on 64-bit Windows unless "Prefer 32-bit").
// Strings travel as UTF-8. Replies are JSON text; read single values with Board.JsonGet / JsonGetInt / JsonGetDouble.
//
// Use in a program:
//     using (var board = PicEthDll.Board.Open("192.168.1.50"))
//     {
//         string st = board.Status();
//         double temp = PicEthDll.Board.JsonGetDouble(st, "temp_c");
//         board.GpioMode("RG6", "out", null, -1, 0);
//         board.GpioSet("RG6", 1);
//     }
// Errors throw PicEthException: Code is the DLL return code (1 board error, 2 timeout, negative = other),
// Reply the board's answer when there is one.
//
// Example program (this file with PIC_ETH_EXAMPLE defined):
//     %WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe /platform:x64 /define:PIC_ETH_EXAMPLE PicEth.cs
//     PicEth.exe --sim          (tools\sim_board.py on this PC)
//     PicEth.exe 192.168.1.50
using System;
using System.Runtime.InteropServices;
using System.Text;

namespace PicEthDll
{
    public class PicEthException : Exception
    {
        public readonly int Code;
        public readonly string Reply;

        public PicEthException(int code, string message, string reply) : base(message)
        {
            Code = code;
            Reply = reply;
        }
    }

    /// <summary>The functions of pic_eth.dll exactly as declared in pic_eth.h (__stdcall).</summary>
    public static class Native
    {
        const string Dll = "pic_eth.dll";
        const CallingConvention Cc = CallingConvention.StdCall;

        public const int OK = 0, ERR_BOARD = 1, ERR_TIMEOUT = 2, ERR_ARG = -1, ERR_BUFFER = -2, ERR_NETWORK = -3,
                         ERR_HANDLE = -4, ERR_SEVERAL = -5, ERR_NOT_FOUND = -6, ERR_REPLY = -7;
        public const int SIM = 1;
        public const int REPLY_SIZE = 2048, DISCOVER_SIZE = 65536, ERROR_SIZE = 512;

        [DllImport(Dll, CallingConvention = Cc)] public static extern IntPtr pic_eth_version();
        [DllImport(Dll, CallingConvention = Cc)] public static extern IntPtr pic_eth_strerror(int code);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_last_error(IntPtr h, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_discover(byte[] bcast, int discPort, int timeoutMs, int flags, [In, Out] byte[] outBuf, int outLen, out int count);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_open(byte[] ip, int port, int discPort, int timeoutMs, int retries, int flags, out IntPtr handle);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_open_mac(byte[] mac, byte[] bcast, int port, int timeoutMs, int retries, int flags, out IntPtr handle);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_set_timeout(IntPtr h, int timeoutMs, int retries);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_close(IntPtr h);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_request(IntPtr h, byte[] json, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_last_reply(IntPtr h, [In, Out] byte[] outBuf, int outLen, out int needed);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_status(IntPtr h, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_selftest(IntPtr h, [In, Out] byte[] outBuf, int outLen, out int passed);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_gpio_get(IntPtr h, byte[] pin, [In, Out] byte[] outBuf, int outLen, out int value);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_gpio_mode(IntPtr h, byte[] pin, byte[] mode, byte[] pull, int od, int value, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_gpio_set(IntPtr h, byte[] pin, int value, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_adc_read(IntPtr h, byte[] pin, int samples, [In, Out] byte[] outBuf, int outLen, out int mv);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_led(IntPtr h, int led, byte[] mode, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_identify(IntPtr h, int seconds, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_reboot(IntPtr h, int delayMs, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_config_get(IntPtr h, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_config_set(IntPtr h, byte[] ipMode, byte[] ip, byte[] mask, byte[] gw, byte[] name, int apply, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_config_reset(IntPtr h, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_i2c_scan(IntPtr h, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_i2c_xfer(IntPtr h, int addr, byte[] writeHex, int readLen, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_json_get(byte[] json, byte[] path, [In, Out] byte[] outBuf, int outLen);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_json_get_int(byte[] json, byte[] path, out int value);
        [DllImport(Dll, CallingConvention = Cc)] public static extern int pic_eth_json_get_double(byte[] json, byte[] path, out double value);

        /// <summary>A .NET string as a zero-terminated UTF-8 byte array (null stays null = "not sent").</summary>
        public static byte[] U(string s)
        {
            return s == null ? null : Encoding.UTF8.GetBytes(s + "\0");
        }

        /// <summary>The zero-terminated UTF-8 text in a buffer.</summary>
        public static string Text(byte[] buf)
        {
            int n = Array.IndexOf(buf, (byte)0);
            return Encoding.UTF8.GetString(buf, 0, n < 0 ? buf.Length : n);
        }
    }

    /// <summary>One open board. Methods return the board's reply (JSON text) or throw PicEthException.
    /// One Board may be used from several threads; its calls are serialized by the DLL.</summary>
    public sealed class Board : IDisposable
    {
        IntPtr handle;

        Board(IntPtr h)
        {
            handle = h;
        }

        public static string Version
        {
            get { return Marshal.PtrToStringAnsi(Native.pic_eth_version()); }
        }

        static string ErrorText(IntPtr h)
        {
            byte[] buf = new byte[Native.ERROR_SIZE];
            Native.pic_eth_last_error(h, buf, buf.Length);
            return Native.Text(buf);
        }

        static void Check(int code, IntPtr h, byte[] reply)
        {
            if (code == Native.OK)
                return;
            string name = Marshal.PtrToStringAnsi(Native.pic_eth_strerror(code));
            string text = reply == null ? null : Native.Text(reply);
            throw new PicEthException(code, name + ": " + ErrorText(h), string.IsNullOrEmpty(text) ? null : text);
        }

        /// <summary>JSON list of the boards that answer (bcast null = 255.255.255.255).</summary>
        public static string Discover(string bcast, int discPort, int timeoutMs, bool sim, out int count)
        {
            byte[] buf = new byte[Native.DISCOVER_SIZE];
            int code = Native.pic_eth_discover(Native.U(bcast), discPort, timeoutMs, sim ? Native.SIM : 0, buf, buf.Length, out count);
            Check(code, IntPtr.Zero, null);
            return Native.Text(buf);
        }

        /// <summary>Open by IP (null = the only board found by discovery). 0 = default for port, timeout, retries.</summary>
        public static Board Open(string ip, int port = 0, int timeoutMs = 0, int retries = 0, bool sim = false)
        {
            IntPtr h;
            Check(Native.pic_eth_open(Native.U(ip), port, 0, timeoutMs, retries, sim ? Native.SIM : 0, out h), IntPtr.Zero, null);
            return new Board(h);
        }

        /// <summary>Open by MAC in broadcast target mode (board on another subnet).</summary>
        public static Board OpenMac(string mac, string bcast = null, int port = 0, int timeoutMs = 0, int retries = 0, bool sim = false)
        {
            IntPtr h;
            Check(Native.pic_eth_open_mac(Native.U(mac), Native.U(bcast), port, timeoutMs, retries, sim ? Native.SIM : 0, out h), IntPtr.Zero, null);
            return new Board(h);
        }

        public void Dispose()
        {
            if (handle != IntPtr.Zero)
            {
                Native.pic_eth_close(handle);
                handle = IntPtr.Zero;
            }
        }

        byte[] Buf()
        {
            return new byte[Native.REPLY_SIZE];
        }

        string Done(int code, byte[] buf)
        {
            Check(code, handle, buf);
            return Native.Text(buf);
        }

        public string Request(string json) { byte[] b = Buf(); return Done(Native.pic_eth_request(handle, Native.U(json), b, b.Length), b); }
        public string Status() { byte[] b = Buf(); return Done(Native.pic_eth_status(handle, b, b.Length), b); }
        public string ConfigGet() { byte[] b = Buf(); return Done(Native.pic_eth_config_get(handle, b, b.Length), b); }
        public string ConfigReset() { byte[] b = Buf(); return Done(Native.pic_eth_config_reset(handle, b, b.Length), b); }
        public string I2cScan() { byte[] b = Buf(); return Done(Native.pic_eth_i2c_scan(handle, b, b.Length), b); }

        /// <summary>Runs the self-test. A failed self-test throws PicEthException with Code 1 and the reply.</summary>
        public string SelfTest()
        {
            byte[] b = Buf();
            int passed;
            return Done(Native.pic_eth_selftest(handle, b, b.Length, out passed), b);
        }

        /// <summary>pin null = all pins.</summary>
        public string GpioGet(string pin) { byte[] b = Buf(); int v; return Done(Native.pic_eth_gpio_get(handle, Native.U(pin), b, b.Length, out v), b); }

        /// <summary>Level of one digital pin: 0 or 1 (-1 for an analog pin).</summary>
        public int GpioRead(string pin) { byte[] b = Buf(); int v; Done(Native.pic_eth_gpio_get(handle, Native.U(pin), b, b.Length, out v), b); return v; }

        /// <summary>mode "in" / "out" / "analog"; pull null or "none" / "up" / "down"; od and value -1 = not sent.</summary>
        public string GpioMode(string pin, string mode, string pull = null, int od = -1, int value = -1)
        {
            byte[] b = Buf();
            return Done(Native.pic_eth_gpio_mode(handle, Native.U(pin), Native.U(mode), Native.U(pull), od, value, b, b.Length), b);
        }

        public string GpioSet(string pin, int value) { byte[] b = Buf(); return Done(Native.pic_eth_gpio_set(handle, Native.U(pin), value, b, b.Length), b); }

        /// <summary>pin null = every analog pin; samples 0 = default. mv = first entry.</summary>
        public string AdcRead(string pin, int samples, out int mv) { byte[] b = Buf(); return Done(Native.pic_eth_adc_read(handle, Native.U(pin), samples, b, b.Length, out mv), b); }

        public string Led(int led, string mode) { byte[] b = Buf(); return Done(Native.pic_eth_led(handle, led, Native.U(mode), b, b.Length), b); }
        public string Identify(int seconds) { byte[] b = Buf(); return Done(Native.pic_eth_identify(handle, seconds, b, b.Length), b); }
        public string Reboot(int delayMs = -1) { byte[] b = Buf(); return Done(Native.pic_eth_reboot(handle, delayMs, b, b.Length), b); }

        /// <summary>null = not sent; apply -1 = not sent, 0 = next reboot, 1 = now.</summary>
        public string ConfigSet(string ipMode, string ip, string mask, string gw, string name, int apply)
        {
            byte[] b = Buf();
            return Done(Native.pic_eth_config_set(handle, Native.U(ipMode), Native.U(ip), Native.U(mask), Native.U(gw), Native.U(name), apply, b, b.Length), b);
        }

        /// <summary>Sent once, never retried. writeHex null = no write; readLen -1 = no read.</summary>
        public string I2cXfer(int addr, string writeHex, int readLen) { byte[] b = Buf(); return Done(Native.pic_eth_i2c_xfer(handle, addr, Native.U(writeHex), readLen, b, b.Length), b); }

        /// <summary>One value of a JSON text: "temp_c", "selftest.pass", "pins[3].mode".</summary>
        public static string JsonGet(string json, string path)
        {
            byte[] b = new byte[Native.REPLY_SIZE];
            Check(Native.pic_eth_json_get(Native.U(json), Native.U(path), b, b.Length), IntPtr.Zero, null);
            return Native.Text(b);
        }

        public static int JsonGetInt(string json, string path)
        {
            int v;
            Check(Native.pic_eth_json_get_int(Native.U(json), Native.U(path), out v), IntPtr.Zero, null);
            return v;
        }

        public static double JsonGetDouble(string json, string path)
        {
            double v;
            Check(Native.pic_eth_json_get_double(Native.U(json), Native.U(path), out v), IntPtr.Zero, null);
            return v;
        }
    }

#if PIC_ETH_EXAMPLE
    public static class Example
    {
        static int failures;

        static void Step(string what, Func<string> action, int expect)
        {
            try
            {
                string reply = action();
                Console.WriteLine("{0,-30} OK      {1}", what, reply.Length > 70 ? reply.Substring(0, 70) + "..." : reply);
                if (expect != Native.OK) { failures++; Console.WriteLine("    ^ expected code " + expect); }
            }
            catch (PicEthException ex)
            {
                Console.WriteLine("{0,-30} code {1,2} {2}", what, ex.Code, ex.Message);
                if (ex.Code != expect) { failures++; Console.WriteLine("    ^ expected code " + expect); }
            }
        }

        public static int Main(string[] args)
        {
            bool sim = Array.IndexOf(args, "--sim") >= 0;
            string ip = null;
            foreach (string a in args)
                if (a != "--sim") ip = a;
            Console.WriteLine("pic_eth.dll {0}, {1}-bit process", Board.Version, IntPtr.Size * 8);
            int count;
            string list = Board.Discover(null, 0, 1000, sim, out count);
            Console.WriteLine("discover: {0} board(s){1}", count, count > 0 ? ", first " + Board.JsonGet(list, "[0].name") : "");
            Board board;
            try
            {
                board = Board.Open(ip, 0, 500, 3, sim);
            }
            catch (PicEthException ex)
            {
                Console.WriteLine("open failed: " + ex.Message);
                return 1;
            }
            using (board)
            {
                string st = board.Status();
                Console.WriteLine("status: {0}, {1:F1} C, link {2}", Board.JsonGet(st, "name"), Board.JsonGetDouble(st, "temp_c"), Board.JsonGet(st, "link"));
                Step("selftest", () => board.SelfTest(), Native.OK);
                Step("gpio_get (all)", () => board.GpioGet(null), Native.OK);
                Step("gpio_mode J4.3 out 0", () => board.GpioMode("J4.3", "out", null, -1, 0), Native.OK);
                Step("gpio_set RG6 1", () => board.GpioSet("RG6", 1), Native.OK);
                int level = board.GpioRead("RG6");
                Console.WriteLine("{0,-30} {1}", "RG6 level", level);
                if (level != 1) failures++;
                int mv;
                Step("adc_read", () => board.AdcRead(null, 4, out mv), Native.OK);
                Step("led 1 blink", () => board.Led(1, "blink"), Native.OK);
                Step("led 1 auto", () => board.Led(1, "auto"), Native.OK);
                Step("identify 3 s", () => board.Identify(3), Native.OK);
                Step("config_get", () => board.ConfigGet(), Native.OK);
                Step("request gpio_get RB0", () => board.Request("{\"cmd\":\"gpio_get\",\"pin\":\"RB0\"}"), Native.OK);
                Step("gpio_get RZ9 (no such pin)", () => board.GpioGet("RZ9"), Native.ERR_BOARD);
                Step("gpio_mode RG6 fast", () => board.GpioMode("RG6", "fast"), Native.ERR_ARG);
            }
            Console.WriteLine(failures == 0 ? "OK: 0 unexpected result(s)" : "FAILED: " + failures + " unexpected result(s)");
            return failures == 0 ? 0 : 1;
        }
    }
#endif
}
