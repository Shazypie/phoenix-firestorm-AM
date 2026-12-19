using System.Text.Json;
using System.Text.Json.Nodes;
using LibreMetaverse;
using LibreMetaverse.StructuredData;

namespace FirestormMcp;

/// A tool that Firestorm runs itself. Parameters are "name:type" with "!" when required;
/// types are id, ids, str, strs, int, ints, num, bool, vec3, vec2, color, map, maps, or a|b|c for a choice.
public sealed record ViewerTool(string Name, string Category, string Access, string Description, string Parameters = "")
{
    private sealed record Parameter(string Name, string Type, bool Required);

    private readonly Parameter[] parameters = Parameters.Split(' ', StringSplitOptions.RemoveEmptyEntries).Select(text =>
    {
        var required = text.EndsWith('!');
        var parts = text.TrimEnd('!').Split(':', 2);
        return new Parameter(parts[0], parts[1], required);
    }).ToArray();

    public JsonElement Schema()
    {
        var properties = new JsonObject();
        foreach (var p in parameters)
        {
            var schema = TypeSchema(p.Type);
            if (Catalog.ParameterHelp.TryGetValue(p.Name, out var help)) schema["description"] = help;
            properties[p.Name] = schema;
        }
        return JsonSerializer.SerializeToElement(new JsonObject
        {
            ["type"] = "object",
            ["properties"] = properties,
            ["required"] = new JsonArray(parameters.Where(p => p.Required).Select(p => (JsonNode)p.Name).ToArray()),
            ["additionalProperties"] = false,
        });
    }

    private static JsonObject TypeSchema(string type) => type switch
    {
        "id" => new() { ["type"] = "string", ["format"] = "uuid" },
        "str" => new() { ["type"] = "string" },
        "int" => new() { ["type"] = "integer" },
        "num" => new() { ["type"] = "number" },
        "bool" => new() { ["type"] = "boolean" },
        "map" => new() { ["type"] = "object" },
        "ids" => List("id"),
        "strs" => List("str"),
        "ints" => List("int"),
        "maps" => List("map"),
        "vec2" => Numbers(2, "[x, y]"),
        "vec3" => Numbers(3, "[x, y, z]"),
        "color" => Numbers(3, "[red, green, blue], each 0 to 1"),
        _ when type.Contains('|') => new() { ["type"] = "string", ["enum"] = new JsonArray(type.Split('|').Select(v => (JsonNode)v).ToArray()) },
        _ => throw new InvalidOperationException($"Unknown parameter type {type}"),
    };

    private static JsonObject List(string item) => new() { ["type"] = "array", ["items"] = TypeSchema(item) };
    private static JsonObject Numbers(int count, string help) => new()
    { ["type"] = "array", ["items"] = TypeSchema("num"), ["minItems"] = count, ["maxItems"] = count, ["description"] = help };

    public OSDMap Arguments(IDictionary<string, JsonElement>? given)
    {
        var result = new OSDMap();
        foreach (var name in given?.Keys ?? [])
            if (parameters.All(p => p.Name != name)) throw new ViewerException($"{Name} has no parameter called {name}.");
        foreach (var p in parameters)
        {
            if (given == null || !given.TryGetValue(p.Name, out var value) || value.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined)
            {
                if (p.Required) throw new ViewerException($"{p.Name} is required.");
                continue;
            }
            result[p.Name] = Convert(p.Type, value) ?? throw new ViewerException($"{p.Name} must be {Expected(p.Type)}.");
        }
        return result;
    }

    private static string Expected(string type) => type switch
    {
        "id" => "a UUID", "str" => "text", "int" => "a whole number", "num" => "a number", "bool" => "true or false", "map" => "an object",
        "vec2" => "two numbers", "vec3" or "color" => "three numbers",
        _ when type.Contains('|') => "one of " + type.Replace("|", ", "),
        _ => "a list of " + type.TrimEnd('s'),
    };

    private static OSD? Convert(string type, JsonElement v)
    {
        switch (type)
        {
            case "id": return v.ValueKind == JsonValueKind.String && UUID.TryParse(v.GetString()!, out var id) ? OSD.FromUUID(id) : null;
            case "str": return v.ValueKind == JsonValueKind.String ? OSD.FromString(v.GetString()!) : null;
            case "int": return v.ValueKind == JsonValueKind.Number && v.TryGetInt32(out var i) ? OSD.FromInteger(i) : null;
            case "num": return v.ValueKind == JsonValueKind.Number && double.IsFinite(v.GetDouble()) ? OSD.FromReal(v.GetDouble()) : null;
            case "bool": return v.ValueKind is JsonValueKind.True or JsonValueKind.False ? OSD.FromBoolean(v.GetBoolean()) : null;
            case "map": return v.ValueKind == JsonValueKind.Object ? Any(v) : null;
            case "ids": return Items("id", v);
            case "strs": return Items("str", v);
            case "ints": return Items("int", v);
            case "maps": return Items("map", v);
            case "vec2": return Items("num", v, 2);
            case "vec3": case "color": return Items("num", v, 3);
            default: return v.ValueKind == JsonValueKind.String && type.Split('|').Contains(v.GetString()) ? OSD.FromString(v.GetString()!) : null;
        }
    }

    private static OSDArray? Items(string type, JsonElement v, int? count = null)
    {
        if (v.ValueKind != JsonValueKind.Array || (count != null && v.GetArrayLength() != count)) return null;
        var list = new OSDArray();
        foreach (var element in v.EnumerateArray())
        {
            if (Convert(type, element) is not { } item) return null;
            list.Add(item);
        }
        return list;
    }

    private static OSD Any(JsonElement v)
    {
        switch (v.ValueKind)
        {
            case JsonValueKind.Object:
                var map = new OSDMap();
                foreach (var p in v.EnumerateObject()) map[p.Name] = Any(p.Value);
                return map;
            case JsonValueKind.Array:
                var array = new OSDArray();
                foreach (var e in v.EnumerateArray()) array.Add(Any(e));
                return array;
            case JsonValueKind.String: return OSD.FromString(v.GetString()!);
            case JsonValueKind.Number: return v.TryGetInt32(out var i) ? OSD.FromInteger(i) : OSD.FromReal(v.GetDouble());
            case JsonValueKind.True: case JsonValueKind.False: return OSD.FromBoolean(v.GetBoolean());
            default: return new OSD();
        }
    }
}
