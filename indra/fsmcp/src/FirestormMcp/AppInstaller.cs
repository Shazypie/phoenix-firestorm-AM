using System.Diagnostics;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using LibreMetaverse.StructuredData;

namespace FirestormMcp;

/// Adds this server to an AI app, when the user presses Install in Preferences > MCP > Connect.
public sealed partial class AppInstaller(string home, string url, string token, Action<string> openInClaude)
{
    private const string Name = "firestorm";
    private static readonly JsonSerializerOptions Indented = new() { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };

    /// Waits for the button for as long as Firestorm runs. The viewer answers "nextInstall" when it is pressed.
    public static async Task RunAsync(LeapBridge viewer, ViewerConfig config)
    {
        var installer = new AppInstaller(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),
            $"http://127.0.0.1:{config.Port}/mcp", config.Token, OpenInClaude);
        try
        {
            while (true)
            {
                var request = await viewer.RequestAsync("FSMCP", "nextInstall", timeout: Timeout.InfiniteTimeSpan);
                string message;
                try { message = installer.Install(request["app"].AsString()); }
                catch (Exception e) { message = "Not installed: " + e.Message; }
                await viewer.RequestAsync("FSMCP", "installDone", new OSDMap { ["message"] = message });
            }
        }
        catch (ViewerException) { } // Firestorm closed the connection
    }

    /// Returns what to tell the user, and throws when nothing was installed.
    public string Install(string app)
    {
        switch (app)
        {
            case "claude":
                openInClaude(FindExtension(AppContext.BaseDirectory));
                return "Claude is opening its install window. Press Install there, then paste the access token, which is on your clipboard.";
            case "chatgpt":
                var codex = Environment.GetEnvironmentVariable("CODEX_HOME") is { Length: > 0 } custom ? custom : Path.Combine(home, ".codex");
                return Update(codex, "config.toml", "ChatGPT or Codex", AddToToml);
            case "gemini":
                return Update(Path.Combine(home, ".gemini"), "settings.json", "Gemini CLI", AddToJson);
            default:
                throw new ArgumentException("unknown app.");
        }
    }

    private static string Update(string folder, string file, string app, Func<string, string> change)
    {
        if (!Directory.Exists(folder)) throw new IOException($"{app} was not found on this computer. Open it once, then try again.");
        var path = Path.Combine(folder, file);
        // Follow a link, so that it is not replaced by a normal file.
        var exists = File.Exists(path);
        if (exists) path = File.ResolveLinkTarget(path, true)?.FullName ?? path;
        var before = exists ? File.ReadAllText(path) : "";
        var after = change(before);
        if (after == before) return $"Firestorm is already installed. Restart {app} if you don't see it.";

        // The settings may hold access tokens, so only the user may read a new file.
        var temporary = path + ".firestorm-new";
        File.Delete(temporary);
        var options = new FileStreamOptions { Mode = FileMode.CreateNew, Access = FileAccess.Write };
        if (!OperatingSystem.IsWindows())
            options.UnixCreateMode = exists ? File.GetUnixFileMode(path) : UnixFileMode.UserRead | UnixFileMode.UserWrite;
        using (var writer = new StreamWriter(temporary, new UTF8Encoding(false), options)) writer.Write(after);
        if (exists) File.Copy(path, path + ".firestorm-backup", true);
        File.Move(temporary, path, true);
        return $"Installed. Restart {app} to use Firestorm.";
    }

    public string AddToToml(string text)
    {
        var newline = text.Contains("\r\n") ? "\r\n" : "\n";
        string[] entry = [$"url = \"{url}\"", $"http_headers = {{ Authorization = \"Bearer {token}\" }}"];
        var result = new List<string>();
        var multiline = ""; // the quotes that end the string we are inside
        var skipping = false;
        var top = true;
        var inside = false;
        var added = false;
        foreach (var line in text.Split('\n').Select(l => l.TrimEnd('\r')))
        {
            var plain = multiline == "";
            if (plain && TableHeader().IsMatch(line))
            {
                top = false;
                inside = OwnTable().IsMatch(line);
                skipping = OwnHeaders().IsMatch(line);
                if (inside)
                {
                    result.Add(line);
                    result.AddRange(entry);
                    added = true;
                    continue;
                }
            }
            else if (plain && (top && InlineServers().IsMatch(line) || ServersTable().IsMatch(result.LastOrDefault(l => TableHeader().IsMatch(l)) ?? "") && InlineOwn().IsMatch(line)))
                throw new InvalidDataException("config.toml lists its MCP servers in a way Firestorm can't change safely. Use Copy settings instead.");
            foreach (var quotes in new[] { "\"\"\"", "'''" })
                if ((multiline == "" || multiline == quotes) && line.Split(quotes).Length % 2 == 0)
                    multiline = multiline == "" ? quotes : "";
            if (skipping || plain && inside && OwnKeys().IsMatch(line)) continue;
            result.Add(line);
        }
        if (!added)
        {
            while (result.Count > 0 && result[^1].Trim() == "") result.RemoveAt(result.Count - 1);
            if (result.Count > 0) result.Add("");
            result.AddRange([$"[mcp_servers.{Name}]", .. entry, ""]);
        }
        return string.Join(newline, result);
    }

    public string AddToJson(string text)
    {
        JsonObject settings;
        try { settings = text.Trim() == "" ? [] : JsonNode.Parse(text)!.AsObject(); }
        catch (Exception e) when (e is JsonException or InvalidOperationException or NullReferenceException)
        {
            // Comments would be lost, so leave such a file alone.
            throw new InvalidDataException("settings.json has comments or a mistake in it, so Firestorm left it alone.");
        }
        if (settings["mcpServers"] is null) settings["mcpServers"] = new JsonObject();
        if (settings["mcpServers"] is not JsonObject servers) throw new InvalidDataException("settings.json has an unexpected mcpServers entry.");
        var server = servers[Name] as JsonObject ?? [];
        if ((string?)(server["httpUrl"] as JsonValue) == url && (server["headers"] as JsonObject)?["Authorization"]?.ToString() == "Bearer " + token) return text;
        foreach (var other in new[] { "url", "command", "args" }) server.Remove(other);
        server["httpUrl"] = url;
        server["headers"] = new JsonObject { ["Authorization"] = "Bearer " + token };
        servers[Name] = server.Parent is null ? server : server.DeepClone();
        return settings.ToJsonString(Indented) + "\n";
    }

    /// The extension is next to this program, or one folder up in a Mac app.
    public static string FindExtension(string folder) =>
        new[] { folder, Path.Combine(folder, "..") }.Select(f => Path.GetFullPath(Path.Combine(f, "firestorm-viewer.mcpb"))).FirstOrDefault(File.Exists)
            ?? throw new FileNotFoundException("this Firestorm does not contain the Claude extension.");

    private static void OpenInClaude(string extension)
    {
        const string missing = "the Claude app was not found. Install it from https://claude.ai/download, open it once, then try again.";
        if (OperatingSystem.IsWindows())
        {
            try { Process.Start(new ProcessStartInfo(extension) { UseShellExecute = true })?.Dispose(); }
            catch (System.ComponentModel.Win32Exception) { throw new IOException(missing); }
            return;
        }
        if (!OperatingSystem.IsMacOS()) throw new IOException("the Claude extension works on Mac and Windows only.");
        // stdin and stdout belong to LEAP, so don't let "open" inherit them.
        using var open = Process.Start(new ProcessStartInfo("/usr/bin/open", ["-a", "Claude", extension])
            { RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true })!;
        if (!open.WaitForExit(20000)) throw new IOException("the Claude app did not answer.");
        if (open.ExitCode != 0) throw new IOException(missing);
    }

    private const string Own = """\s*mcp_servers\s*\.\s*["']?firestorm["']?\s*""";
    [GeneratedRegex("""^\s*\[""")] private static partial Regex TableHeader();
    [GeneratedRegex("""^\s*\[""" + Own + """\]""")] private static partial Regex OwnTable();
    [GeneratedRegex("""^\s*\[""" + Own + """\.\s*["']?http_headers["']?\s*\]""")] private static partial Regex OwnHeaders();
    [GeneratedRegex("""^\s*(url|http_headers|bearer_token_env_var|command|args)\s*=""")] private static partial Regex OwnKeys();
    [GeneratedRegex("""^\s*["']?mcp_servers["']?\s*[.=]""")] private static partial Regex InlineServers();
    [GeneratedRegex("""^\s*\[\s*mcp_servers\s*\]""")] private static partial Regex ServersTable();
    [GeneratedRegex("""^\s*["']?firestorm["']?\s*[.=]""")] private static partial Regex InlineOwn();
}
