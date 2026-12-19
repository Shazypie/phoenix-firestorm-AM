using System.ComponentModel;
using System.Text;
using LibreMetaverse;
using LibreMetaverse.StructuredData;
using ModelContextProtocol.Protocol;
using ModelContextProtocol.Server;

namespace FirestormMcp;

[McpServerToolType]
public sealed class ViewerTools(LeapBridge viewer, ViewerConfig config)
{
    private static string Json(OSD value)
    {
        if (value is OSDMap map) map.Remove("reqid");
        return OSDParser.SerializeJsonString(value);
    }

    private async Task<string> Ask(string api, string op, OSDMap? args = null, CancellationToken ct = default) =>
        Json(await viewer.RequestAsync(api, op, args, ct: ct));

    private static UUID Id(string value) =>
        UUID.TryParse(value, out var id) ? id : throw new ViewerException($"'{value}' is not a UUID.");

    // ---- Session and debugging ----

    [McpServerTool(Name = "get_status", ReadOnly = true), Description("Login state, grid, region, parcel, position and FPS.")]
    public Task<string> GetStatus(CancellationToken ct) => Ask("FSMCP", "getStatus", ct: ct);

    [McpServerTool(Name = "read_log", ReadOnly = true), Description("Recent lines from the viewer log, with secrets hidden.")]
    public async Task<string> ReadLog(
        [Description("Only lines containing this text, ignoring case")] string? contains = null,
        [Description("Most lines to return, up to 1000")] int lines = 100, CancellationToken ct = default)
    {
        const int window = 4 * 1024 * 1024;
        await using var file = new FileStream(config.LogPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        var partial = file.Length > window;
        if (partial) file.Seek(-window, SeekOrigin.End);
        var text = await new StreamReader(file, Encoding.UTF8).ReadToEndAsync(ct);
        return string.Join('\n', text.Split('\n').Skip(partial ? 1 : 0)
            .Where(l => l.Length > 0 && (contains == null || l.Contains(contains, StringComparison.OrdinalIgnoreCase)))
            .TakeLast(Math.Clamp(lines, 1, 1000)).Select(ProtectedData.Redact));
    }

    [McpServerTool(Name = "take_screenshot", ReadOnly = true), Description("Picture of the Firestorm window.")]
    public async Task<ImageContentBlock> TakeScreenshot(
        [Description("Include windows and menus, which may show private chat")] bool show_ui = false, CancellationToken ct = default)
    {
        var folder = Directory.CreateTempSubdirectory("firestorm-mcp-");
        try
        {
            var path = Path.Combine(folder.FullName, "screenshot.png");
            var result = await viewer.RequestAsync("FSMCP", "takeScreenshot",
                new OSDMap { ["filename"] = path, ["show_ui"] = show_ui }, TimeSpan.FromSeconds(60), ct);
            if (!result["ok"].AsBoolean()) throw new ViewerException("Firestorm could not take a screenshot.");
            return ImageContentBlock.FromBytes(await File.ReadAllBytesAsync(path, ct), "image/png");
        }
        finally { folder.Delete(true); }
    }

    [McpServerTool(Name = "get_setting", ReadOnly = true), Description("A viewer setting's value, type and meaning.")]
    public Task<string> GetSetting([Description("Debug setting name, such as RenderFarClip")] string name, CancellationToken ct)
    {
        ProtectedData.CheckReadable(name);
        return Ask("LLViewerControl", "get", new OSDMap { ["group"] = "Global", ["key"] = name }, ct);
    }

    [McpServerTool(Name = "set_setting"), Description("Change a viewer setting.")]
    public async Task<string> SetSetting(string name, [Description("New value; true or false for switches")] string value, CancellationToken ct)
    {
        ProtectedData.CheckWritable(name);
        var current = await viewer.RequestAsync("LLViewerControl", "get", new OSDMap { ["group"] = "Global", ["key"] = name }, ct: ct);
        OSD typed = current["value"].Type switch
        {
            OSDType.Boolean => bool.TryParse(value, out var b) ? b : throw new ViewerException($"{name} needs true or false."),
            OSDType.Integer => int.TryParse(value, out var i) ? i : throw new ViewerException($"{name} needs a whole number."),
            OSDType.Real => double.TryParse(value, System.Globalization.CultureInfo.InvariantCulture, out var r) && double.IsFinite(r)
                ? r : throw new ViewerException($"{name} needs a number."),
            OSDType.String => value,
            _ => throw new ViewerException($"{name} has a type that can't be changed here."),
        };
        return await Ask("LLViewerControl", "set", new OSDMap { ["group"] = "Global", ["key"] = name, ["value"] = typed }, ct);
    }

    [McpServerTool(Name = "set_world_rendering"), Description("Turn 3D world drawing on, or off to save GPU. Chat and inventory keep working.")]
    public Task<string> SetWorldRendering(bool enabled, CancellationToken ct) =>
        Ask("LLViewerControl", "set", new OSDMap { ["group"] = "Global", ["key"] = "FSDisableWorldRendering", ["value"] = !enabled }, ct);

    // ---- Inventory ----

    private async Task<OSD> Folder(string? id, CancellationToken ct) => id != null ? Id(id)
        : (await viewer.RequestAsync("LLInventory", "getBasicFolderID", new OSDMap { ["ft_name"] = "root_inv" }, ct: ct))["id"];

    [McpServerTool(Name = "list_folder", ReadOnly = true), Description("Folders and items directly inside an inventory folder.")]
    public async Task<string> ListFolder([Description("Folder UUID; leave out for My Inventory")] string? folder_id = null, CancellationToken ct = default) =>
        await Ask("LLInventory", "getDirectDescendants", new OSDMap { ["folder_id"] = await Folder(folder_id, ct) }, ct);

    [McpServerTool(Name = "search_inventory", ReadOnly = true), Description("Find inventory items and folders.")]
    public async Task<string> SearchInventory(
        [Description("Text in the name; case matters")] string? name = null,
        [Description("Text in the description; case matters")] string? description = null,
        [Description("Asset type, such as lsltext, notecard, texture, object, sound, animatn, settings or material")] string? type = null,
        [Description("Search inside this folder UUID; leave out for everything")] string? folder_id = null,
        [Description("Most results, up to 500")] int limit = 100, CancellationToken ct = default)
    {
        var query = new OSDMap { ["folder_id"] = await Folder(folder_id, ct), ["limit"] = Math.Clamp(limit, 1, 500) };
        if (name != null) query["name"] = name;
        if (description != null) query["desc"] = description;
        if (type != null) query["type"] = type;
        return await Ask("LLInventory", "collectDescendantsIf", query, ct);
    }

    [McpServerTool(Name = "get_item_info", ReadOnly = true), Description("Details of inventory items or folders.")]
    public Task<string> GetItemInfo(string[] ids, CancellationToken ct) =>
        Ask("LLInventory", "getItemsInfo", new OSDMap { ["item_ids"] = new OSDArray(ids.Select(i => OSD.FromUUID(Id(i))).ToList()) }, ct);

    // ---- People and position ----

    [McpServerTool(Name = "list_nearby_avatars", ReadOnly = true), Description("Avatars near you, with UUIDs and positions.")]
    public Task<string> ListNearbyAvatars([Description("Metres")] double distance = 96, CancellationToken ct = default) =>
        Ask("LLAgent", "getNearbyAvatarsList", new OSDMap { ["dist"] = distance }, ct);

    [McpServerTool(Name = "list_groups", ReadOnly = true), Description("Groups you belong to.")]
    public Task<string> ListGroups(CancellationToken ct) => Ask("LLAgent", "getGroups", ct: ct);

    [McpServerTool(Name = "get_position", ReadOnly = true), Description("Your position and facing.")]
    public Task<string> GetPosition(CancellationToken ct) => Ask("LLAgent", "getPosition", ct: ct);
}
