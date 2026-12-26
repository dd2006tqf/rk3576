// Windows 10/11, .NET Framework 4.x. Build in this directory with cmd.exe:
// "%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /codepage:65001 /optimize+ /out:Read-Station.exe Read-Station.cs
// Read-Station.exe [--host 192.168.1.202] [--port 1502] [--unit 1] [--once]
using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;

internal static class ReadStation
{
    static IPAddress address = IPAddress.Parse("192.168.1.202");
    static int port = 1502;
    static byte unit = 1;
    static bool once;
    static readonly string[] states = { "启动中", "等待清台", "可放件", "等待稳定", "检测中", "故障", "已暂停" };
    static readonly string[] results = { "暂无", "OK", "NG", "REVIEW 待复核", "ERROR 异常" };

    static void Connect(TcpClient client)
    {
        var pending = client.BeginConnect(address, port, null, null);
        using (var ready = pending.AsyncWaitHandle)
        {
            if (!ready.WaitOne(1500)) throw new TimeoutException("连接超时");
            client.EndConnect(pending);
        }
        client.SendTimeout = 1000;
        client.NoDelay = true;
    }

    // TCP may split the header or data. Bound the entire response, not each fragment.
    static void Receive(NetworkStream stream, byte[] data, int start, int end, Stopwatch clock)
    {
        while (start < end)
        {
            int left = 1200 - (int)clock.ElapsedMilliseconds;
            if (left <= 0) throw new TimeoutException("读取超时");
            stream.ReadTimeout = left;
            int n = stream.Read(data, start, end - start);
            if (n == 0) throw new IOException("对端已断开，请核对允许的电脑 IP 和站号");
            start += n;
        }
    }

    static int Word(byte[] frame, int offset)
    {
        return (frame[offset] << 8) | frame[offset + 1];
    }

    static uint Pair(int[] words, int start)
    {
        return ((uint)words[start] << 16) | (uint)words[start + 1];
    }

    static int[] ReadSnapshot(NetworkStream stream, int id)
    {
        // FC04 only. Zero-based input registers 0 to 39 in a single request.
        byte[] request = { (byte)(id >> 8), (byte)id, 0, 0, 0, 6, unit, 4, 0, 0, 0, 40 };
        stream.Write(request, 0, request.Length);
        var clock = Stopwatch.StartNew();
        var response = new byte[89];
        Receive(stream, response, 0, 7, clock);
        int length = Word(response, 4);
        if (Word(response, 0) != id || Word(response, 2) != 0 || response[6] != unit ||
            (length != 83 && length != 3))
            throw new InvalidDataException("Modbus 应答头与请求不符");
        Receive(stream, response, 7, 6 + length, clock);
        if (length == 3 && response[7] == 0x84)
            throw new InvalidDataException("FC04 异常码 " + response[8]);
        if (length != 83 || response[7] != 4 || response[8] != 80)
            throw new InvalidDataException("寄存器数量或功能码不符");

        var words = new int[40];
        for (int i = 0; i < words.Length; ++i) words[i] = Word(response, 9 + 2 * i);
        if (words[0] != 3) throw new InvalidDataException("需要像素试运行网关 v3");
        int flags = words[3];
        if (words[1] >= states.Length || words[2] >= results.Length || (flags & 0xff08) != 0 ||
            ((flags & 16) != 0 && words[2] == 0) ||
            ((flags & 2) != 0 && words[4] > 15) || ((flags & 128) != 0 && words[5] > 15))
            throw new InvalidDataException("工位状态或结果无效");
        return words;
    }

