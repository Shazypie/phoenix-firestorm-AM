using LibreMetaverse.StructuredData;
using ModelContextProtocol.Protocol;
using ModelContextProtocol.Server;

namespace FirestormMcp;

/// Offers one catalogue entry over MCP and passes calls on to Firestorm.
public sealed class CatalogTool(ViewerTool tool, LeapBridge viewer) : McpServerTool
{
    // Firestorm gives up on its own before this; saving many items takes a while.
    private static readonly TimeSpan CallTimeout = TimeSpan.FromMinutes(5);

    public override Tool ProtocolTool { get; } = new()
    {
        Name = tool.Name,
        Description = tool.Description,
        InputSchema = tool.Schema(),
        Annotations = new ToolAnnotations { ReadOnlyHint = tool.Access == "read", DestructiveHint = tool.Access == "always" },
    };

    public override IReadOnlyList<object> Metadata { get; } = [];

    public override async ValueTask<CallToolResult> InvokeAsync(RequestContext<CallToolRequestParams> request, CancellationToken ct = default)
    {
        var reply = await viewer.RequestAsync("FSMCP", "call",
            new OSDMap { ["tool"] = tool.Name, ["args"] = tool.Arguments(request.Params?.Arguments) }, CallTimeout, ct);
        reply.Remove("reqid");
        var content = new List<ContentBlock>();
        if (reply["images"] is OSDArray images)
        {
            reply.Remove("images");
            foreach (var path in images.Select(i => i.AsString()))
            {
                content.Add(ImageContentBlock.FromBytes(await File.ReadAllBytesAsync(path, ct), path.EndsWith(".jpg") ? "image/jpeg" : "image/png"));
                File.Delete(path);
            }
        }
        content.Insert(0, new TextContentBlock { Text = OSDParser.SerializeJsonString(reply) });
        return new CallToolResult { Content = content };
    }
}
