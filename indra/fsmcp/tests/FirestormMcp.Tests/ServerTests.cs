using System.Net;
using System.Text;
using LibreMetaverse.StructuredData;
using ModelContextProtocol.Client;
using ModelContextProtocol.Protocol;
using Microsoft.AspNetCore.Builder;
using Xunit;

namespace FirestormMcp.Tests;

public sealed class ServerTests : IAsyncLifetime
{
    private const string Token = "test-token";
    private readonly FakeViewer viewer = new();
    private readonly string log = Path.GetTempFileName();
    private WebApplication app = null!;
    private string url = "";
    private bool allow = true;
    private string inventory = "ask";
    private OSDMap listenerReply = new();

    public async Task InitializeAsync()
    {
        viewer.Respond = (pump, data) => (pump, data["op"].AsString()) switch
        {
            ("FSMCP", "authorize") => allow ? new OSDMap { ["allowed"] = true }
                                            : new OSDMap { ["allowed"] = false, ["reason"] = "Inventory is off" },
            ("FSMCP", "getPermissions") => new OSDMap { ["inventory"] = inventory, ["scripts"] = "ask", ["session"] = "ask", ["objects"] = "read" },
            _ => listenerReply,
        };
        await viewer.StartAsync();
        app = ServerApp.Build(viewer.Bridge, new ViewerConfig(0, Token, log));
        await app.StartAsync();
        url = app.Urls.First() + "/mcp";
    }

    public async Task DisposeAsync() { await app.DisposeAsync(); viewer.Dispose(); File.Delete(log); }

    private Task<McpClient> Connect() => McpClient.CreateAsync(new HttpClientTransport(new HttpClientTransportOptions
    {
        Endpoint = new Uri(url), TransportMode = HttpTransportMode.StreamableHttp,
        AdditionalHeaders = new Dictionary<string, string> { ["Authorization"] = "Bearer " + Token },
    }));

    private static string Text(CallToolResult r) => string.Join("\n", r.Content.OfType<TextContentBlock>().Select(c => c.Text));

    private async Task<HttpStatusCode> Post(string? token, string? origin = null, string? host = null)
    {
        using var http = new HttpClient();
        var request = new HttpRequestMessage(HttpMethod.Post, url)
        { Content = new StringContent("{}", Encoding.UTF8, "application/json") };
        if (token != null) request.Headers.Add("Authorization", "Bearer " + token);
        if (origin != null) request.Headers.Add("Origin", origin);
        if (host != null) request.Headers.Host = host;
        return (await http.SendAsync(request)).StatusCode;
    }

    [Fact] public void Listens_only_on_this_computer() => Assert.StartsWith("http://127.0.0.1:", url);
    [Fact] public async Task Rejects_a_missing_token() => Assert.Equal(HttpStatusCode.Unauthorized, await Post(null));
    [Fact] public async Task Rejects_a_wrong_token() => Assert.Equal(HttpStatusCode.Unauthorized, await Post("nope"));
    [Fact] public async Task Rejects_web_pages() => Assert.Equal(HttpStatusCode.Forbidden, await Post(Token, "https://evil.example"));
    [Fact] public async Task Rejects_rebound_hosts() => Assert.Equal(HttpStatusCode.Forbidden, await Post(Token, host: "evil.example"));

    [Fact]
    public async Task Every_tool_has_a_permission_category()
    {
        await using var client = await Connect();
        var tools = await client.ListToolsAsync();
        Assert.NotEmpty(tools);
        Assert.All(tools, t => Assert.True(ToolPolicy.All.ContainsKey(t.Name), t.Name));
        Assert.All(tools, t => Assert.False(string.IsNullOrWhiteSpace(t.Description), t.Name));
    }

    [Fact]
    public async Task Does_nothing_when_the_viewer_refuses()
    {
        allow = false;
        await using var client = await Connect();
        var result = await client.CallToolAsync("search_inventory", new Dictionary<string, object?> { ["name"] = "door" });
        Assert.True(result.IsError);
        Assert.Contains("Inventory is off", Text(result));
        Assert.DoesNotContain(viewer.Requests, r => r.Pump == "LLInventory");
    }

    [Fact]
    public async Task Hides_tools_the_user_has_not_allowed()
    {
        inventory = "off";
        await using var client = await Connect();
        var names = (await client.ListToolsAsync()).Select(t => t.Name).ToList();
        Assert.DoesNotContain("search_inventory", names);
        Assert.Contains("read_script", names);
        Assert.DoesNotContain("select_object", names); // a change, in a read-only category
    }

    [Fact]
    public async Task Firestorm_runs_catalogue_tools_after_approval()
    {
        listenerReply = new OSDMap { ["text"] = "default {}" };
        await using var client = await Connect();
        var result = await client.CallToolAsync("read_script", new Dictionary<string, object?> { ["item_id"] = "0f0f0f0f-1111-2222-3333-444444444444" });
        Assert.Contains("default {}", Text(result));
        var ops = viewer.Requests.Select(r => r.Data["op"].AsString()).ToList();
        Assert.True(ops.IndexOf("authorize") < ops.IndexOf("call"));
        var call = viewer.Requests.First(r => r.Data["op"].AsString() == "call");
        Assert.Equal("FSMCP", call.Pump);
        Assert.Equal("read_script", call.Data["tool"].AsString());
        Assert.Equal("0f0f0f0f-1111-2222-3333-444444444444", ((OSDMap)call.Data["args"])["item_id"].AsString());
    }

