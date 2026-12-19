using System.Text.Json;
using LibreMetaverse.StructuredData;
using Xunit;

namespace FirestormMcp.Tests;

public sealed class CatalogTests
{
    private const string Uuid = "0f0f0f0f-1111-2222-3333-444444444444";
    private static readonly ViewerTool Sample = new("sample", "building", "change", "A sample.",
        "object_id:id! link:int size:vec3 color:color faces:ints ids:ids text:str on:bool alpha:num kind:box|ring values:map");

    private static OSDMap Parse(string json) =>
        Sample.Arguments(JsonSerializer.Deserialize<Dictionary<string, JsonElement>>(json));

    [Fact]
    public void Schema_lists_types_and_required_parameters()
    {
        var schema = Sample.Schema();
        Assert.Equal("object", schema.GetProperty("type").GetString());
        Assert.Equal(["object_id"], schema.GetProperty("required").EnumerateArray().Select(e => e.GetString()));
        var p = schema.GetProperty("properties");
        Assert.Equal("integer", p.GetProperty("link").GetProperty("type").GetString());
        Assert.Equal(3, p.GetProperty("size").GetProperty("minItems").GetInt32());
        Assert.Equal(["box", "ring"], p.GetProperty("kind").GetProperty("enum").EnumerateArray().Select(e => e.GetString()));
        Assert.False(schema.GetProperty("additionalProperties").GetBoolean());
    }

    [Fact]
    public void Converts_arguments_to_viewer_types()
    {
        var a = Parse($$"""{"object_id":"{{Uuid}}","link":2,"size":[1,2.5,3],"faces":[0,4],"text":"a\"b","on":true,"alpha":0.5,"kind":"ring","values":{"haze":{"x":1} } }""");
        Assert.Equal(OSDType.UUID, a["object_id"].Type);
        Assert.Equal(OSDType.Integer, a["link"].Type);
        Assert.Equal(2.5, ((OSDArray)a["size"])[1].AsReal());
        Assert.Equal(4, ((OSDArray)a["faces"])[1].AsInteger());
        Assert.Equal("a\"b", a["text"].AsString());
        Assert.True(a["on"].AsBoolean());
        Assert.Equal(1, ((OSDMap)((OSDMap)a["values"])["haze"])["x"].AsInteger());
        Assert.False(a.ContainsKey("color"));
    }

    [Fact]
    public void Leaves_out_null_arguments() => Assert.False(Parse($$"""{"object_id":"{{Uuid}}","link":null}""").ContainsKey("link"));

    [Theory]
    [InlineData("""{}""", "object_id")]
    [InlineData("""{"object_id":"nope"}""", "object_id")]
    [InlineData("""{"object_id":"0f0f0f0f-1111-2222-3333-444444444444","link":1.5}""", "link")]
    [InlineData("""{"object_id":"0f0f0f0f-1111-2222-3333-444444444444","size":[1,2]}""", "size")]
    [InlineData("""{"object_id":"0f0f0f0f-1111-2222-3333-444444444444","kind":"car"}""", "kind")]
    [InlineData("""{"object_id":"0f0f0f0f-1111-2222-3333-444444444444","on":"true"}""", "on")]
    [InlineData("""{"object_id":"0f0f0f0f-1111-2222-3333-444444444444","extra":1}""", "extra")]
    public void Refuses_bad_arguments_by_name(string json, string parameter) =>
        Assert.Contains(parameter, Assert.Throws<ViewerException>(() => Parse(json)).Message);

    [Fact]
    public void Catalogue_is_consistent()
    {
        string[] categories = ["session", "scripts", "contents", "inventory", "objects", "building", "materials", "uploads",
            "social", "avatar", "money", "lookup", "environment", "transfer", "display"];
        Assert.Equal(Catalog.Tools.Count, Catalog.Tools.Select(t => t.Name).Distinct().Count());
        foreach (var t in Catalog.Tools)
        {
            Assert.Contains(t.Category, categories);
            Assert.Contains(t.Access, new[] { "read", "change", "always" });
            Assert.Matches("^[a-z][a-z0-9_]{2,40}$", t.Name);
            Assert.False(string.IsNullOrWhiteSpace(t.Description), t.Name);
            t.Schema();
        }
    }

    [Fact]
    public void Anything_that_spends_or_cannot_be_undone_always_asks()
    {
        foreach (var name in new[] { "pay_avatar", "pay_object", "buy_object", "give_item", "give_folder", "delete_permanently",
            "empty_trash", "buy_land", "abandon_land", "set_for_sale", "deed_to_group", "subdivide_land", "join_land",
            "apply_eep_to_parcel", "apply_eep_to_region", "upload_texture", "upload_sound", "upload_animation",
            "upload_pbr_material", "upload_mesh", "set_parcel_settings", "set_parcel_access", "set_region_settings" })
            Assert.Equal("always", ToolPolicy.All[name].Access);
    }
}
