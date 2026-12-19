namespace FirestormMcp;

/// Access is "read", "change", or "always" (the viewer asks every time, whatever the setting).
public sealed record Policy(string Category, string Access);

/// Every tool must be listed here. The server refuses any tool that isn't.
public static class ToolPolicy
{
    private static Policy Read(string category) => new(category, "read");
    private static Policy Change(string category) => new(category, "change");

    public static readonly IReadOnlyDictionary<string, Policy> All = new Dictionary<string, Policy>(
        Catalog.Tools.Select(t => KeyValuePair.Create(t.Name, new Policy(t.Category, t.Access))))
    {
        ["get_status"] = Read("session"),
        ["read_log"] = Read("session"),
        ["take_screenshot"] = Read("session"),
        ["get_setting"] = Read("session"),
        ["set_setting"] = Change("session"),
        ["set_world_rendering"] = Change("session"),
        ["list_folder"] = Read("inventory"),
        ["search_inventory"] = Read("inventory"),
        ["get_item_info"] = Read("inventory"),
        ["list_nearby_avatars"] = Read("social"),
        ["list_groups"] = Read("social"),
        ["get_position"] = Read("avatar"),
    };
}
