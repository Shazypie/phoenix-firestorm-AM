using System.Collections.Concurrent;
using LibreMetaverse.StructuredData;

namespace FirestormMcp;

public sealed class ViewerException(string message) : Exception(message);

/// Sends requests to the viewer's event APIs over LEAP and matches up the replies.
public sealed class LeapBridge(Stream input, Stream output)
{
    private static readonly TimeSpan DefaultTimeout = TimeSpan.FromSeconds(15);
    private readonly ConcurrentDictionary<int, TaskCompletionSource<OSDMap>> pending = new();
    private readonly SemaphoreSlim writing = new(1, 1);
    private readonly TaskCompletionSource closed = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private string replyPump = "";
    private int lastId;

    /// Completes when Firestorm exits or stops this server.
    public Task Closed => closed.Task;

    public async Task StartAsync(CancellationToken ct = default)
    {
        var hello = await LeapCodec.ReadAsync(input, ct)
            ?? throw new ViewerException("Firestorm closed the connection before it started.");
        replyPump = hello.Pump;
        _ = Task.Run(ReadLoop, CancellationToken.None);
    }

    public async Task<OSDMap> RequestAsync(string api, string op, OSDMap? args = null, TimeSpan? timeout = null, CancellationToken ct = default)
    {
        var id = Interlocked.Increment(ref lastId);
        var reply = new TaskCompletionSource<OSDMap>(TaskCreationOptions.RunContinuationsAsynchronously);
        pending[id] = reply;
        try
        {
            if (closed.Task.IsCompleted) throw new ViewerException("Firestorm is not running.");
            var data = new OSDMap();
            foreach (KeyValuePair<string, OSD> arg in args ?? []) data[arg.Key] = arg.Value;
            data["op"] = op;
            data["reply"] = replyPump;
            data["reqid"] = id;
            var frame = LeapCodec.Encode(api, data);
            await writing.WaitAsync(ct);
            try
            {
                // Never cancel halfway through a frame: that would corrupt the stream.
                await output.WriteAsync(frame, CancellationToken.None);
                await output.FlushAsync(CancellationToken.None);
            }
            catch (IOException) { throw new ViewerException("Firestorm is not running."); }
            finally { writing.Release(); }

            var result = await reply.Task.WaitAsync(timeout ?? DefaultTimeout, ct);
            if (result.TryGetValue("error", out var error)) throw new ViewerException(error.AsString());
            return result;
        }
        catch (TimeoutException) { throw new ViewerException($"Firestorm did not answer {api}.{op} in time."); }
        finally { pending.TryRemove(id, out _); }
    }

    private async Task ReadLoop()
    {
        try
        {
            while (await LeapCodec.ReadAsync(input, CancellationToken.None) is { } packet)
                if (packet.Pump == replyPump && packet.Data is OSDMap data && pending.TryRemove(data["reqid"].AsInteger(), out var waiter))
                    waiter.TrySetResult(data);
        }
        catch (Exception e) { Console.Error.WriteLine("LEAP connection failed: " + e.Message); }
        finally
        {
            closed.TrySetResult();
            foreach (var waiter in pending.Values) waiter.TrySetException(new ViewerException("Firestorm closed the connection."));
        }
    }
}
