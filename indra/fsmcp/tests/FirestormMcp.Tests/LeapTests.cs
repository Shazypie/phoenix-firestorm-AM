using System.Text;
using LibreMetaverse;
using LibreMetaverse.StructuredData;
using Xunit;

namespace FirestormMcp.Tests;

public class LeapTests
{
    [Fact]
    public void Encodes_notation_with_a_byte_length_prefix_and_sized_strings()
    {
        var id = new UUID("11111111-2222-3333-4444-555555555555");
        var frame = Encoding.UTF8.GetString(LeapCodec.Encode("LLAgent", new OSDMap
        {
            ["t"] = "it's \"é\"\n", ["n"] = 7, ["r"] = 1.5, ["b"] = true, ["id"] = id, ["a"] = new OSDArray { 1, 2 },
        }));
        var body = frame[(frame.IndexOf(':') + 1)..];
        Assert.Equal(Encoding.UTF8.GetByteCount(body), int.Parse(frame[..frame.IndexOf(':')]));
        Assert.Contains("s(10)\"it's \"é\"\n\"", body);
        Assert.Contains("i7", body);
        Assert.Contains("r1.5", body);
        Assert.Contains("true", body);
        Assert.Contains("u11111111-2222-3333-4444-555555555555", body);
        Assert.Contains("[i1,i2]", body);
    }

    [Fact]
    public async Task Reads_binary_frames_with_the_viewers_header_and_returns_null_at_the_end()
    {
        var stream = new MemoryStream(FakeViewer.Frame("p", new OSDMap { ["x"] = 3 }));
        var packet = await LeapCodec.ReadAsync(stream, default);
        Assert.Equal("p", packet!.Value.Pump);
        Assert.Equal(3, ((OSDMap)packet.Value.Data)["x"].AsInteger());
        Assert.Null(await LeapCodec.ReadAsync(stream, default));
    }

    [Fact]
    public async Task Matches_concurrent_replies_to_their_requests()
    {
        using var viewer = new FakeViewer { Respond = (_, d) => new OSDMap { ["echo"] = d["v"] } };
        await viewer.StartAsync();
        var replies = await Task.WhenAll(Enumerable.Range(0, 20).Select(i =>
            viewer.Bridge.RequestAsync("X", "op", new OSDMap { ["v"] = i })));
        Assert.Equal(Enumerable.Range(0, 20), replies.Select(r => r["echo"].AsInteger()));
    }

    [Fact]
    public async Task Turns_a_viewer_error_into_an_exception()
    {
        using var viewer = new FakeViewer { Respond = (_, _) => new OSDMap { ["error"] = "Folder not found" } };
        await viewer.StartAsync();
        var e = await Assert.ThrowsAsync<ViewerException>(() => viewer.Bridge.RequestAsync("X", "op"));
        Assert.Equal("Folder not found", e.Message);
    }

    [Fact]
    public async Task Times_out_when_the_viewer_never_answers()
    {
        using var viewer = new FakeViewer { Respond = (_, _) => null };
        await viewer.StartAsync();
        await Assert.ThrowsAsync<ViewerException>(() =>
            viewer.Bridge.RequestAsync("X", "op", timeout: TimeSpan.FromMilliseconds(50)));
    }

    [Fact]
    public async Task Fails_pending_requests_and_closes_when_the_viewer_exits()
    {
        using var viewer = new FakeViewer { Respond = (_, _) => null };
        await viewer.StartAsync();
        var pending = viewer.Bridge.RequestAsync("X", "op");
        viewer.Exit();
        await Assert.ThrowsAsync<ViewerException>(() => pending);
        await viewer.Bridge.Closed.WaitAsync(TimeSpan.FromSeconds(2));
    }
}
