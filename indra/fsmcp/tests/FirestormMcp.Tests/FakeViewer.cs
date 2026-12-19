using System.IO.Pipelines;
using System.Text;
using LibreMetaverse.StructuredData;

namespace FirestormMcp.Tests;

/// Speaks the viewer's half of LEAP: binary LLSD with a header out, notation LLSD in.
public sealed class FakeViewer : IDisposable
{
    private readonly Pipe toServer = new(), fromServer = new();
    public LeapBridge Bridge { get; }
    public List<(string Pump, OSDMap Data)> Requests { get; } = [];
    public Func<string, OSDMap, OSDMap?> Respond { get; set; } = (_, _) => new OSDMap();

    public FakeViewer() => Bridge = new LeapBridge(toServer.Reader.AsStream(), fromServer.Writer.AsStream());

    public async Task StartAsync()
    {
        await Send("reply-pump", new OSDMap { ["command"] = "cmd", ["features"] = new OSDMap() });
        _ = Task.Run(Loop);
        await Bridge.StartAsync();
    }

    public static byte[] Frame(string pump, OSD data)
    {
        var body = OSDParser.SerializeLLSDBinary(new OSDMap { ["pump"] = pump, ["data"] = data }, false);
        var packet = Encoding.ASCII.GetBytes("<? llsd/binary ?>\n").Concat(body).ToArray();
        return Encoding.ASCII.GetBytes($"{packet.Length}:").Concat(packet).ToArray();
    }

    public async Task Send(string pump, OSD data) => await toServer.Writer.WriteAsync(Frame(pump, data));
    public void Exit() => toServer.Writer.Complete();

    private async Task Loop()
    {
        var input = fromServer.Reader.AsStream();
        while (true)
        {
            var length = new StringBuilder();
            int c;
            while ((c = input.ReadByte()) != ':') { if (c < 0) return; length.Append((char)c); }
            var buffer = new byte[int.Parse(length.ToString())];
            await input.ReadExactlyAsync(buffer);
            var packet = (OSDMap)OSDParser.DeserializeLLSDNotation(Encoding.UTF8.GetString(buffer));
            var data = (OSDMap)packet["data"];
            lock (Requests) Requests.Add((packet["pump"].AsString(), data));
            if (Respond(packet["pump"].AsString(), data) is { } reply)
            {
                reply["reqid"] = data["reqid"];
                await Send(data["reply"].AsString(), reply);
            }
        }
    }
    public void Dispose() => toServer.Writer.Complete();
}
