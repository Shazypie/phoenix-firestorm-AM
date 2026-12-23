using System.Text.Json.Nodes;
using LibreMetaverse.StructuredData;

namespace FirestormMcp.Tests;

public sealed class AppInstallerTests : IDisposable
{
    private const string Url = "http://127.0.0.1:8765/mcp";
    private const string Entry = "[mcp_servers.firestorm]\nurl = \"" + Url + "\"\nhttp_headers = { Authorization = \"Bearer tok\" }\n";
    private readonly string home = Directory.CreateTempSubdirectory("fsmcp").FullName;
    private AppInstaller Installer(string token = "tok") => new(home, Url, token, _ => { });

    public void Dispose() => Directory.Delete(home, true);

    [Fact]
    public void Toml_keeps_everything_else()
    {
        const string before = "model = \"x\" # mine\n\n[mcp_servers.other]\ncommand = \"a\"\n";
        Assert.Equal(before + "\n" + Entry, Installer().AddToToml(before));
        Assert.Equal(Entry, Installer().AddToToml(""));
    }

    [Fact]
    public void Toml_replaces_an_old_entry_and_keeps_the_users_own_options()
    {
        const string before = "[mcp_servers.firestorm]\nurl = \"old\"\nenabled = false\n\n[mcp_servers.firestorm.http_headers]\nAuthorization = \"old\"\n[z]\na = 1\n";
        var after = Installer().AddToToml(before);
        Assert.Equal(Entry + "enabled = false\n\n[z]\na = 1\n", after);
        Assert.Equal(after, Installer().AddToToml(after));
    }

    [Fact]
    public void Toml_ignores_headers_inside_long_strings_and_keeps_windows_line_ends()
    {
        const string before = "note = \"\"\"\r\n[mcp_servers.firestorm]\r\nurl = 1\r\n\"\"\"\r\n";
        Assert.Equal(before + "\r\n" + Entry.Replace("\n", "\r\n"), Installer().AddToToml(before));
    }

    [Theory]
    [InlineData("mcp_servers = { a = { command = \"b\" } }\n")]
    [InlineData("mcp_servers.firestorm.url = \"x\"\n")]
    [InlineData("[mcp_servers]\nfirestorm = { url = \"x\" }\n")]
    public void Toml_refuses_layouts_it_would_break(string text) =>
        Assert.Throws<InvalidDataException>(() => Installer().AddToToml(text));

    [Fact]
    public void Json_keeps_everything_else_and_refuses_comments()
    {
        var after = Installer().AddToJson("""{"theme":"é","mcpServers":{"a":{"command":"b"},"firestorm":{"url":"old","trust":false}}}""");
        var servers = JsonNode.Parse(after)!["mcpServers"]!;
        Assert.Contains("é", after);
        Assert.Equal("b", (string?)servers["a"]!["command"]);
        Assert.Equal("""{"trust":false,"httpUrl":"http://127.0.0.1:8765/mcp","headers":{"Authorization":"Bearer tok"}}""", servers["firestorm"]!.ToJsonString());
        Assert.Equal(after, Installer().AddToJson(after));
        Assert.Throws<InvalidDataException>(() => Installer().AddToJson("{} // note"));
        Assert.Throws<InvalidDataException>(() => Installer().AddToJson("[]"));
    }

    [Fact]
    public void Install_writes_a_backup_and_says_when_the_app_is_missing()
    {
        Assert.Contains("not found", Assert.Throws<IOException>(() => Installer().Install("gemini")).Message);
        var file = Path.Combine(Directory.CreateDirectory(Path.Combine(home, ".gemini")).FullName, "settings.json");
        Assert.StartsWith("Installed", Installer().Install("gemini"));
        if (!OperatingSystem.IsWindows()) Assert.Equal(UnixFileMode.UserRead | UnixFileMode.UserWrite, File.GetUnixFileMode(file));
        var first = File.ReadAllText(file);
        Assert.Contains("already", Installer().Install("gemini"));
        Assert.StartsWith("Installed", Installer("new").Install("gemini"));
        Assert.Equal(first, File.ReadAllText(file + ".firestorm-backup"));
        Assert.Equal(2, Directory.GetFiles(Path.GetDirectoryName(file)!).Length);
    }

    [Fact]
    public void Finds_the_extension_beside_the_program_or_one_folder_up()
    {
        var program = Directory.CreateDirectory(Path.Combine(home, "arm64")).FullName;
        Assert.Throws<FileNotFoundException>(() => AppInstaller.FindExtension(program));
        File.WriteAllText(Path.Combine(home, "firestorm-viewer.mcpb"), "");
        Assert.Equal(Path.Combine(home, "firestorm-viewer.mcpb"), AppInstaller.FindExtension(program));
        Assert.Equal(Path.Combine(home, "firestorm-viewer.mcpb"), AppInstaller.FindExtension(home));
    }

    [Fact]
    public async Task Waits_for_the_button_and_reports_the_result()
    {
        var pressed = false;
        var done = new TaskCompletionSource<string>();
        using var viewer = new FakeViewer
        {
            Respond = (_, d) =>
            {
                if (d["op"].AsString() == "installDone") { done.TrySetResult(d["message"].AsString()); return new OSDMap(); }
                if (pressed) return null;
                pressed = true;
                return new OSDMap { ["app"] = "nonsense" };
            },
        };
        await viewer.StartAsync();
        var running = AppInstaller.RunAsync(viewer.Bridge, new ViewerConfig(1, "t", ""));
        Assert.Equal("Not installed: unknown app.", await done.Task.WaitAsync(TimeSpan.FromSeconds(5)));
        viewer.Exit();
        await running.WaitAsync(TimeSpan.FromSeconds(5));
    }
}