    [Fact]
    public async Task Bad_arguments_are_refused_before_the_user_is_asked()
    {
        await using var client = await Connect();
        var result = await client.CallToolAsync("read_script", new Dictionary<string, object?> { ["item_id"] = "nope" });
        Assert.True(result.IsError);
        Assert.DoesNotContain(viewer.Requests, r => r.Data["op"].AsString() is "authorize" or "call");
    }

    [Theory]
    [InlineData("pay_avatar", """{"agent_id":"0f0f0f0f-1111-2222-3333-444444444444","amount":10}""", 10)]
    [InlineData("upload_texture", """{"path":"/a.png","cost":25}""", 25)]
    [InlineData("upload_files_to_object", """{"object_id":"0f0f0f0f-1111-2222-3333-444444444444","paths":["/a.png"]}""", null)]
    [InlineData("set_for_sale", """{"object_id":"0f0f0f0f-1111-2222-3333-444444444444","for_sale":true,"price":5}""", null)]
    public async Task Tells_the_viewer_the_price_only_when_the_tool_keeps_to_it(string tool, string arguments, int? price)
    {
        await using var client = await Connect();
        await client.CallToolAsync(tool, System.Text.Json.JsonSerializer.Deserialize<Dictionary<string, object?>>(arguments));
        var ask = viewer.Requests.Single(r => r.Data["op"].AsString() == "authorize").Data;
        Assert.Equal(price, ask.TryGetValue("price", out var sent) ? sent.AsInteger() : null);
    }

    [Fact]
    public void Every_priced_tool_has_its_price_argument_and_the_limit_is_out_of_reach()
    {
        foreach (var (tool, argument) in ToolPolicy.PriceArguments)
            Assert.Contains($" {argument}:int", Catalog.Tools.Single(t => t.Name == tool).Parameters);
        Assert.Throws<ViewerException>(() => ProtectedData.CheckWritable("FSMCPAskAbove"));
    }

    [Fact]
    public async Task Pictures_from_firestorm_reach_the_agent_and_are_deleted()
    {
        var file = Path.GetTempFileName();
        await File.WriteAllBytesAsync(file, [1, 2, 3]);
        listenerReply = new OSDMap { ["images"] = new OSDArray { file } };
        await using var client = await Connect();
        var result = await client.CallToolAsync("read_script", new Dictionary<string, object?> { ["item_id"] = "0f0f0f0f-1111-2222-3333-444444444444" });
        Assert.Equal([1, 2, 3], Assert.Single(result.Content.OfType<ImageContentBlock>()).DecodedData.ToArray());
        Assert.False(File.Exists(file));
    }

    [Fact]
    public async Task Asks_the_viewer_before_changing_a_setting()
    {
        await using var client = await Connect();
        listenerReply = new OSDMap { ["name"] = "RenderFarClip", ["value"] = 64.0 };
        await client.CallToolAsync("set_setting", new Dictionary<string, object?> { ["name"] = "RenderFarClip", ["value"] = "64" });
        var ask = viewer.Requests.First(r => r.Pump == "FSMCP").Data;
        Assert.Equal("change", ask["access"].AsString());
        Assert.Equal("session", ask["category"].AsString());
        Assert.Contains("RenderFarClip", ask["summary"].AsString());
        Assert.Contains(viewer.Requests, r => r.Pump == "LLViewerControl" && r.Data["op"].AsString() == "set");
    }

    [Theory]
    [InlineData("FSMCPToken")] [InlineData("FSMCPAccessInventory")] [InlineData("FSAIClaudeAPIKey")]
    [InlineData("LeapCommand")] [InlineData("MFAHash")] [InlineData("UserLoginInfo")]
    public async Task Never_reads_or_changes_protected_settings(string name)
    {
        await using var client = await Connect();
        foreach (var (tool, args) in new[] {
            ("get_setting", new Dictionary<string, object?> { ["name"] = name }),
            ("set_setting", new Dictionary<string, object?> { ["name"] = name, ["value"] = "1" }) })
            Assert.True((await client.CallToolAsync(tool, args)).IsError);
        Assert.DoesNotContain(viewer.Requests, r => r.Pump == "LLViewerControl");
    }

    [Fact]
    public async Task Log_is_filtered_and_secrets_are_hidden()
    {
        await File.WriteAllLinesAsync(log, [
            "INFO noise", "WARN Script token=abc123 bad",
            "WARN Script https://simhost.agni.secondlife.io:12043/cap/0f0f0f0f-1111-2222-3333-444444444444 failed"]);
        await using var client = await Connect();
        var text = Text(await client.CallToolAsync("read_log", new Dictionary<string, object?> { ["contains"] = "script" }));
        Assert.DoesNotContain("noise", text);
        Assert.DoesNotContain("abc123", text);
        Assert.DoesNotContain("0f0f0f0f", text);
        Assert.Contains("failed", text);
    }
}