    static string[] Describe(int[] w)
    {
        int flags = w[3];
        string inputs = (flags & 2) == 0 ? "CAN 离线，输入未知" :
            "X1 " + ((w[4] & 1) != 0 ? "遮挡" : "空闲") + "    X2 " + ((w[4] & 2) != 0 ? "按下" : "松开");
        bool relayValid = (flags & 2) != 0 && (flags & 128) != 0;
        string outputs = !relayValid ? "未知" :
            string.Format("{0:X2}  Y1 绿灯 {1}  Y2 红灯 {2}  Y3 黄灯 {3}  Y4 蜂鸣器 {4}", w[5],
                (w[5] & 1) != 0 ? "开" : "关", (w[5] & 2) != 0 ? "开" : "关",
                (w[5] & 4) != 0 ? "开" : "关", (w[5] & 8) != 0 ? "开" : "关");
        return new string[] {
            "工位  " + states[w[1]] + "    本件  " + ((flags & 16) != 0 ? results[w[2]] : "无有效判定"),
            "相机  " + ((flags & 1) != 0 ? "在线" : "未就绪") + "    " + inputs,
            "光照原始值  " + ((flags & 4) != 0 ? Pair(w, 6).ToString() : "无新读数"),
            "继电器回读  " + outputs,
            "最近提交  " + results[w[2]] + "    本次运行已提交 " + Pair(w, 8) + " 件",
            string.Format("OK {0}    NG {1}    待复核 {2}    异常 {3}", Pair(w, 12), Pair(w, 14), Pair(w, 16), Pair(w, 18)),
            "快照 " + Pair(w, 20) + "    会话 " + Pair(w, 22)
        };
    }

    static void Show(string[] lines)
    {
        bool redraw = !once && !Console.IsOutputRedirected;
        string header = string.Format("RK3576  只读试运行   {0}:{1}   站号 {2}   FC04   {3:HH:mm:ss}", address, port, unit, DateTime.Now);
        if (redraw) Console.SetCursorPosition(0, 0);
        Console.WriteLine(header);
        Console.WriteLine("仅供人工复核，请勿自动放行。" + (once ? "" : "    Ctrl+C 退出"));
        for (int i = 0; i < (redraw ? 7 : lines.Length); i++)
        {
            string line = i < lines.Length ? lines[i] : "";
            if (redraw)
            {
                int row = Console.CursorTop;
                Console.Write(new string(' ', Console.BufferWidth - 1));
                Console.SetCursorPosition(0, row);
            }
            Console.WriteLine(line);
        }
    }

    static int Main(string[] args)
    {
        Console.OutputEncoding = new UTF8Encoding(false);
        for (int i = 0; i < args.Length; ++i)
        {
            string key = args[i];
            if (key == "--once") { once = true; continue; }
            if (++i < args.Length)
            {
                if (key == "--host" && IPAddress.TryParse(args[i], out address) && address.AddressFamily == AddressFamily.InterNetwork) continue;
                if (key == "--port" && int.TryParse(args[i], out port) && port >= 1 && port <= 65535) continue;
                if (key == "--unit" && byte.TryParse(args[i], out unit) && unit >= 1 && unit <= 247) continue;
            }
            Console.Error.WriteLine("Read-Station.exe [--host IPv4] [--port 1502] [--unit 1] [--once]");
            return 2;
        }
        if (!once && !Console.IsOutputRedirected)
        {
            Console.Clear();
            Show(new string[] { "正在连接工位…" });
        }
        for (;;)
        {
            try
            {
                using (var client = new TcpClient(AddressFamily.InterNetwork))
                {
                    Connect(client);
                    var stream = client.GetStream();
                    for (int id = 1;; id = (id + 1) & 65535)
                    {
                        var timer = Stopwatch.StartNew();
                        Show(Describe(ReadSnapshot(stream, id)));
                        if (once) return 0;
                        Thread.Sleep(Math.Max(0, 500 - (int)timer.ElapsedMilliseconds));
                        if (client.Client.Poll(0, SelectMode.SelectRead))
                            throw new IOException("连接已断开或收到非预期数据");
                    }
                }
            }
            catch (Exception ex)
            {
                Show(new string[] { "连接或读取失败，当前数据无效。", ex.GetBaseException().Message,
                    "请检查板端监听地址、端口与允许的电脑 IP。" + (once ? "" : "  两秒后重连。") });
                if (once) return 1;
                Thread.Sleep(2000);
            }
        }
    }
}
